/*
 * A7-PenOS Scanner Image Stitching, Multi-Line/Figure Composition & PNG Export
 *
 * Pure C11, zero external library dependencies (no zlib.h / libpng needed).
 * Implements:
 *  1. Pure-C multi-frame optical strip stitcher (fallback & host-testable)
 *  2. Paper luminance estimation, ink/edge metrics & smart strip trimming
 *  3. Auto-classification of continuous text/math vs discontinuous figure scans
 *  4. Multi-line canvas composer:
 *       - Continuous strokes stacked vertically from top-left
 *       - Discontinuous strokes (e.g. problem diagrams/figures) placed BELOW the
 *         continuous content block and aligned flush to its RIGHT edge
 *  5. Standard 8-bit grayscale PNG (zlib stored blocks) & PGM P5 writer
 *  6. Aspect-ratio-preserving grayscale -> RGB565 thumbnail renderer for LVGL
 */
#include "a7os/scan_session.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- Gray Image Lifecycle & Metrics ---------------- */

void a7_gray_img_free(a7_gray_img_t *img) {
    if (!img) return;
    free(img->data);
    img->data = NULL;
    img->w = 0;
    img->h = 0;
}

uint8_t a7_scan_estimate_paper_bg(const a7_gray_img_t *img) {
    if (!img || !img->data || img->w == 0 || img->h == 0) {
        return 244u;
    }
    uint32_t hist[256];
    memset(hist, 0, sizeof(hist));

    uint32_t sx = (img->w > 200u) ? (img->w / 200u) : 1u;
    uint32_t sy = (img->h > 80u) ? (img->h / 80u) : 1u;
    uint32_t total = 0;

    for (uint32_t y = 0; y < img->h; y += sy) {
        const uint8_t *row = img->data + (size_t)y * img->w;
        for (uint32_t x = 0; x < img->w; x += sx) {
            hist[row[x]]++;
            total++;
        }
    }
    if (total == 0) return 244u;

    /* 85th percentile captures bright paper background while ignoring specular highlights */
    uint32_t target = (total * 85u) / 100u;
    uint32_t acc = 0;
    uint32_t bg = 244u;
    for (uint32_t v = 0; v < 256u; v++) {
        acc += hist[v];
        if (acc >= target) {
            bg = v;
            break;
        }
    }
    if (bg < 200u) bg = 228u;
    if (bg > 252u) bg = 252u;
    return (uint8_t)bg;
}

void a7_scan_measure_ink_metrics(const a7_gray_img_t *img, a7_strip_ink_metrics_t *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!img || !img->data || img->w < 2u || img->h < 2u) {
        out->paper_bg = 244u;
        return;
    }

    uint8_t bg = a7_scan_estimate_paper_bg(img);
    out->paper_bg = bg;
    int ink_thr = (int)bg - 36;
    if (ink_thr < 40) ink_thr = 40;

    uint32_t min_x = img->w, max_x = 0;
    uint32_t min_y = img->h, max_y = 0;
    uint64_t ink_cnt = 0;
    uint64_t edge_cnt = 0;
    uint64_t total = (uint64_t)img->w * (uint64_t)img->h;

    for (uint32_t y = 0; y < img->h; y++) {
        const uint8_t *row = img->data + (size_t)y * img->w;
        const uint8_t *nxt = (y + 1u < img->h) ? (row + img->w) : row;
        for (uint32_t x = 0; x < img->w; x++) {
            int v = row[x];
            if (v < ink_thr) {
                ink_cnt++;
                if (x < min_x) min_x = x;
                if (x > max_x) max_x = x;
                if (y < min_y) min_y = y;
                if (y > max_y) max_y = y;
            }
            if (x + 1u < img->w) {
                int gx = abs((int)row[x + 1u] - v);
                int gy = abs((int)nxt[x] - v);
                if (gx + gy > 42) {
                    edge_cnt++;
                }
            }
        }
    }

    out->ink_ratio = (total > 0) ? (float)((double)ink_cnt / (double)total) : 0.0f;
    out->edge_ratio = (total > 0) ? (float)((double)edge_cnt / (double)total) : 0.0f;
    if (min_x <= max_x && min_y <= max_y) {
        out->content_w = max_x - min_x + 1u;
        out->content_h = max_y - min_y + 1u;
    }
}

