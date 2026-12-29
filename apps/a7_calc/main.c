/*
 * A7-PenOS Native App: 科学计算器 (a7-calc)
 *
 * MIUIX Dark 640x172 Scientific & Scan-to-Calc App:
 *  - Left panel (236x136): expression input, large result readout,
 *    scrollable history list (tap to recall), DEG/RAD toggle + scan status.
 *  - Right panel (384x136): 4-row ergonomic keypad (>= 30px tall keys)
 *    with instant toggle between 基础 (basic) and 函数 (scientific) layouts.
 *  - Pen-tip Scan-to-Calc (A7_KEY_SCAN_DOWN / A7_KEY_SCAN_UP):
 *    100fps SC2356 capture + offline RV1106 NPU a7_ocr in background thread,
 *    auto-normalizes Unicode math via a7_calc_normalize_ocr() and evaluates
 *    immediately with live result + toast feedback.
 */
#include "a7os/app.h"
#include "a7os/calc_eval.h"
#include "a7os/clipboard.h"
#include "a7os/ocr.h"
#include "a7os/scanner.h"
#include "ui/ui_anim.h"
#include "ui/ui_theme.h"

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CALC_EXPR_MAX      192
#define CALC_RES_MAX       96
#define CALC_HIST_MAX      12
#define CALC_MAX_SCAN_FRM  400u

typedef enum {
    KEYPAD_BASIC = 0,
    KEYPAD_FUNC  = 1,
} calc_keypad_mode_t;

typedef enum {
    KEY_ACT_INSERT = 0,
    KEY_ACT_BACKSPACE,
    KEY_ACT_CLEAR,
    KEY_ACT_EVAL,
} calc_key_action_t;

typedef struct {
    const char       *label;
    const char       *insert_text;
    calc_key_action_t action;
    uint32_t          bg_hex;
    uint32_t          fg_hex;
} calc_key_def_t;

typedef struct {
    char expr[CALC_EXPR_MAX];
    char result[CALC_RES_MAX];
} calc_hist_item_t;

typedef struct {
    a7_app_t          *app;

    /* Calculator state */
    char               expr[CALC_EXPR_MAX];
    char               result_str[CALC_RES_MAX];
    double             last_ans;
    bool               has_ans;
    bool               deg_mode;
    bool               just_evaluated;
    bool               result_is_err;
    calc_keypad_mode_t keypad_mode;

    calc_hist_item_t   history[CALC_HIST_MAX];
    int                hist_count;

    /* Topbar & Left panel UI */
    lv_obj_t          *tab_basic_btn;
    lv_obj_t          *tab_func_btn;
    lv_obj_t          *expr_lbl;
    lv_obj_t          *res_lbl;
    lv_obj_t          *hist_list;
    lv_obj_t          *deg_btn;
    lv_obj_t          *deg_lbl;
    lv_obj_t          *mode_btn;
    lv_obj_t          *mode_lbl;
    lv_obj_t          *scan_status_lbl;

    /* Right panel keypads */
    lv_obj_t          *pad_basic;
    lv_obj_t          *pad_func;

    /* Scanner + OCR background pipeline */
    pthread_mutex_t    scan_mu;
    pthread_t          cap_thread;
    bool               cap_thread_active;
    volatile bool      cap_run;

    a7_scanner_t      *scanner;
    a7_ocr_t          *ocr;
    a7_ocr_config_t    ocr_cfg;
    bool               ocr_inited;

    bool               scan_recording;
    bool               pen_down;
    bool               pending_pen_start;
    uint32_t           scan_frames;
    uint32_t           last_w;
    uint32_t           last_h;

    pthread_mutex_t    mu;
    bool               ocr_busy;
    bool               ocr_done;
    a7_ocr_result_t    ocr_res;
} calc_ctx_t;

static calc_ctx_t g_calc;

/* ---------------- Key Definitions ---------------- */

static const calc_key_def_t k_basic_r0[] = {
    { "7",  "7",  KEY_ACT_INSERT,    UI_COL_SURFACE_ROW, UI_COL_TEXT },
    { "8",  "8",  KEY_ACT_INSERT,    UI_COL_SURFACE_ROW, UI_COL_TEXT },
    { "9",  "9",  KEY_ACT_INSERT,    UI_COL_SURFACE_ROW, UI_COL_TEXT },
    { "/",  "/",  KEY_ACT_INSERT,    UI_COL_SURFACE_HI,  UI_COL_ORANGE },
    { LV_SYMBOL_BACKSPACE, NULL, KEY_ACT_BACKSPACE, UI_COL_BTN_SEC, UI_COL_TEXT },
};

static const calc_key_def_t k_basic_r1[] = {
    { "4",  "4",  KEY_ACT_INSERT,    UI_COL_SURFACE_ROW, UI_COL_TEXT },
    { "5",  "5",  KEY_ACT_INSERT,    UI_COL_SURFACE_ROW, UI_COL_TEXT },
    { "6",  "6",  KEY_ACT_INSERT,    UI_COL_SURFACE_ROW, UI_COL_TEXT },
    { "×",  "*",  KEY_ACT_INSERT,    UI_COL_SURFACE_HI,  UI_COL_ORANGE },
    { "C",  NULL, KEY_ACT_CLEAR,     0x452222u,          UI_COL_RED },
};

static const calc_key_def_t k_basic_r2[] = {
    { "1",  "1",  KEY_ACT_INSERT,    UI_COL_SURFACE_ROW, UI_COL_TEXT },
    { "2",  "2",  KEY_ACT_INSERT,    UI_COL_SURFACE_ROW, UI_COL_TEXT },
    { "3",  "3",  KEY_ACT_INSERT,    UI_COL_SURFACE_ROW, UI_COL_TEXT },
    { "-",  "-",  KEY_ACT_INSERT,    UI_COL_SURFACE_HI,  UI_COL_ORANGE },
    { "(",  "(",  KEY_ACT_INSERT,    UI_COL_SURFACE_HI,  UI_COL_TEXT },
};

