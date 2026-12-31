/*
 * A7-PenOS LVGL 9.2 Streaming Markdown + LaTeX Math Renderer (liba7app)
 *
 * Pipeline:
 *  1. a7_ai_md_prepare_streaming() auto-closes streaming fences/math/emphasis and
 *     normalizes \[...\] / \(...\) to $$...$$ / $...$.
 *  2. md_parse() (mity/md4c) with MD_FLAG_TABLES | MD_FLAG_STRIKETHROUGH |
 *     MD_FLAG_LATEXMATHSPANS | MD_FLAG_NOHTML drives SAX callbacks.
 *  3. Maps blocks & inline spans onto native LVGL 9.2 widgets:
 *     - Headings (H1-H6): accented lv_spangroup (UI_FONT_18 for H1/H2, UI_FONT_14 for H3+)
 *     - Paragraphs, Lists (UL/OL), Blockquotes: lv_spangroup rich text spans
 *       (bold, italic, inline code, strikethrough, inline math -> Unicode)
 *     - Display math ($$...$$): rounded card with horizontal scroll + 2D Unicode layout
 *     - Code blocks: dark/light bordered rounded card with horizontal scroll
 *     - Tables: native LVGL 9.2 lv_table inside horizontal-scroll wrapper with header styling
 *
 * All widgets explicitly bind UI_FONT_14 / UI_FONT_18 (A7OS_Full.ttc FreeType fallback).
 */
#include "a7os/ai_client_core.h"
#include "md4c/md4c.h"
#include "ui/ui_theme.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- Pixel-Exact Monospace Math Font (8x17 / 16x17) ----------------
 *
 * libtexprintf aligns 2D fractions, roots, matrices, and boxes on a fixed column
 * grid (1 col = normal char, 2 cols = CJK/fullwidth). Rendering that grid with
 * proportional UI_FONT_14 (space=4px, '─'=14px) breaks every fraction bar.
 *
 * a7_font_mono_14 snaps every regular glyph to an exact 8px (or 16px wide) cell
 * and synthesizes crisp 8x17 A8 bitmaps for box-drawing, fraction bars, radicals,
 * and tall brackets so adjacent horizontal/vertical segments join with 0px gap
 * and 0px overhang.
 */

#define MONO_CELL_W    8
#define MONO_CELL_H    17
#define MONO_BASE_LINE 4

static bool is_mono_wide_cp(uint32_t cp) {
    return (cp >= 0x1100u && cp <= 0x115Fu) ||
           (cp >= 0x2E80u && cp <= 0x303Eu) ||
           (cp >= 0x3040u && cp <= 0xA4CFu) ||
           (cp >= 0xAC00u && cp <= 0xD7A3u) ||
           (cp >= 0xF900u && cp <= 0xFAFFu) ||
           (cp >= 0xFE10u && cp <= 0xFE19u) ||
           (cp >= 0xFE30u && cp <= 0xFE6Bu) ||
           (cp >= 0xFF01u && cp <= 0xFF60u) ||
           (cp >= 0xFFE0u && cp <= 0xFFE6u) ||
           (cp >= 0x20000u && cp <= 0x2FFFFu);
}

static bool is_synth_math_glyph(uint32_t cp) {
    switch (cp) {
    case 0x00AFu: /* ¯ macron */
    case 0x203Eu: /* ‾ overline */
    case 0x2320u: case 0x2321u: /* ⌠ ⌡ integral */
    case 0x239Bu: case 0x239Cu: case 0x239Du: /* ⎛ ⎜ ⎝ */
    case 0x239Eu: case 0x239Fu: case 0x23A0u: /* ⎞ ⎟ ⎠ */
    case 0x23A1u: case 0x23A2u: case 0x23A3u: /* ⎡ ⎢ ⎣ */
    case 0x23A4u: case 0x23A5u: case 0x23A6u: /* ⎤ ⎥ ⎦ */
    case 0x23A7u: case 0x23A8u: case 0x23A9u: case 0x23AAu: /* ⎧ ⎨ ⎩ ⎪ */
    case 0x23ABu: case 0x23ACu: case 0x23ADu: /* ⎫ ⎬ ⎭ */
    case 0x23B2u: case 0x23B3u: /* ⎲ ⎳ summation */
    case 0x2500u: case 0x2501u: case 0x2502u: /* ─ ━ │ */
    case 0x250Cu: case 0x2510u: case 0x2514u: case 0x2518u: /* ┌ ┐ └ ┘ */
    case 0x251Cu: case 0x2524u: case 0x252Cu: case 0x2534u: case 0x253Cu: /* ├ ┤ ┬ ┴ ┼ */
    case 0x2551u: /* ║ */
    case 0x2571u: case 0x2572u: /* ╱ ╲ */
    case 0x2575u: case 0x2577u: /* ╵ ╷ */
        return true;
    default:
        return false;
    }
}

static inline void synth_px(uint8_t *buf, uint32_t stride, int x, int y, uint8_t v) {
    if (x >= 0 && x < MONO_CELL_W && y >= 0 && y < MONO_CELL_H) {
        if (v > buf[(size_t)y * stride + (size_t)x]) {
            buf[(size_t)y * stride + (size_t)x] = v;
        }
    }
}

static void synth_hline(uint8_t *buf, uint32_t stride, int x0, int x1, int y) {
    for (int x = x0; x <= x1; x++) synth_px(buf, stride, x, y, 255u);
}

static void synth_vline(uint8_t *buf, uint32_t stride, int x, int y0, int y1) {
    for (int y = y0; y <= y1; y++) synth_px(buf, stride, x, y, 255u);
}

static void synth_line(uint8_t *buf, uint32_t stride, int x0, int y0, int x1, int y1) {
    int dx = x1 - x0;
    int dy = y1 - y0;
    int steps = (dx < 0 ? -dx : dx);
    int ady = (dy < 0 ? -dy : dy);
    if (ady > steps) steps = ady;
    if (steps == 0) {
        synth_px(buf, stride, x0, y0, 255u);
        return;
    }
    for (int i = 0; i <= steps; i++) {
        int x = x0 + (dx * i + (dx >= 0 ? steps / 2 : -steps / 2)) / steps;
        int y = y0 + (dy * i + (dy >= 0 ? steps / 2 : -steps / 2)) / steps;
        synth_px(buf, stride, x, y, 255u);
    }
}