bool a7_scan_auto_trim_y8(const a7_gray_img_t *src, uint32_t margin, a7_gray_img_t *dst) {
    if (!src || !src->data || src->w == 0 || src->h == 0 || !dst) {
        return false;
    }
    memset(dst, 0, sizeof(*dst));

    uint8_t bg = a7_scan_estimate_paper_bg(src);
    int ink_thr = (int)bg - 34;
    if (ink_thr < 35) ink_thr = 35;

    /* Ignore 2px outer border artifacts while scanning for actual ink */
    uint32_t bx0 = (src->w > 8u) ? 2u : 0u;
    uint32_t bx1 = (src->w > 8u) ? (src->w - 2u) : src->w;
    uint32_t by0 = (src->h > 8u) ? 2u : 0u;
    uint32_t by1 = (src->h > 8u) ? (src->h - 2u) : src->h;

    uint32_t min_x = src->w, max_x = 0;
    uint32_t min_y = src->h, max_y = 0;
    bool found = false;

    for (uint32_t y = by0; y < by1; y++) {
        const uint8_t *row = src->data + (size_t)y * src->w;
        uint32_t row_ink = 0;
        uint32_t rx0 = src->w, rx1 = 0;
        for (uint32_t x = bx0; x < bx1; x++) {
            if ((int)row[x] < ink_thr) {
                row_ink++;
                if (x < rx0) rx0 = x;
                if (x > rx1) rx1 = x;
            }
        }
        /* Require at least 2 ink pixels per row to ignore salt noise */
        if (row_ink >= 2u) {
            if (rx0 < min_x) min_x = rx0;
            if (rx1 > max_x) max_x = rx1;
            if (y < min_y) min_y = y;
            if (y > max_y) max_y = y;
            found = true;
        }
    }

    uint32_t cx0 = 0, cy0 = 0, cw = src->w, ch = src->h;
    if (found && max_x >= min_x && max_y >= min_y) {
        cx0 = (min_x > margin) ? (min_x - margin) : 0u;
        cy0 = (min_y > margin) ? (min_y - margin) : 0u;
        uint32_t cx1 = (max_x + 1u + margin < src->w) ? (max_x + 1u + margin) : src->w;
        uint32_t cy1 = (max_y + 1u + margin < src->h) ? (max_y + 1u + margin) : src->h;
        cw = cx1 - cx0;
        ch = cy1 - cy0;
        if (cw < 8u || ch < 8u) {
            cx0 = 0; cy0 = 0; cw = src->w; ch = src->h;
        }
    }

    uint8_t *out = (uint8_t *)malloc((size_t)cw * (size_t)ch);
    if (!out) return false;
    for (uint32_t y = 0; y < ch; y++) {
        memcpy(out + (size_t)y * cw,
               src->data + (size_t)(cy0 + y) * src->w + cx0,
               cw);
    }
    dst->data = out;
    dst->w = cw;
    dst->h = ch;
    return true;
}

/* ---------------- Pure-C Multi-Frame Strip Stitcher (Fallback & Host Testable) ---------------- */

struct a7_strip_stitcher {
    uint32_t fw;
    uint32_t fh;
    bool     right_hand;
    uint32_t frame_count;

    uint8_t *prev_frame;
    uint8_t *canvas;
    uint32_t canvas_cap_w;
    uint32_t canvas_h;
    int      cur_x;        /* Current placement X of the latest frame on canvas */
    int      min_x_used;
    int      max_x_used;
};

a7_strip_stitcher_t *a7_strip_stitcher_create(uint32_t frame_w, uint32_t frame_h, bool right_hand) {
    if (frame_w < 8u || frame_h < 8u || frame_w > 1024u || frame_h > 1024u) {
        return NULL;
    }
    a7_strip_stitcher_t *st = (a7_strip_stitcher_t *)calloc(1, sizeof(*st));
    if (!st) return NULL;
    st->fw = frame_w;
    st->fh = frame_h;
    st->right_hand = right_hand;
    st->canvas_h = (frame_h > A7_SCAN_MAX_STRIP_H) ? A7_SCAN_MAX_STRIP_H : frame_h;
    st->canvas_cap_w = A7_SCAN_MAX_STRIP_W;

    st->prev_frame = (uint8_t *)malloc((size_t)frame_w * (size_t)st->canvas_h);
    st->canvas = (uint8_t *)malloc((size_t)st->canvas_cap_w * (size_t)st->canvas_h);
    if (!st->prev_frame || !st->canvas) {
        free(st->prev_frame);
        free(st->canvas);
        free(st);
        return NULL;
    }
    memset(st->canvas, 245, (size_t)st->canvas_cap_w * (size_t)st->canvas_h);
    /* Start near left (or right for left-hand backward sweep) with headroom */
    st->cur_x = right_hand ? 64 : (int)(st->canvas_cap_w - frame_w - 64);
    st->min_x_used = st->cur_x;
    st->max_x_used = st->cur_x + (int)frame_w;
    return st;
}