static const calc_key_def_t k_basic_r3[] = {
    { "0",  "0",  KEY_ACT_INSERT,    UI_COL_SURFACE_ROW, UI_COL_TEXT },
    { ".",  ".",  KEY_ACT_INSERT,    UI_COL_SURFACE_ROW, UI_COL_TEXT },
    { "^",  "^",  KEY_ACT_INSERT,    UI_COL_SURFACE_HI,  UI_COL_ORANGE },
    { "+",  "+",  KEY_ACT_INSERT,    UI_COL_SURFACE_HI,  UI_COL_ORANGE },
    { ")",  ")",  KEY_ACT_INSERT,    UI_COL_SURFACE_HI,  UI_COL_TEXT },
    { "=",  NULL, KEY_ACT_EVAL,      UI_COL_BLUE,        UI_COL_TEXT },
};

static const calc_key_def_t k_func_r0[] = {
    { "sin",  "sin(",  KEY_ACT_INSERT, UI_COL_SURFACE_ROW, UI_COL_TEXT },
    { "cos",  "cos(",  KEY_ACT_INSERT, UI_COL_SURFACE_ROW, UI_COL_TEXT },
    { "tan",  "tan(",  KEY_ACT_INSERT, UI_COL_SURFACE_ROW, UI_COL_TEXT },
    { "sqrt", "sqrt(", KEY_ACT_INSERT, UI_COL_SURFACE_HI,  UI_COL_BLUE },
};

static const calc_key_def_t k_func_r1[] = {
    { "asin", "asin(", KEY_ACT_INSERT, UI_COL_SURFACE_ROW, UI_COL_TEXT },
    { "acos", "acos(", KEY_ACT_INSERT, UI_COL_SURFACE_ROW, UI_COL_TEXT },
    { "atan", "atan(", KEY_ACT_INSERT, UI_COL_SURFACE_ROW, UI_COL_TEXT },
    { "pi",   "pi",    KEY_ACT_INSERT, UI_COL_SURFACE_HI,  UI_COL_ORANGE },
};

static const calc_key_def_t k_func_r2[] = {
    { "ln",   "ln(",   KEY_ACT_INSERT, UI_COL_SURFACE_ROW, UI_COL_TEXT },
    { "log",  "log(",  KEY_ACT_INSERT, UI_COL_SURFACE_ROW, UI_COL_TEXT },
    { "abs",  "abs(",  KEY_ACT_INSERT, UI_COL_SURFACE_ROW, UI_COL_TEXT },
    { "e",    "e",     KEY_ACT_INSERT, UI_COL_SURFACE_HI,  UI_COL_ORANGE },
};

static const calc_key_def_t k_func_r3[] = {
    { "ANS",  "ans",   KEY_ACT_INSERT, UI_COL_TINT_INDIGO, UI_COL_TEXT },
    { "%",    "%",     KEY_ACT_INSERT, UI_COL_SURFACE_HI,  UI_COL_ORANGE },
    { "(",    "(",     KEY_ACT_INSERT, UI_COL_SURFACE_HI,  UI_COL_TEXT },
    { ")",    ")",     KEY_ACT_INSERT, UI_COL_SURFACE_HI,  UI_COL_TEXT },
    { "=",    NULL,    KEY_ACT_EVAL,   UI_COL_BLUE,        UI_COL_TEXT },
};

/* ---------------- Status & Display Helpers ---------------- */

static void update_status_ui(calc_ctx_t *c) {
    bool busy = false;
    pthread_mutex_lock(&c->mu);
    busy = c->ocr_busy;
    pthread_mutex_unlock(&c->mu);

    bool rec = false;
    uint32_t frames = 0;
    pthread_mutex_lock(&c->scan_mu);
    rec = c->scan_recording;
    frames = c->scan_frames;
    pthread_mutex_unlock(&c->scan_mu);

    if (busy) {
        a7_app_set_status(c->app, "识别中", UI_COL_BLUE);
        if (c->scan_status_lbl) {
            lv_label_set_text(c->scan_status_lbl, "算式识别...");
            lv_obj_set_style_text_color(c->scan_status_lbl, UI_COLOR(UI_COL_BLUE), 0);
        }
    } else if (rec) {
        a7_app_set_status(c->app, "扫算中", UI_COL_GREEN);
        if (c->scan_status_lbl) {
            lv_label_set_text_fmt(c->scan_status_lbl, "扫算 %u帧", (unsigned)frames);
            lv_obj_set_style_text_color(c->scan_status_lbl, UI_COLOR(UI_COL_GREEN), 0);
        }
    } else if (c->ocr && a7_ocr_is_npu_ready(c->ocr)) {
        a7_app_set_status(c->app, c->deg_mode ? "DEG · 扫算" : "RAD · 扫算", UI_COL_GREEN);
        if (c->scan_status_lbl) {
            lv_label_set_text(c->scan_status_lbl, "扫算就绪");
            lv_obj_set_style_text_color(c->scan_status_lbl, UI_COLOR(UI_COL_GREEN), 0);
        }
    } else if (c->ocr && c->ocr_cfg.provider != A7_OCR_PROVIDER_NPU_LOCAL) {
        a7_app_set_status(c->app, c->deg_mode ? "DEG · 云算" : "RAD · 云算", UI_COL_BLUE);
        if (c->scan_status_lbl) {
            lv_label_set_text(c->scan_status_lbl, "扫算就绪");
            lv_obj_set_style_text_color(c->scan_status_lbl, UI_COLOR(UI_COL_BLUE), 0);
        }
    } else {
        a7_app_set_status(c->app, c->deg_mode ? "DEG" : "RAD", UI_COL_BLUE);
        if (c->scan_status_lbl) {
            lv_label_set_text(c->scan_status_lbl, "扫算就绪");
            lv_obj_set_style_text_color(c->scan_status_lbl, UI_COLOR(UI_COL_MUTED), 0);
        }
    }
}

