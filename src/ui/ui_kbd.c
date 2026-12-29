/*
 * A7-PenOS Shared LVGL Soft Keyboard Modal (640x172)
 *
 * Layout:
 *  - Top input bar (y=2, h=36): title label, horizontally-scrollable live
 *    text preview box (masks with '*' in password_mode), 粘贴, 清空, 取消, 确定.
 *  - Pinyin candidate bar (y=40, h=26, visible only in IME_MODE_PINYIN).
 *  - Bottom compact keyboard:
 *      * Mode 0 (小写): y=42, h=126 (4 rows x 30px) QWERTY lowercase
 *      * Mode 1 (大写): y=42, h=126 (4 rows x 30px) QWERTY uppercase
 *      * Mode 2 (数符): y=42, h=126 (4 rows x 30px) 0-9, symbols, URL shortcuts
 *      * Mode 3 (拼音): y=68, h=102 (4 rows x 24px) Pinyin input + candidates + assoc
 *  - Zero <ctype.h> usage; zero-leak cleanup via LV_EVENT_DELETE.
 */
#include "a7os/ime.h"
#include "a7os/clipboard.h"
#include "a7os/pinyin.h"
#include "ui/ui_anim.h"
#include "ui/ui_theme.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define IME_CTX_MAGIC      0x4137494Du /* "A7IM" */
#define IME_DEFAULT_MAX    256u
#define IME_HARD_MAX       4096u

typedef enum {
    IME_MODE_LOWER  = 0,
    IME_MODE_UPPER  = 1,
    IME_MODE_SYM    = 2,
    IME_MODE_PINYIN = 3,
} ime_mode_t;

typedef enum {
    KEY_KIND_CHAR   = 0,
    KEY_KIND_BS     = 1,
    KEY_KIND_SHIFT  = 2,
    KEY_KIND_MODE   = 3,
    KEY_KIND_OK     = 4,
    KEY_KIND_PINYIN = 5,
} ime_key_kind_t;

typedef struct {
    const char    *label;
    const char    *insert;
    ime_key_kind_t kind;
    int32_t        grow;
    uint32_t       bg_hex;
} ime_key_def_t;

typedef struct {
    uint32_t         magic;
    lv_obj_t        *modal;
    lv_obj_t        *preview_box;
    lv_obj_t        *preview_lbl;
    lv_obj_t        *cand_bar;
    lv_obj_t        *kb_box;

    char            *buf;
    size_t           len;
    size_t           max_len;
    char            *disp_buf;
    size_t           disp_cap;

    char             py_buf[24];
    size_t           py_len;
    a7_pinyin_cand_t cands[16];
    size_t           cand_count;
    bool             showing_assoc;

    char             placeholder[128];
    bool             password_mode;
    ime_mode_t       mode;
    bool             closing;

    a7_ime_done_cb_t on_done;
    void            *user_data;
} a7_ime_ctx_t;

/* ---------------- UTF-8 Safe Helpers (Zero <ctype.h>) ---------------- */

static size_t ime_utf8_lead_len(uint8_t b) {
    if ((b & 0x80u) == 0u) return 1u;
    if ((b & 0xE0u) == 0xC0u) return 2u;
    if ((b & 0xF0u) == 0xE0u) return 3u;
    if ((b & 0xF8u) == 0xF0u) return 4u;
    return 1u;
}

static bool ime_utf8_is_cont(uint8_t b) {
    return (b & 0xC0u) == 0x80u;
}

static size_t ime_utf8_codepoint_count(const char *s, size_t byte_len) {
    size_t count = 0;
    size_t i = 0;
    while (i < byte_len && s[i] != '\0') {
        size_t step = ime_utf8_lead_len((uint8_t)s[i]);
        if (i + step > byte_len) {
            step = byte_len - i;
        }
        i += step;
        count++;
    }
    return count;
}

static a7_ime_ctx_t *ime_get_ctx(lv_obj_t *modal) {
    if (!modal) return NULL;
    a7_ime_ctx_t *ctx = (a7_ime_ctx_t *)lv_obj_get_user_data(modal);
    if (!ctx || ctx->magic != IME_CTX_MAGIC) return NULL;
    return ctx;
}

/* ---------------- Preview & Buffer Operations ---------------- */

static void ime_refresh_preview(a7_ime_ctx_t *ctx) {
    if (!ctx || !ctx->preview_lbl || !ctx->preview_box) return;

    if (ctx->len == 0u) {
        lv_obj_set_style_text_color(ctx->preview_lbl, UI_COLOR(UI_COL_DIM), 0);
        lv_label_set_text(ctx->preview_lbl,
                          ctx->placeholder[0] ? ctx->placeholder : "请输入内容...");
        lv_obj_scroll_to_x(ctx->preview_box, 0, LV_ANIM_OFF);
        return;
    }

    lv_obj_set_style_text_color(ctx->preview_lbl, UI_COLOR(UI_COL_TEXT), 0);
    if (ctx->password_mode) {
        size_t stars = ime_utf8_codepoint_count(ctx->buf, ctx->len);
        if (stars + 2u > ctx->disp_cap) {
            stars = (ctx->disp_cap >= 2u) ? (ctx->disp_cap - 2u) : 0u;
        }
        if (stars > 0u) {
            memset(ctx->disp_buf, '*', stars);
        }
        ctx->disp_buf[stars] = '|';
        ctx->disp_buf[stars + 1u] = '\0';
        lv_label_set_text(ctx->preview_lbl, ctx->disp_buf);
    } else {
        size_t copy_len = ctx->len;
        if (copy_len + 2u > ctx->disp_cap) {
            copy_len = (ctx->disp_cap >= 2u) ? (ctx->disp_cap - 2u) : 0u;
        }
        if (copy_len > 0u) {
            memcpy(ctx->disp_buf, ctx->buf, copy_len);
        }
        ctx->disp_buf[copy_len] = '|';
        ctx->disp_buf[copy_len + 1u] = '\0';
        lv_label_set_text(ctx->preview_lbl, ctx->disp_buf);
    }

    /* Keep the live tail visible inside the horizontally scrollable preview box */
    lv_obj_update_layout(ctx->preview_box);
    int32_t right_rem = lv_obj_get_scroll_right(ctx->preview_box);
    if (right_rem > 0) {
        lv_obj_scroll_by(ctx->preview_box, -right_rem, 0, LV_ANIM_OFF);
    }
}