static void copy_frame_packed(const uint8_t *src, uint32_t stride,
                              uint8_t *dst, uint32_t w, uint32_t h) {
    if (stride < w) stride = w;
    for (uint32_t y = 0; y < h; y++) {
        memcpy(dst + (size_t)y * w, src + (size_t)y * stride, w);
    }
}

/* Estimate horizontal shift dx (new frame relative to previous frame) via 2x subsampled SAD.
 * Positive dx means the camera moved RIGHT across the paper (new content appears on right). */
static int estimate_shift_x(const uint8_t *prev, const uint8_t *cur,
                            uint32_t w, uint32_t h, int *out_best_sad) {
    uint32_t y0 = h / 6u;
    uint32_t y1 = h - h / 6u;
    if (y1 <= y0 + 2u) { y0 = 0; y1 = h; }

    int max_shift = (int)(w / 2u);
    if (max_shift > 80) max_shift = 80;
    if (max_shift < 4) max_shift = 4;

    int best_dx = 0;
    int best_score = 1000000000;

    for (int dx = -max_shift; dx <= max_shift; dx += 2) {
        int px0 = (dx >= 0) ? dx : 0;
        int cx0 = (dx >= 0) ? 0 : -dx;
        int ov_w = (int)w - abs(dx);
        if (ov_w < (int)(w / 3u)) continue;

        uint64_t sad = 0;
        uint32_t samples = 0;
        for (uint32_t y = y0; y < y1; y += 3u) {
            const uint8_t *pr = prev + (size_t)y * w + px0;
            const uint8_t *cr = cur + (size_t)y * w + cx0;
            for (int x = 0; x < ov_w; x += 3) {
                int d = (int)pr[x] - (int)cr[x];
                sad += (uint64_t)(d < 0 ? -d : d);
                samples++;
            }
        }
        if (samples == 0) continue;
        int mean_sad = (int)((sad * 16u) / samples);
        if (mean_sad < best_score) {
            best_score = mean_sad;
            best_dx = dx;
        }
    }

    /* Fine +-1px refinement around best_dx */
    int coarse = best_dx;
    for (int dx = coarse - 1; dx <= coarse + 1; dx++) {
        if (dx == coarse || dx < -max_shift || dx > max_shift) continue;
        int px0 = (dx >= 0) ? dx : 0;
        int cx0 = (dx >= 0) ? 0 : -dx;
        int ov_w = (int)w - abs(dx);
        if (ov_w < (int)(w / 3u)) continue;

        uint64_t sad = 0;
        uint32_t samples = 0;
        for (uint32_t y = y0; y < y1; y += 2u) {
            const uint8_t *pr = prev + (size_t)y * w + px0;
            const uint8_t *cr = cur + (size_t)y * w + cx0;
            for (int x = 0; x < ov_w; x += 2) {
                int d = (int)pr[x] - (int)cr[x];
                sad += (uint64_t)(d < 0 ? -d : d);
                samples++;
            }
        }
        if (samples == 0) continue;
        int mean_sad = (int)((sad * 16u) / samples);
        if (mean_sad < best_score) {
            best_score = mean_sad;
            best_dx = dx;
        }
    }

    if (out_best_sad) *out_best_sad = best_score;
    return best_dx;
}