static void refresh_display(calc_ctx_t *c, bool live_preview) {
    if (c->expr_lbl) {
        if (c->expr[0] != '\0') {
            lv_label_set_text(c->expr_lbl, c->expr);
            lv_obj_set_style_text_color(c->expr_lbl, UI_COLOR(UI_COL_TEXT), 0);
        } else {
            lv_label_set_text(c->expr_lbl, "输入或压笔扫算");
            lv_obj_set_style_text_color(c->expr_lbl, UI_COLOR(UI_COL_DIM), 0);
        }
    }

    if (live_preview) {
        if (c->expr[0] == '\0') {
            snprintf(c->result_str, sizeof(c->result_str), "0");
            c->result_is_err = false;
            if (c->res_lbl) {
                lv_label_set_text(c->res_lbl, "0");
                lv_obj_set_style_text_color(c->res_lbl, UI_COLOR(UI_COL_MUTED), 0);
            }
            return;
        }
        double val = 0.0;
        char fmt[CALC_RES_MAX];
        char err[96];
        if (a7_calc_eval_with_ans(c->expr, c->deg_mode, c->last_ans,
                                   &val, fmt, sizeof(fmt), err, sizeof(err))) {
            snprintf(c->result_str, sizeof(c->result_str), "%s", fmt);
            c->result_is_err = false;
            if (c->res_lbl) {
                lv_label_set_text_fmt(c->res_lbl, "= %s", fmt);
                lv_obj_set_style_text_color(c->res_lbl, UI_COLOR(UI_COL_MUTED), 0);
            }
        } else if (c->res_lbl) {
            lv_label_set_text(c->res_lbl, "...");
            lv_obj_set_style_text_color(c->res_lbl, UI_COLOR(UI_COL_DIM), 0);
        }
        return;
    }

    if (c->res_lbl) {
        lv_label_set_text(c->res_lbl, c->result_str[0] ? c->result_str : "0");
        lv_obj_set_style_text_color(c->res_lbl,
                                    UI_COLOR(c->result_is_err ? UI_COL_ORANGE : UI_COL_TEXT), 0);
    }
}

static void on_result_clicked(lv_event_t *e) {
    calc_ctx_t *c = (calc_ctx_t *)lv_event_get_user_data(e);
    if (!c) return;
    if (c->result_is_err || c->result_str[0] == '\0') {
        a7_app_toast(c->app, "暂无可复制的计算结果", 1200);
        return;
    }
    (void)a7_clip_set(c->result_str, "calc");
    a7_app_toast(c->app, "已复制计算结果", 1400);
}

static void on_hist_item_clicked(lv_event_t *e) {
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (idx < 0 || idx >= g_calc.hist_count) return;

    snprintf(g_calc.expr, sizeof(g_calc.expr), "%s", g_calc.history[idx].expr);
    snprintf(g_calc.result_str, sizeof(g_calc.result_str), "%s", g_calc.history[idx].result);
    g_calc.just_evaluated = false;
    g_calc.result_is_err = false;
    refresh_display(&g_calc, false);
    a7_app_toast(g_calc.app, "已载入历史算式", 1200);
}

static void rebuild_history_list(calc_ctx_t *c) {
    if (!c->hist_list) return;
    lv_obj_clean(c->hist_list);

    if (c->hist_count == 0) {
        lv_obj_t *empty = lv_label_create(c->hist_list);
        lv_obj_set_width(empty, lv_pct(100));
        lv_label_set_text(empty, "暂无计算历史 (点击可回填)");
        lv_obj_set_style_text_font(empty, UI_FONT_14, 0);
        lv_obj_set_style_text_color(empty, UI_COLOR(UI_COL_DIM), 0);
        lv_obj_set_style_text_align(empty, LV_TEXT_ALIGN_CENTER, 0);
        return;
    }

    for (int i = 0; i < c->hist_count; i++) {
        lv_obj_t *row = lv_button_create(c->hist_list);
        lv_obj_set_size(row, lv_pct(100), 18);
        ui_style_button(row, UI_COL_SURFACE_ROW, UI_COL_MUTED, 5);
        lv_obj_set_style_bg_color(row, UI_COLOR(UI_COL_SURFACE_HI), LV_STATE_PRESSED);
        lv_obj_set_style_pad_hor(row, 6, 0);
        lv_obj_add_event_cb(row, on_hist_item_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)i);

        lv_obj_t *lbl = lv_label_create(row);
        lv_obj_set_width(lbl, lv_pct(100));
        lv_label_set_long_mode(lbl, LV_LABEL_LONG_DOT);
        lv_label_set_text_fmt(lbl, "%s = %s", c->history[i].expr, c->history[i].result);
        lv_obj_set_style_text_font(lbl, UI_FONT_14, 0);
        lv_obj_set_style_text_color(lbl, UI_COLOR(UI_COL_MUTED), 0);
        lv_obj_align(lbl, LV_ALIGN_LEFT_MID, 0, 0);
    }
}

static void push_history(calc_ctx_t *c, const char *expr, const char *res) {
    if (!expr || expr[0] == '\0' || !res || res[0] == '\0') return;

    /* Avoid consecutive duplicate history entries */
    if (c->hist_count > 0 &&
        strcmp(c->history[0].expr, expr) == 0 &&
        strcmp(c->history[0].result, res) == 0) {
        return;
    }

    int move_n = c->hist_count < CALC_HIST_MAX ? c->hist_count : (CALC_HIST_MAX - 1);
    for (int i = move_n; i > 0; i--) {
        c->history[i] = c->history[i - 1];
    }
    snprintf(c->history[0].expr, sizeof(c->history[0].expr), "%s", expr);
    snprintf(c->history[0].result, sizeof(c->history[0].result), "%s", res);
    if (c->hist_count < CALC_HIST_MAX) {
        c->hist_count++;
    }
    rebuild_history_list(c);
}

static bool is_binary_op_str(const char *s) {
    if (!s || s[0] == '\0' || s[1] != '\0') return false;
    return s[0] == '+' || s[0] == '-' || s[0] == '*' ||
           s[0] == '/' || s[0] == '^' || s[0] == '%';
}