static void render_synth_math_glyph(uint32_t cp, uint8_t *dst, uint32_t stride) {
    for (int r = 0; r < MONO_CELL_H; r++) {
        memset(dst + (size_t)r * stride, 0, stride);
    }
    const int mid_y = 8;
    const int mid_x = 4;

    switch (cp) {
    case 0x2500u: /* ─ fraction bar / box horizontal */
        synth_hline(dst, stride, 0, 7, mid_y);
        break;
    case 0x2501u: /* ━ thick horizontal */
        synth_hline(dst, stride, 0, 7, mid_y);
        synth_hline(dst, stride, 0, 7, mid_y + 1);
        break;
    case 0x00AFu: /* ¯ */
    case 0x203Eu: /* ‾ overline */
        synth_hline(dst, stride, 0, 7, 2);
        break;
    case 0x2502u: /* │ vertical */
        synth_vline(dst, stride, mid_x, 0, 16);
        break;
    case 0x2551u: /* ║ double vertical */
        synth_vline(dst, stride, 2, 0, 16);
        synth_vline(dst, stride, 5, 0, 16);
        break;
    case 0x2575u: /* ╵ upper half vertical */
        synth_vline(dst, stride, mid_x, 0, mid_y);
        break;
    case 0x2577u: /* ╷ lower half vertical */
        synth_vline(dst, stride, mid_x, mid_y, 16);
        break;
    case 0x250Cu: /* ┌ */
        synth_hline(dst, stride, mid_x, 7, mid_y);
        synth_vline(dst, stride, mid_x, mid_y, 16);
        break;
    case 0x2510u: /* ┐ */
        synth_hline(dst, stride, 0, mid_x, mid_y);
        synth_vline(dst, stride, mid_x, mid_y, 16);
        break;
    case 0x2514u: /* └ */
        synth_hline(dst, stride, mid_x, 7, mid_y);
        synth_vline(dst, stride, mid_x, 0, mid_y);
        break;
    case 0x2518u: /* ┘ */
        synth_hline(dst, stride, 0, mid_x, mid_y);
        synth_vline(dst, stride, mid_x, 0, mid_y);
        break;
    case 0x251Cu: /* ├ */
        synth_vline(dst, stride, mid_x, 0, 16);
        synth_hline(dst, stride, mid_x, 7, mid_y);
        break;
    case 0x2524u: /* ┤ */
        synth_vline(dst, stride, mid_x, 0, 16);
        synth_hline(dst, stride, 0, mid_x, mid_y);
        break;
    case 0x252Cu: /* ┬ */
        synth_hline(dst, stride, 0, 7, mid_y);
        synth_vline(dst, stride, mid_x, mid_y, 16);
        break;
    case 0x2534u: /* ┴ */
        synth_hline(dst, stride, 0, 7, mid_y);
        synth_vline(dst, stride, mid_x, 0, mid_y);
        break;
    case 0x253Cu: /* ┼ */
        synth_hline(dst, stride, 0, 7, mid_y);
        synth_vline(dst, stride, mid_x, 0, 16);
        break;
    case 0x2572u: /* ╲ radical hook diagonal */
        synth_line(dst, stride, 0, 0, 7, 16);
        break;
    case 0x2571u: /* ╱ forward diagonal */
        synth_line(dst, stride, 7, 0, 0, 16);
        break;
    /* Tall parentheses: ⎛ ⎜ ⎝ ⎞ ⎟ ⎠ */
    case 0x239Bu: /* ⎛ */
        synth_px(dst, stride, 6, 2, 255u);
        synth_px(dst, stride, 5, 3, 255u);
        synth_px(dst, stride, 4, 4, 255u);
        synth_px(dst, stride, 4, 5, 255u);
        synth_vline(dst, stride, 3, 6, 16);
        break;
    case 0x239Cu: /* ⎜ */
        synth_vline(dst, stride, 3, 0, 16);
        break;
    case 0x239Du: /* ⎝ */
        synth_vline(dst, stride, 3, 0, 10);
        synth_px(dst, stride, 4, 11, 255u);
        synth_px(dst, stride, 4, 12, 255u);
        synth_px(dst, stride, 5, 13, 255u);
        synth_px(dst, stride, 6, 14, 255u);
        break;
    case 0x239Eu: /* ⎞ */
        synth_px(dst, stride, 1, 2, 255u);
        synth_px(dst, stride, 2, 3, 255u);
        synth_px(dst, stride, 3, 4, 255u);
        synth_px(dst, stride, 3, 5, 255u);
        synth_vline(dst, stride, 4, 6, 16);
        break;
    case 0x239Fu: /* ⎟ */
        synth_vline(dst, stride, 4, 0, 16);
        break;
    case 0x23A0u: /* ⎠ */
        synth_vline(dst, stride, 4, 0, 10);
        synth_px(dst, stride, 3, 11, 255u);
        synth_px(dst, stride, 3, 12, 255u);
        synth_px(dst, stride, 2, 13, 255u);
        synth_px(dst, stride, 1, 14, 255u);
        break;
    /* Tall square brackets: ⎡ ⎢ ⎣ ⎤ ⎥ ⎦ */
    case 0x23A1u: /* ⎡ */
        synth_hline(dst, stride, 2, 6, 2);
        synth_vline(dst, stride, 2, 2, 16);
        break;
    case 0x23A2u: /* ⎢ */
        synth_vline(dst, stride, 2, 0, 16);
        break;
    case 0x23A3u: /* ⎣ */
        synth_vline(dst, stride, 2, 0, 14);
        synth_hline(dst, stride, 2, 6, 14);
        break;
    case 0x23A4u: /* ⎤ */
        synth_hline(dst, stride, 1, 5, 2);
        synth_vline(dst, stride, 5, 2, 16);
        break;
    case 0x23A5u: /* ⎥ */
        synth_vline(dst, stride, 5, 0, 16);
        break;
    case 0x23A6u: /* ⎦ */
        synth_vline(dst, stride, 5, 0, 14);
        synth_hline(dst, stride, 1, 5, 14);
        break;
    /* Tall curly braces: ⎧ ⎨ ⎩ ⎪ ⎫ ⎬ ⎭ */
    case 0x23A7u: /* ⎧ */
        synth_hline(dst, stride, 5, 6, 2);
        synth_px(dst, stride, 4, 3, 255u);
        synth_vline(dst, stride, 4, 4, 16);
        break;
    case 0x23A8u: /* ⎨ */
        synth_vline(dst, stride, 4, 0, 6);
        synth_px(dst, stride, 3, 7, 255u);
        synth_px(dst, stride, 2, 8, 255u);
        synth_px(dst, stride, 3, 9, 255u);
        synth_vline(dst, stride, 4, 10, 16);
        break;
    case 0x23A9u: /* ⎩ */
        synth_vline(dst, stride, 4, 0, 13);
        synth_px(dst, stride, 4, 13, 255u);
        synth_hline(dst, stride, 5, 6, 14);
        break;
    case 0x23AAu: /* ⎪ */
        synth_vline(dst, stride, 4, 0, 16);
        break;
    case 0x23ABu: /* ⎫ */
        synth_hline(dst, stride, 1, 2, 2);
        synth_px(dst, stride, 3, 3, 255u);
        synth_vline(dst, stride, 3, 4, 16);
        break;
    case 0x23ACu: /* ⎬ */
        synth_vline(dst, stride, 3, 0, 6);
        synth_px(dst, stride, 4, 7, 255u);
        synth_px(dst, stride, 5, 8, 255u);
        synth_px(dst, stride, 4, 9, 255u);
        synth_vline(dst, stride, 3, 10, 16);
        break;
    case 0x23ADu: /* ⎭ */
        synth_vline(dst, stride, 3, 0, 13);
        synth_hline(dst, stride, 1, 2, 14);
        break;
    /* Summation ⎲ ⎳ */
    case 0x23B2u: /* ⎲ */
        synth_hline(dst, stride, 0, 7, 1);
        synth_px(dst, stride, 7, 2, 255u);
        synth_line(dst, stride, 0, 2, 6, 16);
        break;
    case 0x23B3u: /* ⎳ */
        synth_line(dst, stride, 6, 0, 0, 14);
        synth_hline(dst, stride, 0, 7, 15);
        synth_px(dst, stride, 7, 14, 255u);
        break;
    /* Integral ⌠ ⌡ */
    case 0x2320u: /* ⌠ */
        synth_hline(dst, stride, 5, 6, 1);
        synth_px(dst, stride, 4, 2, 255u);
        synth_vline(dst, stride, 4, 3, 16);
        break;
    case 0x2321u: /* ⌡ */
        synth_vline(dst, stride, 4, 0, 13);
        synth_px(dst, stride, 3, 14, 255u);
        synth_hline(dst, stride, 1, 2, 15);
        break;
    default:
        break;
    }
}