bool a7_strip_stitcher_push_y8(a7_strip_stitcher_t *st,
                               const uint8_t *y8,
                               uint32_t stride) {
    if (!st || !y8) return false;
    uint32_t w = st->fw;
    uint32_t h = st->canvas_h;

    if (st->frame_count == 0) {
        copy_frame_packed(y8, stride, st->prev_frame, w, h);
        for (uint32_t y = 0; y < h; y++) {
            memcpy(st->canvas + (size_t)y * st->canvas_cap_w + st->cur_x,
                   st->prev_frame + (size_t)y * w, w);
        }
        st->min_x_used = st->cur_x;
        st->max_x_used = st->cur_x + (int)w;
        st->frame_count = 1;
        return true;
    }

    uint8_t *cur = (uint8_t *)malloc((size_t)w * (size_t)h);
    if (!cur) return false;
    copy_frame_packed(y8, stride, cur, w, h);

    int best_sad = 0;
    int dx = estimate_shift_x(st->prev_frame, cur, w, h, &best_sad);
    st->frame_count++;

    /* Skip stationary/jitter frames */
    if (abs(dx) < 2) {
        free(cur);
        return true;
    }

    int next_x = st->cur_x + dx;
    if (next_x < 0 || next_x + (int)w > (int)st->canvas_cap_w) {
        /* Canvas reached max strip width; keep what we already stitched cleanly */
        free(cur);
        return true;
    }

    /* Feather-blend a narrow seam band and paint the newly exposed region */
    const int feather = 8;
    if (dx > 0) {
        int new_start = st->cur_x + (int)w;
        int blend_start = (new_start - feather > next_x) ? (new_start - feather) : next_x;
        int end_x = next_x + (int)w;
        for (uint32_t y = 0; y < h; y++) {
            uint8_t *crow = st->canvas + (size_t)y * st->canvas_cap_w;
            const uint8_t *frow = cur + (size_t)y * w;
            for (int x = blend_start; x < new_start && x < end_x; x++) {
                int alpha = ((x - blend_start + 1) * 256) / (new_start - blend_start + 1);
                int fx = x - next_x;
                crow[x] = (uint8_t)((crow[x] * (256 - alpha) + frow[fx] * alpha) >> 8);
            }
            if (end_x > new_start) {
                memcpy(crow + new_start, frow + (new_start - next_x),
                       (size_t)(end_x - new_start));
            }
        }
        if (end_x > st->max_x_used) st->max_x_used = end_x;
    } else {
        int old_start = st->cur_x;
        int blend_end = (old_start + feather < next_x + (int)w) ? (old_start + feather) : (next_x + (int)w);
        for (uint32_t y = 0; y < h; y++) {
            uint8_t *crow = st->canvas + (size_t)y * st->canvas_cap_w;
            const uint8_t *frow = cur + (size_t)y * w;
            if (old_start > next_x) {
                memcpy(crow + next_x, frow, (size_t)(old_start - next_x));
            }
            for (int x = old_start; x < blend_end; x++) {
                int alpha = ((blend_end - x) * 256) / (blend_end - old_start + 1);
                int fx = x - next_x;
                crow[x] = (uint8_t)((crow[x] * (256 - alpha) + frow[fx] * alpha) >> 8);
            }
        }
        if (next_x < st->min_x_used) st->min_x_used = next_x;
    }

    st->cur_x = next_x;
    memcpy(st->prev_frame, cur, (size_t)w * (size_t)h);
    free(cur);
    return true;
}

bool a7_strip_stitcher_finish(a7_strip_stitcher_t *st, a7_gray_img_t *out) {
    if (!st || !out || st->frame_count == 0 || st->max_x_used <= st->min_x_used) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    uint32_t w = (uint32_t)(st->max_x_used - st->min_x_used);
    uint32_t h = st->canvas_h;
    uint8_t *buf = (uint8_t *)malloc((size_t)w * (size_t)h);
    if (!buf) return false;
    for (uint32_t y = 0; y < h; y++) {
        memcpy(buf + (size_t)y * w,
               st->canvas + (size_t)y * st->canvas_cap_w + st->min_x_used,
               w);
    }
    out->data = buf;
    out->w = w;
    out->h = h;
    return true;
}

void a7_strip_stitcher_destroy(a7_strip_stitcher_t *st) {
    if (!st) return;
    free(st->prev_frame);
    free(st->canvas);
    free(st);
}

/* ---------------- Continuous vs Discontinuous Classifier ---------------- */

static size_t count_non_ws_utf8(const char *s) {
    if (!s) return 0;
    size_t n = 0;
    const unsigned char *u = (const unsigned char *)s;
    while (*u) {
        if (*u == ' ' || *u == '\t' || *u == '\r' || *u == '\n') {
            u++;
            continue;
        }
        /* Count UTF-8 leading bytes */
        if ((*u & 0xC0u) != 0x80u) n++;
        u++;
    }
    return n;
}