static void evaluate_current(calc_ctx_t *c, bool from_scan) {
    if (c->expr[0] == '\0') {
        snprintf(c->result_str, sizeof(c->result_str), "0");
        c->result_is_err = false;
        refresh_display(c, false);
        return;
    }

    double val = 0.0;
    char fmt[CALC_RES_MAX];
    char err[CALC_RES_MAX];
    if (a7_calc_eval_with_ans(c->expr, c->deg_mode, c->last_ans,
                               &val, fmt, sizeof(fmt), err, sizeof(err))) {
        c->last_ans = val;
        c->has_ans = true;
        c->just_evaluated = true;
        c->result_is_err = false;
        snprintf(c->result_str, sizeof(c->result_str), "%s", fmt);
        refresh_display(c, false);
        push_history(c, c->expr, fmt);

        if (from_scan) {
            char toast[320];
            snprintf(toast, sizeof(toast), "扫算: %s = %s", c->expr, fmt);
            a7_app_toast(c->app, toast, 2200);
        }
    } else {
        c->just_evaluated = false;
        c->result_is_err = true;
        snprintf(c->result_str, sizeof(c->result_str), "%s", err[0] ? err : "语法错误");
        refresh_display(c, false);
        if (from_scan) {
            char toast[256];
            snprintf(toast, sizeof(toast), "扫算失败: %s", c->result_str);
            a7_app_toast(c->app, toast, 2000);
        }
    }
}

static void expr_backspace(calc_ctx_t *c) {
    size_t len = strlen(c->expr);
    if (len == 0) return;

    /* Delete multi-character function/constant tokens in a single tap */
    static const char *const k_tokens[] = {
        "floor(", "asin(", "acos(", "atan(", "sqrt(", "ceil(",
        "sin(", "cos(", "tan(", "abs(", "log(", "exp(", "ln(",
        "ans", "pi",
    };
    for (size_t i = 0; i < sizeof(k_tokens) / sizeof(k_tokens[0]); i++) {
        size_t tlen = strlen(k_tokens[i]);
        if (len >= tlen && strcmp(c->expr + len - tlen, k_tokens[i]) == 0) {
            c->expr[len - tlen] = '\0';
            return;
        }
    }
    c->expr[len - 1] = '\0';
}

/* ---------------- Mode Switching & Keypad Callbacks ---------------- */

static void set_keypad_mode(calc_ctx_t *c, calc_keypad_mode_t m) {
    c->keypad_mode = m;
    if (m == KEYPAD_BASIC) {
        if (c->pad_basic) lv_obj_remove_flag(c->pad_basic, LV_OBJ_FLAG_HIDDEN);
        if (c->pad_func)  lv_obj_add_flag(c->pad_func, LV_OBJ_FLAG_HIDDEN);
        if (c->tab_basic_btn) lv_obj_set_style_bg_color(c->tab_basic_btn, UI_COLOR(UI_COL_BLUE), 0);
        if (c->tab_func_btn)  lv_obj_set_style_bg_color(c->tab_func_btn, UI_COLOR(UI_COL_SURFACE), 0);
        if (c->mode_lbl) lv_label_set_text(c->mode_lbl, "函数");
        if (c->mode_btn) lv_obj_set_style_bg_color(c->mode_btn, UI_COLOR(UI_COL_SURFACE_HI), 0);
    } else {
        if (c->pad_basic) lv_obj_add_flag(c->pad_basic, LV_OBJ_FLAG_HIDDEN);
        if (c->pad_func)  lv_obj_remove_flag(c->pad_func, LV_OBJ_FLAG_HIDDEN);
        if (c->tab_basic_btn) lv_obj_set_style_bg_color(c->tab_basic_btn, UI_COLOR(UI_COL_SURFACE), 0);
        if (c->tab_func_btn)  lv_obj_set_style_bg_color(c->tab_func_btn, UI_COLOR(UI_COL_BLUE), 0);
        if (c->mode_lbl) lv_label_set_text(c->mode_lbl, "基础");
        if (c->mode_btn) lv_obj_set_style_bg_color(c->mode_btn, UI_COLOR(UI_COL_BLUE), 0);
    }
}

static void on_tab_basic_clicked(lv_event_t *e) {
    calc_ctx_t *c = (calc_ctx_t *)lv_event_get_user_data(e);
    set_keypad_mode(c, KEYPAD_BASIC);
}

static void on_tab_func_clicked(lv_event_t *e) {
    calc_ctx_t *c = (calc_ctx_t *)lv_event_get_user_data(e);
    set_keypad_mode(c, KEYPAD_FUNC);
}

static void on_mode_toggle_clicked(lv_event_t *e) {
    calc_ctx_t *c = (calc_ctx_t *)lv_event_get_user_data(e);
    set_keypad_mode(c, c->keypad_mode == KEYPAD_BASIC ? KEYPAD_FUNC : KEYPAD_BASIC);
}

static void on_deg_toggle_clicked(lv_event_t *e) {
    calc_ctx_t *c = (calc_ctx_t *)lv_event_get_user_data(e);
    c->deg_mode = !c->deg_mode;
    if (c->deg_lbl) {
        lv_label_set_text(c->deg_lbl, c->deg_mode ? "DEG" : "RAD");
    }
    if (c->deg_btn) {
        lv_obj_set_style_bg_color(c->deg_btn,
                                  UI_COLOR(c->deg_mode ? UI_COL_INDIGO : UI_COL_PURPLE), 0);
    }
    update_status_ui(c);
    if (c->expr[0] != '\0') {
        if (c->just_evaluated) {
            evaluate_current(c, false);
        } else {
            refresh_display(c, true);
        }
    }
    a7_app_toast(c->app, c->deg_mode ? "角度制 (DEG)" : "弧度制 (RAD)", 1000);
}

