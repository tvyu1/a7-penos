/*
 * A7-PenOS Flagship App: AI 扫题学习 (a7-study)
 *
 * Combines all core dictionary-pen capabilities on RV1106G (640x172 RGB565):
 *  - 100fps SC2356 scanner capture + official RV1106 NPU OCR + strip stitching
 *    (multi-line 10s window, ten-line mode, math LaTeX/Unicode, diagram align,
 *     immediate LED-on + queued pen-down start)
 *  - 0ms offline English-Chinese dictionary lookup (with morphological stemming)
 *  - Standard OpenAI-compatible SSE streaming AI tutor (Vision + multi-turn chat,
 *    reasoning_content toggle, instant cancellation, /v1/models connectivity test)
 *  - Native Slot-A Youdao WebSocket ASR voice follow-up (physical Voice key PTT)
 *  - Direct 1-tap export to Mistake Book (/userdisk/a7os/notes)
 *  - Scan history browser (/userdisk/a7os/scans/ JSON bundles)
 *
 * Zero <ctype.h> usage (uClibc-ng safe).
 */
#include "a7os/ai.h"
#include "a7os/app.h"
#include "a7os/asr.h"
#include "a7os/audio.h"
#include "a7os/clipboard.h"
#include "a7os/dict.h"
#include "a7os/notes.h"
#include "a7os/ocr.h"
#include "a7os/scan_session.h"
#include "a7os/scanner.h"
#include "ui/ui_theme.h"

#include <dirent.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define STUDY_THUMB_W      114
#define STUDY_THUMB_H      114
#define STUDY_MODAL_IMG_W  600
#define STUDY_MODAL_IMG_H  124
#define STUDY_MAX_SCAN_FRM 420u
#define STUDY_WAV_PATH     "/tmp/a7_study_voice.wav"
#define STUDY_MAX_REC_MS   15000u
#define STUDY_PTT_HOLD_MS  300u
#define STUDY_MAX_HIST     24u
#define STUDY_STREAM_CAP   16384u

typedef enum {
    TAB_SCAN = 0,
    TAB_AI   = 1,
    TAB_HIST = 2,
} study_tab_t;

typedef enum {
    AI_TASK_SOLVE     = 0,
    AI_TASK_TRANSLATE = 1,
    AI_TASK_SUMMARIZE = 2,
    AI_TASK_FOLLOWUP  = 3,
} ai_task_kind_t;

typedef struct {
    char filename[96];
    char json_path[256];
    char png_path[256];
    char preview[128];
} hist_item_t;

typedef struct {
    a7_app_t   *app;
    study_tab_t tab;

    /* Topbar tabs */
    lv_obj_t   *tab_btns[3];
    lv_obj_t   *pages[3];

    /* Scanner + OCR + Session */
    pthread_mutex_t    scan_mu;
    pthread_t          cap_thread;
    bool               cap_thread_active;
    volatile bool      cap_run;

    a7_scanner_t      *scanner;
    a7_ocr_t          *ocr;
    a7_ocr_config_t    ocr_cfg;
    a7_scan_session_t *scan_sess;
    a7_scan_options_t  scan_opt;

    bool               scan_recording;
    bool               pen_down;
    bool               pending_pen_start;
    bool               scan_led_manual;
    uint32_t           scan_frames;
    uint32_t           last_w;
    uint32_t           last_h;
    uint8_t           *last_y8;
    size_t             last_y8_cap;
    bool               preview_dirty;
    uint64_t           last_preview_ms;

    /* Thumbnail & fullscreen modal */
    uint16_t           thumb_buf[STUDY_THUMB_W * STUDY_THUMB_H];
    lv_image_dsc_t     thumb_dsc;
    uint16_t          *modal_buf;
    lv_image_dsc_t     modal_dsc;
    bool               showing_stitched;

    /* Last finalized scan / loaded history text */
    a7_study_payload_t last_payload;
    bool               has_payload;
    char               current_text[4096];
    char               current_bundle_path[256];
    char               current_png_path[256];
    bool               has_dict_hit;
    a7_dict_entry_t    dict_entry;
    char               dict_stem[64];

    /* Scan page widgets */
    lv_obj_t *scan_img;
    lv_obj_t *scan_hint;
    lv_obj_t *scan_pill;
    lv_obj_t *scan_pill_lbl;
    lv_obj_t *scan_res_lbl;
    lv_obj_t *btn_multi;
    lv_obj_t *lbl_multi;
    lv_obj_t *btn_tenline;
    lv_obj_t *lbl_tenline;
    lv_obj_t *btn_math;
    lv_obj_t *lbl_math;
    lv_obj_t *btn_fig;
    lv_obj_t *lbl_fig;
    lv_obj_t *btn_primary;
    lv_obj_t *lbl_primary;
    lv_obj_t *btn_led;
    lv_obj_t *lbl_led;
    lv_obj_t *btn_save_note;
    lv_obj_t *lbl_save_note;

    /* Fullscreen stitched image modal */
    lv_obj_t *img_modal;
    lv_obj_t *img_modal_pic;
    lv_obj_t *img_modal_info;

    /* AI client & page widgets */
    a7_ai_config_t  ai_cfg;
    a7_ai_chat_t   *ai_chat;
    bool            show_reasoning;
    lv_obj_t       *ai_meta_lbl;
    lv_obj_t       *ai_ans_lbl;
    lv_obj_t       *ai_ans_scroll;
    lv_obj_t       *ai_btn_act;
    lv_obj_t       *ai_btn_act_lbl;
    lv_obj_t       *ai_btn_voice;
    lv_obj_t       *ai_btn_voice_lbl;
    lv_obj_t       *ai_btn_think;
    lv_obj_t       *ai_btn_think_lbl;

    /* History & Diagnostics page widgets */
    lv_obj_t       *hist_list;
    lv_obj_t       *diag_lbl;
    lv_obj_t       *diag_btn_ping;
    lv_obj_t       *diag_btn_ping_lbl;
    hist_item_t     hist_items[STUDY_MAX_HIST];
    size_t          hist_count;

    /* Voice ASR state */
    a7_asr_config_t asr_cfg;
    a7_audio_rec_t *rec;
    bool            voice_recording;
    uint64_t        rec_start_ms;
    bool            voice_key_down;
    uint64_t        voice_key_down_ms;
    bool            voice_key_ptt_started;

    /* Async worker coordination */
    pthread_mutex_t mu;
    bool            ocr_busy;
    bool            stroke_done;
    bool            stroke_ok;
    a7_scan_stroke_t last_stroke_sum;
    bool            final_done;
    a7_study_payload_t pending_payload;
    bool            single_done;
    a7_ocr_result_t single_res;

    /* AI streaming worker state */
    bool            ai_busy;
    volatile bool   ai_cancel_req;
    bool            ai_dirty;
    bool            ai_done;
    bool            ai_ok;
    bool            ai_cancelled;
    uint32_t        ai_elapsed_ms;
    uint32_t        ai_first_ms;
    int             ai_total_tokens;
    char            ai_model_used[96];
    char            ai_err[256];
    char           *ai_stream_buf;
    size_t          ai_stream_len;
    char           *ai_reason_buf;
    size_t          ai_reason_len;
    uint64_t        last_ai_render_ms;
    char            last_ai_answer[2048];
    ai_task_kind_t  last_ai_kind;

    /* AI ping worker */
    bool               ping_busy;
    bool               ping_done;
    a7_ai_model_list_t ping_res;

    /* ASR worker */
    bool            asr_busy;
    bool            asr_done;
    a7_asr_result_t asr_res;
} study_ctx_t;

static study_ctx_t g_st;