a7_strip_kind_t a7_scan_classify_stroke(const char *raw_text,
                                        const a7_strip_ink_metrics_t *metrics,
                                        uint32_t gap_from_prev_ms,
                                        uint32_t figure_gap_ms,
                                        bool has_prev_text,
                                        bool math_mode) {
    size_t nchars = count_non_ws_utf8(raw_text);
    bool has_math = a7_scan_text_has_math(raw_text);
    float ink = metrics ? metrics->ink_ratio : 0.0f;
    float edge = metrics ? metrics->edge_ratio : 0.0f;

    /* Strong figure signal: OCR returned empty or <=2 stray chars (not a math formula),
     * while the strip contains clear visual strokes/lines (diagram/geometry/chart). */
    if (nchars == 0 && (ink >= 0.012f || edge >= 0.015f)) {
        return A7_STRIP_KIND_FIGURE;
    }
    if (nchars <= 2 && !has_math && has_prev_text &&
        (ink >= 0.025f || edge >= 0.030f)) {
        return A7_STRIP_KIND_FIGURE;
    }

    /* Secondary discontinuous signal: long pause after continuous text AND very sparse text
     * with high graphic/line ink content (e.g. geometry diagram labelled "A B C" or "O"). */
    if (has_prev_text && figure_gap_ms > 0 && gap_from_prev_ms >= figure_gap_ms &&
        nchars <= 4 && !has_math && (ink >= 0.035f || edge >= 0.045f)) {
        return A7_STRIP_KIND_FIGURE;
    }

    if (math_mode && has_math) {
        return A7_STRIP_KIND_MATH;
    }
    if (has_math) {
        return A7_STRIP_KIND_MATH;
    }
    return A7_STRIP_KIND_TEXT;
}

/* ---------------- Multi-Line + Right-Aligned Lower Figure Composer ---------------- */

void a7_compose_params_defaults(a7_compose_params_t *out) {
    if (!out) return;
    out->pad = 12u;
    out->line_gap = 10u;
    out->section_gap = 18u;
    out->fig_gap = 10u;
    out->max_w = A7_SCAN_MAX_CANVAS_W;
    out->max_h = A7_SCAN_MAX_CANVAS_H;
    out->trim_strips = true;
}

static void blit_gray(uint8_t *dst, uint32_t dst_w, uint32_t dst_h,
                      const uint8_t *src, uint32_t src_w, uint32_t src_h,
                      uint32_t dx, uint32_t dy) {
    for (uint32_t y = 0; y < src_h && (dy + y) < dst_h; y++) {
        uint32_t copy_w = src_w;
        if (dx >= dst_w) break;
        if (dx + copy_w > dst_w) copy_w = dst_w - dx;
        memcpy(dst + (size_t)(dy + y) * dst_w + dx,
               src + (size_t)y * src_w,
               copy_w);
    }
}