static void on_key_clicked(lv_event_t *e) {
    const calc_key_def_t *k = (const calc_key_def_t *)lv_event_get_user_data(e);
    calc_ctx_t *c = &g_calc;
    if (!k) return;

    switch (k->action) {
    case KEY_ACT_CLEAR:
        c->expr[0] = '\0';
        snprintf(c->result_str, sizeof(c->result_str), "0");
        c->just_evaluated = false;
        c->result_is_err = false;
        refresh_display(c, false);
        break;

    case KEY_ACT_BACKSPACE:
        c->just_evaluated = false;
        c->result_is_err = false;
        expr_backspace(c);
        refresh_display(c, true);
        break;

    case KEY_ACT_EVAL:
        evaluate_current(c, false);
        break;

    case KEY_ACT_INSERT:
        if (!k->insert_text) break;
        if (c->just_evaluated) {
            c->just_evaluated = false;
            if (is_binary_op_str(k->insert_text) && c->has_ans) {
                snprintf(c->expr, sizeof(c->expr), "ans");
            } else {
                c->expr[0] = '\0';
            }
        }
        c->result_is_err = false;
        {
            size_t cur_len = strlen(c->expr);
            size_t add_len = strlen(k->insert_text);
            if (cur_len + add_len + 1 < sizeof(c->expr)) {
                memcpy(c->expr + cur_len, k->insert_text, add_len + 1);
            } else {
                a7_app_toast(c->app, "算式已达最大长度", 1200);
            }
        }
        refresh_display(c, true);
        break;
    }
}

/* ---------------- 100fps Scanner Capture & OCR Worker ---------------- */

static void *scanner_capture_thread(void *arg) {
    calc_ctx_t *c = (calc_ctx_t *)arg;
    while (c->cap_run) {
        a7_scanner_frame_t f;
        memset(&f, 0, sizeof(f));
        if (!a7_scanner_grab(c->scanner, &f, 30)) {
            continue;
        }

        bool is_rec = false;
        pthread_mutex_lock(&c->scan_mu);
        c->last_w = f.width;
        c->last_h = f.height;
        is_rec = c->scan_recording;
        if (is_rec && c->ocr && c->scan_frames < CALC_MAX_SCAN_FRM) {
            (void)a7_ocr_scan_push_y8(c->ocr, f.data, f.stride);
            c->scan_frames++;
        }
        pthread_mutex_unlock(&c->scan_mu);

        a7_scanner_release(c->scanner, &f);

        if (!is_rec) {
            usleep(40000); /* Low-power idle polling when pen is lifted */
        }
    }
    return NULL;
}

static void ensure_scanner_started(calc_ctx_t *c) {
    if (c->scanner) return;
    c->scanner = a7_scanner_open(NULL);
    if (c->scanner && !a7_scanner_start(c->scanner)) {
        a7_scanner_close(c->scanner);
        c->scanner = NULL;
    }
    if (c->scanner) {
        c->cap_run = true;
        if (pthread_create(&c->cap_thread, NULL, scanner_capture_thread, c) == 0) {
            c->cap_thread_active = true;
        } else {
            c->cap_run = false;
        }
    }
}

static void stop_scanner(calc_ctx_t *c) {
    if (c->cap_thread_active) {
        c->cap_run = false;
        pthread_join(c->cap_thread, NULL);
        c->cap_thread_active = false;
    }
    if (c->scanner) {
        a7_scanner_close(c->scanner);
        c->scanner = NULL;
    }
    (void)a7_scanner_set_led(0);
}

static void *ocr_finish_worker(void *arg) {
    calc_ctx_t *c = (calc_ctx_t *)arg;
    a7_ocr_result_t *res = (a7_ocr_result_t *)calloc(1, sizeof(*res));

    if (res) {
        if (c->ocr) {
            (void)a7_ocr_scan_finish(c->ocr, res);
        } else {
            snprintf(res->error, sizeof(res->error), "OCR 引擎未初始化");
        }
    }

    pthread_mutex_lock(&c->mu);
    if (res) {
        c->ocr_res = *res;
    } else {
        memset(&c->ocr_res, 0, sizeof(c->ocr_res));
        snprintf(c->ocr_res.error, sizeof(c->ocr_res.error), "内存不足");
    }
    c->ocr_busy = false;
    c->ocr_done = true;
    pthread_mutex_unlock(&c->mu);
    free(res);
    return NULL;
}

static void start_pen_scan(calc_ctx_t *c) {
    if (c->scan_recording) return;

    ensure_scanner_started(c);
    if (!c->scanner) {
        a7_app_toast(c->app, "扫描头未就绪", 1500);
        return;
    }
    if (!c->ocr) {
        a7_app_toast(c->app, "OCR 引擎未就绪", 1500);
        return;
    }

    /* Turn on white fill LED immediately for 0ms tactile feedback */
    (void)a7_scanner_set_led(255);

    pthread_mutex_lock(&c->mu);
    bool busy = c->ocr_busy;
    pthread_mutex_unlock(&c->mu);
    if (busy) {
        c->pending_pen_start = true;
        if (c->scan_status_lbl) {
            lv_label_set_text(c->scan_status_lbl, "接续扫算...");
            lv_obj_set_style_text_color(c->scan_status_lbl, UI_COLOR(UI_COL_GREEN), 0);
        }
        return;
    }

    pthread_mutex_lock(&c->scan_mu);
    uint32_t w = c->last_w ? c->last_w : 288u;
    uint32_t h = c->last_h ? c->last_h : 360u;
    a7_ocr_set_options(c->ocr, false, true, A7_OCR_FORMAT_PLAIN);
    a7_ocr_set_ten_line(c->ocr, false);
    bool ok = a7_ocr_scan_begin(c->ocr, w, h, c->ocr_cfg.right_hand);
    if (ok) {
        c->scan_frames = 0;
        c->scan_recording = true;
    }
    pthread_mutex_unlock(&c->scan_mu);

    if (!ok) {
        (void)a7_scanner_set_led(0);
        const char *err = a7_ocr_last_error(c->ocr);
        a7_app_toast(c->app, (err && err[0]) ? err : "启动扫算失败", 1800);
        return;
    }

    update_status_ui(c);
}