static void copy_str(char *dst, size_t dst_sz, const char *src) {
    if (!dst || dst_sz == 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t n = strlen(src);
    if (n >= dst_sz) n = dst_sz - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void append_buf(char *dst, size_t cap, size_t *len, const char *src) {
    if (!dst || !len || !src || !src[0] || cap < 2) return;
    size_t slen = strlen(src);
    if (*len + 1 >= cap) return;
    size_t avail = cap - 1 - *len;
    if (slen > avail) slen = avail;
    memcpy(dst + *len, src, slen);
    *len += slen;
    dst[*len] = '\0';
}

/* Forward declarations */
static void switch_tab(study_ctx_t *s, study_tab_t tab);
static void start_ai_request(study_ctx_t *s, ai_task_kind_t kind, const char *custom_q);
static void refresh_history_list(study_ctx_t *s);
static void update_diag_label(study_ctx_t *s, const char *extra_status);

static const char *math_btn_text(const a7_scan_options_t *opt) {
    if (!opt->math_mode) return "数:关";
    switch (opt->format) {
    case A7_OCR_FORMAT_LATEX:    return "数:TeX";
    case A7_OCR_FORMAT_MARKDOWN: return "数:MD";
    case A7_OCR_FORMAT_PLAIN:
    default:                     return "数:纯";
    }
}

static void persist_scan_options(study_ctx_t *s) {
    s->ocr_cfg.multi_line = s->scan_opt.multi_line;
    s->ocr_cfg.ten_line_mode = s->scan_opt.ten_line_mode;
    s->ocr_cfg.multi_line_window_ms = (int)s->scan_opt.window_ms;
    s->ocr_cfg.math_mode = s->scan_opt.math_mode;
    s->ocr_cfg.format = s->scan_opt.format;
    s->ocr_cfg.save_stitched_img = s->scan_opt.save_images;
    if (s->scan_sess) a7_scan_session_set_options(s->scan_sess, &s->scan_opt);
    (void)a7_ocr_config_save(A7OS_OCR_CONF_PATH, &s->ocr_cfg);
}

static void update_status_badge(study_ctx_t *s) {
    pthread_mutex_lock(&s->mu);
    bool ai_b = s->ai_busy;
    bool asr_b = s->asr_busy;
    bool ocr_b = s->ocr_busy;
    pthread_mutex_unlock(&s->mu);

    if (ai_b) {
        a7_app_set_status(s->app, "AI生成中", UI_COL_INDIGO);
    } else if (s->voice_recording) {
        a7_app_set_status(s->app, "语音录音", UI_COL_RED);
    } else if (asr_b) {
        a7_app_set_status(s->app, "语音转写", UI_COL_BLUE);
    } else if (ocr_b) {
        a7_app_set_status(s->app, "识别中", UI_COL_BLUE);
    } else if (s->scan_recording) {
        a7_app_set_status(s->app, "扫题中", UI_COL_GREEN);
    } else if (s->scan_sess && a7_scan_session_is_pending(s->scan_sess)) {
        a7_app_set_status(s->app, "多行续扫", UI_COL_ORANGE);
    } else if (!a7_ai_config_is_ready(&s->ai_cfg)) {
        a7_app_set_status(s->app, "待配AI", UI_COL_ORANGE);
    } else if (s->ocr && a7_ocr_is_npu_ready(s->ocr)) {
        a7_app_set_status(s->app, "NPU+AI", UI_COL_GREEN);
    } else {
        a7_app_set_status(s->app, "AI就绪", UI_COL_BLUE);
    }
}

static void sync_scan_controls(study_ctx_t *s) {
    if (s->btn_multi && s->lbl_multi) {
        lv_obj_set_style_bg_color(s->btn_multi,
                                  UI_COLOR(s->scan_opt.multi_line ? UI_COL_BLUE : UI_COL_SURFACE_HI), 0);
        lv_label_set_text(s->lbl_multi, s->scan_opt.multi_line ? "多行:开" : "多行");
    }
    if (s->btn_tenline && s->lbl_tenline) {
        lv_obj_set_style_bg_color(s->btn_tenline,
                                  UI_COLOR(s->scan_opt.ten_line_mode ? UI_COL_GREEN : UI_COL_SURFACE_HI), 0);
        lv_label_set_text(s->lbl_tenline, s->scan_opt.ten_line_mode ? "十行:开" : "十行");
    }
    if (s->btn_math && s->lbl_math) {
        lv_obj_set_style_bg_color(s->btn_math,
                                  UI_COLOR(s->scan_opt.math_mode ? UI_COL_INDIGO : UI_COL_SURFACE_HI), 0);
        lv_label_set_text(s->lbl_math, math_btn_text(&s->scan_opt));
    }
    if (s->btn_fig && s->lbl_fig && s->scan_sess) {
        bool fig = (a7_scan_session_get_next_kind(s->scan_sess) == A7_STRIP_KIND_FIGURE);
        lv_obj_set_style_bg_color(s->btn_fig,
                                  UI_COLOR(fig ? UI_COL_ORANGE : UI_COL_SURFACE_HI), 0);
        lv_label_set_text(s->lbl_fig, fig ? "下:图" : "配图");
    }
    if (s->btn_primary && s->lbl_primary && s->scan_sess) {
        bool pending = a7_scan_session_is_pending(s->scan_sess);
        lv_obj_set_style_bg_color(s->btn_primary,
                                  UI_COLOR(pending ? UI_COL_GREEN : UI_COL_BLUE), 0);
        lv_label_set_text(s->lbl_primary, pending ? "完成" : "单帧");
    }
    if (s->btn_led && s->lbl_led) {
        bool on = a7_scanner_get_led() > 0;
        lv_obj_set_style_bg_color(s->btn_led,
                                  UI_COLOR(on ? 0xD48806u : UI_COL_SURFACE_HI), 0);
        lv_label_set_text(s->lbl_led, on ? "灯:开" : "灯");
    }
    if (s->lbl_save_note) {
        lv_label_set_text(s->lbl_save_note, s->has_dict_hit ? "存生词" : "存错题");
    }
}

static void set_scan_pill(study_ctx_t *s, const char *txt, uint32_t bg) {
    if (!s->scan_pill || !s->scan_pill_lbl) return;
    lv_obj_set_style_bg_color(s->scan_pill, UI_COLOR(bg), 0);
    lv_label_set_text(s->scan_pill_lbl, txt);
}

static void sync_ai_buttons(study_ctx_t *s) {
    pthread_mutex_lock(&s->mu);
    bool ai_b = s->ai_busy;
    bool asr_b = s->asr_busy;
    pthread_mutex_unlock(&s->mu);

    if (s->ai_btn_act && s->ai_btn_act_lbl) {
        if (ai_b) {
            lv_obj_set_style_bg_color(s->ai_btn_act, UI_COLOR(UI_COL_RED), 0);
            lv_label_set_text(s->ai_btn_act_lbl, "中止生成");
        } else {
            lv_obj_set_style_bg_color(s->ai_btn_act, UI_COLOR(UI_COL_INDIGO), 0);
            lv_label_set_text(s->ai_btn_act_lbl, "重新讲题");
        }
    }
    if (s->ai_btn_voice && s->ai_btn_voice_lbl) {
        if (s->voice_recording) {
            lv_obj_set_style_bg_color(s->ai_btn_voice, UI_COLOR(UI_COL_RED), 0);
            lv_label_set_text(s->ai_btn_voice_lbl, "停止说话");
        } else if (asr_b) {
            lv_obj_set_style_bg_color(s->ai_btn_voice, UI_COLOR(UI_COL_BLUE), 0);
            lv_label_set_text(s->ai_btn_voice_lbl, "转写中...");
        } else {
            lv_obj_set_style_bg_color(s->ai_btn_voice, UI_COLOR(UI_COL_GREEN), 0);
            lv_label_set_text(s->ai_btn_voice_lbl, "语音追问");
        }
    }
    if (s->ai_btn_think && s->ai_btn_think_lbl) {
        lv_obj_set_style_bg_color(s->ai_btn_think,
                                  UI_COLOR(s->show_reasoning ? UI_COL_BLUE : UI_COL_SURFACE_HI), 0);
        lv_label_set_text(s->ai_btn_think_lbl, s->show_reasoning ? "思考:开" : "思考:关");
    }
}

/* Display scanned text + instant 0ms offline dictionary lookup when single English word */
static void apply_scanned_text(study_ctx_t *s, const char *text) {
    copy_str(s->current_text, sizeof(s->current_text), text ? text : "");
    s->has_dict_hit = false;
    s->dict_stem[0] = '\0';

    char word_buf[64];
    if (a7_dict_is_single_english_word(s->current_text, word_buf, sizeof(word_buf)) &&
        a7_dict_lookup(word_buf, &s->dict_entry, s->dict_stem, sizeof(s->dict_stem))) {
        s->has_dict_hit = true;
        char card[1024];
        if (s->dict_stem[0]) {
            snprintf(card, sizeof(card),
                     "%s -> %s  %s  [%s]\n%s\n例: %s",
                     word_buf, s->dict_entry.word,
                     s->dict_entry.phonetic, s->dict_entry.pos,
                     s->dict_entry.meaning,
                     s->dict_entry.example[0] ? s->dict_entry.example : "(离线词库命中)");
        } else {
            snprintf(card, sizeof(card),
                     "%s  %s  [%s]\n%s\n例: %s",
                     s->dict_entry.word, s->dict_entry.phonetic,
                     s->dict_entry.pos, s->dict_entry.meaning,
                     s->dict_entry.example[0] ? s->dict_entry.example : "(离线词库命中)");
        }
        lv_obj_set_style_text_font(s->scan_res_lbl, &a7_font_cn_full_18, 0);
        lv_label_set_text(s->scan_res_lbl, card);
    } else if (s->current_text[0]) {
        lv_obj_set_style_text_font(s->scan_res_lbl, &a7_font_cn_full_18, 0);
        lv_label_set_text(s->scan_res_lbl, s->current_text);
    } else {
        lv_obj_set_style_text_font(s->scan_res_lbl, UI_FONT_14, 0);
        lv_label_set_text(s->scan_res_lbl,
                          "压笔扫描题目、段落或英文单词\n"
                          "• 单词秒出离线释义  • 多行/十行/数学自动拼图\n"
                          "• 点下方按钮调用 AI 流式讲题 / 翻译 / 存错题");
    }
    sync_scan_controls(s);
}

/* ---------------- 100fps Scanner Capture Thread ---------------- */

static void *scanner_capture_thread(void *arg) {
    study_ctx_t *s = (study_ctx_t *)arg;
    while (s->cap_run) {
        a7_scanner_frame_t f;
        memset(&f, 0, sizeof(f));
        if (!a7_scanner_grab(s->scanner, &f, 30)) continue;

        pthread_mutex_lock(&s->scan_mu);
        pthread_mutex_lock(&s->mu);
        bool ocr_b = s->ocr_busy;
        pthread_mutex_unlock(&s->mu);
        bool is_rec = s->scan_recording && !ocr_b;
        if (is_rec && s->scan_frames < STUDY_MAX_SCAN_FRM && s->scan_sess) {
            (void)a7_scan_session_push_y8(s->scan_sess, f.data, f.stride);
            s->scan_frames++;
        }

        uint64_t now = a7_app_now_ms();
        uint64_t pv_gap = is_rec ? 90u : 70u;
        if (now >= s->last_preview_ms + pv_gap) {
            size_t need = (size_t)f.width * (size_t)f.height;
            if (s->last_y8_cap < need) {
                uint8_t *nb = (uint8_t *)realloc(s->last_y8, need);
                if (nb) {
                    s->last_y8 = nb;
                    s->last_y8_cap = need;
                }
            }
            if (s->last_y8 && s->last_y8_cap >= need) {
                if (f.stride == f.width) {
                    memcpy(s->last_y8, f.data, need);
                } else {
                    for (uint32_t y = 0; y < f.height; y++) {
                        memcpy(s->last_y8 + (size_t)y * f.width,
                               f.data + (size_t)y * f.stride, f.width);
                    }
                }
                s->last_w = f.width;
                s->last_h = f.height;
                s->preview_dirty = true;
                s->last_preview_ms = now;
            }
        }
        pthread_mutex_unlock(&s->scan_mu);

        a7_scanner_release(s->scanner, &f);
        if (!is_rec) usleep(45000);
    }
    return NULL;
}

static void ensure_scanner_started(study_ctx_t *s) {
    if (s->scanner) return;
    s->scanner = a7_scanner_open(NULL);
    if (s->scanner && !a7_scanner_start(s->scanner)) {
        a7_scanner_close(s->scanner);
        s->scanner = NULL;
    }
    if (s->scanner) {
        s->cap_run = true;
        if (pthread_create(&s->cap_thread, NULL, scanner_capture_thread, s) == 0) {
            s->cap_thread_active = true;
        } else {
            s->cap_run = false;
        }
    } else if (s->scan_hint) {
        lv_label_set_text(s->scan_hint, "扫描头\n离线");
        lv_obj_remove_flag(s->scan_hint, LV_OBJ_FLAG_HIDDEN);
    }
}

static void stop_scanner(study_ctx_t *s) {
    if (s->cap_thread_active) {
        s->cap_run = false;
        pthread_join(s->cap_thread, NULL);
        s->cap_thread_active = false;
    }
    if (s->scanner) {
        a7_scanner_close(s->scanner);
        s->scanner = NULL;
    }
}

/* ---------------- OCR & Scan Session Workers ---------------- */

static void *stroke_end_worker(void *arg) {
    study_ctx_t *s = (study_ctx_t *)arg;
    a7_scan_stroke_t sum;
    memset(&sum, 0, sizeof(sum));
    bool ok = a7_scan_session_end_stroke(s->scan_sess, a7_app_now_ms(), &sum);

    pthread_mutex_lock(&s->mu);
    s->last_stroke_sum = sum;
    s->stroke_ok = ok;
    s->stroke_done = true;
    s->ocr_busy = false;
    pthread_mutex_unlock(&s->mu);
    return NULL;
}

static void *finalize_worker(void *arg) {
    study_ctx_t *s = (study_ctx_t *)arg;
    a7_study_payload_t *pl = (a7_study_payload_t *)calloc(1, sizeof(*pl));
    if (!pl) {
        pthread_mutex_lock(&s->mu);
        a7_study_payload_free(&s->pending_payload);
        memset(&s->pending_payload, 0, sizeof(s->pending_payload));
        snprintf(s->pending_payload.error, sizeof(s->pending_payload.error), "out of memory");
        s->final_done = true;
        s->ocr_busy = false;
        pthread_mutex_unlock(&s->mu);
        return NULL;
    }
    (void)a7_scan_session_finalize(s->scan_sess, pl);

    pthread_mutex_lock(&s->mu);
    a7_study_payload_free(&s->pending_payload);
    s->pending_payload = *pl;
    s->final_done = true;
    s->ocr_busy = false;
    pthread_mutex_unlock(&s->mu);
    free(pl);
    return NULL;
}

typedef struct {
    study_ctx_t *s;
    uint8_t     *y8;
    uint32_t     w;
    uint32_t     h;
} single_ocr_job_t;

static void *single_ocr_worker(void *arg) {
    single_ocr_job_t *job = (single_ocr_job_t *)arg;
    study_ctx_t *s = job->s;
    a7_ocr_result_t *res = (a7_ocr_result_t *)calloc(1, sizeof(*res));
    if (res) {
        (void)a7_ocr_recognize_y8(s->ocr, job->y8, job->w, job->h, job->w, res);
    }
    free(job->y8);
    free(job);

    pthread_mutex_lock(&s->mu);
    if (res) {
        s->single_res = *res;
    } else {
        memset(&s->single_res, 0, sizeof(s->single_res));
        snprintf(s->single_res.error, sizeof(s->single_res.error), "out of memory");
    }
    s->single_done = true;
    s->ocr_busy = false;
    pthread_mutex_unlock(&s->mu);
    free(res);
    return NULL;
}

static void launch_finalize(study_ctx_t *s) {
    pthread_mutex_lock(&s->mu);
    if (s->ocr_busy || !s->scan_sess || a7_scan_session_stroke_count(s->scan_sess) == 0) {
        pthread_mutex_unlock(&s->mu);
        return;
    }
    s->ocr_busy = true;
    pthread_mutex_unlock(&s->mu);

    set_scan_pill(s, "拼图合成...", UI_COL_INDIGO);
    update_status_badge(s);
    pthread_t th;
    if (pthread_create(&th, NULL, finalize_worker, s) == 0) {
        pthread_detach(th);
    } else {
        pthread_mutex_lock(&s->mu);
        s->ocr_busy = false;
        pthread_mutex_unlock(&s->mu);
    }
}

static void start_pen_scan(study_ctx_t *s) {
    s->pen_down = true;
    if (s->tab != TAB_SCAN) switch_tab(s, TAB_SCAN);
    ensure_scanner_started(s);
    if (!s->scanner) {
        a7_app_toast(s->app, "扫描头未就绪", 1400);
        return;
    }

    /* Turn LED ON immediately with 0ms delay so continuous sweeps never miss lighting */
    a7_scanner_set_led(255);
    sync_scan_controls(s);

    pthread_mutex_lock(&s->mu);
    bool busy = s->ocr_busy;
    pthread_mutex_unlock(&s->mu);
    if (busy) {
        s->pending_pen_start = true;
        set_scan_pill(s, "排队续扫...", UI_COL_ORANGE);
        return;
    }
    if (s->scan_recording) return;

    s->pending_pen_start = false;
    uint32_t w = s->last_w ? s->last_w : 400u;
    uint32_t h = s->last_h ? s->last_h : 240u;

    pthread_mutex_lock(&s->scan_mu);
    s->scan_frames = 0;
    s->showing_stitched = false;
    if (s->scan_sess && a7_scan_session_begin_stroke(s->scan_sess, w, h)) {
        s->scan_recording = true;
    }
    pthread_mutex_unlock(&s->scan_mu);

    if (s->scan_recording) {
        set_scan_pill(s, "正在扫题...", UI_COL_GREEN);
        update_status_badge(s);
    }
}

static void stop_pen_scan(study_ctx_t *s) {
    s->pen_down = false;
    s->pending_pen_start = false;
    if (!s->scan_led_manual) {
        a7_scanner_set_led(0);
        sync_scan_controls(s);
    }

    pthread_mutex_lock(&s->scan_mu);
    bool was_rec = s->scan_recording;
    uint32_t frms = s->scan_frames;
    s->scan_recording = false;
    pthread_mutex_unlock(&s->scan_mu);

    if (!was_rec) return;
    if (frms < 3u) {
        set_scan_pill(s, "扫幅过短", UI_COL_ORANGE);
        update_status_badge(s);
        return;
    }

    pthread_mutex_lock(&s->mu);
    s->ocr_busy = true;
    pthread_mutex_unlock(&s->mu);

    set_scan_pill(s, "NPU识别中", UI_COL_BLUE);
    update_status_badge(s);
    pthread_t th;
    if (pthread_create(&th, NULL, stroke_end_worker, s) == 0) {
        pthread_detach(th);
    } else {
        pthread_mutex_lock(&s->mu);
        s->ocr_busy = false;
        pthread_mutex_unlock(&s->mu);
    }
}

/* ---------------- OpenAI SSE Streaming Worker ---------------- */

typedef struct {
    study_ctx_t   *s;
    ai_task_kind_t kind;
    char           prompt[4096];
    char           bundle_path[256];
    char           image_path[256];
    bool           use_bundle;
} ai_job_t;

static bool on_ai_sse_delta(const a7_ai_delta_t *delta, void *ud) {
    study_ctx_t *s = (study_ctx_t *)ud;
    if (s->ai_cancel_req) return false;

    pthread_mutex_lock(&s->mu);
    if (delta->reasoning_content && delta->reasoning_content[0]) {
        append_buf(s->ai_reason_buf, STUDY_STREAM_CAP, &s->ai_reason_len,
                   delta->reasoning_content);
        s->ai_dirty = true;
    }
    if (delta->content && delta->content[0]) {
        append_buf(s->ai_stream_buf, STUDY_STREAM_CAP, &s->ai_stream_len,
                   delta->content);
        s->ai_dirty = true;
    }
    pthread_mutex_unlock(&s->mu);
    return !s->ai_cancel_req;
}

static void *ai_stream_worker(void *arg) {
    ai_job_t *job = (ai_job_t *)arg;
    study_ctx_t *s = job->s;

    a7_ai_result_t *res = (a7_ai_result_t *)calloc(1, sizeof(*res));
    bool ok = false;

    if (res) {
        if (job->kind == AI_TASK_FOLLOWUP && s->ai_chat) {
            ok = a7_ai_chat_send(s->ai_chat, job->prompt, NULL, on_ai_sse_delta, s, res);
        } else {
            if (s->ai_chat) a7_ai_chat_clear(s->ai_chat);
            if (job->use_bundle && job->bundle_path[0]) {
                ok = a7_ai_ask_study_bundle(&s->ai_cfg, job->bundle_path,
                                            job->prompt[0] ? job->prompt : NULL,
                                            true, on_ai_sse_delta, s, res);
                /* Seed follow-up session with context */
                if (ok && s->ai_chat && res->content) {
                    char sys_ctx[512];
                    snprintf(sys_ctx, sizeof(sys_ctx),
                             "你是严谨耐心的学科辅导老师，请针对刚才讲解的题目继续简明回答学生追问。原题：%.240s",
                             s->current_text);
                    a7_ai_chat_set_system(s->ai_chat, sys_ctx);
                }
            } else if (s->ai_chat) {
                const char *img = (job->kind == AI_TASK_SOLVE && job->image_path[0])
                                      ? job->image_path : NULL;
                ok = a7_ai_chat_send(s->ai_chat, job->prompt, img, on_ai_sse_delta, s, res);
            } else {
                ok = a7_ai_ask(&s->ai_cfg, s->ai_cfg.system_prompt, job->prompt,
                               job->image_path[0] ? job->image_path : NULL,
                               on_ai_sse_delta, s, res);
            }
        }
    }

    pthread_mutex_lock(&s->mu);
    if (res) {
        if (res->content && res->content[0] && s->ai_stream_len == 0) {
            append_buf(s->ai_stream_buf, STUDY_STREAM_CAP, &s->ai_stream_len, res->content);
        }
        if (res->reasoning_content && res->reasoning_content[0] && s->ai_reason_len == 0) {
            append_buf(s->ai_reason_buf, STUDY_STREAM_CAP, &s->ai_reason_len, res->reasoning_content);
        }
        if (s->ai_stream_len > 0) {
            copy_str(s->last_ai_answer, sizeof(s->last_ai_answer), s->ai_stream_buf);
        }
        s->ai_ok = ok;
        s->ai_cancelled = res->cancelled || s->ai_cancel_req;
        s->ai_elapsed_ms = res->elapsed_ms;
        s->ai_first_ms = res->first_token_ms;
        s->ai_total_tokens = res->total_tokens;
        copy_str(s->ai_model_used, sizeof(s->ai_model_used),
                 res->model_used[0] ? res->model_used : s->ai_cfg.model);
        copy_str(s->ai_err, sizeof(s->ai_err), res->error);
    } else {
        s->ai_ok = false;
        s->ai_cancelled = s->ai_cancel_req;
        copy_str(s->ai_err, sizeof(s->ai_err), "内存不足");
    }
    s->ai_done = true;
    s->ai_dirty = true;
    s->ai_busy = false;
    pthread_mutex_unlock(&s->mu);

    if (res) {
        a7_ai_result_free(res);
        free(res);
    }
    free(job);
    return NULL;
}

static void start_ai_request(study_ctx_t *s, ai_task_kind_t kind, const char *custom_q) {
    /* Reload ai.conf in case user updated it via Settings or ADB */
    (void)a7_ai_config_load(A7OS_AI_CONF_PATH, &s->ai_cfg);
    if (!a7_ai_config_is_ready(&s->ai_cfg)) {
        switch_tab(s, TAB_HIST);
        a7_app_toast(s->app, "请先配置 /userdata/a7os/ai.conf", 2200);
        update_diag_label(s, "未配置 API Key 或局域网地址");
        return;
    }

    pthread_mutex_lock(&s->mu);
    if (s->ai_busy) {
        pthread_mutex_unlock(&s->mu);
        a7_app_toast(s->app, "AI 正在生成中，可点中止", 1400);
        return;
    }
    s->ai_busy = true;
    s->ai_cancel_req = false;
    s->ai_done = false;
    s->ai_dirty = false;
    s->ai_stream_len = 0;
    s->ai_reason_len = 0;
    if (s->ai_stream_buf) s->ai_stream_buf[0] = '\0';
    if (s->ai_reason_buf) s->ai_reason_buf[0] = '\0';
    s->ai_err[0] = '\0';
    s->last_ai_kind = kind;
    pthread_mutex_unlock(&s->mu);

    ai_job_t *job = (ai_job_t *)calloc(1, sizeof(*job));
    if (!job) {
        pthread_mutex_lock(&s->mu);
        s->ai_busy = false;
        pthread_mutex_unlock(&s->mu);
        return;
    }
    job->s = s;
    job->kind = kind;
    copy_str(job->bundle_path, sizeof(job->bundle_path), s->current_bundle_path);
    copy_str(job->image_path, sizeof(job->image_path), s->current_png_path);

    if (kind == AI_TASK_FOLLOWUP && custom_q && custom_q[0]) {
        copy_str(job->prompt, sizeof(job->prompt), custom_q);
    } else if (kind == AI_TASK_TRANSLATE) {
        snprintf(job->prompt, sizeof(job->prompt),
                 "请将以下内容精准流畅地翻译（英文译中文、中文译地道英文），并列出 2-3 个关键词汇解析：\n\n%.3800s",
                 s->current_text);
    } else if (kind == AI_TASK_SUMMARIZE) {
        snprintf(job->prompt, sizeof(job->prompt),
                 "请用清晰简洁的 3 条要点总结以下内容，并提炼核心知识点：\n\n%.3800s",
                 s->current_text);
    } else {
        /* AI_TASK_SOLVE */
        if (job->bundle_path[0] && access(job->bundle_path, R_OK) == 0) {
            job->use_bundle = true;
            copy_str(job->prompt, sizeof(job->prompt),
                     "请结合扫描文字与配图，先给出解题思路，再分步推导并给出最终答案，最后补充易错提醒。");
        } else {
            snprintf(job->prompt, sizeof(job->prompt),
                     "请详细讲解并解答以下学习内容（若是单词请给词根词缀、辨析与例句；若是题目请分步求解并标出易错点）：\n\n%.3800s",
                     s->current_text[0] ? s->current_text : "请介绍高效学习的 3 个方法。");
        }
    }

    switch_tab(s, TAB_AI);
    char meta[160];
    snprintf(meta, sizeof(meta), "模型: %s · 正在流式连接...", s->ai_cfg.model);
    lv_label_set_text(s->ai_meta_lbl, meta);
    lv_label_set_text(s->ai_ans_lbl, "思考中，等待首字返回...");
    sync_ai_buttons(s);
    update_status_badge(s);

    pthread_t th;
    if (pthread_create(&th, NULL, ai_stream_worker, job) == 0) {
        pthread_detach(th);
    } else {
        free(job);
        pthread_mutex_lock(&s->mu);
        s->ai_busy = false;
        pthread_mutex_unlock(&s->mu);
        sync_ai_buttons(s);
    }
}

static void *ai_ping_worker(void *arg) {
    study_ctx_t *s = (study_ctx_t *)arg;
    a7_ai_config_t *cfg = (a7_ai_config_t *)calloc(1, sizeof(*cfg));
    a7_ai_model_list_t *list = (a7_ai_model_list_t *)calloc(1, sizeof(*list));
    if (cfg && list) {
        a7_ai_config_load(A7OS_AI_CONF_PATH, cfg);
        (void)a7_ai_list_models(cfg, list);
    }

    pthread_mutex_lock(&s->mu);
    if (list) {
        s->ping_res = *list;
    } else {
        memset(&s->ping_res, 0, sizeof(s->ping_res));
        snprintf(s->ping_res.error, sizeof(s->ping_res.error), "oom");
    }
    s->ping_done = true;
    s->ping_busy = false;
    pthread_mutex_unlock(&s->mu);
    free(list);
    free(cfg);
    return NULL;
}

/* ---------------- Voice Follow-Up (ALSA + Native Youdao WS ASR) ---------------- */

static void *asr_worker(void *arg) {
    study_ctx_t *s = (study_ctx_t *)arg;
    a7_asr_result_t res;
    memset(&res, 0, sizeof(res));
    (void)a7_asr_recognize_wav(&s->asr_cfg, STUDY_WAV_PATH, &res);

    pthread_mutex_lock(&s->mu);
    s->asr_res = res;
    s->asr_done = true;
    s->asr_busy = false;
    pthread_mutex_unlock(&s->mu);
    return NULL;
}

static void start_voice_followup(study_ctx_t *s) {
    pthread_mutex_lock(&s->mu);
    bool busy = s->asr_busy || s->ai_busy;
    pthread_mutex_unlock(&s->mu);
    if (busy || s->voice_recording) return;

    s->rec = a7_audio_rec_start(STUDY_WAV_PATH, 16000);
    if (!s->rec) {
        a7_app_toast(s->app, "麦克风打开失败", 1500);
        return;
    }
    s->voice_recording = true;
    s->rec_start_ms = a7_app_now_ms();
    switch_tab(s, TAB_AI);
    sync_ai_buttons(s);
    update_status_badge(s);
    a7_app_toast(s->app, "请说出你的追问...", 1200);
}

static void stop_voice_followup(study_ctx_t *s) {
    if (!s->voice_recording) return;
    s->voice_recording = false;
    uint32_t dur_ms = 0;
    if (s->rec) {
        (void)a7_audio_rec_stop(s->rec, &dur_ms);
        s->rec = NULL;
    }
    sync_ai_buttons(s);
    if (dur_ms < 280u) {
        a7_app_toast(s->app, "语音太短，请重试", 1200);
        update_status_badge(s);
        return;
    }

    pthread_mutex_lock(&s->mu);
    s->asr_busy = true;
    pthread_mutex_unlock(&s->mu);
    sync_ai_buttons(s);
    update_status_badge(s);

    pthread_t th;
    if (pthread_create(&th, NULL, asr_worker, s) == 0) {
        pthread_detach(th);
    } else {
        pthread_mutex_lock(&s->mu);
        s->asr_busy = false;
        pthread_mutex_unlock(&s->mu);
        sync_ai_buttons(s);
    }
}

/* ---------------- Save to Mistake Book ---------------- */

static void save_current_to_notes(study_ctx_t *s) {
    if (!s->current_text[0] && !s->last_ai_answer[0]) {
        a7_app_toast(s->app, "暂无可保存的学习内容", 1400);
        return;
    }

    a7_note_t saved;
    memset(&saved, 0, sizeof(saved));
    bool ok = false;

    if (s->has_dict_hit) {
        copy_str(saved.tag, sizeof(saved.tag), "生词");
        copy_str(saved.title, sizeof(saved.title), s->dict_entry.word);
        snprintf(saved.front, sizeof(saved.front), "%.63s  %.47s",
                 s->dict_entry.word, s->dict_entry.phonetic);
        if (s->last_ai_answer[0]) {
            snprintf(saved.back, sizeof(saved.back), "[%.15s] %.160s\n\n%.1800s",
                     s->dict_entry.pos, s->dict_entry.meaning, s->last_ai_answer);
        } else {
            snprintf(saved.back, sizeof(saved.back), "[%.15s] %.160s\n例: %.160s",
                     s->dict_entry.pos, s->dict_entry.meaning, s->dict_entry.example);
        }
        copy_str(saved.image_path, sizeof(saved.image_path), s->current_png_path);
        ok = a7_notes_save(A7OS_NOTES_DIR, &saved);
    } else if (s->current_bundle_path[0] && access(s->current_bundle_path, R_OK) == 0) {
        ok = a7_notes_import_study_bundle(A7OS_NOTES_DIR,
                                          s->current_bundle_path,
                                          "错题",
                                          s->last_ai_answer[0] ? s->last_ai_answer : NULL,
                                          &saved);
    } else {
        copy_str(saved.tag, sizeof(saved.tag), "错题");
        copy_str(saved.front, sizeof(saved.front), s->current_text);
        copy_str(saved.back, sizeof(saved.back), s->last_ai_answer);
        copy_str(saved.image_path, sizeof(saved.image_path), s->current_png_path);
        ok = a7_notes_save(A7OS_NOTES_DIR, &saved);
    }

    if (ok) {
        a7_app_toast(s->app, s->has_dict_hit ? "已存入生词本" : "已存入错题本", 1500);
    } else {
        a7_app_toast(s->app, "保存失败，请检查存储空间", 1800);
    }
}

/* ---------------- History Scan Loader ---------------- */

static bool extract_json_str_simple(const char *json, const char *key,
                                    char *out, size_t out_sz) {
    if (!json || !key || !out || out_sz < 2) return false;
    char pat[80];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (!p) return false;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == ':') p++;
    if (*p != '"') return false;
    p++;
    size_t w = 0;
    while (*p && *p != '"' && w + 1 < out_sz) {
        if (*p == '\\' && p[1]) {
            p++;
            if (*p == 'n') out[w++] = '\n';
            else if (*p == 't') out[w++] = ' ';
            else out[w++] = *p;
        } else {
            out[w++] = *p;
        }
        p++;
    }
    out[w] = '\0';
    return w > 0;
}

static int cmp_hist_desc(const void *a, const void *b) {
    const hist_item_t *ha = (const hist_item_t *)a;
    const hist_item_t *hb = (const hist_item_t *)b;
    return strcmp(hb->filename, ha->filename);
}

static void on_hist_row_click(lv_event_t *e) {
    study_ctx_t *s = &g_st;
    size_t idx = (size_t)(uintptr_t)lv_event_get_user_data(e);
    if (idx >= s->hist_count) return;

    FILE *fp = fopen(s->hist_items[idx].json_path, "r");
    if (!fp) {
        a7_app_toast(s->app, "历史文件读取失败", 1400);
        return;
    }
    char *buf = (char *)calloc(1, 16384);
    if (!buf) {
        fclose(fp);
        return;
    }
    size_t n = fread(buf, 1, 16383, fp);
    fclose(fp);
    buf[n] = '\0';

    char *text = (char *)calloc(1, 4096);
    if (!text) {
        free(buf);
        return;
    }
    if (!extract_json_str_simple(buf, "formatted_text", text, 4096)) {
        (void)extract_json_str_simple(buf, "plain_text", text, 4096);
    }
    char png[256];
    png[0] = '\0';
    (void)extract_json_str_simple(buf, "png_path", png, sizeof(png));
    free(buf);

    copy_str(s->current_bundle_path, sizeof(s->current_bundle_path), s->hist_items[idx].json_path);
    copy_str(s->current_png_path, sizeof(s->current_png_path),
             png[0] ? png : s->hist_items[idx].png_path);
    apply_scanned_text(s, text[0] ? text : s->hist_items[idx].preview);
    free(text);
    set_scan_pill(s, "已载入历史", UI_COL_BLUE);
    switch_tab(s, TAB_SCAN);
    a7_app_toast(s->app, "已载入历史扫题，可点 AI 讲题", 1500);
}

static void refresh_history_list(study_ctx_t *s) {
    if (!s->hist_list) return;
    lv_obj_clean(s->hist_list);
    s->hist_count = 0;

    DIR *dp = opendir(A7_SCAN_DEFAULT_SAVE_DIR);
    if (dp) {
        struct dirent *ent;
        while ((ent = readdir(dp)) != NULL && s->hist_count < STUDY_MAX_HIST) {
            size_t nl = strlen(ent->d_name);
            if (nl < 6 || strcmp(ent->d_name + nl - 5, ".json") != 0) continue;

            hist_item_t *it = &s->hist_items[s->hist_count];
            memset(it, 0, sizeof(*it));
            copy_str(it->filename, sizeof(it->filename), ent->d_name);
            snprintf(it->json_path, sizeof(it->json_path), "%s/%s",
                     A7_SCAN_DEFAULT_SAVE_DIR, ent->d_name);

            /* Derive sibling .png path */
            char stem[96];
            copy_str(stem, sizeof(stem), ent->d_name);
            if (nl >= 5 && nl - 5 < sizeof(stem)) stem[nl - 5] = '\0';
            snprintf(it->png_path, sizeof(it->png_path), "%s/%s.png",
                     A7_SCAN_DEFAULT_SAVE_DIR, stem);

            /* Read short preview */
            FILE *fp = fopen(it->json_path, "r");
            if (fp) {
                char head[2048];
                size_t rn = fread(head, 1, sizeof(head) - 1, fp);
                fclose(fp);
                head[rn] = '\0';
                if (!extract_json_str_simple(head, "formatted_text", it->preview, sizeof(it->preview))) {
                    (void)extract_json_str_simple(head, "plain_text", it->preview, sizeof(it->preview));
                }
            }
            for (size_t i = 0; it->preview[i]; i++) {
                if (it->preview[i] == '\n' || it->preview[i] == '\r') it->preview[i] = ' ';
            }
            if (!it->preview[0]) copy_str(it->preview, sizeof(it->preview), stem);
            s->hist_count++;
        }
        closedir(dp);
    }

    if (s->hist_count > 1) {
        qsort(s->hist_items, s->hist_count, sizeof(hist_item_t), cmp_hist_desc);
    }

    if (s->hist_count == 0) {
        lv_obj_t *empty = lv_label_create(s->hist_list);
        lv_obj_set_style_text_font(empty, UI_FONT_14, 0);
        lv_obj_set_style_text_color(empty, UI_COLOR(UI_COL_MUTED), 0);
        lv_label_set_text(empty, "暂无扫描历史记录\n压笔完成扫描后会自动保存在\n/userdisk/a7os/scans/");
        lv_obj_set_pos(empty, 8, 12);
        return;
    }

    for (size_t i = 0; i < s->hist_count; i++) {
        lv_obj_t *row = lv_button_create(s->hist_list);
        lv_obj_set_size(row, 356, 32);
        ui_style_button(row, UI_COL_SURFACE_ROW, UI_COL_TEXT, 8);
        lv_obj_set_style_pad_left(row, 10, 0);
        lv_obj_set_style_pad_right(row, 8, 0);
        lv_obj_add_event_cb(row, on_hist_row_click, LV_EVENT_CLICKED, (void *)(uintptr_t)i);

        lv_obj_t *lbl = lv_label_create(row);
        lv_obj_set_width(lbl, 336);
        lv_label_set_long_mode(lbl, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_font(lbl, UI_FONT_14, 0);
        lv_obj_set_style_text_color(lbl, UI_COLOR(UI_COL_TEXT), 0);
        lv_obj_align(lbl, LV_ALIGN_LEFT_MID, 0, 0);
        lv_label_set_text(lbl, s->hist_items[i].preview);
    }
}

static void update_diag_label(study_ctx_t *s, const char *extra_status) {
    if (!s->diag_lbl) return;
    char masked[64];
    a7_ai_config_mask_key(s->ai_cfg.api_key, masked, sizeof(masked));
    char text[512];
    snprintf(text, sizeof(text),
             "AI 配置 (/userdata/a7os/ai.conf)\n"
             "模型: %s\n"
             "密钥: %s\n"
             "接口: %.32s\n"
             "词典: 内置 %u 词 (0ms离线)%s%s",
             s->ai_cfg.model[0] ? s->ai_cfg.model : "(未设)",
             masked,
             s->ai_cfg.base_url[0] ? s->ai_cfg.base_url : "(未设)",
             (unsigned)a7_dict_builtin_count(),
             (extra_status && extra_status[0]) ? "\n状态: " : "",
             (extra_status && extra_status[0]) ? extra_status : "");
    lv_label_set_text(s->diag_lbl, text);
}

/* ---------------- Fullscreen Stitched Image Modal ---------------- */

static void close_img_modal_cb(lv_event_t *e) {
    (void)e;
    if (g_st.img_modal) lv_obj_add_flag(g_st.img_modal, LV_OBJ_FLAG_HIDDEN);
}

static void open_img_modal(study_ctx_t *s) {
    if (!s->has_payload || !s->last_payload.stitched_img.data) {
        a7_app_toast(s->app, "暂无已合成的拼图", 1200);
        return;
    }
    if (!s->modal_buf) {
        s->modal_buf = (uint16_t *)malloc((size_t)STUDY_MODAL_IMG_W * STUDY_MODAL_IMG_H * 2u);
        if (!s->modal_buf) return;
    }
    a7_scan_gray_to_rgb565_fit(s->last_payload.stitched_img.data,
                               s->last_payload.stitched_img.w,
                               s->last_payload.stitched_img.h,
                               s->modal_buf,
                               STUDY_MODAL_IMG_W,
                               STUDY_MODAL_IMG_H,
                               0x18E3u);
    s->modal_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    s->modal_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    s->modal_dsc.header.w = STUDY_MODAL_IMG_W;
    s->modal_dsc.header.h = STUDY_MODAL_IMG_H;
    s->modal_dsc.header.stride = STUDY_MODAL_IMG_W * 2u;
    s->modal_dsc.data_size = STUDY_MODAL_IMG_W * STUDY_MODAL_IMG_H * 2u;
    s->modal_dsc.data = (const uint8_t *)s->modal_buf;

    lv_image_set_src(s->img_modal_pic, &s->modal_dsc);
    char info[128];
    snprintf(info, sizeof(info), "拼图 %ux%u · %u笔 (点任意处关闭)",
             (unsigned)s->last_payload.stitched_img.w,
             (unsigned)s->last_payload.stitched_img.h,
             (unsigned)s->last_payload.stroke_count);
    lv_label_set_text(s->img_modal_info, info);
    lv_obj_remove_flag(s->img_modal, LV_OBJ_FLAG_HIDDEN);
}

/* ---------------- UI Event Callbacks ---------------- */

static void switch_tab(study_ctx_t *s, study_tab_t tab) {
    s->tab = tab;
    for (int i = 0; i < 3; i++) {
        bool active = ((int)tab == i);
        if (s->pages[i]) {
            if (active) lv_obj_remove_flag(s->pages[i], LV_OBJ_FLAG_HIDDEN);
            else lv_obj_add_flag(s->pages[i], LV_OBJ_FLAG_HIDDEN);
        }
        if (s->tab_btns[i]) {
            lv_obj_set_style_bg_color(s->tab_btns[i],
                                      UI_COLOR(active ? UI_COL_BLUE : UI_COL_SURFACE_HI), 0);
        }
    }
    if (tab == TAB_HIST) {
        refresh_history_list(s);
        update_diag_label(s, NULL);
    }
}

static void on_tab_click(lv_event_t *e) {
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    switch_tab(&g_st, (study_tab_t)idx);
}

static void on_thumb_click(lv_event_t *e) {
    (void)e;
    open_img_modal(&g_st);
}

static void on_toggle_multi(lv_event_t *e) {
    (void)e;
    g_st.scan_opt.multi_line = !g_st.scan_opt.multi_line;
    persist_scan_options(&g_st);
    sync_scan_controls(&g_st);
    a7_app_toast(g_st.app, g_st.scan_opt.multi_line ? "多行续扫已开 (10秒窗口)" : "已切回单行直出", 1200);
}

static void on_toggle_tenline(lv_event_t *e) {
    (void)e;
    g_st.scan_opt.ten_line_mode = !g_st.scan_opt.ten_line_mode;
    persist_scan_options(&g_st);
    sync_scan_controls(&g_st);
    a7_app_toast(g_st.app, g_st.scan_opt.ten_line_mode ? "一目十行已开" : "一目十行已关", 1200);
}

static void on_cycle_math(lv_event_t *e) {
    (void)e;
    if (!g_st.scan_opt.math_mode) {
        g_st.scan_opt.math_mode = true;
        g_st.scan_opt.format = A7_OCR_FORMAT_PLAIN;
    } else if (g_st.scan_opt.format == A7_OCR_FORMAT_PLAIN) {
        g_st.scan_opt.format = A7_OCR_FORMAT_LATEX;
    } else if (g_st.scan_opt.format == A7_OCR_FORMAT_LATEX) {
        g_st.scan_opt.format = A7_OCR_FORMAT_MARKDOWN;
    } else {
        g_st.scan_opt.math_mode = false;
        g_st.scan_opt.format = A7_OCR_FORMAT_PLAIN;
    }
    persist_scan_options(&g_st);
    sync_scan_controls(&g_st);
}

static void on_toggle_fig(lv_event_t *e) {
    (void)e;
    if (!g_st.scan_sess) return;
    bool cur = (a7_scan_session_get_next_kind(g_st.scan_sess) == A7_STRIP_KIND_FIGURE);
    a7_scan_session_set_next_kind(g_st.scan_sess, cur ? A7_STRIP_KIND_AUTO : A7_STRIP_KIND_FIGURE);
    sync_scan_controls(&g_st);
    a7_app_toast(g_st.app, cur ? "已取消配图标记" : "下一笔将作为配图右对齐附于下方", 1400);
}

static void on_primary_scan_btn(lv_event_t *e) {
    (void)e;
    if (g_st.scan_sess && a7_scan_session_is_pending(g_st.scan_sess)) {
        launch_finalize(&g_st);
        return;
    }
    ensure_scanner_started(&g_st);
    pthread_mutex_lock(&g_st.mu);
    bool busy = g_st.ocr_busy;
    pthread_mutex_unlock(&g_st.mu);
    if (busy) return;

    pthread_mutex_lock(&g_st.scan_mu);
    if (!g_st.last_y8 || g_st.last_w == 0 || g_st.last_h == 0) {
        pthread_mutex_unlock(&g_st.scan_mu);
        a7_app_toast(g_st.app, "尚未收到扫描头画面", 1400);
        return;
    }
    size_t sz = (size_t)g_st.last_w * (size_t)g_st.last_h;
    uint8_t *copy = (uint8_t *)malloc(sz);
    uint32_t w = g_st.last_w, h = g_st.last_h;
    if (copy) memcpy(copy, g_st.last_y8, sz);
    pthread_mutex_unlock(&g_st.scan_mu);
    if (!copy) return;

    single_ocr_job_t *job = (single_ocr_job_t *)malloc(sizeof(*job));
    if (!job) {
        free(copy);
        return;
    }
    job->s = &g_st;
    job->y8 = copy;
    job->w = w;
    job->h = h;

    pthread_mutex_lock(&g_st.mu);
    g_st.ocr_busy = true;
    pthread_mutex_unlock(&g_st.mu);
    set_scan_pill(&g_st, "单帧识别中", UI_COL_BLUE);
    update_status_badge(&g_st);

    pthread_t th;
    if (pthread_create(&th, NULL, single_ocr_worker, job) == 0) {
        pthread_detach(th);
    } else {
        free(copy);
        free(job);
        pthread_mutex_lock(&g_st.mu);
        g_st.ocr_busy = false;
        pthread_mutex_unlock(&g_st.mu);
    }
}

static void on_toggle_led(lv_event_t *e) {
    (void)e;
    bool on = a7_scanner_get_led() > 0;
    g_st.scan_led_manual = !on;
    a7_scanner_set_led(on ? 0 : 255);
    sync_scan_controls(&g_st);
}

static void on_ai_solve_click(lv_event_t *e) {
    (void)e;
    start_ai_request(&g_st, AI_TASK_SOLVE, NULL);
}

static void on_ai_translate_click(lv_event_t *e) {
    (void)e;
    if (!g_st.current_text[0]) {
        a7_app_toast(g_st.app, "请先扫描要翻译的内容", 1300);
        return;
    }
    start_ai_request(&g_st, AI_TASK_TRANSLATE, NULL);
}

static void on_ai_summary_click(lv_event_t *e) {
    (void)e;
    if (!g_st.current_text[0]) {
        a7_app_toast(g_st.app, "请先扫描要总结的文本", 1300);
        return;
    }
    start_ai_request(&g_st, AI_TASK_SUMMARIZE, NULL);
}

static void utf8_trim_tail_study(char *s) {
    if (!s) return;
    size_t len = strlen(s);
    if (len == 0u || ((unsigned char)s[len - 1u] & 0x80u) == 0u) return;
    size_t pos = len;
    while (pos > 0u && ((unsigned char)s[pos - 1u] & 0xC0u) == 0x80u) {
        pos--;
    }
    if (pos == 0u) {
        s[0] = '\0';
        return;
    }
    unsigned char lead = (unsigned char)s[pos - 1u];
    size_t need = (lead >= 0xF0u) ? 4u : (lead >= 0xE0u) ? 3u : (lead >= 0xC0u) ? 2u : 1u;
    if ((len - (pos - 1u)) < need) {
        s[pos - 1u] = '\0';
    }
}

static void on_copy_study_click(lv_event_t *e) {
    (void)e;
    study_ctx_t *s = &g_st;
    char clip_buf[A7_CLIP_MAX_TEXT];
    clip_buf[0] = '\0';

    pthread_mutex_lock(&s->mu);
    if (s->last_ai_answer[0] != '\0') {
        copy_str(clip_buf, sizeof(clip_buf), s->last_ai_answer);
    } else if (s->ai_stream_buf && s->ai_stream_len > 0u) {
        copy_str(clip_buf, sizeof(clip_buf), s->ai_stream_buf);
    }
    pthread_mutex_unlock(&s->mu);

    if (clip_buf[0] == '\0') {
        if (s->has_dict_hit && s->dict_entry.word[0] != '\0') {
            if (s->dict_entry.meaning[0] != '\0') {
                snprintf(clip_buf, sizeof(clip_buf), "%.63s  %.440s",
                         s->dict_entry.word, s->dict_entry.meaning);
            } else {
                copy_str(clip_buf, sizeof(clip_buf), s->dict_entry.word);
            }
        } else if (s->current_text[0] != '\0') {
            copy_str(clip_buf, sizeof(clip_buf), s->current_text);
        }
    }

    if (clip_buf[0] == '\0') {
        a7_app_toast(s->app, "暂无可复制内容", 1200);
        return;
    }

    utf8_trim_tail_study(clip_buf);
    (void)a7_clip_set(clip_buf, "study");
    a7_app_toast(s->app, "已复制到剪贴板", 1500);
}

static void on_save_note_click(lv_event_t *e) {
    (void)e;
    save_current_to_notes(&g_st);
}

static void on_clear_scan_click(lv_event_t *e) {
    (void)e;
    if (g_st.scan_sess) a7_scan_session_reset(g_st.scan_sess);
    g_st.current_bundle_path[0] = '\0';
    g_st.current_png_path[0] = '\0';
    g_st.last_ai_answer[0] = '\0';
    g_st.showing_stitched = false;
    apply_scanned_text(&g_st, "");
    set_scan_pill(&g_st, "按笔扫题", UI_COL_SURFACE_HI);
    sync_scan_controls(&g_st);
}

static void on_ai_act_click(lv_event_t *e) {
    (void)e;
    pthread_mutex_lock(&g_st.mu);
    bool busy = g_st.ai_busy;
    pthread_mutex_unlock(&g_st.mu);
    if (busy) {
        g_st.ai_cancel_req = true;
        a7_app_toast(g_st.app, "正在中止 AI 输出...", 1000);
    } else {
        start_ai_request(&g_st, g_st.last_ai_kind, NULL);
    }
}

static void on_ai_voice_click(lv_event_t *e) {
    (void)e;
    if (g_st.voice_recording) stop_voice_followup(&g_st);
    else start_voice_followup(&g_st);
}

static void on_ai_think_click(lv_event_t *e) {
    (void)e;
    g_st.show_reasoning = !g_st.show_reasoning;
    sync_ai_buttons(&g_st);
    pthread_mutex_lock(&g_st.mu);
    g_st.ai_dirty = true;
    pthread_mutex_unlock(&g_st.mu);
}

static void on_diag_ping_click(lv_event_t *e) {
    (void)e;
    pthread_mutex_lock(&g_st.mu);
    if (g_st.ping_busy) {
        pthread_mutex_unlock(&g_st.mu);
        return;
    }
    g_st.ping_busy = true;
    pthread_mutex_unlock(&g_st.mu);

    lv_label_set_text(g_st.diag_btn_ping_lbl, "测速中...");
    update_diag_label(&g_st, "正在请求 /v1/models ...");

    pthread_t th;
    if (pthread_create(&th, NULL, ai_ping_worker, &g_st) == 0) {
        pthread_detach(th);
    } else {
        pthread_mutex_lock(&g_st.mu);
        g_st.ping_busy = false;
        pthread_mutex_unlock(&g_st.mu);
        lv_label_set_text(g_st.diag_btn_ping_lbl, "测试AI连通");
    }
}

static void on_hist_refresh_click(lv_event_t *e) {
    (void)e;
    refresh_history_list(&g_st);
    a7_app_toast(g_st.app, "历史记录已刷新", 1000);
}

/* ---------------- Physical Keys & Main Tick ---------------- */

static void on_app_key(a7_app_t *app, a7_key_event_t ev, void *ud) {
    (void)app;
    study_ctx_t *s = (study_ctx_t *)ud;
    if (ev == A7_KEY_SCAN_DOWN) {
        start_pen_scan(s);
    } else if (ev == A7_KEY_SCAN_UP) {
        stop_pen_scan(s);
    } else if (ev == A7_KEY_VOICE_DOWN) {
        s->voice_key_down = true;
        s->voice_key_down_ms = a7_app_now_ms();
        s->voice_key_ptt_started = false;
    } else if (ev == A7_KEY_VOICE_UP) {
        bool was_ptt = s->voice_key_ptt_started;
        s->voice_key_down = false;
        s->voice_key_ptt_started = false;
        if (was_ptt) {
            stop_voice_followup(s);
        } else {
            /* Short Voice key press returns Home */
            a7_app_quit(s->app);
        }
    }
}

static void render_ai_stream_text(study_ctx_t *s) {
    pthread_mutex_lock(&s->mu);
    bool has_reason = (s->show_reasoning && s->ai_reason_buf && s->ai_reason_len > 0);
    bool has_ans = (s->ai_stream_buf && s->ai_stream_len > 0);
    if (has_reason && has_ans) {
        size_t need = s->ai_reason_len + s->ai_stream_len + 64u;
        char *comb = (char *)malloc(need);
        if (comb) {
            snprintf(comb, need, "[思考过程]\n%s\n\n[解答]\n%s",
                     s->ai_reason_buf, s->ai_stream_buf);
            pthread_mutex_unlock(&s->mu);
            lv_label_set_text(s->ai_ans_lbl, comb);
            free(comb);
            return;
        }
    } else if (has_reason) {
        size_t need = s->ai_reason_len + 32u;
        char *comb = (char *)malloc(need);
        if (comb) {
            snprintf(comb, need, "[思考过程]\n%s", s->ai_reason_buf);
            pthread_mutex_unlock(&s->mu);
            lv_label_set_text(s->ai_ans_lbl, comb);
            free(comb);
            return;
        }
    } else if (has_ans) {
        char *dup = strdup(s->ai_stream_buf);
        pthread_mutex_unlock(&s->mu);
        if (dup) {
            lv_label_set_text(s->ai_ans_lbl, dup);
            free(dup);
        }
        return;
    }
    pthread_mutex_unlock(&s->mu);
}

static void on_app_tick(a7_app_t *app, uint64_t now_ms, void *ud) {
    (void)app;
    study_ctx_t *s = (study_ctx_t *)ud;

    /* 1. Physical Voice key hold >= 300ms triggers PTT voice follow-up */
    if (s->voice_key_down && !s->voice_key_ptt_started &&
        now_ms >= s->voice_key_down_ms + STUDY_PTT_HOLD_MS) {
        s->voice_key_ptt_started = true;
        start_voice_followup(s);
    }
    if (s->voice_recording && s->rec) {
        (void)a7_audio_rec_step(s->rec, 0, NULL);
        if (now_ms >= s->rec_start_ms + STUDY_MAX_REC_MS) {
            stop_voice_followup(s);
        }
    }

    /* 2. Update live scanner thumbnail */
    if (s->tab == TAB_SCAN && !s->showing_stitched) {
        pthread_mutex_lock(&s->scan_mu);
        bool dirty = s->preview_dirty && s->last_y8 && s->last_w > 0 && s->last_h > 0;
        if (dirty) {
            a7_scan_gray_to_rgb565_fit(s->last_y8, s->last_w, s->last_h,
                                       s->thumb_buf, STUDY_THUMB_W, STUDY_THUMB_H, 0x1082u);
            s->preview_dirty = false;
        }
        pthread_mutex_unlock(&s->scan_mu);
        if (dirty) {
            lv_obj_add_flag(s->scan_hint, LV_OBJ_FLAG_HIDDEN);
            lv_image_set_src(s->scan_img, &s->thumb_dsc);
            lv_obj_invalidate(s->scan_img);
        }
    }

    /* 3. Handle completed stroke / finalize / single OCR (heap-copy large structs on demand) */
    pthread_mutex_lock(&s->mu);
    bool stroke_done = s->stroke_done;
    bool stroke_ok = s->stroke_ok;
    a7_scan_stroke_t *stroke_sum = NULL;
    if (stroke_done) {
        stroke_sum = (a7_scan_stroke_t *)calloc(1, sizeof(*stroke_sum));
        if (stroke_sum) {
            *stroke_sum = s->last_stroke_sum;
        }
        s->stroke_done = false;
    }

    bool final_done = s->final_done;
    a7_study_payload_t *fin_pl = NULL;
    if (final_done) {
        fin_pl = (a7_study_payload_t *)calloc(1, sizeof(*fin_pl));
        if (fin_pl) {
            *fin_pl = s->pending_payload;
            memset(&s->pending_payload, 0, sizeof(s->pending_payload));
            s->final_done = false;
        } else {
            final_done = false;
        }
    }

    bool single_done = s->single_done;
    a7_ocr_result_t *single_res = NULL;
    if (single_done) {
        single_res = (a7_ocr_result_t *)calloc(1, sizeof(*single_res));
        if (single_res) {
            *single_res = s->single_res;
        }
        s->single_done = false;
    }

    bool ai_dirty = s->ai_dirty;
    bool ai_done = s->ai_done;
    bool ai_ok = s->ai_ok;
    bool ai_cancelled = s->ai_cancelled;
    uint32_t ai_elapsed = s->ai_elapsed_ms;
    uint32_t ai_first = s->ai_first_ms;
    int ai_tokens = s->ai_total_tokens;
    size_t ai_stream_len = s->ai_stream_len;
    char ai_model[96];
    char ai_err[256];
    copy_str(ai_model, sizeof(ai_model), s->ai_model_used);
    copy_str(ai_err, sizeof(ai_err), s->ai_err);
    if (ai_done) s->ai_done = false;

    bool ping_done = s->ping_done;
    a7_ai_model_list_t *ping_res = NULL;
    if (ping_done) {
        ping_res = (a7_ai_model_list_t *)calloc(1, sizeof(*ping_res));
        if (ping_res) {
            *ping_res = s->ping_res;
        }
        s->ping_done = false;
    }

    bool asr_done = s->asr_done;
    a7_asr_result_t *asr_res = NULL;
    if (asr_done) {
        asr_res = (a7_asr_result_t *)calloc(1, sizeof(*asr_res));
        if (asr_res) {
            *asr_res = s->asr_res;
        }
        s->asr_done = false;
    }
    pthread_mutex_unlock(&s->mu);

    if (stroke_done) {
        if (stroke_ok && stroke_sum) {
            if (!s->scan_opt.multi_line) {
                launch_finalize(s);
            } else {
                const char *txt = stroke_sum->fmt_text[0] ? stroke_sum->fmt_text : stroke_sum->raw_text;
                if (txt[0]) apply_scanned_text(s, txt);
                sync_scan_controls(s);
            }
        } else {
            set_scan_pill(s, "未识别出字", UI_COL_ORANGE);
        }
        free(stroke_sum);
        stroke_sum = NULL;
        update_status_badge(s);
        pthread_mutex_lock(&s->mu);
        bool ocr_b = s->ocr_busy;
        pthread_mutex_unlock(&s->mu);
        if (s->pending_pen_start && s->pen_down && !ocr_b) {
            start_pen_scan(s);
        }
    }

    if (final_done && fin_pl) {
        a7_study_payload_free(&s->last_payload);
        s->last_payload = *fin_pl;
        s->has_payload = fin_pl->ok;
        if (fin_pl->ok) {
            copy_str(s->current_bundle_path, sizeof(s->current_bundle_path), fin_pl->bundle_json_path);
            copy_str(s->current_png_path, sizeof(s->current_png_path), fin_pl->image_png_path);
            const char *txt = fin_pl->formatted_text[0] ? fin_pl->formatted_text : fin_pl->plain_text;
            apply_scanned_text(s, txt);
            if (fin_pl->stitched_img.data) {
                a7_scan_gray_to_rgb565_fit(fin_pl->stitched_img.data,
                                           fin_pl->stitched_img.w,
                                           fin_pl->stitched_img.h,
                                           s->thumb_buf, STUDY_THUMB_W, STUDY_THUMB_H, 0x1082u);
                s->showing_stitched = true;
                lv_obj_add_flag(s->scan_hint, LV_OBJ_FLAG_HIDDEN);
                lv_image_set_src(s->scan_img, &s->thumb_dsc);
                lv_obj_invalidate(s->scan_img);
            }
            set_scan_pill(s, s->has_dict_hit ? "离线已查词" : "已拼图(点看)", UI_COL_GREEN);
        } else {
            set_scan_pill(s, "合成失败", UI_COL_RED);
        }
        free(fin_pl);
        sync_scan_controls(s);
        update_status_badge(s);
        pthread_mutex_lock(&s->mu);
        bool ocr_b = s->ocr_busy;
        pthread_mutex_unlock(&s->mu);
        if (s->pending_pen_start && s->pen_down && !ocr_b) {
            start_pen_scan(s);
        }
    }

    if (single_done) {
        if (single_res && single_res->ok && single_res->text[0]) {
            s->current_bundle_path[0] = '\0';
            s->current_png_path[0] = '\0';
            apply_scanned_text(s, single_res->text);
            set_scan_pill(s, s->has_dict_hit ? "离线已查词" : "单帧完成", UI_COL_GREEN);
        } else {
            set_scan_pill(s, "未识别", UI_COL_ORANGE);
        }
        free(single_res);
        single_res = NULL;
        update_status_badge(s);
    }

    /* Multi-line 10s countdown auto-finalize */
    pthread_mutex_lock(&s->mu);
    bool ocr_busy_now = s->ocr_busy;
    pthread_mutex_unlock(&s->mu);
    if (!s->scan_recording && !ocr_busy_now && s->scan_sess &&
        a7_scan_session_is_pending(s->scan_sess)) {
        if (a7_scan_session_should_finalize(s->scan_sess, now_ms)) {
            launch_finalize(s);
        } else {
            uint32_t rem = a7_scan_session_remaining_ms(s->scan_sess, now_ms);
            char pill[40];
            snprintf(pill, sizeof(pill), "续扫 %u.%us",
                     (unsigned)(rem / 1000u), (unsigned)((rem % 1000u) / 100u));
            set_scan_pill(s, pill, UI_COL_ORANGE);
        }
    }

    /* 4. Live AI SSE stream refresh (~12-15Hz throttle for RV1106G single core) */
    if (ai_dirty && (ai_done || now_ms >= s->last_ai_render_ms + 80u)) {
        pthread_mutex_lock(&s->mu);
        s->ai_dirty = false;
        pthread_mutex_unlock(&s->mu);
        s->last_ai_render_ms = now_ms;
        render_ai_stream_text(s);
    }

    if (ai_done) {
        char meta[192];
        if (ai_cancelled) {
            snprintf(meta, sizeof(meta), "已中止 · %s · %.1fs", ai_model, ai_elapsed / 1000.0);
        } else if (ai_ok) {
            snprintf(meta, sizeof(meta), "%s · 首字%ums · %.1fs · %dtok",
                     ai_model, (unsigned)ai_first, ai_elapsed / 1000.0, ai_tokens);
        } else {
            snprintf(meta, sizeof(meta), "请求失败: %.150s", ai_err[0] ? ai_err : "网络/配置错误");
            if (ai_stream_len == 0) {
                char msg[384];
                snprintf(msg, sizeof(msg),
                         "AI 请求失败：%.180s\n\n请检查 Wi-Fi 与 /userdata/a7os/ai.conf 配置，或在「历史」页点击「测试AI连通」。",
                         ai_err[0] ? ai_err : "未知错误");
                lv_label_set_text(s->ai_ans_lbl, msg);
            }
        }
        lv_label_set_text(s->ai_meta_lbl, meta);
        sync_ai_buttons(s);
        update_status_badge(s);
    }

    /* 5. AI connectivity ping result */
    if (ping_done) {
        lv_label_set_text(s->diag_btn_ping_lbl, "测试AI连通");
        if (ping_res && ping_res->ok) {
            char msg[96];
            snprintf(msg, sizeof(msg), "连通 OK (%ums, %u模型)",
                     (unsigned)ping_res->elapsed_ms, (unsigned)ping_res->count);
            update_diag_label(s, msg);
            a7_app_toast(s->app, msg, 1800);
        } else if (ping_res) {
            char msg[128];
            snprintf(msg, sizeof(msg), "失败(HTTP %d): %.48s",
                     ping_res->http_status, ping_res->error);
            update_diag_label(s, msg);
            a7_app_toast(s->app, "AI 连通测试失败", 1800);
        } else {
            update_diag_label(s, "失败: 内存不足");
        }
        free(ping_res);
        ping_res = NULL;
    }

    /* 6. Voice follow-up ASR completion -> auto-send to multi-turn AI chat */
    if (asr_done) {
        sync_ai_buttons(s);
        update_status_badge(s);
        if (asr_res && asr_res->ok && asr_res->text[0]) {
            a7_app_toast(s->app, asr_res->text, 1600);
            start_ai_request(s, AI_TASK_FOLLOWUP, asr_res->text);
        } else {
            a7_app_toast(s->app, (asr_res && asr_res->error[0]) ? asr_res->error : "语音识别失败", 1800);
        }
        free(asr_res);
        asr_res = NULL;
    }
}

/* ---------------- UI Construction (640x172 MIUIX Dark) ---------------- */

static lv_obj_t *make_pill_btn(lv_obj_t *parent, int32_t x, int32_t y,
                               int32_t w, int32_t h, const char *text,
                               uint32_t bg, lv_event_cb_t cb, lv_obj_t **out_lbl) {
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_pos(btn, x, y);
    lv_obj_set_size(btn, w, h);
    ui_style_button(btn, bg, UI_COL_TEXT, 8);
    if (cb) lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lbl = lv_label_create(btn);
    lv_obj_set_style_text_font(lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(lbl, UI_COLOR(UI_COL_TEXT), 0);
    lv_label_set_text(lbl, text);
    lv_obj_center(lbl);
    if (out_lbl) *out_lbl = lbl;
    return btn;
}

static void build_ui(study_ctx_t *s) {
    /* Topbar 3-tab selector */
    lv_obj_t *tb = a7_app_topbar_center(s->app);
    lv_obj_set_size(tb, 226, 22);
    static const char *k_tabs[3] = {"扫题", "AI解答", "历史"};
    for (int i = 0; i < 3; i++) {
        lv_obj_t *b = lv_button_create(tb);
        lv_obj_set_pos(b, i * 76, 0);
        lv_obj_set_size(b, 72, 22);
        ui_style_button(b, i == 0 ? UI_COL_BLUE : UI_COL_SURFACE_HI, UI_COL_TEXT, 11);
        lv_obj_add_event_cb(b, on_tab_click, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        lv_obj_t *l = lv_label_create(b);
        lv_obj_set_style_text_font(l, UI_FONT_14, 0);
        lv_label_set_text(l, k_tabs[i]);
        lv_obj_center(l);
        s->tab_btns[i] = b;
    }

    lv_obj_t *root = a7_app_content(s->app);

    /* ---------- Page 0: Scan + Offline Dict + AI Action Strip ---------- */
    lv_obj_t *p0 = lv_obj_create(root);
    ui_style_clear_container(p0);
    lv_obj_set_size(p0, UI_W, UI_CONTENT_H);
    s->pages[0] = p0;

    /* Left thumbnail card (124x136) */
    lv_obj_t *lcard = lv_obj_create(p0);
    ui_style_card(lcard, 12);
    lv_obj_remove_flag(lcard, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(lcard, 8, 4);
    lv_obj_set_size(lcard, 124, 136);
    lv_obj_set_style_pad_all(lcard, 0, 0);
    lv_obj_add_flag(lcard, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(lcard, on_thumb_click, LV_EVENT_CLICKED, NULL);

    s->thumb_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    s->thumb_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    s->thumb_dsc.header.w = STUDY_THUMB_W;
    s->thumb_dsc.header.h = STUDY_THUMB_H;
    s->thumb_dsc.header.stride = STUDY_THUMB_W * 2u;
    s->thumb_dsc.data_size = sizeof(s->thumb_buf);
    s->thumb_dsc.data = (const uint8_t *)s->thumb_buf;

    s->scan_img = lv_image_create(lcard);
    lv_obj_set_pos(s->scan_img, 5, 4);
    lv_obj_set_size(s->scan_img, STUDY_THUMB_W, 104);

    s->scan_hint = lv_label_create(lcard);
    lv_obj_set_style_text_font(s->scan_hint, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s->scan_hint, UI_COLOR(UI_COL_MUTED), 0);
    lv_obj_set_style_text_align(s->scan_hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(s->scan_hint, "压笔扫题\n或查单词");
    lv_obj_align(s->scan_hint, LV_ALIGN_CENTER, 0, -10);

    s->scan_pill = lv_obj_create(lcard);
    ui_style_clear_container(s->scan_pill);
    lv_obj_set_pos(s->scan_pill, 6, 110);
    lv_obj_set_size(s->scan_pill, 112, 22);
    lv_obj_set_style_bg_color(s->scan_pill, UI_COLOR(UI_COL_SURFACE_HI), 0);
    lv_obj_set_style_bg_opa(s->scan_pill, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s->scan_pill, 8, 0);
    s->scan_pill_lbl = lv_label_create(s->scan_pill);
    lv_obj_set_style_text_font(s->scan_pill_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s->scan_pill_lbl, UI_COLOR(UI_COL_TEXT), 0);
    lv_label_set_text(s->scan_pill_lbl, "按笔扫题");
    lv_obj_center(s->scan_pill_lbl);

    /* Right main scan card (492x136) */
    lv_obj_t *rcard = lv_obj_create(p0);
    ui_style_card(rcard, 12);
    lv_obj_remove_flag(rcard, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(rcard, 140, 4);
    lv_obj_set_size(rcard, 492, 136);
    lv_obj_set_style_pad_all(rcard, 0, 0);

    /* Top scan toggles (y=5, h=24) */
    s->btn_multi   = make_pill_btn(rcard,   8, 5, 72, 24, "多行",   UI_COL_SURFACE_HI, on_toggle_multi,   &s->lbl_multi);
    s->btn_tenline = make_pill_btn(rcard,  86, 5, 72, 24, "十行",   UI_COL_SURFACE_HI, on_toggle_tenline, &s->lbl_tenline);
    s->btn_math    = make_pill_btn(rcard, 164, 5, 76, 24, "数:关",  UI_COL_SURFACE_HI, on_cycle_math,     &s->lbl_math);
    s->btn_fig     = make_pill_btn(rcard, 246, 5, 68, 24, "配图",   UI_COL_SURFACE_HI, on_toggle_fig,     &s->lbl_fig);
    s->btn_primary = make_pill_btn(rcard, 320, 5, 84, 24, "单帧",   UI_COL_BLUE,       on_primary_scan_btn, &s->lbl_primary);
    s->btn_led     = make_pill_btn(rcard, 410, 5, 74, 24, "灯",     UI_COL_SURFACE_HI, on_toggle_led,     &s->lbl_led);

    /* Middle scrollable OCR / Offline Dict viewport (y=33, h=68) */
    lv_obj_t *scroll = lv_obj_create(rcard);
    ui_style_clear_container(scroll);
    lv_obj_add_flag(scroll, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(scroll, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(scroll, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_pos(scroll, 8, 33);
    lv_obj_set_size(scroll, 476, 68);
    lv_obj_set_style_bg_color(scroll, UI_COLOR(UI_COL_SURFACE_ROW), 0);
    lv_obj_set_style_bg_opa(scroll, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(scroll, 8, 0);
    lv_obj_set_style_pad_hor(scroll, 8, 0);
    lv_obj_set_style_pad_ver(scroll, 4, 0);

    s->scan_res_lbl = lv_label_create(scroll);
    lv_obj_set_width(s->scan_res_lbl, 456);
    lv_label_set_long_mode(s->scan_res_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(s->scan_res_lbl, &a7_font_cn_full_18, 0);
    lv_obj_set_style_text_color(s->scan_res_lbl, UI_COLOR(UI_COL_TEXT), 0);

    /* Bottom AI & Note action bar (y=105, h=26, x=8..484 inside 492px rcard) */
    make_pill_btn(rcard,   8, 105,  92, 26, "AI 讲题", UI_COL_INDIGO,     on_ai_solve_click,     NULL);
    make_pill_btn(rcard, 106, 105,  66, 26, "翻译",    UI_COL_BLUE,       on_ai_translate_click, NULL);
    make_pill_btn(rcard, 178, 105,  66, 26, "总结",    UI_COL_GREEN,      on_ai_summary_click,   NULL);
    s->btn_save_note = make_pill_btn(rcard, 250, 105, 80, 26, "存错题", UI_COL_ORANGE,
                                     on_save_note_click, &s->lbl_save_note);
    make_pill_btn(rcard, 336, 105,  72, 26, "复制",    UI_COL_SURFACE_HI, on_copy_study_click,   NULL);
    make_pill_btn(rcard, 414, 105,  70, 26, "清空",    UI_COL_BTN_SEC,    on_clear_scan_click,   NULL);

    /* ---------- Page 1: AI Streaming Answer + Voice Follow-up ---------- */
    lv_obj_t *p1 = lv_obj_create(root);
    ui_style_clear_container(p1);
    lv_obj_set_size(p1, UI_W, UI_CONTENT_H);
    lv_obj_add_flag(p1, LV_OBJ_FLAG_HIDDEN);
    s->pages[1] = p1;

    lv_obj_t *acard = lv_obj_create(p1);
    ui_style_card(acard, 12);
    lv_obj_remove_flag(acard, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(acard, 8, 4);
    lv_obj_set_size(acard, 502, 136);
    lv_obj_set_style_pad_all(acard, 0, 0);

    s->ai_meta_lbl = lv_label_create(acard);
    lv_obj_set_pos(s->ai_meta_lbl, 10, 5);
    lv_obj_set_width(s->ai_meta_lbl, 430);
    lv_label_set_long_mode(s->ai_meta_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(s->ai_meta_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s->ai_meta_lbl, UI_COLOR(UI_COL_MUTED), 0);
    lv_label_set_text(s->ai_meta_lbl, "标准 OpenAI 流式辅导 · 按住语音键可随时追问");

    make_pill_btn(acard, 446, 3, 48, 19, "复制", UI_COL_SURFACE_HI, on_copy_study_click, NULL);

    s->ai_ans_scroll = lv_obj_create(acard);
    ui_style_clear_container(s->ai_ans_scroll);
    lv_obj_add_flag(s->ai_ans_scroll, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(s->ai_ans_scroll, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s->ai_ans_scroll, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_pos(s->ai_ans_scroll, 8, 24);
    lv_obj_set_size(s->ai_ans_scroll, 486, 106);
    lv_obj_set_style_bg_color(s->ai_ans_scroll, UI_COLOR(UI_COL_SURFACE_ROW), 0);
    lv_obj_set_style_bg_opa(s->ai_ans_scroll, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s->ai_ans_scroll, 8, 0);
    lv_obj_set_style_pad_hor(s->ai_ans_scroll, 8, 0);
    lv_obj_set_style_pad_ver(s->ai_ans_scroll, 5, 0);

    s->ai_ans_lbl = lv_label_create(s->ai_ans_scroll);
    lv_obj_set_width(s->ai_ans_lbl, 466);
    lv_label_set_long_mode(s->ai_ans_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(s->ai_ans_lbl, &a7_font_cn_full_18, 0);
    lv_obj_set_style_text_color(s->ai_ans_lbl, UI_COLOR(UI_COL_TEXT), 0);
    lv_label_set_text(s->ai_ans_lbl, "扫描题目后点击「AI 讲题」即可流式获取解析。\n支持按住物理语音键直接多轮追问！");

    /* Right action column (116x136, 4 stacked 30px buttons) */
    s->ai_btn_act   = make_pill_btn(p1, 518,   4, 114, 30, "重新讲题", UI_COL_INDIGO,     on_ai_act_click,   &s->ai_btn_act_lbl);
    s->ai_btn_voice = make_pill_btn(p1, 518,  39, 114, 30, "语音追问", UI_COL_GREEN,      on_ai_voice_click, &s->ai_btn_voice_lbl);
    make_pill_btn(p1,                   518,  74, 114, 30, "存错题本", UI_COL_ORANGE,     on_save_note_click, NULL);
    s->ai_btn_think = make_pill_btn(p1, 518, 109, 114, 30, "思考:关",  UI_COL_SURFACE_HI, on_ai_think_click, &s->ai_btn_think_lbl);

    /* ---------- Page 2: Scan History & AI Connectivity Test ---------- */
    lv_obj_t *p2 = lv_obj_create(root);
    ui_style_clear_container(p2);
    lv_obj_set_size(p2, UI_W, UI_CONTENT_H);
    lv_obj_add_flag(p2, LV_OBJ_FLAG_HIDDEN);
    s->pages[2] = p2;

    s->hist_list = lv_obj_create(p2);
    ui_style_card(s->hist_list, 12);
    lv_obj_add_flag(s->hist_list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(s->hist_list, LV_DIR_VER);
    lv_obj_set_pos(s->hist_list, 8, 4);
    lv_obj_set_size(s->hist_list, 376, 136);
    lv_obj_set_flex_flow(s->hist_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(s->hist_list, 8, 0);
    lv_obj_set_style_pad_row(s->hist_list, 6, 0);

    lv_obj_t *dcard = lv_obj_create(p2);
    ui_style_card(dcard, 12);
    lv_obj_remove_flag(dcard, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(dcard, 392, 4);
    lv_obj_set_size(dcard, 240, 136);
    lv_obj_set_style_pad_all(dcard, 0, 0);

    s->diag_lbl = lv_label_create(dcard);
    lv_obj_set_pos(s->diag_lbl, 10, 8);
    lv_obj_set_width(s->diag_lbl, 220);
    lv_label_set_long_mode(s->diag_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(s->diag_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s->diag_lbl, UI_COLOR(UI_COL_TEXT), 0);

    s->diag_btn_ping = make_pill_btn(dcard, 10, 102, 114, 26, "测试AI连通", UI_COL_BLUE,
                                     on_diag_ping_click, &s->diag_btn_ping_lbl);
    make_pill_btn(dcard, 132, 102, 98, 26, "刷新历史", UI_COL_SURFACE_HI,
                  on_hist_refresh_click, NULL);

    /* ---------- Fullscreen Stitched Image Modal Overlay ---------- */
    s->img_modal = lv_obj_create(lv_layer_top());
    lv_obj_set_pos(s->img_modal, 0, 0);
    lv_obj_set_size(s->img_modal, UI_W, UI_H);
    lv_obj_set_style_bg_color(s->img_modal, UI_COLOR(0x000000u), 0);
    lv_obj_set_style_bg_opa(s->img_modal, LV_OPA_90, 0);
    lv_obj_set_style_border_width(s->img_modal, 0, 0);
    lv_obj_set_style_radius(s->img_modal, 0, 0);
    lv_obj_remove_flag(s->img_modal, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s->img_modal, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s->img_modal, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(s->img_modal, close_img_modal_cb, LV_EVENT_CLICKED, NULL);

    s->img_modal_info = lv_label_create(s->img_modal);
    lv_obj_set_style_text_font(s->img_modal_info, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s->img_modal_info, UI_COLOR(UI_COL_TEXT), 0);
    lv_obj_align(s->img_modal_info, LV_ALIGN_TOP_MID, 0, 6);

    s->img_modal_pic = lv_image_create(s->img_modal);
    lv_obj_align(s->img_modal_pic, LV_ALIGN_BOTTOM_MID, 0, -8);
    lv_obj_set_size(s->img_modal_pic, STUDY_MODAL_IMG_W, STUDY_MODAL_IMG_H);

    apply_scanned_text(s, "");
    sync_scan_controls(s);
    sync_ai_buttons(s);
    update_diag_label(s, NULL);
}

int main(void) {
    memset(&g_st, 0, sizeof(g_st));
    pthread_mutex_init(&g_st.mu, NULL);
    pthread_mutex_init(&g_st.scan_mu, NULL);

    g_st.ai_stream_buf = (char *)calloc(1, STUDY_STREAM_CAP);
    g_st.ai_reason_buf = (char *)calloc(1, STUDY_STREAM_CAP);

    /* Load configs & optional custom offline dictionary */
    (void)a7_ocr_config_ensure_template(A7OS_OCR_CONF_PATH);
    (void)a7_ocr_config_load(A7OS_OCR_CONF_PATH, &g_st.ocr_cfg);
    (void)a7_asr_config_ensure_template(A7OS_ASR_CONF_PATH);
    (void)a7_asr_config_load(A7OS_ASR_CONF_PATH, &g_st.asr_cfg);
    (void)a7_ai_config_ensure_template(A7OS_AI_CONF_PATH);
    (void)a7_ai_config_load(A7OS_AI_CONF_PATH, &g_st.ai_cfg);
    (void)a7_dict_load_custom(A7OS_DICT_CUSTOM_PATH);

    a7_scan_options_from_ocr_cfg(&g_st.ocr_cfg, &g_st.scan_opt);
    g_st.ocr = a7_ocr_init(&g_st.ocr_cfg);
    g_st.scan_sess = a7_scan_session_create(g_st.ocr, &g_st.scan_opt);
    g_st.ai_chat = a7_ai_chat_create(&g_st.ai_cfg, g_st.ai_cfg.system_prompt);

    a7_app_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.app_id = "a7-study";
    cfg.title = "AI扫题";
    cfg.voice_raw_mode = true;
    cfg.idle_timeout_sec = 180;
    cfg.on_key = on_app_key;
    cfg.on_tick = on_app_tick;
    cfg.user_data = &g_st;

    g_st.app = a7_app_init(&cfg);
    if (!g_st.app) {
        if (g_st.ocr) { fflush(NULL); _exit(1); }
        return 1;
    }

    build_ui(&g_st);
    ensure_scanner_started(&g_st);
    update_status_badge(&g_st);

    int rc = a7_app_run(g_st.app);

    /* Clean shutdown */
    g_st.ai_cancel_req = true;
    stop_scanner(&g_st);
    a7_scanner_set_led(0);
    if (g_st.rec) {
        (void)a7_audio_rec_stop(g_st.rec, NULL);
        g_st.rec = NULL;
    }
    pthread_mutex_lock(&g_st.mu);
    bool workers_busy = g_st.ocr_busy || g_st.ai_busy || g_st.asr_busy || g_st.ping_busy;
    pthread_mutex_unlock(&g_st.mu);
    a7_app_deinit(g_st.app);

    /* Avoid uClibc dlclose hang or UAF if background workers are still winding down */
    if (g_st.ocr || workers_busy) {
        fflush(NULL);
        _exit(rc);
    }
    a7_study_payload_free(&g_st.last_payload);
    a7_study_payload_free(&g_st.pending_payload);
    if (g_st.scan_sess) a7_scan_session_destroy(g_st.scan_sess);
    if (g_st.ai_chat) a7_ai_chat_destroy(g_st.ai_chat);
    a7_dict_unload_custom();
    free(g_st.last_y8);
    free(g_st.modal_buf);
    free(g_st.ai_stream_buf);
    free(g_st.ai_reason_buf);
    return rc;
}