bool a7_scan_compose_canvas(const a7_scan_stroke_t *strokes,
                            size_t count,
                            const a7_compose_params_t *params,
                            a7_compose_result_t *out) {
    if (!strokes || count == 0 || !out) return false;
    memset(out, 0, sizeof(*out));
    if (count > A7_SCAN_MAX_STROKES) count = A7_SCAN_MAX_STROKES;

    a7_compose_params_t p;
    if (params) {
        p = *params;
    } else {
        a7_compose_params_defaults(&p);
    }
    if (p.max_w == 0) p.max_w = A7_SCAN_MAX_CANVAS_W;
    if (p.max_h == 0) p.max_h = A7_SCAN_MAX_CANVAS_H;

    a7_gray_img_t prepared[A7_SCAN_MAX_STROKES];
    memset(prepared, 0, sizeof(prepared));
    bool owned[A7_SCAN_MAX_STROKES];
    memset(owned, 0, sizeof(owned));

    uint32_t bg_sum = 0;
    uint32_t valid_cnt = 0;

    uint32_t text_max_w = 0, text_total_h = 0, text_cnt = 0;
    uint32_t fig_max_w = 0, fig_total_h = 0, fig_cnt = 0;

    for (size_t i = 0; i < count; i++) {
        if (!strokes[i].img.data || strokes[i].img.w == 0 || strokes[i].img.h == 0) {
            continue;
        }
        if (p.trim_strips && a7_scan_auto_trim_y8(&strokes[i].img, 4u, &prepared[i])) {
            owned[i] = true;
        } else {
            prepared[i] = strokes[i].img;
            owned[i] = false;
        }

        bg_sum += a7_scan_estimate_paper_bg(&prepared[i]);
        valid_cnt++;

        if (strokes[i].kind == A7_STRIP_KIND_FIGURE) {
            if (prepared[i].w > fig_max_w) fig_max_w = prepared[i].w;
            if (fig_cnt > 0) fig_total_h += p.fig_gap;
            fig_total_h += prepared[i].h;
            fig_cnt++;
        } else {
            if (prepared[i].w > text_max_w) text_max_w = prepared[i].w;
            if (text_cnt > 0) text_total_h += p.line_gap;
            text_total_h += prepared[i].h;
            text_cnt++;
        }
    }

    if (valid_cnt == 0) {
        return false;
    }

    uint8_t bg_luma = (uint8_t)(bg_sum / valid_cnt);
    if (bg_luma < 215u) bg_luma = 242u;

    uint32_t inner_w = (text_max_w >= fig_max_w) ? text_max_w : fig_max_w;
    uint32_t canvas_w = p.pad * 2u + inner_w;
    uint32_t canvas_h = p.pad * 2u + text_total_h +
                        ((text_cnt > 0 && fig_cnt > 0) ? p.section_gap : 0u) +
                        fig_total_h;

    if (canvas_w > p.max_w) canvas_w = p.max_w;
    if (canvas_h > p.max_h) canvas_h = p.max_h;

    uint8_t *buf = (uint8_t *)malloc((size_t)canvas_w * (size_t)canvas_h);
    if (!buf) {
        for (size_t i = 0; i < count; i++) {
            if (owned[i]) a7_gray_img_free(&prepared[i]);
        }
        return false;
    }
    memset(buf, bg_luma, (size_t)canvas_w * (size_t)canvas_h);

    /* Right-alignment reference line:
     * Matches the right edge of the continuous text content block (pad + inner_w). */
    uint32_t align_right = (canvas_w > p.pad) ? (canvas_w - p.pad) : canvas_w;
    if (text_cnt > 0 && p.pad + text_max_w <= align_right && fig_max_w <= text_max_w) {
        align_right = p.pad + text_max_w;
    }

    /* Pass 1: Place continuous text/math strokes vertically from top-left */
    uint32_t cur_y = p.pad;
    bool first_text = true;
    uint32_t text_y0 = p.pad;
    for (size_t i = 0; i < count; i++) {
        if (!prepared[i].data || strokes[i].kind == A7_STRIP_KIND_FIGURE) continue;
        if (!first_text) cur_y += p.line_gap;
        first_text = false;

        uint32_t dx = p.pad;
        uint32_t dy = cur_y;
        blit_gray(buf, canvas_w, canvas_h, prepared[i].data, prepared[i].w, prepared[i].h, dx, dy);

        out->placed[i].x = dx;
        out->placed[i].y = dy;
        out->placed[i].w = (dx + prepared[i].w <= canvas_w) ? prepared[i].w : (canvas_w - dx);
        out->placed[i].h = (dy + prepared[i].h <= canvas_h) ? prepared[i].h : (canvas_h - dy);
        cur_y += prepared[i].h;
    }

    if (text_cnt > 0) {
        out->text_bbox.x = p.pad;
        out->text_bbox.y = text_y0;
        out->text_bbox.w = (p.pad + text_max_w <= canvas_w) ? text_max_w : (canvas_w - p.pad);
        out->text_bbox.h = (cur_y > text_y0) ? (cur_y - text_y0) : 0u;
    }

    /* Pass 2: Place discontinuous figure strokes BELOW continuous content,
     * aligned flush to the RIGHT edge of continuous content. */
    uint32_t fig_y = (text_cnt > 0) ? (cur_y + p.section_gap) : p.pad;
    uint32_t fig_y0 = fig_y;
    uint32_t fig_min_x = canvas_w;
    uint32_t fig_max_right = 0;
    bool first_fig = true;

    for (size_t i = 0; i < count; i++) {
        if (!prepared[i].data || strokes[i].kind != A7_STRIP_KIND_FIGURE) continue;
        if (!first_fig) fig_y += p.fig_gap;
        first_fig = false;

        uint32_t fw = prepared[i].w;
        uint32_t dx = (align_right >= fw) ? (align_right - fw) : p.pad;
        uint32_t dy = fig_y;
        blit_gray(buf, canvas_w, canvas_h, prepared[i].data, fw, prepared[i].h, dx, dy);

        uint32_t pw = (dx + fw <= canvas_w) ? fw : (canvas_w - dx);
        uint32_t ph = (dy + prepared[i].h <= canvas_h) ? prepared[i].h : (canvas_h - dy);
        out->placed[i].x = dx;
        out->placed[i].y = dy;
        out->placed[i].w = pw;
        out->placed[i].h = ph;

        if (dx < fig_min_x) fig_min_x = dx;
        if (dx + pw > fig_max_right) fig_max_right = dx + pw;
        fig_y += prepared[i].h;
    }

    if (fig_cnt > 0 && fig_max_right > fig_min_x) {
        out->figure_bbox.x = fig_min_x;
        out->figure_bbox.y = fig_y0;
        out->figure_bbox.w = fig_max_right - fig_min_x;
        out->figure_bbox.h = (fig_y > fig_y0) ? (fig_y - fig_y0) : 0u;
    }

    for (size_t i = 0; i < count; i++) {
        if (owned[i]) a7_gray_img_free(&prepared[i]);
    }

    out->canvas.data = buf;
    out->canvas.w = canvas_w;
    out->canvas.h = canvas_h;
    out->bg_luma = bg_luma;
    out->text_count = text_cnt;
    out->figure_count = fig_cnt;
    return true;
}