static void finish_pen_scan(calc_ctx_t *c) {
    pthread_mutex_lock(&c->scan_mu);
    if (!c->scan_recording) {
        pthread_mutex_unlock(&c->scan_mu);
        (void)a7_scanner_set_led(0);
        return;
    }
    c->scan_recording = false;
    pthread_mutex_lock(&c->mu);
    c->ocr_busy = true;
    pthread_mutex_unlock(&c->mu);
    pthread_mutex_unlock(&c->scan_mu);

    (void)a7_scanner_set_led(0);
    update_status_ui(c);

    pthread_t th;
    if (pthread_create(&th, NULL, ocr_finish_worker, c) == 0) {
        pthread_detach(th);
    } else {
        pthread_mutex_lock(&c->mu);
        c->ocr_busy = false;
        pthread_mutex_unlock(&c->mu);
        update_status_ui(c);
        a7_app_toast(c->app, "识别线程启动失败", 1500);
    }
}

/* ---------------- App Event Callbacks ---------------- */

static void on_app_key(a7_app_t *app, a7_key_event_t ev, void *ud) {
    calc_ctx_t *c = (calc_ctx_t *)ud;
    switch (ev) {
    case A7_KEY_SCAN_DOWN:
        c->pen_down = true;
        start_pen_scan(c);
        break;
    case A7_KEY_SCAN_UP:
        c->pen_down = false;
        c->pending_pen_start = false;
        finish_pen_scan(c);
        break;
    case A7_KEY_HOME_SHORT:
        a7_app_quit(app);
        break;
    default:
        break;
    }
}

static void on_app_tick(a7_app_t *app, uint64_t now_ms, void *ud) {
    (void)app;
    (void)now_ms;
    calc_ctx_t *c = (calc_ctx_t *)ud;

    /* Live frame counter update during pen scan */
    bool rec = false;
    uint32_t frames = 0;
    pthread_mutex_lock(&c->scan_mu);
    rec = c->scan_recording;
    frames = c->scan_frames;
    pthread_mutex_unlock(&c->scan_mu);
    if (rec && c->scan_status_lbl) {
        lv_label_set_text_fmt(c->scan_status_lbl, "扫算 %u帧", (unsigned)frames);
    }

    /* Poll OCR worker completion */
    bool got_ocr = false;
    a7_ocr_result_t *res = NULL;
    pthread_mutex_lock(&c->mu);
    if (c->ocr_done) {
        res = (a7_ocr_result_t *)malloc(sizeof(*res));
        if (res) {
            *res = c->ocr_res;
            c->ocr_done = false;
            got_ocr = true;
        }
    }
    pthread_mutex_unlock(&c->mu);

    if (got_ocr && res) {
        update_status_ui(c);
        if (res->ok && (res->text[0] != '\0' || res->raw_text[0] != '\0')) {
            char norm[CALC_EXPR_MAX];
            bool ok = a7_calc_normalize_ocr(res->text[0] ? res->text : res->raw_text,
                                            norm, sizeof(norm));
            if (!ok && res->raw_text[0] != '\0') {
                ok = a7_calc_normalize_ocr(res->raw_text, norm, sizeof(norm));
            }
            if (ok) {
                snprintf(c->expr, sizeof(c->expr), "%s", norm);
                evaluate_current(c, true);
            } else {
                c->result_is_err = true;
                snprintf(c->result_str, sizeof(c->result_str), "未识别到算式");
                refresh_display(c, false);
                a7_app_toast(c->app, "未识别到有效算式", 1800);
            }
        } else {
            c->result_is_err = true;
            snprintf(c->result_str, sizeof(c->result_str), "%.95s",
                     res->error[0] ? res->error : "未识别到算式");
            refresh_display(c, false);
            a7_app_toast(c->app, c->result_str, 1800);
        }
        free(res);
    }

    /* Seamlessly honor pen press that arrived while previous OCR was finishing */
    pthread_mutex_lock(&c->mu);
    bool ocr_busy_now = c->ocr_busy;
    pthread_mutex_unlock(&c->mu);
    if (c->pen_down && c->pending_pen_start && !ocr_busy_now && !c->scan_recording) {
        c->pending_pen_start = false;
        start_pen_scan(c);
    }
}

/* ---------------- UI Construction (640x172 MIUIX Dark) ---------------- */

static void add_keypad_row(lv_obj_t *pad, const calc_key_def_t *keys, size_t count) {
    lv_obj_t *row = lv_obj_create(pad);
    ui_style_clear_container(row);
    lv_obj_set_size(row, lv_pct(100), 31);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 4, 0);

    for (size_t i = 0; i < count; i++) {
        lv_obj_t *btn = lv_button_create(row);
        lv_obj_set_height(btn, 31);
        lv_obj_set_flex_grow(btn, 1);
        ui_style_button(btn, keys[i].bg_hex, keys[i].fg_hex, 8);
        ui_anim_bind_press_feedback(btn);
        lv_obj_add_event_cb(btn, on_key_clicked, LV_EVENT_CLICKED, (void *)&keys[i]);

        lv_obj_t *lbl = lv_label_create(btn);
        lv_label_set_text(lbl, keys[i].label);
        lv_obj_set_style_text_font(lbl, UI_FONT_14, 0);
        lv_obj_set_style_text_color(lbl, UI_COLOR(keys[i].fg_hex), 0);
        lv_obj_center(lbl);
    }
}