static const lv_font_t *mono_sub_font(uint32_t tag) {
    const lv_font_t *f = UI_FONT_14;
    for (uint32_t i = 0; i < tag && f; i++) {
        f = f->fallback;
    }
    return f;
}

static bool mono_get_glyph_dsc(const lv_font_t *font, lv_font_glyph_dsc_t *dsc_out,
                               uint32_t letter, uint32_t letter_next) {
    (void)letter_next;
    if (is_synth_math_glyph(letter)) {
        dsc_out->resolved_font = font;
        dsc_out->adv_w = MONO_CELL_W;
        dsc_out->box_w = MONO_CELL_W;
        dsc_out->box_h = MONO_CELL_H;
        dsc_out->ofs_x = 0;
        dsc_out->ofs_y = -MONO_BASE_LINE;
        dsc_out->format = LV_FONT_GLYPH_FORMAT_A8;
        dsc_out->is_placeholder = 0;
        dsc_out->gid.index = (3u << 30) | (letter & 0x3FFFFFFFu);
        return true;
    }

    const lv_font_t *f = UI_FONT_14;
    uint32_t tag = 0;
    bool found = false;
    while (f && tag < 3u) {
        if (f->get_glyph_dsc(f, dsc_out, letter, 0) && !dsc_out->is_placeholder) {
            found = true;
            break;
        }
        f = f->fallback;
        tag++;
    }
    if (!found) return false;

    uint16_t cell_w = is_mono_wide_cp(letter) ? (uint16_t)(MONO_CELL_W * 2) : (uint16_t)MONO_CELL_W;
    dsc_out->adv_w = cell_w;
    if (dsc_out->box_w > 0) {
        int centered = ((int)cell_w - (int)dsc_out->box_w) / 2;
        if (centered < 0) centered = 0;
        dsc_out->ofs_x = (int16_t)centered;
    } else {
        dsc_out->ofs_x = 0;
    }
    dsc_out->gid.index = (tag << 30) | (dsc_out->gid.index & 0x3FFFFFFFu);
    return true;
}

static const void *mono_get_glyph_bitmap(lv_font_glyph_dsc_t *g_dsc, lv_draw_buf_t *draw_buf) {
    if (!g_dsc || !draw_buf || !draw_buf->data) return NULL;
    uint32_t tag = g_dsc->gid.index >> 30;
    uint32_t orig_gid = g_dsc->gid.index & 0x3FFFFFFFu;

    if (tag == 3u) {
        uint32_t stride = draw_buf->header.stride
                              ? draw_buf->header.stride
                              : lv_draw_buf_width_to_stride(MONO_CELL_W, LV_COLOR_FORMAT_A8);
        if (stride < MONO_CELL_W ||
            (draw_buf->data_size > 0 && (size_t)MONO_CELL_H * (size_t)stride > draw_buf->data_size)) {
            return NULL;
        }
        render_synth_math_glyph(orig_gid, draw_buf->data, stride);
        return draw_buf;
    }

    const lv_font_t *sub = mono_sub_font(tag);
    if (!sub || !sub->get_glyph_bitmap) return NULL;
    lv_font_glyph_dsc_t sub_dsc = *g_dsc;
    sub_dsc.resolved_font = sub;
    sub_dsc.gid.index = orig_gid;
    return sub->get_glyph_bitmap(&sub_dsc, draw_buf);
}

static const lv_font_t a7_font_mono_14 = {
    .get_glyph_dsc = mono_get_glyph_dsc,
    .get_glyph_bitmap = mono_get_glyph_bitmap,
    .release_glyph = NULL,
    .line_height = MONO_CELL_H,
    .base_line = MONO_BASE_LINE,
    .subpx = LV_FONT_SUBPX_NONE,
    .kerning = LV_FONT_KERNING_NONE,
    .dsc = NULL,
    .fallback = NULL,
};

#define MD_MAX_PARENT_DEPTH 8
#define MD_MAX_LIST_DEPTH   6
#define MD_MAX_TABLE_ROWS   32
#define MD_MAX_TABLE_COLS   12
#define MD_MAX_BUF_BYTES    A7_AI_MSG_MAX_BYTES

/* Inline style bitmask */
#define MD_STY_STRONG (1u << 0)
#define MD_STY_EM     (1u << 1)
#define MD_STY_CODE   (1u << 2)
#define MD_STY_DEL    (1u << 3)
#define MD_STY_LINK   (1u << 4)

/* ---------------- Bounded Growable String Buffer ---------------- */

typedef struct {
    char  *data;
    size_t len;
    size_t cap;
    bool   oom;
} rbuf_t;

static void rb_init(rbuf_t *b, size_t init_cap) {
    b->len = 0;
    b->cap = init_cap ? init_cap : 128u;
    b->data = (char *)malloc(b->cap);
    b->oom = (b->data == NULL);
    if (b->data) b->data[0] = '\0';
}

static void rb_clear(rbuf_t *b) {
    b->len = 0;
    if (b->data) b->data[0] = '\0';
}

static void rb_append(rbuf_t *b, const char *s, size_t n) {
    if (!s || n == 0 || b->oom || b->len >= MD_MAX_BUF_BYTES) return;
    if (n > MD_MAX_BUF_BYTES - b->len) n = MD_MAX_BUF_BYTES - b->len;
    if (b->len + n + 1u > b->cap) {
        size_t ncap = b->cap ? b->cap : 128u;
        while (ncap < b->len + n + 1u) {
            if (ncap > MD_MAX_BUF_BYTES / 2u) { ncap = MD_MAX_BUF_BYTES + 1u; break; }
            ncap *= 2u;
        }
        char *nb = (char *)realloc(b->data, ncap);
        if (!nb) { b->oom = true; return; }
        b->data = nb;
        b->cap = ncap;
    }
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
}