static void ime_buf_append(a7_ime_ctx_t *ctx, const char *utf8) {
    if (!ctx || !utf8 || utf8[0] == '\0') return;
    size_t slen = strlen(utf8);
    size_t i = 0;

    while (i < slen && ctx->len < ctx->max_len) {
        uint8_t b = (uint8_t)utf8[i];
        if (b == '\r') {
            i++;
            continue;
        }
        if (b == '\n' || b == '\t') {
            ctx->buf[ctx->len++] = ' ';
            i++;
            continue;
        }
        size_t clen = ime_utf8_lead_len(b);
        if (i + clen > slen) {
            break; /* Incomplete trailing UTF-8 sequence */
        }
        if (ctx->len + clen > ctx->max_len) {
            break; /* Do not split a multi-byte UTF-8 character at max_len */
        }
        bool valid_cont = true;
        for (size_t k = 1u; k < clen; k++) {
            if (!ime_utf8_is_cont((uint8_t)utf8[i + k])) {
                valid_cont = false;
                break;
            }
        }
        if (!valid_cont) {
            i++;
            continue;
        }
        memcpy(ctx->buf + ctx->len, utf8 + i, clen);
        ctx->len += clen;
        i += clen;
    }

    ctx->buf[ctx->len] = '\0';
    ime_refresh_preview(ctx);
}

static void ime_buf_backspace(a7_ime_ctx_t *ctx) {
    if (!ctx || ctx->len == 0u) return;
    size_t pos = ctx->len - 1u;
    while (pos > 0u && ime_utf8_is_cont((uint8_t)ctx->buf[pos])) {
        pos--;
    }
    ctx->len = pos;
    ctx->buf[ctx->len] = '\0';
    ime_refresh_preview(ctx);
}

static void ime_py_refresh_bar(a7_ime_ctx_t *ctx);

static void ime_py_clear_state(a7_ime_ctx_t *ctx) {
    if (!ctx) return;
    ctx->py_len = 0u;
    ctx->py_buf[0] = '\0';
    ctx->cand_count = 0u;
    ctx->showing_assoc = false;
}

static void ime_py_commit_pending_raw(a7_ime_ctx_t *ctx) {
    if (!ctx || ctx->py_len == 0u) return;
    ime_buf_append(ctx, ctx->py_buf);
    ime_py_clear_state(ctx);
}

static void ime_buf_clear(a7_ime_ctx_t *ctx) {
    if (!ctx) return;
    ctx->len = 0u;
    ctx->buf[0] = '\0';
    ime_py_clear_state(ctx);
    ime_refresh_preview(ctx);
    if (ctx->mode == IME_MODE_PINYIN) {
        ime_py_refresh_bar(ctx);
    }
}

static void ime_finish(a7_ime_ctx_t *ctx, bool confirmed) {
    if (!ctx || ctx->closing) return;
    if (confirmed && ctx->py_len > 0u) {
        if (!ctx->showing_assoc && ctx->cand_count > 0u) {
            ime_buf_append(ctx, ctx->cands[0].text);
            size_t cons = ctx->cands[0].consumed;
            if (cons > 0u && cons < ctx->py_len) {
                ime_buf_append(ctx, ctx->py_buf + cons);
            }
        } else {
            ime_buf_append(ctx, ctx->py_buf);
        }
        ime_py_clear_state(ctx);
    }
    ctx->closing = true;

    a7_ime_done_cb_t cb = ctx->on_done;
    void *ud = ctx->user_data;
    lv_obj_t *modal = ctx->modal;

    char *text_copy = NULL;
    if (cb) {
        text_copy = (char *)malloc(ctx->len + 1u);
        if (text_copy) {
            if (ctx->len > 0u) {
                memcpy(text_copy, ctx->buf, ctx->len);
            }
            text_copy[ctx->len] = '\0';
        }
    }

    /* Destroy modal before invoking callback so caller can safely open new UI */
    lv_obj_delete(modal);

    if (cb) {
        cb(confirmed, text_copy ? text_copy : "", ud);
    }
    free(text_copy);
}

/* ---------------- Keyboard Layouts ---------------- */