void a7_compose_result_free(a7_compose_result_t *res) {
    if (!res) return;
    a7_gray_img_free(&res->canvas);
    memset(res, 0, sizeof(*res));
}

/* ---------------- Zero-Dependency Standard 8-bit Grayscale PNG Writer ---------------- */

static uint32_t png_crc32_update(uint32_t crc, const uint8_t *buf, size_t len) {
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint32_t)buf[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc & 1u) ? (0xEDB88320u ^ (crc >> 1)) : (crc >> 1);
        }
    }
    return crc;
}

static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)((v >> 24) & 0xFFu);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

static bool png_write_chunk(FILE *fp, const char type[4], const uint8_t *data, uint32_t len) {
    uint8_t hdr[8];
    put_be32(hdr, len);
    memcpy(hdr + 4, type, 4);
    if (fwrite(hdr, 1, 8, fp) != 8) return false;
    if (len > 0 && fwrite(data, 1, len, fp) != len) return false;

    uint32_t crc = 0xFFFFFFFFu;
    crc = png_crc32_update(crc, (const uint8_t *)type, 4);
    if (len > 0) crc = png_crc32_update(crc, data, len);
    crc ^= 0xFFFFFFFFu;

    uint8_t crc_be[4];
    put_be32(crc_be, crc);
    return fwrite(crc_be, 1, 4, fp) == 4;
}

bool a7_scan_save_png_y8(const char *path, const uint8_t *y8, uint32_t w, uint32_t h) {
    if (!path || !y8 || w == 0 || h == 0) return false;

    /* Raw PNG scanlines: each row prefixed by 1 filter byte (0 = None) */
    size_t row_bytes = (size_t)w + 1u;
    size_t raw_size = row_bytes * (size_t)h;
    if (raw_size > 16u * 1024u * 1024u) return false;

    /* Zlib stored blocks: 2-byte header + N*(5 + block_len) + 4-byte Adler32 */
    const size_t max_blk = 65535u;
    size_t num_blks = (raw_size + max_blk - 1u) / max_blk;
    if (num_blks == 0) num_blks = 1;
    size_t zlib_size = 2u + raw_size + num_blks * 5u + 4u;

    uint8_t *zbuf = (uint8_t *)malloc(zlib_size);
    if (!zbuf) return false;

    size_t zp = 0;
    /* Zlib header: CMF=0x78 (deflate, 32K), FLG=0x01 (check bits valid, no dict) */
    zbuf[zp++] = 0x78u;
    zbuf[zp++] = 0x01u;

    uint32_t s1 = 1u;
    uint32_t s2 = 0u;
    size_t remaining = raw_size;
    uint32_t cur_row = 0;
    size_t cur_col = 0; /* 0 means filter byte, 1..w means pixel index (cur_col - 1) */

    while (remaining > 0) {
        size_t chunk = (remaining > max_blk) ? max_blk : remaining;
        uint8_t bfinal = (remaining == chunk) ? 1u : 0u;
        uint16_t len16 = (uint16_t)chunk;
        uint16_t nlen16 = (uint16_t)(~len16);

        zbuf[zp++] = bfinal; /* BTYPE = 00 (stored), BFINAL = bfinal */
        zbuf[zp++] = (uint8_t)(len16 & 0xFFu);
        zbuf[zp++] = (uint8_t)((len16 >> 8) & 0xFFu);
        zbuf[zp++] = (uint8_t)(nlen16 & 0xFFu);
        zbuf[zp++] = (uint8_t)((nlen16 >> 8) & 0xFFu);

        size_t left = chunk;
        while (left > 0) {
            if (cur_col == 0) {
                zbuf[zp++] = 0x00u; /* Filter type 0 (None) */
                /* Adler-32 for byte 0: s1 unchanged, s2 += s1 */
                s2 += s1;
                if (s2 >= 65521u) s2 -= 65521u;
                cur_col = 1;
                left--;
            } else {
                size_t avail = (size_t)w - (cur_col - 1u);
                size_t take = (left < avail) ? left : avail;
                const uint8_t *src = y8 + (size_t)cur_row * w + (cur_col - 1u);
                memcpy(zbuf + zp, src, take);
                for (size_t k = 0; k < take; k++) {
                    s1 += src[k];
                    if (s1 >= 65521u) s1 -= 65521u;
                    s2 += s1;
                    if (s2 >= 65521u) s2 -= 65521u;
                }
                zp += take;
                cur_col += take;
                left -= take;
                if (cur_col > (size_t)w) {
                    cur_col = 0;
                    cur_row++;
                }
            }
        }
        remaining -= chunk;
    }

    uint32_t adler = (s2 << 16) | s1;
    put_be32(zbuf + zp, adler);
    zp += 4;

    FILE *fp = fopen(path, "wb");
    if (!fp) {
        free(zbuf);
        return false;
    }

    static const uint8_t k_sig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
    uint8_t ihdr[13];
    put_be32(ihdr + 0, w);
    put_be32(ihdr + 4, h);
    ihdr[8] = 8u;  /* bit depth */
    ihdr[9] = 0u;  /* color type: grayscale */
    ihdr[10] = 0u; /* compression */
    ihdr[11] = 0u; /* filter */
    ihdr[12] = 0u; /* interlace */

    bool ok = (fwrite(k_sig, 1, 8, fp) == 8) &&
              png_write_chunk(fp, "IHDR", ihdr, 13u) &&
              png_write_chunk(fp, "IDAT", zbuf, (uint32_t)zp) &&
              png_write_chunk(fp, "IEND", NULL, 0u);
    if (fclose(fp) != 0) ok = false;
    free(zbuf);
    return ok;
}