static void rb_append_str(rbuf_t *b, const char *s) {
    if (!s) return;
    rb_append(b, s, strlen(s));
}

static void rb_free(rbuf_t *b) {
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

/* ---------------- Theme Palette (Dark & Light) ---------------- */

typedef struct {
    uint32_t text;
    uint32_t heading;
    uint32_t heading_sub;
    uint32_t strong;
    uint32_t em;
    uint32_t code_inline;
    uint32_t strike;
    uint32_t link;
    uint32_t math_inline;
    uint32_t bullet;
    uint32_t quote_bg;
    uint32_t quote_bar;
    uint32_t code_bg;
    uint32_t code_border;
    uint32_t code_text;
    uint32_t code_lang;
    uint32_t math_bg;
    uint32_t math_border;
    uint32_t math_text;
    uint32_t hr_col;
    uint32_t tbl_border;
    uint32_t tbl_head_bg;
    uint32_t tbl_head_fg;
    uint32_t tbl_row_bg;
    uint32_t tbl_alt_bg;
    uint32_t tbl_fg;
} md_palette_t;

static md_palette_t get_palette(bool dark_mode) {
    md_palette_t p;
    if (dark_mode) {
        p.text        = 0xEBEBF0u;
        p.heading     = 0xFFFFFFu;
        p.heading_sub = 0x64B5F6u;
        p.strong      = 0xFFFFFFu;
        p.em          = 0x9BC4FFu;
        p.code_inline = 0x64D2FFu;
        p.strike      = 0x8E8E93u;
        p.link        = 0x5EA2FFu;
        p.math_inline = 0xFFD60Au;
        p.bullet      = 0x3482FFu;
        p.quote_bg    = 0x161820u;
        p.quote_bar   = 0x3482FFu;
        p.code_bg     = 0x121318u;
        p.code_border = 0x2C2D36u;
        p.code_text   = 0xD8DCE6u;
        p.code_lang   = 0x7E8799u;
        p.math_bg     = 0x141A26u;
        p.math_border = 0x2A436Cu;
        p.math_text   = 0xE6F1FFu;
        p.hr_col      = 0x38383Eu;
        p.tbl_border  = 0x32343Eu;
        p.tbl_head_bg = 0x243048u;
        p.tbl_head_fg = 0xFFFFFFu;
        p.tbl_row_bg  = 0x16161Au;
        p.tbl_alt_bg  = 0x1E1E24u;
        p.tbl_fg      = 0xE5E5EAu;
    } else {
        p.text        = 0x1C1C1Eu;
        p.heading     = 0x0A0A0Cu;
        p.heading_sub = 0x1D4ED8u;
        p.strong      = 0x000000u;
        p.em          = 0x3B5BDBu;
        p.code_inline = 0x0066CCu;
        p.strike      = 0x8E8E93u;
        p.link        = 0x1D4ED8u;
        p.math_inline = 0x9A4D00u;
        p.bullet      = 0x2563EBu;
        p.quote_bg    = 0xF1F4F9u;
        p.quote_bar   = 0x3482FFu;
        p.code_bg     = 0xEEF1F6u;
        p.code_border = 0xCFD6E2u;
        p.code_text   = 0x1E293Bu;
        p.code_lang   = 0x64748Bu;
        p.math_bg     = 0xEDF3FFu;
        p.math_border = 0xB6CEFAu;
        p.math_text   = 0x0F2557u;
        p.hr_col      = 0xCBD5E1u;
        p.tbl_border  = 0xCBD5E1u;
        p.tbl_head_bg = 0xDCE7F8u;
        p.tbl_head_fg = 0x0F172Au;
        p.tbl_row_bg  = 0xFFFFFFu;
        p.tbl_alt_bg  = 0xF5F7FAu;
        p.tbl_fg      = 0x1F2937u;
    }
    return p;
}

/* ---------------- Renderer SAX Context ---------------- */

typedef struct {
    bool     ordered;
    unsigned index;
} md_list_frame_t;

typedef struct {
    bool             dark_mode;
    md_palette_t     pal;

    /* Nested parent container stack (root + blockquotes) */
    lv_obj_t        *parents[MD_MAX_PARENT_DEPTH];
    int              parent_top;

    /* Current rich-text spangroup for paragraph / heading / list item */
    lv_obj_t        *cur_sg;
    bool             cur_sg_has_text;
    unsigned         heading_level; /* 0 = normal, 1..6 = heading */
    uint32_t         style_mask;

    /* List nesting */
    md_list_frame_t  list_stack[MD_MAX_LIST_DEPTH];
    int              list_depth;
    bool             li_prefix_pending;

    /* Code block state */
    bool             in_code_block;
    char             code_lang[32];
    rbuf_t           code_buf;

    /* Math span state (inline or display) */
    bool             in_math_inline;
    bool             in_math_display;
    rbuf_t           math_buf;

    /* Table capture state */
    bool             in_table;
    bool             in_cell;
    uint32_t         tbl_rows;
    uint32_t         tbl_cols;
    uint32_t         cur_row;
    uint32_t         cur_col;
    char           **tbl_cells; /* [MD_MAX_TABLE_ROWS * MD_MAX_TABLE_COLS] */
    rbuf_t           cell_buf;
} md_ctx_t;

static lv_obj_t *cur_parent(md_ctx_t *ctx) {
    return ctx->parents[ctx->parent_top];
}

static void detach_spangroup(md_ctx_t *ctx) {
    if (!ctx->cur_sg) return;
    if (!ctx->cur_sg_has_text) {
        lv_obj_delete(ctx->cur_sg);
    } else {
        lv_spangroup_refr_mode(ctx->cur_sg);
    }
    ctx->cur_sg = NULL;
    ctx->cur_sg_has_text = false;
}

static lv_obj_t *ensure_spangroup(md_ctx_t *ctx) {
    if (ctx->cur_sg) return ctx->cur_sg;
    lv_obj_t *sg = lv_spangroup_create(cur_parent(ctx));
    lv_obj_set_width(sg, LV_PCT(100));
    lv_obj_set_height(sg, LV_SIZE_CONTENT);
    lv_spangroup_set_mode(sg, LV_SPAN_MODE_BREAK);
    lv_spangroup_set_overflow(sg, LV_SPAN_OVERFLOW_CLIP);
    lv_spangroup_set_align(sg, LV_TEXT_ALIGN_LEFT);
    lv_obj_set_style_bg_opa(sg, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(sg, 0, 0);
    lv_obj_set_style_pad_all(sg, 0, 0);
    lv_obj_set_style_text_line_space(sg, 2, 0);

    if (ctx->list_depth > 0 && ctx->heading_level == 0) {
        int32_t indent = (ctx->list_depth - 1) * 12;
        if (indent > 0) lv_obj_set_style_pad_left(sg, indent, 0);
    }
    if (ctx->heading_level > 0) {
        lv_obj_set_style_pad_top(sg, (ctx->heading_level <= 2u) ? 4 : 2, 0);
        lv_obj_set_style_pad_bottom(sg, 1, 0);
    }

    ctx->cur_sg = sg;
    ctx->cur_sg_has_text = false;
    return sg;
}

static void add_styled_span(md_ctx_t *ctx, const char *text, uint32_t color_hex,
                            const lv_font_t *font, bool strike, bool underline) {
    if (!text || text[0] == '\0') return;
    lv_obj_t *sg = ensure_spangroup(ctx);
    lv_span_t *sp = lv_spangroup_new_span(sg);
    if (!sp) return;
    lv_span_set_text(sp, text);
    lv_style_t *st = lv_span_get_style(sp);
    lv_style_set_text_color(st, lv_color_hex(color_hex));
    lv_style_set_text_font(st, font ? font : UI_FONT_14);
    lv_text_decor_t decor = LV_TEXT_DECOR_NONE;
    if (strike)    decor |= LV_TEXT_DECOR_STRIKETHROUGH;
    if (underline) decor |= LV_TEXT_DECOR_UNDERLINE;
    if (decor != LV_TEXT_DECOR_NONE) {
        lv_style_set_text_decor(st, decor);
    }
    ctx->cur_sg_has_text = true;
}

static void emit_pending_li_prefix(md_ctx_t *ctx) {
    if (!ctx->li_prefix_pending || ctx->list_depth <= 0) return;
    ctx->li_prefix_pending = false;
    md_list_frame_t *lf = &ctx->list_stack[ctx->list_depth - 1];
    char prefix[24];
    if (lf->ordered) {
        snprintf(prefix, sizeof(prefix), "%u. ", lf->index);
    } else {
        snprintf(prefix, sizeof(prefix), "%s ", (ctx->list_depth > 1) ? "◦" : "•");
    }
    add_styled_span(ctx, prefix, ctx->pal.bullet, UI_FONT_14, false, false);
}

static void emit_text_chunk(md_ctx_t *ctx, const char *text, size_t size) {
    if (!text || size == 0) return;

    char *copy = (char *)malloc(size + 1u);
    if (!copy) return;
    memcpy(copy, text, size);
    copy[size] = '\0';

    emit_pending_li_prefix(ctx);

    const lv_font_t *font = UI_FONT_14;
    uint32_t col = ctx->pal.text;
    bool strike = (ctx->style_mask & MD_STY_DEL) != 0u;
    bool underline = (ctx->style_mask & MD_STY_LINK) != 0u;

    if (ctx->heading_level > 0) {
        font = (ctx->heading_level <= 2u) ? UI_FONT_18 : UI_FONT_14;
        col = (ctx->heading_level <= 2u) ? ctx->pal.heading : ctx->pal.heading_sub;
    } else if (ctx->style_mask & MD_STY_CODE) {
        col = ctx->pal.code_inline;
    } else if (ctx->style_mask & MD_STY_DEL) {
        col = ctx->pal.strike;
    } else if (ctx->style_mask & MD_STY_LINK) {
        col = ctx->pal.link;
    } else if (ctx->style_mask & MD_STY_STRONG) {
        col = ctx->pal.strong;
    } else if (ctx->style_mask & MD_STY_EM) {
        col = ctx->pal.em;
    }

    add_styled_span(ctx, copy, col, font, strike, underline);
    free(copy);
}

/* ---------------- Special Block Builders ---------------- */

static void create_math_block_card(md_ctx_t *ctx, const char *latex) {
    char *rendered = a7_ai_math_render_block(latex, A7_AI_MATH_DEFAULT_COLS);
    if (!rendered || rendered[0] == '\0') {
        free(rendered);
        return;
    }

    lv_obj_t *card = lv_obj_create(cur_parent(ctx));
    lv_obj_set_width(card, LV_PCT(100));
    lv_obj_set_height(card, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(card, lv_color_hex(ctx->pal.math_bg), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(ctx->pal.math_border), 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_radius(card, 8, 0);
    lv_obj_set_style_pad_hor(card, 8, 0);
    lv_obj_set_style_pad_ver(card, 6, 0);
    lv_obj_set_style_shadow_width(card, 0, 0);
    lv_obj_set_style_outline_width(card, 0, 0);
    /* Horizontal scroll prevents clipping wide 2D equations on 640px strip */
    lv_obj_set_scroll_dir(card, LV_DIR_HOR);
    lv_obj_set_scrollbar_mode(card, LV_SCROLLBAR_MODE_AUTO);

    lv_obj_t *lbl = lv_label_create(card);
    lv_obj_set_width(lbl, LV_SIZE_CONTENT);
    lv_obj_set_height(lbl, LV_SIZE_CONTENT);
    lv_label_set_long_mode(lbl, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_font(lbl, &a7_font_mono_14, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(ctx->pal.math_text), 0);
    lv_obj_set_style_text_line_space(lbl, 0, 0);
    lv_label_set_text(lbl, rendered);

    free(rendered);
}

static void create_code_block_card(md_ctx_t *ctx) {
    /* Strip single trailing newline common in fenced code blocks */
    if (ctx->code_buf.len > 0 && ctx->code_buf.data[ctx->code_buf.len - 1u] == '\n') {
        ctx->code_buf.data[--ctx->code_buf.len] = '\0';
    }
    if (ctx->code_buf.len == 0) return;

    lv_obj_t *card = lv_obj_create(cur_parent(ctx));
    lv_obj_set_width(card, LV_PCT(100));
    lv_obj_set_height(card, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(card, 2, 0);
    lv_obj_set_style_bg_color(card, lv_color_hex(ctx->pal.code_bg), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(ctx->pal.code_border), 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_radius(card, 8, 0);
    lv_obj_set_style_pad_hor(card, 8, 0);
    lv_obj_set_style_pad_ver(card, 6, 0);
    lv_obj_set_style_shadow_width(card, 0, 0);
    lv_obj_set_style_outline_width(card, 0, 0);
    lv_obj_set_scroll_dir(card, LV_DIR_HOR);
    lv_obj_set_scrollbar_mode(card, LV_SCROLLBAR_MODE_AUTO);

    if (ctx->code_lang[0] != '\0') {
        lv_obj_t *lang_lbl = lv_label_create(card);
        lv_obj_set_style_text_font(lang_lbl, UI_FONT_14, 0);
        lv_obj_set_style_text_color(lang_lbl, lv_color_hex(ctx->pal.code_lang), 0);
        lv_label_set_text(lang_lbl, ctx->code_lang);
    }

    lv_obj_t *lbl = lv_label_create(card);
    lv_obj_set_width(lbl, LV_SIZE_CONTENT);
    lv_obj_set_height(lbl, LV_SIZE_CONTENT);
    lv_label_set_long_mode(lbl, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_font(lbl, &a7_font_mono_14, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(ctx->pal.code_text), 0);
    lv_obj_set_style_text_line_space(lbl, 1, 0);
    lv_label_set_text(lbl, ctx->code_buf.data);
}

static void md_table_draw_task_cb(lv_event_t *e) {
    lv_draw_task_t *task = lv_event_get_draw_task(e);
    if (!task) return;
    lv_draw_dsc_base_t *base = (lv_draw_dsc_base_t *)lv_draw_task_get_draw_dsc(task);
    if (!base || base->part != LV_PART_ITEMS) return;

    bool dark = ((uintptr_t)lv_event_get_user_data(e) != 0u);
    md_palette_t pal = get_palette(dark);
    uint32_t row = base->id1;

    lv_draw_task_type_t type = lv_draw_task_get_type(task);
    if (type == LV_DRAW_TASK_TYPE_FILL) {
        lv_draw_fill_dsc_t *fill = lv_draw_task_get_fill_dsc(task);
        if (fill) {
            if (row == 0u) {
                fill->color = lv_color_hex(pal.tbl_head_bg);
            } else if ((row & 1u) == 0u) {
                fill->color = lv_color_hex(pal.tbl_alt_bg);
            } else {
                fill->color = lv_color_hex(pal.tbl_row_bg);
            }
        }
    } else if (type == LV_DRAW_TASK_TYPE_LABEL) {
        lv_draw_label_dsc_t *lbl = lv_draw_task_get_label_dsc(task);
        if (lbl) {
            lbl->color = lv_color_hex(row == 0u ? pal.tbl_head_fg : pal.tbl_fg);
        }
    }
}

static uint32_t estimate_utf8_px(const char *s) {
    if (!s) return 0;
    uint32_t px = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; ) {
        if (*p < 0x80u) {
            px += 8u;
            p += 1;
        } else if ((*p & 0xE0u) == 0xC0u) {
            px += 12u;
            p += (p[1] ? 2 : 1);
        } else if ((*p & 0xF0u) == 0xE0u) {
            px += 15u;
            p += (p[1] && p[2] ? 3 : 1);
        } else {
            px += 15u;
            p += (p[1] && p[2] && p[3] ? 4 : 1);
        }
    }
    return px;
}

static void flush_table_widget(md_ctx_t *ctx) {
    if (!ctx->tbl_cells || ctx->tbl_rows == 0 || ctx->tbl_cols == 0) return;

    /* Horizontal scroll container prevents squeezing wide tables on 640px display */
    lv_obj_t *wrap = lv_obj_create(cur_parent(ctx));
    lv_obj_set_width(wrap, LV_PCT(100));
    lv_obj_set_height(wrap, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(wrap, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(wrap, 0, 0);
    lv_obj_set_style_outline_width(wrap, 0, 0);
    lv_obj_set_style_shadow_width(wrap, 0, 0);
    lv_obj_set_style_pad_all(wrap, 0, 0);
    lv_obj_set_scroll_dir(wrap, LV_DIR_HOR);
    lv_obj_set_scrollbar_mode(wrap, LV_SCROLLBAR_MODE_AUTO);

    lv_obj_t *tbl = lv_table_create(wrap);
    lv_table_set_row_count(tbl, ctx->tbl_rows);
    lv_table_set_column_count(tbl, ctx->tbl_cols);

    lv_obj_set_style_bg_color(tbl, lv_color_hex(ctx->pal.tbl_row_bg), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(tbl, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(tbl, lv_color_hex(ctx->pal.tbl_border), LV_PART_MAIN);
    lv_obj_set_style_border_width(tbl, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(tbl, 6, LV_PART_MAIN);
    lv_obj_set_style_pad_all(tbl, 0, LV_PART_MAIN);

    lv_obj_set_style_text_font(tbl, UI_FONT_14, LV_PART_ITEMS);
    lv_obj_set_style_text_color(tbl, lv_color_hex(ctx->pal.tbl_fg), LV_PART_ITEMS);
    lv_obj_set_style_border_color(tbl, lv_color_hex(ctx->pal.tbl_border), LV_PART_ITEMS);
    lv_obj_set_style_border_width(tbl, 1, LV_PART_ITEMS);
    lv_obj_set_style_pad_hor(tbl, 6, LV_PART_ITEMS);
    lv_obj_set_style_pad_ver(tbl, 4, LV_PART_ITEMS);

    /* Compute column widths from longest cell text in each column */
    uint32_t col_w[MD_MAX_TABLE_COLS];
    for (uint32_t c = 0; c < ctx->tbl_cols; c++) col_w[c] = 56u;

    for (uint32_t r = 0; r < ctx->tbl_rows; r++) {
        for (uint32_t c = 0; c < ctx->tbl_cols; c++) {
            const char *txt = ctx->tbl_cells[r * MD_MAX_TABLE_COLS + c];
            const char *val = txt ? txt : "";
            lv_table_set_cell_value(tbl, r, c, val);
            uint32_t w = estimate_utf8_px(val) + 18u;
            if (w > col_w[c]) col_w[c] = w;
        }
    }
    for (uint32_t c = 0; c < ctx->tbl_cols; c++) {
        if (col_w[c] > 220u) col_w[c] = 220u;
        lv_table_set_column_width(tbl, c, (int32_t)col_w[c]);
    }

    lv_obj_add_flag(tbl, LV_OBJ_FLAG_SEND_DRAW_TASK_EVENTS);
    lv_obj_add_event_cb(tbl, md_table_draw_task_cb, LV_EVENT_DRAW_TASK_ADDED,
                        (void *)(uintptr_t)(ctx->dark_mode ? 1u : 0u));
}

static void free_table_cells(md_ctx_t *ctx) {
    if (!ctx->tbl_cells) return;
    for (size_t i = 0; i < (size_t)MD_MAX_TABLE_ROWS * MD_MAX_TABLE_COLS; i++) {
        free(ctx->tbl_cells[i]);
    }
    free(ctx->tbl_cells);
    ctx->tbl_cells = NULL;
    ctx->tbl_rows = 0;
    ctx->tbl_cols = 0;
    ctx->cur_row = 0;
    ctx->cur_col = 0;
}

/* ---------------- md4c SAX Callbacks ---------------- */

static int cb_enter_block(MD_BLOCKTYPE type, void *detail, void *userdata) {
    md_ctx_t *ctx = (md_ctx_t *)userdata;
    switch (type) {
    case MD_BLOCK_DOC:
        break;

    case MD_BLOCK_QUOTE:
        detach_spangroup(ctx);
        if (ctx->parent_top + 1 < MD_MAX_PARENT_DEPTH) {
            lv_obj_t *q = lv_obj_create(cur_parent(ctx));
            lv_obj_set_width(q, LV_PCT(100));
            lv_obj_set_height(q, LV_SIZE_CONTENT);
            lv_obj_set_flex_flow(q, LV_FLEX_FLOW_COLUMN);
            lv_obj_set_style_pad_row(q, 3, 0);
            lv_obj_set_style_bg_color(q, lv_color_hex(ctx->pal.quote_bg), 0);
            lv_obj_set_style_bg_opa(q, LV_OPA_COVER, 0);
            lv_obj_set_style_border_color(q, lv_color_hex(ctx->pal.quote_bar), 0);
            lv_obj_set_style_border_width(q, 3, 0);
            lv_obj_set_style_border_side(q, LV_BORDER_SIDE_LEFT, 0);
            lv_obj_set_style_radius(q, 4, 0);
            lv_obj_set_style_pad_left(q, 8, 0);
            lv_obj_set_style_pad_right(q, 6, 0);
            lv_obj_set_style_pad_ver(q, 4, 0);
            lv_obj_set_style_shadow_width(q, 0, 0);
            lv_obj_set_style_outline_width(q, 0, 0);
            lv_obj_remove_flag(q, LV_OBJ_FLAG_SCROLLABLE);
            ctx->parents[++ctx->parent_top] = q;
        }
        break;

    case MD_BLOCK_UL:
        detach_spangroup(ctx);
        if (ctx->list_depth < MD_MAX_LIST_DEPTH) {
            ctx->list_stack[ctx->list_depth].ordered = false;
            ctx->list_stack[ctx->list_depth].index = 0;
            ctx->list_depth++;
        }
        break;

    case MD_BLOCK_OL: {
        detach_spangroup(ctx);
        const MD_BLOCK_OL_DETAIL *d = (const MD_BLOCK_OL_DETAIL *)detail;
        if (ctx->list_depth < MD_MAX_LIST_DEPTH) {
            ctx->list_stack[ctx->list_depth].ordered = true;
            ctx->list_stack[ctx->list_depth].index = d ? (d->start > 0 ? d->start - 1u : 0u) : 0u;
            ctx->list_depth++;
        }
        break;
    }

    case MD_BLOCK_LI:
        detach_spangroup(ctx);
        if (ctx->list_depth > 0) {
            ctx->list_stack[ctx->list_depth - 1].index++;
            ctx->li_prefix_pending = true;
        }
        break;

    case MD_BLOCK_H: {
        detach_spangroup(ctx);
        const MD_BLOCK_H_DETAIL *d = (const MD_BLOCK_H_DETAIL *)detail;
        ctx->heading_level = (d && d->level >= 1u && d->level <= 6u) ? d->level : 3u;
        break;
    }

    case MD_BLOCK_P:
        detach_spangroup(ctx);
        break;

    case MD_BLOCK_HR: {
        detach_spangroup(ctx);
        lv_obj_t *hr = lv_obj_create(cur_parent(ctx));
        lv_obj_set_width(hr, LV_PCT(100));
        lv_obj_set_height(hr, 1);
        lv_obj_set_style_bg_color(hr, lv_color_hex(ctx->pal.hr_col), 0);
        lv_obj_set_style_bg_opa(hr, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(hr, 0, 0);
        lv_obj_set_style_pad_all(hr, 0, 0);
        lv_obj_remove_flag(hr, LV_OBJ_FLAG_SCROLLABLE);
        break;
    }

    case MD_BLOCK_CODE: {
        detach_spangroup(ctx);
        ctx->in_code_block = true;
        ctx->code_lang[0] = '\0';
        rb_clear(&ctx->code_buf);
        const MD_BLOCK_CODE_DETAIL *d = (const MD_BLOCK_CODE_DETAIL *)detail;
        if (d && d->lang.text && d->lang.size > 0) {
            size_t n = d->lang.size < sizeof(ctx->code_lang) - 1u ? d->lang.size : sizeof(ctx->code_lang) - 1u;
            memcpy(ctx->code_lang, d->lang.text, n);
            ctx->code_lang[n] = '\0';
        }
        break;
    }

    case MD_BLOCK_TABLE:
        detach_spangroup(ctx);
        free_table_cells(ctx);
        ctx->tbl_cells = (char **)calloc((size_t)MD_MAX_TABLE_ROWS * MD_MAX_TABLE_COLS, sizeof(char *));
        ctx->in_table = (ctx->tbl_cells != NULL);
        ctx->tbl_rows = 0;
        ctx->tbl_cols = 0;
        ctx->cur_row = 0;
        ctx->cur_col = 0;
        break;

    case MD_BLOCK_TR:
        if (ctx->in_table) {
            ctx->cur_col = 0;
        }
        break;

    case MD_BLOCK_TH:
    case MD_BLOCK_TD:
        if (ctx->in_table) {
            ctx->in_cell = true;
            rb_clear(&ctx->cell_buf);
        }
        break;

    default:
        break;
    }
    return 0;
}

static int cb_leave_block(MD_BLOCKTYPE type, void *detail, void *userdata) {
    (void)detail;
    md_ctx_t *ctx = (md_ctx_t *)userdata;
    switch (type) {
    case MD_BLOCK_QUOTE:
        detach_spangroup(ctx);
        if (ctx->parent_top > 0) ctx->parent_top--;
        break;

    case MD_BLOCK_UL:
    case MD_BLOCK_OL:
        detach_spangroup(ctx);
        if (ctx->list_depth > 0) ctx->list_depth--;
        break;

    case MD_BLOCK_LI:
        detach_spangroup(ctx);
        ctx->li_prefix_pending = false;
        break;

    case MD_BLOCK_H:
        detach_spangroup(ctx);
        ctx->heading_level = 0;
        break;

    case MD_BLOCK_P:
        detach_spangroup(ctx);
        break;

    case MD_BLOCK_CODE:
        create_code_block_card(ctx);
        ctx->in_code_block = false;
        rb_clear(&ctx->code_buf);
        break;

    case MD_BLOCK_TH:
    case MD_BLOCK_TD:
        if (ctx->in_table && ctx->in_cell) {
            if (ctx->cur_row < MD_MAX_TABLE_ROWS && ctx->cur_col < MD_MAX_TABLE_COLS) {
                char *val = strdup(ctx->cell_buf.data ? ctx->cell_buf.data : "");
                if (val) {
                    free(ctx->tbl_cells[ctx->cur_row * MD_MAX_TABLE_COLS + ctx->cur_col]);
                    ctx->tbl_cells[ctx->cur_row * MD_MAX_TABLE_COLS + ctx->cur_col] = val;
                }
                if (ctx->cur_col + 1u > ctx->tbl_cols) ctx->tbl_cols = ctx->cur_col + 1u;
            }
            ctx->cur_col++;
            ctx->in_cell = false;
            rb_clear(&ctx->cell_buf);
        }
        break;

    case MD_BLOCK_TR:
        if (ctx->in_table) {
            if (ctx->cur_row < MD_MAX_TABLE_ROWS) {
                ctx->cur_row++;
                ctx->tbl_rows = ctx->cur_row;
            }
        }
        break;

    case MD_BLOCK_TABLE:
        if (ctx->in_table) {
            flush_table_widget(ctx);
            free_table_cells(ctx);
            ctx->in_table = false;
        }
        break;

    default:
        break;
    }
    return 0;
}

static int cb_enter_span(MD_SPANTYPE type, void *detail, void *userdata) {
    (void)detail;
    md_ctx_t *ctx = (md_ctx_t *)userdata;
    switch (type) {
    case MD_SPAN_STRONG: ctx->style_mask |= MD_STY_STRONG; break;
    case MD_SPAN_EM:     ctx->style_mask |= MD_STY_EM;     break;
    case MD_SPAN_CODE:   ctx->style_mask |= MD_STY_CODE;   break;
    case MD_SPAN_DEL:    ctx->style_mask |= MD_STY_DEL;    break;
    case MD_SPAN_A:      ctx->style_mask |= MD_STY_LINK;   break;
    case MD_SPAN_LATEXMATH:
        ctx->in_math_inline = true;
        rb_clear(&ctx->math_buf);
        break;
    case MD_SPAN_LATEXMATH_DISPLAY:
        if (!ctx->in_cell) detach_spangroup(ctx);
        ctx->in_math_display = true;
        rb_clear(&ctx->math_buf);
        break;
    default:
        break;
    }
    return 0;
}

static int cb_leave_span(MD_SPANTYPE type, void *detail, void *userdata) {
    (void)detail;
    md_ctx_t *ctx = (md_ctx_t *)userdata;
    switch (type) {
    case MD_SPAN_STRONG: ctx->style_mask &= ~MD_STY_STRONG; break;
    case MD_SPAN_EM:     ctx->style_mask &= ~MD_STY_EM;     break;
    case MD_SPAN_CODE:   ctx->style_mask &= ~MD_STY_CODE;   break;
    case MD_SPAN_DEL:    ctx->style_mask &= ~MD_STY_DEL;    break;
    case MD_SPAN_A:      ctx->style_mask &= ~MD_STY_LINK;   break;
    case MD_SPAN_LATEXMATH:
        ctx->in_math_inline = false;
        if (ctx->math_buf.len > 0) {
            char *uni = a7_ai_math_render_inline(ctx->math_buf.data);
            if (uni && uni[0] != '\0') {
                if (ctx->in_cell) {
                    rb_append_str(&ctx->cell_buf, uni);
                } else {
                    emit_pending_li_prefix(ctx);
                    const lv_font_t *f = (ctx->heading_level >= 1u && ctx->heading_level <= 2u)
                                             ? UI_FONT_18 : UI_FONT_14;
                    add_styled_span(ctx, uni, ctx->pal.math_inline, f, false, false);
                }
            }
            free(uni);
        }
        rb_clear(&ctx->math_buf);
        break;
    case MD_SPAN_LATEXMATH_DISPLAY:
        ctx->in_math_display = false;
        if (ctx->math_buf.len > 0) {
            if (ctx->in_cell) {
                char *uni = a7_ai_math_render_inline(ctx->math_buf.data);
                if (uni) {
                    rb_append_str(&ctx->cell_buf, uni);
                    free(uni);
                }
            } else {
                create_math_block_card(ctx, ctx->math_buf.data);
            }
        }
        rb_clear(&ctx->math_buf);
        break;
    default:
        break;
    }
    return 0;
}

static int cb_text(MD_TEXTTYPE type, const MD_CHAR *text, MD_SIZE size, void *userdata) {
    md_ctx_t *ctx = (md_ctx_t *)userdata;
    if (!text || size == 0) return 0;

    if (ctx->in_code_block) {
        rb_append(&ctx->code_buf, text, (size_t)size);
        return 0;
    }
    if (ctx->in_math_inline || ctx->in_math_display) {
        rb_append(&ctx->math_buf, text, (size_t)size);
        return 0;
    }
    if (ctx->in_cell) {
        if (type == MD_TEXT_BR || type == MD_TEXT_SOFTBR) {
            rb_append_str(&ctx->cell_buf, " ");
        } else {
            rb_append(&ctx->cell_buf, text, (size_t)size);
        }
        return 0;
    }

    if (type == MD_TEXT_BR) {
        emit_text_chunk(ctx, "\n", 1u);
        return 0;
    }
    if (type == MD_TEXT_SOFTBR) {
        emit_text_chunk(ctx, "\n", 1u);
        return 0;
    }
    if (type == MD_TEXT_NULLCHAR) {
        emit_text_chunk(ctx, "\xEF\xBF\xBD", 3u);
        return 0;
    }

    emit_text_chunk(ctx, text, (size_t)size);
    return 0;
}

/* ---------------- Public Entry Point ---------------- */

void a7_ai_md_render_into(lv_obj_t *container, const char *markdown_utf8, bool dark_mode) {
    if (!container) return;

    lv_obj_clean(container);
    lv_obj_set_flex_flow(container, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(container, 4, 0);

    if (!markdown_utf8 || markdown_utf8[0] == '\0') return;

    char *prepared = a7_ai_md_prepare_streaming(markdown_utf8);
    if (!prepared) return;

    md_ctx_t *ctx = (md_ctx_t *)calloc(1, sizeof(*ctx));
    if (!ctx) {
        free(prepared);
        return;
    }
    ctx->dark_mode = dark_mode;
    ctx->pal = get_palette(dark_mode);
    ctx->parents[0] = container;
    ctx->parent_top = 0;
    rb_init(&ctx->code_buf, 256u);
    rb_init(&ctx->math_buf, 128u);
    rb_init(&ctx->cell_buf, 64u);

    MD_PARSER parser;
    memset(&parser, 0, sizeof(parser));
    parser.abi_version = 0;
    parser.flags = MD_FLAG_TABLES |
                   MD_FLAG_STRIKETHROUGH |
                   MD_FLAG_LATEXMATHSPANS |
                   MD_FLAG_NOHTML;
    parser.enter_block = cb_enter_block;
    parser.leave_block = cb_leave_block;
    parser.enter_span  = cb_enter_span;
    parser.leave_span  = cb_leave_span;
    parser.text        = cb_text;

    (void)md_parse(prepared, (MD_SIZE)strlen(prepared), &parser, ctx);
    detach_spangroup(ctx);

    free_table_cells(ctx);
    rb_free(&ctx->code_buf);
    rb_free(&ctx->math_buf);
    rb_free(&ctx->cell_buf);
    free(ctx);
    free(prepared);
}