static const ime_key_def_t k_lower_r0[] = {
    {"q", "q", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"w", "w", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"e", "e", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"r", "r", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"t", "t", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"y", "y", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"u", "u", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"i", "i", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"o", "o", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"p", "p", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
};

static const ime_key_def_t k_lower_r1[] = {
    {"a", "a", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"s", "s", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"d", "d", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"f", "f", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"g", "g", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"h", "h", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"j", "j", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"k", "k", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"l", "l", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {LV_SYMBOL_BACKSPACE, NULL, KEY_KIND_BS, 1, UI_COL_BTN_SEC},
};

static const ime_key_def_t k_lower_r2[] = {
    {LV_SYMBOL_UP, NULL, KEY_KIND_SHIFT, 1, UI_COL_BTN_SEC},
    {"z", "z", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"x", "x", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"c", "c", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"v", "v", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"b", "b", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"n", "n", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"m", "m", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {".", ".", KEY_KIND_CHAR, 1, UI_COL_SURFACE_HI},
    {"/", "/", KEY_KIND_CHAR, 1, UI_COL_SURFACE_HI},
};

static const ime_key_def_t k_alpha_r3[] = {
    {"拼",   NULL, KEY_KIND_PINYIN, 1, UI_COL_BTN_SEC},
    {"123",  NULL, KEY_KIND_MODE,   1, UI_COL_BTN_SEC},
    {"空格", " ",  KEY_KIND_CHAR,   4, UI_COL_SURFACE},
    {"-",    "-",  KEY_KIND_CHAR,   1, UI_COL_SURFACE_HI},
    {"_",    "_",  KEY_KIND_CHAR,   1, UI_COL_SURFACE_HI},
    {":",    ":",  KEY_KIND_CHAR,   1, UI_COL_SURFACE_HI},
    {"确定", NULL, KEY_KIND_OK,     2, UI_COL_BLUE},
};

static const ime_key_def_t k_upper_r0[] = {
    {"Q", "Q", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"W", "W", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"E", "E", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"R", "R", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"T", "T", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"Y", "Y", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"U", "U", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"I", "I", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"O", "O", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"P", "P", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
};

static const ime_key_def_t k_upper_r1[] = {
    {"A", "A", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"S", "S", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"D", "D", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"F", "F", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"G", "G", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"H", "H", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"J", "J", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"K", "K", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"L", "L", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {LV_SYMBOL_BACKSPACE, NULL, KEY_KIND_BS, 1, UI_COL_BTN_SEC},
};

static const ime_key_def_t k_upper_r2[] = {
    {LV_SYMBOL_UP, NULL, KEY_KIND_SHIFT, 1, UI_COL_BLUE},
    {"Z", "Z", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"X", "X", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"C", "C", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"V", "V", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"B", "B", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"N", "N", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"M", "M", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {".", ".", KEY_KIND_CHAR, 1, UI_COL_SURFACE_HI},
    {"/", "/", KEY_KIND_CHAR, 1, UI_COL_SURFACE_HI},
};

static const ime_key_def_t k_sym_r0[] = {
    {"1", "1", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"2", "2", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"3", "3", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"4", "4", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"5", "5", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"6", "6", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"7", "7", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"8", "8", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"9", "9", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"0", "0", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
};

static const ime_key_def_t k_sym_r1[] = {
    {"@", "@", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"#", "#", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"$", "$", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"%", "%", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"&", "&", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"*", "*", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"(", "(", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {")", ")", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"-", "-", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {LV_SYMBOL_BACKSPACE, NULL, KEY_KIND_BS, 1, UI_COL_BTN_SEC},
};

static const ime_key_def_t k_sym_r2[] = {
    {"+", "+", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"=", "=", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"/", "/", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {":", ":", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {";", ";", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"?", "?", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"!", "!", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {",", ",", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {".", ".", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"'", "'", KEY_KIND_CHAR, 1, UI_COL_SURFACE},
};

static const ime_key_def_t k_sym_r3[] = {
    {"拼",       NULL,       KEY_KIND_PINYIN, 1, UI_COL_BTN_SEC},
    {"abc",      NULL,       KEY_KIND_MODE,   1, UI_COL_BTN_SEC},
    {"空格",     " ",        KEY_KIND_CHAR,   3, UI_COL_SURFACE},
    {"https://", "https://", KEY_KIND_CHAR,   2, UI_COL_SURFACE_HI},
    {".com",     ".com",     KEY_KIND_CHAR,   2, UI_COL_SURFACE_HI},
    {"确定",     NULL,       KEY_KIND_OK,     2, UI_COL_BLUE},
};

static const ime_key_def_t k_pinyin_r2[] = {
    {LV_SYMBOL_UP, NULL, KEY_KIND_SHIFT, 1, UI_COL_BTN_SEC},
    {"z",  "z",  KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"x",  "x",  KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"c",  "c",  KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"v",  "v",  KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"b",  "b",  KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"n",  "n",  KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"m",  "m",  KEY_KIND_CHAR, 1, UI_COL_SURFACE},
    {"，", "，", KEY_KIND_CHAR, 1, UI_COL_SURFACE_HI},
    {"。", "。", KEY_KIND_CHAR, 1, UI_COL_SURFACE_HI},
};

static const ime_key_def_t k_pinyin_r3[] = {
    {"拼",   NULL, KEY_KIND_PINYIN, 1, UI_COL_BLUE},
    {"123",  NULL, KEY_KIND_MODE,   1, UI_COL_BTN_SEC},
    {"空格", " ",  KEY_KIND_CHAR,   4, UI_COL_SURFACE},
    {"？",   "？", KEY_KIND_CHAR,   1, UI_COL_SURFACE_HI},
    {"！",   "！", KEY_KIND_CHAR,   1, UI_COL_SURFACE_HI},
    {"、",   "、", KEY_KIND_CHAR,   1, UI_COL_SURFACE_HI},
    {"确定", NULL, KEY_KIND_OK,     2, UI_COL_BLUE},
};

static void ime_rebuild_keyboard(a7_ime_ctx_t *ctx);

/* ---------------- Pinyin Candidate Bar Helpers ---------------- */

static void ime_py_commit_candidate(a7_ime_ctx_t *ctx, size_t idx) {
    if (!ctx || ctx->closing || idx >= ctx->cand_count) return;
    a7_pinyin_cand_t chosen = ctx->cands[idx];
    ime_buf_append(ctx, chosen.text);

    if (!ctx->showing_assoc && ctx->py_len > 0u) {
        size_t cons = chosen.consumed;
        if (cons == 0u || cons >= ctx->py_len) {
            ctx->py_len = 0u;
            ctx->py_buf[0] = '\0';
        } else {
            size_t rem = ctx->py_len - cons;
            memmove(ctx->py_buf, ctx->py_buf + cons, rem);
            ctx->py_len = rem;
            ctx->py_buf[rem] = '\0';
        }
    }

    if (ctx->py_len > 0u) {
        ctx->showing_assoc = false;
        ctx->cand_count = a7_pinyin_query(ctx->py_buf, ctx->cands, 16u);
    } else {
        ctx->cand_count = a7_pinyin_associate(chosen.text, ctx->cands, 16u);
        ctx->showing_assoc = (ctx->cand_count > 0u);
    }
    ime_py_refresh_bar(ctx);
}

static void on_ime_py_raw_clicked(lv_event_t *e) {
    a7_ime_ctx_t *ctx = (a7_ime_ctx_t *)lv_event_get_user_data(e);
    if (!ctx || ctx->closing || ctx->py_len == 0u) return;
    ime_py_commit_pending_raw(ctx);
    ime_py_refresh_bar(ctx);
}

static void on_ime_cand_clicked(lv_event_t *e) {
    lv_obj_t *btn = lv_event_get_target(e);
    a7_ime_ctx_t *ctx = (a7_ime_ctx_t *)lv_event_get_user_data(e);
    if (!ctx || !btn || ctx->closing) return;
    size_t idx = (size_t)(uintptr_t)lv_obj_get_user_data(btn);
    ime_py_commit_candidate(ctx, idx);
}

static void ime_py_refresh_bar(a7_ime_ctx_t *ctx) {
    if (!ctx || !ctx->cand_bar) return;
    lv_obj_clean(ctx->cand_bar);
    lv_obj_scroll_to_x(ctx->cand_bar, 0, LV_ANIM_OFF);

    if (ctx->py_len > 0u) {
        /* Leading [py_buf] raw ASCII commit pill */
        lv_obj_t *raw_btn = lv_button_create(ctx->cand_bar);
        lv_obj_set_size(raw_btn, LV_SIZE_CONTENT, 20);
        ui_style_button(raw_btn, UI_COL_BLUE, UI_COL_TEXT, 5);
        lv_obj_set_style_pad_hor(raw_btn, 7, 0);
        lv_obj_add_event_cb(raw_btn, on_ime_py_raw_clicked, LV_EVENT_CLICKED, ctx);

        lv_obj_t *raw_lbl = lv_label_create(raw_btn);
        lv_label_set_text(raw_lbl, ctx->py_buf);
        lv_obj_set_style_text_font(raw_lbl, UI_FONT_14, 0);
        lv_obj_center(raw_lbl);

        for (size_t i = 0u; i < ctx->cand_count; i++) {
            lv_obj_t *btn = lv_button_create(ctx->cand_bar);
            lv_obj_set_size(btn, LV_SIZE_CONTENT, 20);
            ui_style_button(btn, (i == 0u) ? UI_COL_SURFACE_HI : UI_COL_SURFACE,
                            UI_COL_TEXT, 5);
            lv_obj_set_style_bg_color(btn, UI_COLOR(UI_COL_BLUE), LV_STATE_PRESSED);
            lv_obj_set_style_pad_hor(btn, 8, 0);
            lv_obj_set_user_data(btn, (void *)(uintptr_t)i);
            lv_obj_add_event_cb(btn, on_ime_cand_clicked, LV_EVENT_CLICKED, ctx);

            lv_obj_t *lbl = lv_label_create(btn);
            lv_label_set_text(lbl, ctx->cands[i].text);
            lv_obj_set_style_text_font(lbl, &a7_font_ft_14, 0);
            lv_obj_center(lbl);
        }
        return;
    }

    if (ctx->showing_assoc && ctx->cand_count > 0u) {
        lv_obj_t *hint = lv_obj_create(ctx->cand_bar);
        ui_style_clear_container(hint);
        lv_obj_set_size(hint, LV_SIZE_CONTENT, 20);
        lv_obj_set_style_bg_color(hint, UI_COLOR(UI_COL_TINT_INDIGO), 0);
        lv_obj_set_style_bg_opa(hint, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(hint, 5, 0);
        lv_obj_set_style_pad_hor(hint, 6, 0);

        lv_obj_t *hlbl = lv_label_create(hint);
        lv_label_set_text(hlbl, "联想");
        lv_obj_set_style_text_font(hlbl, UI_FONT_14, 0);
        lv_obj_set_style_text_color(hlbl, UI_COLOR(UI_COL_BLUE), 0);
        lv_obj_center(hlbl);

        for (size_t i = 0u; i < ctx->cand_count; i++) {
            lv_obj_t *btn = lv_button_create(ctx->cand_bar);
            lv_obj_set_size(btn, LV_SIZE_CONTENT, 20);
            ui_style_button(btn, UI_COL_SURFACE, UI_COL_TEXT, 5);
            lv_obj_set_style_bg_color(btn, UI_COLOR(UI_COL_BLUE), LV_STATE_PRESSED);
            lv_obj_set_style_pad_hor(btn, 8, 0);
            lv_obj_set_user_data(btn, (void *)(uintptr_t)i);
            lv_obj_add_event_cb(btn, on_ime_cand_clicked, LV_EVENT_CLICKED, ctx);

            lv_obj_t *lbl = lv_label_create(btn);
            lv_label_set_text(lbl, ctx->cands[i].text);
            lv_obj_set_style_text_font(lbl, &a7_font_ft_14, 0);
            lv_obj_center(lbl);
        }
        return;
    }

    lv_obj_t *tip = lv_label_create(ctx->cand_bar);
    lv_label_set_text(tip, "拼音模式 · 输入字母选字 (空格上屏首项)");
    lv_obj_set_style_text_font(tip, UI_FONT_14, 0);
    lv_obj_set_style_text_color(tip, UI_COLOR(UI_COL_DIM), 0);
}

/* ---------------- Event Handlers ---------------- */

static void on_ime_modal_delete(lv_event_t *e) {
    a7_ime_ctx_t *ctx = (a7_ime_ctx_t *)lv_event_get_user_data(e);
    if (!ctx) return;
    ctx->magic = 0u;
    if (ctx->password_mode) {
        if (ctx->buf) {
            volatile unsigned char *p = (volatile unsigned char *)ctx->buf;
            for (size_t i = 0; i <= ctx->max_len; i++) p[i] = 0;
        }
        if (ctx->disp_buf) {
            volatile unsigned char *p = (volatile unsigned char *)ctx->disp_buf;
            for (size_t i = 0; i < ctx->disp_cap; i++) p[i] = 0;
        }
    }
    free(ctx->buf);
    free(ctx->disp_buf);
    free(ctx);
}

static void on_ime_paste_clicked(lv_event_t *e) {
    a7_ime_ctx_t *ctx = (a7_ime_ctx_t *)lv_event_get_user_data(e);
    if (!ctx || ctx->closing) return;
    char clip_buf[A7_CLIP_MAX_TEXT];
    if (a7_clip_get(clip_buf, sizeof(clip_buf)) && clip_buf[0] != '\0') {
        ime_buf_append(ctx, clip_buf);
    }
}

static void on_ime_clear_clicked(lv_event_t *e) {
    a7_ime_ctx_t *ctx = (a7_ime_ctx_t *)lv_event_get_user_data(e);
    ime_buf_clear(ctx);
}

static void on_ime_cancel_clicked(lv_event_t *e) {
    a7_ime_ctx_t *ctx = (a7_ime_ctx_t *)lv_event_get_user_data(e);
    ime_finish(ctx, false);
}

static void on_ime_confirm_clicked(lv_event_t *e) {
    a7_ime_ctx_t *ctx = (a7_ime_ctx_t *)lv_event_get_user_data(e);
    ime_finish(ctx, true);
}

static void ime_handle_backspace(a7_ime_ctx_t *ctx) {
    if (!ctx) return;
    if (ctx->mode == IME_MODE_PINYIN) {
        if (ctx->py_len > 0u) {
            ctx->py_buf[--ctx->py_len] = '\0';
            ctx->showing_assoc = false;
            ctx->cand_count = (ctx->py_len > 0u)
                ? a7_pinyin_query(ctx->py_buf, ctx->cands, 16u)
                : 0u;
            ime_py_refresh_bar(ctx);
            return;
        }
        if (ctx->showing_assoc) {
            ctx->cand_count = 0u;
            ctx->showing_assoc = false;
            ime_py_refresh_bar(ctx);
        }
    }
    ime_buf_backspace(ctx);
}

static void on_ime_key_event(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    lv_obj_t *btn = lv_event_get_target(e);
    a7_ime_ctx_t *ctx = (a7_ime_ctx_t *)lv_event_get_user_data(e);
    const ime_key_def_t *kd = (const ime_key_def_t *)lv_obj_get_user_data(btn);
    if (!ctx || !kd || ctx->closing) return;

    if (code == LV_EVENT_LONG_PRESSED_REPEAT) {
        if (kd->kind == KEY_KIND_BS) {
            ime_handle_backspace(ctx);
        }
        return;
    }
    if (code != LV_EVENT_CLICKED) return;

    switch (kd->kind) {
    case KEY_KIND_CHAR:
        if (kd->insert) {
            if (ctx->mode == IME_MODE_PINYIN) {
                char c0 = kd->insert[0];
                if (c0 >= 'a' && c0 <= 'z' && kd->insert[1] == '\0') {
                    if (ctx->py_len < 20u) {
                        ctx->py_buf[ctx->py_len++] = c0;
                        ctx->py_buf[ctx->py_len] = '\0';
                        ctx->showing_assoc = false;
                        ctx->cand_count = a7_pinyin_query(ctx->py_buf, ctx->cands, 16u);
                        ime_py_refresh_bar(ctx);
                    }
                } else if (c0 == ' ' && kd->insert[1] == '\0') {
                    if (ctx->py_len > 0u) {
                        if (!ctx->showing_assoc && ctx->cand_count > 0u) {
                            ime_py_commit_candidate(ctx, 0u);
                        } else {
                            ime_py_commit_pending_raw(ctx);
                            ime_py_refresh_bar(ctx);
                        }
                    } else {
                        if (ctx->showing_assoc) {
                            ctx->cand_count = 0u;
                            ctx->showing_assoc = false;
                            ime_py_refresh_bar(ctx);
                        }
                        ime_buf_append(ctx, " ");
                    }
                } else {
                    if (ctx->py_len > 0u) {
                        if (!ctx->showing_assoc && ctx->cand_count > 0u) {
                            ime_buf_append(ctx, ctx->cands[0].text);
                            size_t cons = ctx->cands[0].consumed;
                            if (cons > 0u && cons < ctx->py_len) {
                                ime_buf_append(ctx, ctx->py_buf + cons);
                            }
                            ime_py_clear_state(ctx);
                        } else {
                            ime_py_commit_pending_raw(ctx);
                        }
                    } else {
                        ctx->cand_count = 0u;
                        ctx->showing_assoc = false;
                    }
                    ime_buf_append(ctx, kd->insert);
                    ime_py_refresh_bar(ctx);
                }
            } else {
                ime_buf_append(ctx, kd->insert);
            }
        }
        break;
    case KEY_KIND_BS:
        ime_handle_backspace(ctx);
        break;
    case KEY_KIND_SHIFT:
        if (ctx->mode == IME_MODE_PINYIN) {
            ime_py_commit_pending_raw(ctx);
            ctx->mode = IME_MODE_UPPER;
        } else {
            ctx->mode = (ctx->mode == IME_MODE_UPPER) ? IME_MODE_LOWER : IME_MODE_UPPER;
        }
        ime_rebuild_keyboard(ctx);
        break;
    case KEY_KIND_MODE:
        if (ctx->mode == IME_MODE_PINYIN) {
            ime_py_commit_pending_raw(ctx);
            ctx->mode = IME_MODE_SYM;
        } else {
            ctx->mode = (ctx->mode == IME_MODE_SYM) ? IME_MODE_LOWER : IME_MODE_SYM;
        }
        ime_rebuild_keyboard(ctx);
        break;
    case KEY_KIND_PINYIN:
        if (ctx->password_mode) break;
        if (ctx->mode == IME_MODE_PINYIN) {
            ime_py_commit_pending_raw(ctx);
            ctx->mode = IME_MODE_LOWER;
        } else {
            ime_py_clear_state(ctx);
            ctx->mode = IME_MODE_PINYIN;
        }
        ime_rebuild_keyboard(ctx);
        break;
    case KEY_KIND_OK:
        ime_finish(ctx, true);
        break;
    default:
        break;
    }
}

static void ime_build_row(a7_ime_ctx_t *ctx, const ime_key_def_t *keys,
                          size_t count, int32_t row_h) {
    lv_obj_t *row = lv_obj_create(ctx->kb_box);
    ui_style_clear_container(row);
    lv_obj_set_size(row, UI_W - 8, row_h);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 3, 0);

    for (size_t i = 0; i < count; i++) {
        if (keys[i].kind == KEY_KIND_PINYIN && ctx->password_mode) {
            continue;
        }
        lv_obj_t *btn = lv_button_create(row);
        lv_obj_set_height(btn, row_h);
        lv_obj_set_flex_grow(btn, (uint8_t)keys[i].grow);
        ui_style_button(btn, keys[i].bg_hex, UI_COL_TEXT, 6);
        lv_obj_set_style_bg_color(btn, UI_COLOR(UI_COL_BLUE), LV_STATE_PRESSED);
        lv_obj_set_user_data(btn, (void *)&keys[i]);
        lv_obj_add_event_cb(btn, on_ime_key_event, LV_EVENT_CLICKED, ctx);
        if (keys[i].kind == KEY_KIND_BS) {
            lv_obj_add_event_cb(btn, on_ime_key_event, LV_EVENT_LONG_PRESSED_REPEAT, ctx);
        }

        lv_obj_t *lbl = lv_label_create(btn);
        lv_label_set_text(lbl, keys[i].label);
        lv_obj_set_style_text_font(lbl, UI_FONT_14, 0);
        lv_obj_center(lbl);
    }
}

static void ime_rebuild_keyboard(a7_ime_ctx_t *ctx) {
    if (!ctx || !ctx->kb_box) return;
    lv_obj_clean(ctx->kb_box);

    if (ctx->mode == IME_MODE_PINYIN) {
        if (ctx->cand_bar) {
            lv_obj_remove_flag(ctx->cand_bar, LV_OBJ_FLAG_HIDDEN);
        }
        lv_obj_set_pos(ctx->kb_box, 4, 68);
        lv_obj_set_size(ctx->kb_box, UI_W - 8, 102);

        ime_build_row(ctx, k_lower_r0, sizeof(k_lower_r0) / sizeof(k_lower_r0[0]), 24);
        ime_build_row(ctx, k_lower_r1, sizeof(k_lower_r1) / sizeof(k_lower_r1[0]), 24);
        ime_build_row(ctx, k_pinyin_r2, sizeof(k_pinyin_r2) / sizeof(k_pinyin_r2[0]), 24);
        ime_build_row(ctx, k_pinyin_r3, sizeof(k_pinyin_r3) / sizeof(k_pinyin_r3[0]), 24);
        ime_py_refresh_bar(ctx);
        return;
    }

    if (ctx->cand_bar) {
        lv_obj_add_flag(ctx->cand_bar, LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_set_pos(ctx->kb_box, 4, 42);
    lv_obj_set_size(ctx->kb_box, UI_W - 8, 126);

    if (ctx->mode == IME_MODE_LOWER) {
        ime_build_row(ctx, k_lower_r0, sizeof(k_lower_r0) / sizeof(k_lower_r0[0]), 30);
        ime_build_row(ctx, k_lower_r1, sizeof(k_lower_r1) / sizeof(k_lower_r1[0]), 30);
        ime_build_row(ctx, k_lower_r2, sizeof(k_lower_r2) / sizeof(k_lower_r2[0]), 30);
        ime_build_row(ctx, k_alpha_r3, sizeof(k_alpha_r3) / sizeof(k_alpha_r3[0]), 30);
    } else if (ctx->mode == IME_MODE_UPPER) {
        ime_build_row(ctx, k_upper_r0, sizeof(k_upper_r0) / sizeof(k_upper_r0[0]), 30);
        ime_build_row(ctx, k_upper_r1, sizeof(k_upper_r1) / sizeof(k_upper_r1[0]), 30);
        ime_build_row(ctx, k_upper_r2, sizeof(k_upper_r2) / sizeof(k_upper_r2[0]), 30);
        ime_build_row(ctx, k_alpha_r3, sizeof(k_alpha_r3) / sizeof(k_alpha_r3[0]), 30);
    } else {
        ime_build_row(ctx, k_sym_r0, sizeof(k_sym_r0) / sizeof(k_sym_r0[0]), 30);
        ime_build_row(ctx, k_sym_r1, sizeof(k_sym_r1) / sizeof(k_sym_r1[0]), 30);
        ime_build_row(ctx, k_sym_r2, sizeof(k_sym_r2) / sizeof(k_sym_r2[0]), 30);
        ime_build_row(ctx, k_sym_r3, sizeof(k_sym_r3) / sizeof(k_sym_r3[0]), 30);
    }
}

static lv_obj_t *make_top_btn(lv_obj_t *parent, const char *txt, int32_t w,
                              uint32_t bg, lv_event_cb_t cb, void *ud) {
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_size(btn, w, 30);
    ui_style_button(btn, bg, UI_COL_TEXT, 8);
    ui_anim_bind_press_feedback(btn);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, ud);

    lv_obj_t *lbl = lv_label_create(btn);
    lv_label_set_text(lbl, txt);
    lv_obj_set_style_text_font(lbl, UI_FONT_14, 0);
    lv_obj_center(lbl);
    return btn;
}

/* ---------------- Public API ---------------- */

lv_obj_t *a7_ime_open(lv_obj_t *parent, const a7_ime_opts_t *opts) {
    lv_obj_t *host = parent ? parent : lv_layer_top();
    if (!host) return NULL;

    size_t max_len = (opts && opts->max_len > 0u) ? opts->max_len : IME_DEFAULT_MAX;
    if (max_len > IME_HARD_MAX) max_len = IME_HARD_MAX;

    a7_ime_ctx_t *ctx = (a7_ime_ctx_t *)calloc(1u, sizeof(*ctx));
    if (!ctx) return NULL;

    ctx->buf = (char *)calloc(1u, max_len + 1u);
    ctx->disp_cap = max_len + 4u;
    ctx->disp_buf = (char *)calloc(1u, ctx->disp_cap);
    if (!ctx->buf || !ctx->disp_buf) {
        free(ctx->buf);
        free(ctx->disp_buf);
        free(ctx);
        return NULL;
    }

    ctx->magic = IME_CTX_MAGIC;
    ctx->max_len = max_len;
    ctx->mode = IME_MODE_LOWER;
    if (opts) {
        ctx->password_mode = opts->password_mode;
        ctx->on_done = opts->on_done;
        ctx->user_data = opts->user_data;
        if (opts->placeholder && opts->placeholder[0] != '\0') {
            snprintf(ctx->placeholder, sizeof(ctx->placeholder), "%s", opts->placeholder);
        }
    }

    /* Full-screen 640x172 dark overlay modal */
    lv_obj_t *modal = lv_obj_create(host);
    ui_style_clear_container(modal);
    lv_obj_set_pos(modal, 0, 0);
    lv_obj_set_size(modal, UI_W, UI_H);
    lv_obj_set_style_bg_color(modal, UI_COLOR(UI_COL_BG), 0);
    lv_obj_set_style_bg_opa(modal, LV_OPA_COVER, 0);
    lv_obj_add_flag(modal, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_user_data(modal, ctx);
    lv_obj_add_event_cb(modal, on_ime_modal_delete, LV_EVENT_DELETE, ctx);
    ctx->modal = modal;

    /* Top input bar: y=2, h=36 */
    lv_obj_t *topbar = lv_obj_create(modal);
    ui_style_clear_container(topbar);
    lv_obj_set_pos(topbar, 4, 2);
    lv_obj_set_size(topbar, UI_W - 8, 36);
    lv_obj_set_flex_flow(topbar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(topbar, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(topbar, 5, 0);

    if (opts && opts->title && opts->title[0] != '\0') {
        lv_obj_t *title_lbl = lv_label_create(topbar);
        lv_obj_set_size(title_lbl, 100, 18);
        lv_label_set_long_mode(title_lbl, LV_LABEL_LONG_DOT);
        lv_label_set_text(title_lbl, opts->title);
        lv_obj_set_style_text_font(title_lbl, UI_FONT_14, 0);
        lv_obj_set_style_text_color(title_lbl, UI_COLOR(UI_COL_BLUE), 0);
    }

    /* Horizontally scrollable live preview field */
    ctx->preview_box = lv_obj_create(topbar);
    ui_style_clear_container(ctx->preview_box);
    lv_obj_set_height(ctx->preview_box, 32);
    lv_obj_set_flex_grow(ctx->preview_box, 1);
    lv_obj_set_style_bg_color(ctx->preview_box, UI_COLOR(UI_COL_SURFACE), 0);
    lv_obj_set_style_bg_opa(ctx->preview_box, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(ctx->preview_box, UI_COLOR(UI_COL_BORDER), 0);
    lv_obj_set_style_border_width(ctx->preview_box, 1, 0);
    lv_obj_set_style_radius(ctx->preview_box, 8, 0);
    lv_obj_set_style_pad_hor(ctx->preview_box, 8, 0);
    lv_obj_set_style_pad_ver(ctx->preview_box, 6, 0);
    lv_obj_add_flag(ctx->preview_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(ctx->preview_box, LV_DIR_HOR);
    lv_obj_set_scrollbar_mode(ctx->preview_box, LV_SCROLLBAR_MODE_OFF);

    ctx->preview_lbl = lv_label_create(ctx->preview_box);
    lv_obj_set_width(ctx->preview_lbl, LV_SIZE_CONTENT);
    lv_obj_set_style_text_font(ctx->preview_lbl, &a7_font_ft_14, 0);
    lv_obj_set_style_text_color(ctx->preview_lbl, UI_COLOR(UI_COL_TEXT), 0);
    lv_obj_align(ctx->preview_lbl, LV_ALIGN_LEFT_MID, 0, 0);

    (void)make_top_btn(topbar, "粘贴", 42, UI_COL_SURFACE_HI, on_ime_paste_clicked, ctx);
    (void)make_top_btn(topbar, "清空", 42, UI_COL_SURFACE_HI, on_ime_clear_clicked, ctx);
    (void)make_top_btn(topbar, "取消", 42, UI_COL_BTN_SEC, on_ime_cancel_clicked, ctx);
    (void)make_top_btn(topbar, "确定", 48, UI_COL_BLUE, on_ime_confirm_clicked, ctx);

    /* Pinyin candidate bar: y=40, h=26 (hidden unless IME_MODE_PINYIN) */
    ctx->cand_bar = lv_obj_create(modal);
    ui_style_clear_container(ctx->cand_bar);
    lv_obj_set_pos(ctx->cand_bar, 4, 40);
    lv_obj_set_size(ctx->cand_bar, UI_W - 8, 26);
    lv_obj_set_style_bg_color(ctx->cand_bar, lv_color_hex(0x141925u), 0);
    lv_obj_set_style_bg_opa(ctx->cand_bar, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(ctx->cand_bar, 6, 0);
    lv_obj_set_style_pad_hor(ctx->cand_bar, 4, 0);
    lv_obj_set_style_pad_ver(ctx->cand_bar, 2, 0);
    lv_obj_set_style_pad_column(ctx->cand_bar, 4, 0);
    lv_obj_set_flex_flow(ctx->cand_bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(ctx->cand_bar, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(ctx->cand_bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(ctx->cand_bar, LV_DIR_HOR);
    lv_obj_set_scrollbar_mode(ctx->cand_bar, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(ctx->cand_bar, LV_OBJ_FLAG_HIDDEN);

    /* Bottom compact keyboard: y=42, h=126 (or y=68, h=102 in Pinyin mode) */
    ctx->kb_box = lv_obj_create(modal);
    ui_style_clear_container(ctx->kb_box);
    lv_obj_set_pos(ctx->kb_box, 4, 42);
    lv_obj_set_size(ctx->kb_box, UI_W - 8, 126);
    lv_obj_set_flex_flow(ctx->kb_box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(ctx->kb_box, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(ctx->kb_box, 2, 0);

    const char *env_py = getenv("A7_IME_PREVIEW_PINYIN");
    if (!ctx->password_mode && env_py && env_py[0] != '\0') {
        ctx->mode = IME_MODE_PINYIN;
        for (size_t i = 0u; env_py[i] != '\0' && ctx->py_len < 20u; i++) {
            char c = env_py[i];
            if (c >= 'A' && c <= 'Z') c = (char)(c + ('a' - 'A'));
            if (c >= 'a' && c <= 'z') {
                ctx->py_buf[ctx->py_len++] = c;
            }
        }
        ctx->py_buf[ctx->py_len] = '\0';
        if (ctx->py_len > 0u) {
            ctx->cand_count = a7_pinyin_query(ctx->py_buf, ctx->cands, 16u);
        }
    }

    ime_rebuild_keyboard(ctx);

    if (opts && opts->initial_text && opts->initial_text[0] != '\0') {
        ime_buf_append(ctx, opts->initial_text);
    } else {
        ime_refresh_preview(ctx);
    }

    return modal;
}

void a7_ime_close(lv_obj_t *ime_modal) {
    a7_ime_ctx_t *ctx = ime_get_ctx(ime_modal);
    if (!ctx || ctx->closing) return;
    ctx->closing = true;
    lv_obj_delete(ime_modal);
}

void a7_ime_append_text(lv_obj_t *ime_modal, const char *utf8) {
    a7_ime_ctx_t *ctx = ime_get_ctx(ime_modal);
    if (!ctx || ctx->closing || !utf8 || utf8[0] == '\0') return;
    ime_buf_append(ctx, utf8);
}