bool a7_scan_save_pgm_y8(const char *path, const uint8_t *y8, uint32_t w, uint32_t h) {
    if (!path || !y8 || w == 0 || h == 0) return false;
    FILE *fp = fopen(path, "wb");
    if (!fp) return false;
    bool ok = (fprintf(fp, "P5\n%u %u\n255\n", w, h) > 0) &&
              (fwrite(y8, 1, (size_t)w * (size_t)h, fp) == (size_t)w * (size_t)h);
    if (fclose(fp) != 0) ok = false;
    return ok;
}

void a7_scan_gray_to_rgb565_fit(const uint8_t *y8,
                                uint32_t src_w, uint32_t src_h,
                                uint16_t *dst_rgb565,
                                int dst_w, int dst_h,
                                uint16_t bg_rgb565) {
    if (!dst_rgb565 || dst_w <= 0 || dst_h <= 0) return;
    int total = dst_w * dst_h;
    for (int i = 0; i < total; i++) dst_rgb565[i] = bg_rgb565;
    if (!y8 || src_w == 0 || src_h == 0) return;

    double sx = (double)dst_w / (double)src_w;
    double sy = (double)dst_h / (double)src_h;
    double scale = (sx < sy) ? sx : sy;
    int rw = (int)((double)src_w * scale);
    int rh = (int)((double)src_h * scale);
    if (rw < 1) rw = 1;
    if (rh < 1) rh = 1;
    if (rw > dst_w) rw = dst_w;
    if (rh > dst_h) rh = dst_h;

    int ox = (dst_w - rw) / 2;
    int oy = (dst_h - rh) / 2;

    for (int y = 0; y < rh; y++) {
        uint32_t sy0 = (uint32_t)(((uint64_t)y * src_h) / (uint64_t)rh);
        if (sy0 >= src_h) sy0 = src_h - 1u;
        const uint8_t *srow = y8 + (size_t)sy0 * src_w;
        uint16_t *drow = dst_rgb565 + (size_t)(oy + y) * (size_t)dst_w + ox;
        for (int x = 0; x < rw; x++) {
            uint32_t sx0 = (uint32_t)(((uint64_t)x * src_w) / (uint64_t)rw);
            if (sx0 >= src_w) sx0 = src_w - 1u;
            uint8_t g = srow[sx0];
            drow[x] = (uint16_t)(((uint16_t)(g >> 3) << 11) |
                                 ((uint16_t)(g >> 2) << 5) |
                                 (uint16_t)(g >> 3));
        }
    }
}