static lv_obj_t *create_keypad_page(lv_obj_t *parent) {
    lv_obj_t *page = lv_obj_create(parent);
    ui_style_clear_container(page);
    lv_obj_set_size(page, 376, 130);
    lv_obj_center(page);
    lv_obj_set_flex_flow(page, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(page, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(page, 2, 0);
    return page;
}

static void build_ui(calc_ctx_t *c) {
    /* Topbar center segmented keypad switcher */
    lv_obj_t *tc = a7_app_topbar_center(c->app);
    c->tab_basic_btn = lv_button_create(tc);
    lv_obj_set_size(c->tab_basic_btn, 64, 22);
    ui_style_button(c->tab_basic_btn, UI_COL_BLUE, UI_COL_TEXT, 11);
    lv_obj_add_event_cb(c->tab_basic_btn, on_tab_basic_clicked, LV_EVENT_CLICKED, c);
    lv_obj_t *tbl = lv_label_create(c->tab_basic_btn);
    lv_label_set_text(tbl, "基础");
    lv_obj_set_style_text_font(tbl, UI_FONT_14, 0);
    lv_obj_center(tbl);

    c->tab_func_btn = lv_button_create(tc);
    lv_obj_set_size(c->tab_func_btn, 64, 22);
    ui_style_button(c->tab_func_btn, UI_COL_SURFACE, UI_COL_TEXT, 11);
    lv_obj_add_event_cb(c->tab_func_btn, on_tab_func_clicked, LV_EVENT_CLICKED, c);
    lv_obj_t *tfl = lv_label_create(c->tab_func_btn);
    lv_label_set_text(tfl, "函数");
    lv_obj_set_style_text_font(tfl, UI_FONT_14, 0);
    lv_obj_center(tfl);

    /* Main 640x144 body: Left (236x136) + 8px gap + Right (384x136) + 6px hor margins */
    lv_obj_t *body = a7_app_content(c->app);
    lv_obj_t *root = lv_obj_create(body);
    ui_style_clear_container(root);
    lv_obj_set_pos(root, 0, 0);
    lv_obj_set_size(root, UI_W, UI_CONTENT_H);
    lv_obj_set_style_pad_hor(root, 6, 0);
    lv_obj_set_style_pad_ver(root, 4, 0);
    lv_obj_set_style_pad_column(root, 8, 0);
    lv_obj_set_flex_flow(root, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(root, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    /* ===== Left Panel (236x136): Display, Result, History, Mode/Status ===== */
    lv_obj_t *left = lv_obj_create(root);
    ui_style_card(left, 14);
    lv_obj_remove_flag(left, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(left, 236, 136);
    lv_obj_set_style_pad_hor(left, 8, 0);
    lv_obj_set_style_pad_ver(left, 5, 0);
    lv_obj_set_style_pad_row(left, 3, 0);
    lv_obj_set_flex_flow(left, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(left, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    /* 1. Top expression input display */
    lv_obj_t *expr_box = lv_obj_create(left);
    ui_style_clear_container(expr_box);
    lv_obj_set_size(expr_box, 220, 22);
    lv_obj_set_style_bg_color(expr_box, UI_COLOR(UI_COL_BG), 0);
    lv_obj_set_style_bg_opa(expr_box, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(expr_box, 6, 0);
    lv_obj_set_style_pad_hor(expr_box, 6, 0);
    lv_obj_add_flag(expr_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(expr_box, LV_DIR_HOR);
    lv_obj_set_scrollbar_mode(expr_box, LV_SCROLLBAR_MODE_OFF);

    c->expr_lbl = lv_label_create(expr_box);
    lv_obj_set_width(c->expr_lbl, LV_SIZE_CONTENT);
    lv_obj_set_style_min_width(c->expr_lbl, 208, 0);
    lv_label_set_text(c->expr_lbl, "输入或压笔扫算");
    lv_obj_set_style_text_font(c->expr_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(c->expr_lbl, UI_COLOR(UI_COL_DIM), 0);
    lv_obj_set_style_text_align(c->expr_lbl, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_align(c->expr_lbl, LV_ALIGN_RIGHT_MID, 0, 0);

    /* 2. Big crisp result label (tap to copy result to system clipboard) */
    c->res_lbl = lv_label_create(left);
    lv_obj_set_size(c->res_lbl, 220, 26);
    lv_label_set_long_mode(c->res_lbl, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_label_set_text(c->res_lbl, "0");
    lv_obj_set_style_text_font(c->res_lbl, &a7_font_cn_full_18, 0);
    lv_obj_set_style_text_color(c->res_lbl, UI_COLOR(UI_COL_TEXT), 0);
    lv_obj_set_style_text_align(c->res_lbl, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_add_flag(c->res_lbl, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(c->res_lbl, on_result_clicked, LV_EVENT_CLICKED, c);

    /* 3. Scrollable 3-item history list */
    c->hist_list = lv_obj_create(left);
    ui_style_clear_container(c->hist_list);
    lv_obj_set_size(c->hist_list, 220, 46);
    lv_obj_set_style_bg_color(c->hist_list, UI_COLOR(UI_COL_BG), 0);
    lv_obj_set_style_bg_opa(c->hist_list, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(c->hist_list, 8, 0);
    lv_obj_set_style_pad_all(c->hist_list, 3, 0);
    lv_obj_set_style_pad_row(c->hist_list, 2, 0);
    lv_obj_add_flag(c->hist_list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(c->hist_list, LV_DIR_VER);
    lv_obj_set_flex_flow(c->hist_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(c->hist_list, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    /* 4. Mode/Status bottom row */
    lv_obj_t *status_row = lv_obj_create(left);
    ui_style_clear_container(status_row);
    lv_obj_set_size(status_row, 220, 22);
    lv_obj_set_flex_flow(status_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(status_row, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(status_row, 5, 0);

    c->deg_btn = lv_button_create(status_row);
    lv_obj_set_size(c->deg_btn, 46, 22);
    ui_style_button(c->deg_btn, UI_COL_INDIGO, UI_COL_TEXT, 8);
    ui_anim_bind_press_feedback(c->deg_btn);
    lv_obj_add_event_cb(c->deg_btn, on_deg_toggle_clicked, LV_EVENT_CLICKED, c);
    c->deg_lbl = lv_label_create(c->deg_btn);
    lv_label_set_text(c->deg_lbl, "DEG");
    lv_obj_set_style_text_font(c->deg_lbl, UI_FONT_14, 0);
    lv_obj_center(c->deg_lbl);

    c->mode_btn = lv_button_create(status_row);
    lv_obj_set_size(c->mode_btn, 46, 22);
    ui_style_button(c->mode_btn, UI_COL_SURFACE_HI, UI_COL_TEXT, 8);
    ui_anim_bind_press_feedback(c->mode_btn);
    lv_obj_add_event_cb(c->mode_btn, on_mode_toggle_clicked, LV_EVENT_CLICKED, c);
    c->mode_lbl = lv_label_create(c->mode_btn);
    lv_label_set_text(c->mode_lbl, "函数");
    lv_obj_set_style_text_font(c->mode_lbl, UI_FONT_14, 0);
    lv_obj_center(c->mode_lbl);

    c->scan_status_lbl = lv_label_create(status_row);
    lv_obj_set_flex_grow(c->scan_status_lbl, 1);
    lv_label_set_long_mode(c->scan_status_lbl, LV_LABEL_LONG_DOT);
    lv_label_set_text(c->scan_status_lbl, "扫算就绪");
    lv_obj_set_style_text_font(c->scan_status_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(c->scan_status_lbl, UI_COLOR(UI_COL_GREEN), 0);
    lv_obj_set_style_text_align(c->scan_status_lbl, LV_TEXT_ALIGN_RIGHT, 0);

    /* ===== Right Panel (384x136): Compact 4-row Ergonomic Keypad ===== */
    lv_obj_t *right = lv_obj_create(root);
    ui_style_card(right, 14);
    lv_obj_remove_flag(right, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(right, 384, 136);
    lv_obj_set_style_pad_all(right, 0, 0);

    /* Basic keypad page (基础) */
    c->pad_basic = create_keypad_page(right);
    add_keypad_row(c->pad_basic, k_basic_r0, sizeof(k_basic_r0) / sizeof(k_basic_r0[0]));
    add_keypad_row(c->pad_basic, k_basic_r1, sizeof(k_basic_r1) / sizeof(k_basic_r1[0]));
    add_keypad_row(c->pad_basic, k_basic_r2, sizeof(k_basic_r2) / sizeof(k_basic_r2[0]));
    add_keypad_row(c->pad_basic, k_basic_r3, sizeof(k_basic_r3) / sizeof(k_basic_r3[0]));

    /* Scientific function keypad page (函数) */
    c->pad_func = create_keypad_page(right);
    add_keypad_row(c->pad_func, k_func_r0, sizeof(k_func_r0) / sizeof(k_func_r0[0]));
    add_keypad_row(c->pad_func, k_func_r1, sizeof(k_func_r1) / sizeof(k_func_r1[0]));
    add_keypad_row(c->pad_func, k_func_r2, sizeof(k_func_r2) / sizeof(k_func_r2[0]));
    add_keypad_row(c->pad_func, k_func_r3, sizeof(k_func_r3) / sizeof(k_func_r3[0]));

    set_keypad_mode(c, KEYPAD_BASIC);
    rebuild_history_list(c);
    refresh_display(c, false);
}

/* ---------------- Entry Point ---------------- */

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;

    memset(&g_calc, 0, sizeof(g_calc));
    g_calc.deg_mode = true;
    snprintf(g_calc.result_str, sizeof(g_calc.result_str), "0");
    pthread_mutex_init(&g_calc.mu, NULL);
    pthread_mutex_init(&g_calc.scan_mu, NULL);

    /* Initialize offline/configured OCR engine for Scan-to-Calc */
    (void)a7_ocr_config_ensure_template(A7OS_OCR_CONF_PATH);
    (void)a7_ocr_config_load(A7OS_OCR_CONF_PATH, &g_calc.ocr_cfg);
    g_calc.ocr_cfg.multi_line = false;
    g_calc.ocr_cfg.ten_line_mode = false;
    g_calc.ocr_cfg.math_mode = true;
    g_calc.ocr_cfg.format = A7_OCR_FORMAT_PLAIN;
    g_calc.ocr_cfg.save_stitched_img = false;

    g_calc.ocr = a7_ocr_init(&g_calc.ocr_cfg);
    g_calc.ocr_inited = (g_calc.ocr != NULL);

    a7_app_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.app_id = "a7-calc";
    cfg.title = "科学计算器";
    cfg.voice_raw_mode = false;
    cfg.idle_timeout_sec = 180;
    cfg.on_key = on_app_key;
    cfg.on_tick = on_app_tick;
    cfg.user_data = &g_calc;

    g_calc.app = a7_app_init(&cfg);
    if (!g_calc.app) {
        fprintf(stderr, "a7-calc: a7_app_init failed\n");
        if (g_calc.ocr) {
            a7_ocr_deinit(g_calc.ocr);
            fflush(NULL);
            _exit(1);
        }
        return 1;
    }

    build_ui(&g_calc);
    ensure_scanner_started(&g_calc);
    update_status_ui(&g_calc);

    int rc = a7_app_run(g_calc.app);

    stop_scanner(&g_calc);
    a7_app_deinit(g_calc.app);

    pthread_mutex_lock(&g_calc.mu);
    bool ocr_still_busy = g_calc.ocr_busy;
    pthread_mutex_unlock(&g_calc.mu);

    if (ocr_still_busy) {
        /* Detached OCR worker still active; avoid UAF / destroying locked mutex */
        fflush(NULL);
        _exit(rc);
    }

    if (g_calc.ocr) {
        a7_ocr_deinit(g_calc.ocr);
        g_calc.ocr = NULL;
    }

    pthread_mutex_destroy(&g_calc.scan_mu);
    pthread_mutex_destroy(&g_calc.mu);

    if (g_calc.ocr_inited) {
        /* Bypass uClibc __cxa_atexit / dlclose destructors of dlopen'd C++ NPU libs */
        fflush(NULL);
        _exit(rc);
    }
    return rc;
}
