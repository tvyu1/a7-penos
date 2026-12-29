/*
 * A7-PenOS Example App: 扫词语音示例 (demo-scan-voice)
 *
 * Demonstrates the A7-PenOS App SDK v2 (liba7app + liba7hal):
 *  - Universal HyperOS/MIUIX pull-down shade (top-edge drag or tap status badge)
 *  - Mode 1 (扫词 / 搜题采集):
 *      * 100fps calibrated SC2356 capture thread feeding official RV1106 NPU
 *        libYoudaoStitch.so + optical strip stitching
 *      * Toggleable Multi-Line scanning (10s continuation window with countdown)
 *      * Toggleable Math scanning & format (关 / 数学纯 / LaTeX / Markdown)
 *      * Auto & explicit "标配图" (discontinuous figure placed right-aligned below text)
 *      * Live stitched image thumbnail & fullscreen viewer + auto PNG/JSON study bundle
 *  - Mode 2 (语音):
 *      * ALSA 16kHz mono streaming WAV recording + live RMS meter
 *      * Physical Voice key Push-To-Talk (>=300ms) + Native Slot-A Youdao WS ASR
 *        (zero API key out-of-the-box) + configurable OpenAI/Hook fallback + playback.
 */
#include "a7os/app.h"
#include "a7os/asr.h"
#include "a7os/audio.h"
#include "a7os/ocr.h"
#include "a7os/scan_session.h"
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

#define DEMO_THUMB_W       114
#define DEMO_THUMB_H       114
#define DEMO_MODAL_IMG_W   600
#define DEMO_MODAL_IMG_H   126
#define DEMO_WAV_PATH      "/tmp/a7_demo_voice.wav"
#define DEMO_MAX_REC_MS    15000u
#define DEMO_PTT_HOLD_MS   300u
#define DEMO_MAX_SCAN_FRM  400u

typedef enum {
    MODE_SCAN = 0,
    MODE_VOICE = 1,
} demo_mode_t;

typedef struct {
    a7_app_t      *app;
    demo_mode_t    mode;

    /* Topbar tabs */
    lv_obj_t      *tab_scan_btn;
    lv_obj_t      *tab_voice_btn;

    /* Mode pages */
    lv_obj_t      *page_scan;
    lv_obj_t      *page_voice;

    /* Dedicated 100fps scanner capture thread & state */
    pthread_mutex_t scan_mu;
    pthread_t       cap_thread;
    bool            cap_thread_active;
    volatile bool   cap_run;

    a7_scanner_t      *scanner;
    a7_ocr_t          *ocr;
    a7_ocr_config_t    ocr_cfg;
    a7_scan_session_t *scan_sess;
    a7_scan_options_t  scan_opt;

    uint16_t        thumb_buf[DEMO_THUMB_W * DEMO_THUMB_H];
    lv_image_dsc_t  thumb_dsc;
    uint16_t       *modal_buf;
    lv_image_dsc_t  modal_dsc;
    bool            showing_stitched_thumb;

    lv_obj_t       *scan_img;
    lv_obj_t       *scan_hint;
    lv_obj_t       *scan_pill;
    lv_obj_t       *scan_pill_lbl;
    lv_obj_t       *scan_meta_lbl;
    lv_obj_t       *scan_res_lbl;
    lv_obj_t       *btn_multi;
    lv_obj_t       *lbl_multi;
    lv_obj_t       *btn_tenline;
    lv_obj_t       *lbl_tenline;
    lv_obj_t       *btn_math;
    lv_obj_t       *lbl_math;
    lv_obj_t       *btn_fig;
    lv_obj_t       *lbl_fig;
    lv_obj_t       *btn_primary;
    lv_obj_t       *lbl_primary;
    lv_obj_t       *scan_led_btn;
    lv_obj_t       *scan_led_lbl;

    /* Fullscreen stitched image preview modal */
    lv_obj_t       *img_modal;
    lv_obj_t       *img_modal_pic;
    lv_obj_t       *img_modal_info;

    bool            scan_recording;
    bool            pen_down;
    bool            pending_pen_start;
    bool            scan_led_manual;
    uint32_t        scan_frames;
    uint32_t        last_w;
    uint32_t        last_h;
    uint8_t        *last_y8;
    size_t          last_y8_cap;
    bool            preview_dirty;
    uint64_t        last_preview_ms;

    /* Last finalized study payload (for thumbnail/modal viewing) */
    a7_study_payload_t last_payload;
    bool               has_payload;

    /* Voice UI & state */
    a7_asr_config_t asr_cfg;
    a7_audio_rec_t *rec;
    bool            voice_recording;
    bool            voice_has_wav;
    uint64_t        rec_start_ms;
    uint32_t        last_rec_dur_ms;

    bool            voice_key_down;
    uint64_t        voice_key_down_ms;
    bool            voice_key_ptt_started;

    lv_obj_t       *voice_btn;
    lv_obj_t       *voice_btn_lbl;
    lv_obj_t       *voice_bar;
    lv_obj_t       *voice_timer_lbl;
    lv_obj_t       *voice_meta_lbl;
    lv_obj_t       *voice_res_lbl;

    /* Background worker coordination (OCR / Finalize / ASR / Playback) */
    pthread_mutex_t mu;
    bool            ocr_busy;
    bool            stroke_done;
    bool            stroke_ok;
    a7_scan_stroke_t last_stroke_sum;
    bool            final_done;
    a7_study_payload_t pending_payload;
    bool            single_done;
    a7_ocr_result_t single_res;

    bool            asr_busy;
    bool            asr_done;
    a7_asr_result_t asr_res;

    bool            play_busy;
} demo_ctx_t;

static demo_ctx_t g_demo;

static const char *math_btn_text(const a7_scan_options_t *opt) {
    if (!opt->math_mode) return "数:关";
    switch (opt->format) {
    case A7_OCR_FORMAT_LATEX:    return "数:TeX";
    case A7_OCR_FORMAT_MARKDOWN: return "数:MD";
    case A7_OCR_FORMAT_PLAIN:
    default:                     return "数:纯";
    }
}

static void persist_scan_options(demo_ctx_t *d) {
    d->ocr_cfg.multi_line = d->scan_opt.multi_line;
    d->ocr_cfg.ten_line_mode = d->scan_opt.ten_line_mode;
    d->ocr_cfg.multi_line_window_ms = (int)d->scan_opt.window_ms;
    d->ocr_cfg.math_mode = d->scan_opt.math_mode;
    d->ocr_cfg.format = d->scan_opt.format;
    d->ocr_cfg.save_stitched_img = d->scan_opt.save_images;
    a7_scan_session_set_options(d->scan_sess, &d->scan_opt);
    (void)a7_ocr_config_save(A7OS_OCR_CONF_PATH, &d->ocr_cfg);
}

static void sync_scan_controls(demo_ctx_t *d) {
    if (d->btn_multi && d->lbl_multi) {
        lv_obj_set_style_bg_color(d->btn_multi,
                                  UI_COLOR(d->scan_opt.multi_line ? UI_COL_BLUE : UI_COL_SURFACE_HI), 0);
        lv_label_set_text(d->lbl_multi, d->scan_opt.multi_line ? "多行:开" : "多行");
    }
    if (d->btn_tenline && d->lbl_tenline) {
        lv_obj_set_style_bg_color(d->btn_tenline,
                                  UI_COLOR(d->scan_opt.ten_line_mode ? UI_COL_GREEN : UI_COL_SURFACE_HI), 0);
        lv_label_set_text(d->lbl_tenline, d->scan_opt.ten_line_mode ? "十行:开" : "十行");
    }
    if (d->btn_math && d->lbl_math) {
        lv_obj_set_style_bg_color(d->btn_math,
                                  UI_COLOR(d->scan_opt.math_mode ? UI_COL_INDIGO : UI_COL_SURFACE_HI), 0);
        lv_label_set_text(d->lbl_math, math_btn_text(&d->scan_opt));
    }
    if (d->btn_fig && d->lbl_fig) {
        bool fig_next = (a7_scan_session_get_next_kind(d->scan_sess) == A7_STRIP_KIND_FIGURE);
        lv_obj_set_style_bg_color(d->btn_fig,
                                  UI_COLOR(fig_next ? UI_COL_ORANGE : UI_COL_SURFACE_HI), 0);
        lv_label_set_text(d->lbl_fig, fig_next ? "下:图" : "配图");
    }
    if (d->btn_primary && d->lbl_primary) {
        bool pending = a7_scan_session_is_pending(d->scan_sess);
        lv_obj_set_style_bg_color(d->btn_primary,
                                  UI_COLOR(pending ? UI_COL_GREEN : UI_COL_BLUE), 0);
        lv_label_set_text(d->lbl_primary, pending ? "完成" : "单帧");
    }
}

static bool d_is_ocr_busy(demo_ctx_t *d) {
    pthread_mutex_lock(&d->mu);
    bool b = d->ocr_busy;
    pthread_mutex_unlock(&d->mu);
    return b;
}

static bool d_is_asr_busy(demo_ctx_t *d) {
    pthread_mutex_lock(&d->mu);
    bool b = d->asr_busy;
    pthread_mutex_unlock(&d->mu);
    return b;
}

static void update_status_badge(demo_ctx_t *d) {
    if (d->mode == MODE_SCAN) {
        if (d_is_ocr_busy(d)) {
            a7_app_set_status(d->app, "识别中", UI_COL_BLUE);
        } else if (d->scan_recording) {
            a7_app_set_status(d->app, "扫词中", UI_COL_GREEN);
        } else if (a7_scan_session_is_pending(d->scan_sess)) {
            a7_app_set_status(d->app, "多行续扫", UI_COL_ORANGE);
        } else if (d->ocr_cfg.provider == A7_OCR_PROVIDER_NPU_LOCAL) {
            if (a7_ocr_is_npu_ready(d->ocr)) {
                a7_app_set_status(d->app, "NPU就绪", UI_COL_GREEN);
            } else {
                a7_app_set_status(d->app, "缺NPU模型", UI_COL_ORANGE);
            }
        } else {
            a7_app_set_status(d->app, "云端OCR", UI_COL_BLUE);
        }
    } else {
        if (d_is_asr_busy(d)) {
            a7_app_set_status(d->app, "转写中", UI_COL_BLUE);
        } else if (d->voice_recording) {
            a7_app_set_status(d->app, "录音中", UI_COL_RED);
        } else if (d->asr_cfg.provider == A7_ASR_PROVIDER_YOUDAO_WS) {
            a7_app_set_status(d->app, "有道ASR", UI_COL_GREEN);
        } else if (a7_asr_config_is_ready(&d->asr_cfg)) {
            a7_app_set_status(d->app, "ASR就绪", UI_COL_GREEN);
        } else {
            a7_app_set_status(d->app, "仅录音", UI_COL_ORANGE);
        }
    }
}

static void sync_led_btn(demo_ctx_t *d) {
    bool on = a7_scanner_get_led() > 0;
    if (!d->scan_led_btn || !d->scan_led_lbl) return;
    lv_obj_set_style_bg_color(d->scan_led_btn,
                              UI_COLOR(on ? 0xD48806u : UI_COL_SURFACE_HI), 0);
    lv_label_set_text(d->scan_led_lbl, on ? "灯:开" : "灯:关");
}

static void set_scan_pill(demo_ctx_t *d, const char *txt, uint32_t bg) {
    if (!d->scan_pill || !d->scan_pill_lbl) return;
    lv_obj_set_style_bg_color(d->scan_pill, UI_COLOR(bg), 0);
    lv_label_set_text(d->scan_pill_lbl, txt);
}

static void sync_voice_btn(demo_ctx_t *d) {
    if (!d->voice_btn || !d->voice_btn_lbl) return;
    if (d->voice_recording) {
        lv_obj_set_style_bg_color(d->voice_btn, UI_COLOR(UI_COL_RED), 0);
        lv_label_set_text(d->voice_btn_lbl, "停止并识别");
    } else if (d_is_asr_busy(d)) {
        lv_obj_set_style_bg_color(d->voice_btn, UI_COLOR(UI_COL_INDIGO), 0);
        lv_label_set_text(d->voice_btn_lbl, "正在识别...");
    } else {
        lv_obj_set_style_bg_color(d->voice_btn, UI_COLOR(UI_COL_BLUE), 0);
        lv_label_set_text(d->voice_btn_lbl, "点按开始说话");
    }
}

/* Dedicated 100fps SC2356 capture & real-time optical stitch feeder */
static void *scanner_capture_thread(void *arg) {
    demo_ctx_t *d = (demo_ctx_t *)arg;
    while (d->cap_run) {
        a7_scanner_frame_t f;
        memset(&f, 0, sizeof(f));
        if (!a7_scanner_grab(d->scanner, &f, 30)) {
            continue;
        }

        bool is_rec = false;
        pthread_mutex_lock(&d->scan_mu);
        pthread_mutex_lock(&d->mu);
        bool busy = d->ocr_busy;
        pthread_mutex_unlock(&d->mu);
        is_rec = d->scan_recording && !busy;

        if (is_rec && d->scan_frames < DEMO_MAX_SCAN_FRM) {
            (void)a7_scan_session_push_y8(d->scan_sess, f.data, f.stride);
            d->scan_frames++;
        }

        uint64_t now = a7_app_now_ms();
        uint64_t pv_gap = is_rec ? 90u : 60u;
        if (now >= d->last_preview_ms + pv_gap) {
            size_t need = (size_t)f.width * (size_t)f.height;
            if (d->last_y8_cap < need) {
                uint8_t *nb = (uint8_t *)realloc(d->last_y8, need);
                if (nb) {
                    d->last_y8 = nb;
                    d->last_y8_cap = need;
                }
            }
            if (d->last_y8 && d->last_y8_cap >= need) {
                if (f.stride == f.width) {
                    memcpy(d->last_y8, f.data, need);
                } else {
                    for (uint32_t y = 0; y < f.height; y++) {
                        memcpy(d->last_y8 + (size_t)y * f.width,
                               f.data + (size_t)y * f.stride, f.width);
                    }
                }
                d->last_w = f.width;
                d->last_h = f.height;
                d->preview_dirty = true;
                d->last_preview_ms = now;
            }
        }
        pthread_mutex_unlock(&d->scan_mu);

        a7_scanner_release(d->scanner, &f);

        if (!is_rec) {
            usleep(40000); /* Idle preview ~20fps */
        }
    }
    return NULL;
}

static void ensure_scanner_started(demo_ctx_t *d) {
    if (d->scanner) return;
    d->scanner = a7_scanner_open(NULL);
    if (d->scanner && !a7_scanner_start(d->scanner)) {
        a7_scanner_close(d->scanner);
        d->scanner = NULL;
    }
    if (d->scanner) {
        d->cap_run = true;
        if (pthread_create(&d->cap_thread, NULL, scanner_capture_thread, d) == 0) {
            d->cap_thread_active = true;
        } else {
            d->cap_run = false;
        }
    } else if (d->scan_hint) {
        lv_label_set_text(d->scan_hint, "扫描头\n未就绪");
        lv_obj_remove_flag(d->scan_hint, LV_OBJ_FLAG_HIDDEN);
    }
}

static void stop_scanner(demo_ctx_t *d) {
    if (d->cap_thread_active) {
        d->cap_run = false;
        pthread_join(d->cap_thread, NULL);
        d->cap_thread_active = false;
    }
    if (d->scanner) {
        a7_scanner_close(d->scanner);
        d->scanner = NULL;
    }
    if (!d->scan_led_manual) {
        (void)a7_scanner_set_led(0);
    }
    sync_led_btn(d);
}

static void switch_mode(demo_ctx_t *d, demo_mode_t m) {
    d->mode = m;
    if (m == MODE_SCAN) {
        lv_obj_remove_flag(d->page_scan, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(d->page_voice, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_bg_color(d->tab_scan_btn, UI_COLOR(UI_COL_BLUE), 0);
        lv_obj_set_style_bg_color(d->tab_voice_btn, UI_COLOR(UI_COL_SURFACE), 0);
        ensure_scanner_started(d);
    } else {
        lv_obj_add_flag(d->page_scan, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(d->page_voice, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_bg_color(d->tab_scan_btn, UI_COLOR(UI_COL_SURFACE), 0);
        lv_obj_set_style_bg_color(d->tab_voice_btn, UI_COLOR(UI_COL_BLUE), 0);
        stop_scanner(d);
    }
    update_status_badge(d);
}

/* ---------------- Worker Threads ---------------- */

static void *stroke_finish_worker(void *arg) {
    demo_ctx_t *d = (demo_ctx_t *)arg;
    a7_scan_stroke_t sum;
    memset(&sum, 0, sizeof(sum));
    bool ok = a7_scan_session_end_stroke(d->scan_sess, a7_app_now_ms(), &sum);

    bool do_final = ok && (!d->scan_opt.multi_line ||
                           a7_scan_session_stroke_count(d->scan_sess) >= A7_SCAN_MAX_STROKES);
    a7_study_payload_t *pl = NULL;
    if (do_final) {
        pl = (a7_study_payload_t *)calloc(1, sizeof(*pl));
        if (pl) {
            (void)a7_scan_session_finalize(d->scan_sess, pl);
        }
    }

    pthread_mutex_lock(&d->mu);
    d->ocr_busy = false;
    if (do_final) {
        a7_study_payload_free(&d->pending_payload);
        if (pl) {
            d->pending_payload = *pl;
        } else {
            memset(&d->pending_payload, 0, sizeof(d->pending_payload));
            snprintf(d->pending_payload.error, sizeof(d->pending_payload.error), "out of memory");
        }
        d->final_done = true;
    } else {
        d->last_stroke_sum = sum;
        d->stroke_ok = ok;
        d->stroke_done = true;
    }
    pthread_mutex_unlock(&d->mu);
    free(pl);
    return NULL;
}

static void *session_finalize_worker(void *arg) {
    demo_ctx_t *d = (demo_ctx_t *)arg;
    a7_study_payload_t *pl = (a7_study_payload_t *)calloc(1, sizeof(*pl));
    if (!pl) {
        pthread_mutex_lock(&d->mu);
        a7_study_payload_free(&d->pending_payload);
        memset(&d->pending_payload, 0, sizeof(d->pending_payload));
        snprintf(d->pending_payload.error, sizeof(d->pending_payload.error), "out of memory");
        d->ocr_busy = false;
        d->final_done = true;
        pthread_mutex_unlock(&d->mu);
        return NULL;
    }
    (void)a7_scan_session_finalize(d->scan_sess, pl);

    pthread_mutex_lock(&d->mu);
    a7_study_payload_free(&d->pending_payload);
    d->pending_payload = *pl;
    d->ocr_busy = false;
    d->final_done = true;
    pthread_mutex_unlock(&d->mu);
    free(pl);
    return NULL;
}

typedef struct {
    demo_ctx_t *d;
    uint8_t    *buf;
    uint32_t    w;
    uint32_t    h;
} single_ocr_job_t;

static void *ocr_single_worker(void *arg) {
    single_ocr_job_t *job = (single_ocr_job_t *)arg;
    demo_ctx_t *d = job->d;
    a7_ocr_set_options(d->ocr, d->scan_opt.multi_line, d->scan_opt.math_mode, d->scan_opt.format);
    a7_ocr_result_t *res = (a7_ocr_result_t *)calloc(1, sizeof(*res));
    if (res) {
        (void)a7_ocr_recognize_y8(d->ocr, job->buf, job->w, job->h, job->w, res);
    }
    free(job->buf);
    free(job);

    pthread_mutex_lock(&d->mu);
    if (res) {
        d->single_res = *res;
    } else {
        memset(&d->single_res, 0, sizeof(d->single_res));
        snprintf(d->single_res.error, sizeof(d->single_res.error), "out of memory");
    }
    d->ocr_busy = false;
    d->single_done = true;
    pthread_mutex_unlock(&d->mu);
    free(res);
    return NULL;
}

static void *asr_worker(void *arg) {
    demo_ctx_t *d = (demo_ctx_t *)arg;
    a7_asr_config_t cfg;
    (void)a7_asr_config_load(A7OS_ASR_CONF_PATH, &cfg);
    a7_asr_result_t *res = (a7_asr_result_t *)calloc(1, sizeof(*res));
    if (res) {
        (void)a7_asr_recognize_wav(&cfg, DEMO_WAV_PATH, res);
    }

    pthread_mutex_lock(&d->mu);
    d->asr_cfg = cfg;
    if (res) {
        d->asr_res = *res;
    } else {
        memset(&d->asr_res, 0, sizeof(d->asr_res));
        snprintf(d->asr_res.error, sizeof(d->asr_res.error), "out of memory");
    }
    d->asr_busy = false;
    d->asr_done = true;
    pthread_mutex_unlock(&d->mu);
    free(res);
    return NULL;
}

static void *play_worker(void *arg) {
    demo_ctx_t *d = (demo_ctx_t *)arg;
    (void)a7_audio_play_wav(DEMO_WAV_PATH);
    pthread_mutex_lock(&d->mu);
    d->play_busy = false;
    pthread_mutex_unlock(&d->mu);
    return NULL;
}

/* ---------------- Scan Actions ---------------- */

static void trigger_session_finalize(demo_ctx_t *d) {
    pthread_mutex_lock(&d->mu);
    bool busy = d->ocr_busy;
    if (!busy && !d->scan_recording && a7_scan_session_is_pending(d->scan_sess)) {
        d->ocr_busy = true;
    } else {
        busy = true;
    }
    pthread_mutex_unlock(&d->mu);
    if (busy) return;
    set_scan_pill(d, "合成拼图...", UI_COL_BLUE);
    update_status_badge(d);

    pthread_t th;
    if (pthread_create(&th, NULL, session_finalize_worker, d) == 0) {
        pthread_detach(th);
    } else {
        pthread_mutex_lock(&d->mu);
        d->ocr_busy = false;
        pthread_mutex_unlock(&d->mu);
    }
}

static void start_pen_scan(demo_ctx_t *d) {
    if (d->scan_recording) return;
    if (d->mode != MODE_SCAN) {
        switch_mode(d, MODE_SCAN);
    }
    ensure_scanner_started(d);
    if (!d->scanner) {
        a7_app_toast(d->app, "扫描头未就绪", 1500);
        return;
    }

    /* Always light the LED immediately on pen press for 0ms tactile feedback */
    d->showing_stitched_thumb = false;
    (void)a7_scanner_set_led(255);
    sync_led_btn(d);

    /* If previous stroke's NPU OCR is still finishing, queue auto-start as soon as
     * ocr_busy clears instead of silently dropping the pen press! */
    pthread_mutex_lock(&d->mu);
    bool busy = d->ocr_busy;
    pthread_mutex_unlock(&d->mu);
    if (busy) {
        d->pending_pen_start = true;
        set_scan_pill(d, "接续扫词...", UI_COL_GREEN);
        return;
    }

    pthread_mutex_lock(&d->scan_mu);
    uint32_t w = d->last_w ? d->last_w : 288u;
    uint32_t h = d->last_h ? d->last_h : 360u;
    bool ok = a7_scan_session_begin_stroke(d->scan_sess, w, h);
    if (ok) {
        d->scan_frames = 0;
        d->scan_recording = true;
    }
    pthread_mutex_unlock(&d->scan_mu);

    if (!ok) {
        a7_app_toast(d->app, a7_ocr_last_error(d->ocr), 2000);
        if (!d->scan_led_manual) {
            (void)a7_scanner_set_led(0);
            sync_led_btn(d);
        }
        return;
    }

    set_scan_pill(d, "100fps扫词...", UI_COL_GREEN);
    update_status_badge(d);
}

static void finish_pen_scan(demo_ctx_t *d) {
    pthread_mutex_lock(&d->scan_mu);
    if (!d->scan_recording) {
        pthread_mutex_unlock(&d->scan_mu);
        return;
    }
    d->scan_recording = false;
    pthread_mutex_lock(&d->mu);
    d->ocr_busy = true;
    pthread_mutex_unlock(&d->mu);
    pthread_mutex_unlock(&d->scan_mu);

    if (!d->scan_led_manual) {
        (void)a7_scanner_set_led(0);
        sync_led_btn(d);
    }

    set_scan_pill(d, "拼接识别...", UI_COL_BLUE);
    update_status_badge(d);

    pthread_t th;
    if (pthread_create(&th, NULL, stroke_finish_worker, d) == 0) {
        pthread_detach(th);
    } else {
        pthread_mutex_lock(&d->mu);
        d->ocr_busy = false;
        pthread_mutex_unlock(&d->mu);
        set_scan_pill(d, "等待压笔", UI_COL_SURFACE_HI);
        update_status_badge(d);
    }
}

static void on_primary_scan_clicked(lv_event_t *e) {
    demo_ctx_t *d = (demo_ctx_t *)lv_event_get_user_data(e);
    if (d_is_ocr_busy(d) || d->scan_recording) return;

    if (a7_scan_session_is_pending(d->scan_sess)) {
        trigger_session_finalize(d);
        return;
    }

    pthread_mutex_lock(&d->scan_mu);
    if (!d->last_y8 || d->last_w == 0 || d->last_h == 0) {
        pthread_mutex_unlock(&d->scan_mu);
        a7_app_toast(d->app, "尚未获取到扫描帧", 1500);
        return;
    }
    uint32_t w = d->last_w, h = d->last_h;
    size_t sz = (size_t)w * (size_t)h;
    uint8_t *copy = (uint8_t *)malloc(sz);
    if (copy) memcpy(copy, d->last_y8, sz);
    pthread_mutex_unlock(&d->scan_mu);

    single_ocr_job_t *job = (single_ocr_job_t *)calloc(1, sizeof(*job));
    if (!job || !copy) {
        free(job);
        free(copy);
        return;
    }
    job->d = d;
    job->buf = copy;
    job->w = w;
    job->h = h;

    pthread_mutex_lock(&d->mu);
    d->ocr_busy = true;
    pthread_mutex_unlock(&d->mu);
    set_scan_pill(d, "单帧识别...", UI_COL_BLUE);
    update_status_badge(d);

    pthread_t th;
    if (pthread_create(&th, NULL, ocr_single_worker, job) == 0) {
        pthread_detach(th);
    } else {
        free(copy);
        free(job);
        pthread_mutex_lock(&d->mu);
        d->ocr_busy = false;
        pthread_mutex_unlock(&d->mu);
    }
}

static void on_multi_toggle_clicked(lv_event_t *e) {
    demo_ctx_t *d = (demo_ctx_t *)lv_event_get_user_data(e);
    if (d->scan_recording || d_is_ocr_busy(d)) return;
    d->scan_opt.multi_line = !d->scan_opt.multi_line;
    persist_scan_options(d);
    sync_scan_controls(d);
    const char *tip = d->scan_opt.multi_line
                          ? (d->scan_opt.ten_line_mode
                                 ? "多行+十行共存: 10s续扫 · 自动裁重叠 · 过滤重复"
                                 : "多行续扫:开 (10s续扫 · 自动去重 · 配图右对齐)")
                          : (d->scan_opt.ten_line_mode
                                 ? "多行:关 (单次一目十行全识)"
                                 : "已切回单行速扫");
    a7_app_toast(d->app, tip, 1600);
}

static void on_tenline_toggle_clicked(lv_event_t *e) {
    demo_ctx_t *d = (demo_ctx_t *)lv_event_get_user_data(e);
    if (d->scan_recording || d_is_ocr_busy(d)) return;
    d->scan_opt.ten_line_mode = !d->scan_opt.ten_line_mode;
    persist_scan_options(d);
    sync_scan_controls(d);
    const char *tip = d->scan_opt.ten_line_mode
                          ? (d->scan_opt.multi_line
                                 ? "一目十行+多行: 全行识别 · 跨扫裁重叠 · 留缩进"
                                 : "一目十行:开 (视野多行全识 · 可与多行同时开)")
                          : (d->scan_opt.multi_line
                                 ? "十行:关 (保留多行10s续扫)"
                                 : "十行:关 (单行中心识别)");
    a7_app_toast(d->app, tip, 1600);
}

static void on_math_toggle_clicked(lv_event_t *e) {
    demo_ctx_t *d = (demo_ctx_t *)lv_event_get_user_data(e);
    if (d->scan_recording || d_is_ocr_busy(d)) return;
    /* Cycle: Off -> Plain Math -> LaTeX -> Markdown -> Off */
    if (!d->scan_opt.math_mode) {
        d->scan_opt.math_mode = true;
        d->scan_opt.format = A7_OCR_FORMAT_PLAIN;
    } else if (d->scan_opt.format == A7_OCR_FORMAT_PLAIN) {
        d->scan_opt.format = A7_OCR_FORMAT_LATEX;
    } else if (d->scan_opt.format == A7_OCR_FORMAT_LATEX) {
        d->scan_opt.format = A7_OCR_FORMAT_MARKDOWN;
    } else {
        d->scan_opt.math_mode = false;
        d->scan_opt.format = A7_OCR_FORMAT_PLAIN;
    }
    persist_scan_options(d);
    sync_scan_controls(d);
    char msg[64];
    snprintf(msg, sizeof(msg), "数学扫描: %s", math_btn_text(&d->scan_opt));
    a7_app_toast(d->app, msg, 1300);
}

static void on_fig_mark_clicked(lv_event_t *e) {
    demo_ctx_t *d = (demo_ctx_t *)lv_event_get_user_data(e);
    if (d->scan_recording || d_is_ocr_busy(d)) return;
    bool cur = (a7_scan_session_get_next_kind(d->scan_sess) == A7_STRIP_KIND_FIGURE);
    if (!cur && !d->scan_opt.multi_line) {
        d->scan_opt.multi_line = true;
        persist_scan_options(d);
    }
    a7_scan_session_set_next_kind(d->scan_sess, cur ? A7_STRIP_KIND_AUTO : A7_STRIP_KIND_FIGURE);
    sync_scan_controls(d);
    a7_app_toast(d->app, cur ? "已恢复自动识别行/图" : "下一条将作为配图拼接至右对齐下部", 1500);
}

static void on_led_clicked(lv_event_t *e) {
    demo_ctx_t *d = (demo_ctx_t *)lv_event_get_user_data(e);
    bool next = !(a7_scanner_get_led() > 0);
    d->scan_led_manual = next;
    (void)a7_scanner_set_led(next ? 255 : 0);
    sync_led_btn(d);
}

static void on_scan_clear_clicked(lv_event_t *e) {
    demo_ctx_t *d = (demo_ctx_t *)lv_event_get_user_data(e);
    if (d_is_ocr_busy(d) || d->scan_recording) return;
    a7_scan_session_reset(d->scan_sess);
    d->showing_stitched_thumb = false;
    sync_scan_controls(d);
    set_scan_pill(d, "等待压笔", UI_COL_SURFACE_HI);
    if (d->scan_res_lbl) {
        lv_label_set_text(d->scan_res_lbl, "按压笔头扫纸面文字/公式；多行模式下10秒内可续扫与附扫配图");
        lv_obj_set_style_text_color(d->scan_res_lbl, UI_COLOR(UI_COL_MUTED), 0);
    }
    update_status_badge(d);
}

static void on_img_modal_close(lv_event_t *e) {
    demo_ctx_t *d = (demo_ctx_t *)lv_event_get_user_data(e);
    if (d->img_modal) lv_obj_add_flag(d->img_modal, LV_OBJ_FLAG_HIDDEN);
}

static void on_view_card_clicked(lv_event_t *e) {
    demo_ctx_t *d = (demo_ctx_t *)lv_event_get_user_data(e);
    if (!d->has_payload || !d->last_payload.stitched_img.data || !d->modal_buf || !d->img_modal) {
        a7_app_toast(d->app, "暂无已拼接图片，请先压笔滑动扫描", 1400);
        return;
    }
    a7_scan_gray_to_rgb565_fit(d->last_payload.stitched_img.data,
                               d->last_payload.stitched_img.w,
                               d->last_payload.stitched_img.h,
                               d->modal_buf, DEMO_MODAL_IMG_W, DEMO_MODAL_IMG_H,
                               0x10A2u);
    lv_obj_invalidate(d->img_modal_pic);
    if (d->img_modal_info) {
        lv_label_set_text_fmt(d->img_modal_info,
                              "拼图 %ux%u · %u行+%u图 · %s（轻点关闭）",
                              d->last_payload.stitched_img.w,
                              d->last_payload.stitched_img.h,
                              d->last_payload.text_line_count,
                              d->last_payload.figure_count,
                              d->last_payload.image_png_path[0] ? d->last_payload.image_png_path : "仅内存");
    }
    lv_obj_remove_flag(d->img_modal, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(d->img_modal);
}

/* ---------------- Voice Actions ---------------- */

static void start_asr_job(demo_ctx_t *d) {
    if (!d->voice_has_wav) return;
    pthread_mutex_lock(&d->mu);
    if (d->asr_busy) {
        pthread_mutex_unlock(&d->mu);
        return;
    }
    d->asr_busy = true;
    pthread_mutex_unlock(&d->mu);
    sync_voice_btn(d);
    update_status_badge(d);

    pthread_t th;
    if (pthread_create(&th, NULL, asr_worker, d) == 0) {
        pthread_detach(th);
    } else {
        pthread_mutex_lock(&d->mu);
        d->asr_busy = false;
        pthread_mutex_unlock(&d->mu);
        sync_voice_btn(d);
        update_status_badge(d);
    }
}

static void start_voice_rec(demo_ctx_t *d) {
    if (d->voice_recording || d_is_asr_busy(d)) return;
    if (d->mode != MODE_VOICE) {
        switch_mode(d, MODE_VOICE);
    }
    d->rec = a7_audio_rec_start(DEMO_WAV_PATH, 16000);
    if (!d->rec) {
        a7_app_toast(d->app, "麦克风打开失败", 1600);
        return;
    }
    d->voice_recording = true;
    d->rec_start_ms = a7_app_now_ms();
    if (d->voice_bar) lv_bar_set_value(d->voice_bar, 5, LV_ANIM_OFF);
    if (d->voice_timer_lbl) lv_label_set_text(d->voice_timer_lbl, "00:00.0 / 15.0s");
    sync_voice_btn(d);
    update_status_badge(d);
}

static void stop_voice_rec_and_recognize(demo_ctx_t *d) {
    if (!d->voice_recording || !d->rec) return;
    uint32_t dur_ms = 0;
    bool ok = a7_audio_rec_stop(d->rec, &dur_ms);
    d->rec = NULL;
    d->voice_recording = false;
    d->last_rec_dur_ms = dur_ms;
    if (d->voice_bar) lv_bar_set_value(d->voice_bar, 0, LV_ANIM_OFF);

    if (!ok || dur_ms < 200u) {
        sync_voice_btn(d);
        update_status_badge(d);
        a7_app_toast(d->app, "录音过短，请重试", 1400);
        return;
    }

    d->voice_has_wav = true;
    start_asr_job(d);
}

static void on_voice_btn_clicked(lv_event_t *e) {
    demo_ctx_t *d = (demo_ctx_t *)lv_event_get_user_data(e);
    if (d_is_asr_busy(d)) return;
    if (d->voice_recording) {
        stop_voice_rec_and_recognize(d);
    } else {
        start_voice_rec(d);
    }
}

static void on_play_clicked(lv_event_t *e) {
    demo_ctx_t *d = (demo_ctx_t *)lv_event_get_user_data(e);
    if (d->voice_recording || !d->voice_has_wav) {
        a7_app_toast(d->app, "暂无可回放录音", 1300);
        return;
    }
    pthread_mutex_lock(&d->mu);
    if (d->play_busy) {
        pthread_mutex_unlock(&d->mu);
        return;
    }
    d->play_busy = true;
    pthread_mutex_unlock(&d->mu);

    pthread_t th;
    if (pthread_create(&th, NULL, play_worker, d) == 0) {
        pthread_detach(th);
        a7_app_toast(d->app, "正在回放录音...", 1200);
    } else {
        pthread_mutex_lock(&d->mu);
        d->play_busy = false;
        pthread_mutex_unlock(&d->mu);
    }
}

static void on_retry_asr_clicked(lv_event_t *e) {
    demo_ctx_t *d = (demo_ctx_t *)lv_event_get_user_data(e);
    if (!d->voice_has_wav) {
        a7_app_toast(d->app, "请先录制语音", 1300);
        return;
    }
    start_asr_job(d);
}

static void on_voice_clear_clicked(lv_event_t *e) {
    demo_ctx_t *d = (demo_ctx_t *)lv_event_get_user_data(e);
    if (d->voice_res_lbl) {
        lv_label_set_text(d->voice_res_lbl, "按住物理语音键或点左侧按钮说话");
        lv_obj_set_style_text_color(d->voice_res_lbl, UI_COLOR(UI_COL_MUTED), 0);
    }
}

static void on_tab_scan_clicked(lv_event_t *e) {
    demo_ctx_t *d = (demo_ctx_t *)lv_event_get_user_data(e);
    if (!d->voice_recording) switch_mode(d, MODE_SCAN);
}

static void on_tab_voice_clicked(lv_event_t *e) {
    demo_ctx_t *d = (demo_ctx_t *)lv_event_get_user_data(e);
    if (!d->scan_recording) switch_mode(d, MODE_VOICE);
}

/* ---------------- App Callbacks ---------------- */

static void on_app_key(a7_app_t *app, a7_key_event_t ev, void *ud) {
    demo_ctx_t *d = (demo_ctx_t *)ud;
    switch (ev) {
    case A7_KEY_SCAN_DOWN:
        d->pen_down = true;
        start_pen_scan(d);
        break;
    case A7_KEY_SCAN_UP:
        d->pen_down = false;
        if (d->pending_pen_start && !d->scan_recording) {
            d->pending_pen_start = false;
            if (!d->scan_led_manual) {
                (void)a7_scanner_set_led(0);
                sync_led_btn(d);
            }
        } else {
            finish_pen_scan(d);
        }
        break;
    case A7_KEY_VOICE_DOWN:
        d->voice_key_down = true;
        d->voice_key_down_ms = a7_app_now_ms();
        d->voice_key_ptt_started = false;
        break;
    case A7_KEY_VOICE_UP:
        if (d->voice_key_ptt_started) {
            stop_voice_rec_and_recognize(d);
        } else if (d->voice_key_down && !d->voice_recording && !d->scan_recording) {
            if (d->img_modal && !lv_obj_has_flag(d->img_modal, LV_OBJ_FLAG_HIDDEN)) {
                lv_obj_add_flag(d->img_modal, LV_OBJ_FLAG_HIDDEN);
            } else {
                a7_app_quit(app);
            }
        }
        d->voice_key_down = false;
        d->voice_key_ptt_started = false;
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
    demo_ctx_t *d = (demo_ctx_t *)ud;

    if (d->voice_key_down && !d->voice_key_ptt_started &&
        (now_ms - d->voice_key_down_ms) >= DEMO_PTT_HOLD_MS) {
        d->voice_key_ptt_started = true;
        start_voice_rec(d);
    }

    /* Update viewfinder thumbnail (unless displaying finalized stitched preview) */
    if (d->mode == MODE_SCAN) {
        bool refresh_pv = false;
        bool is_rec = false;
        uint32_t frames = 0;

        pthread_mutex_lock(&d->scan_mu);
        is_rec = d->scan_recording;
        frames = d->scan_frames;
        if (!d->showing_stitched_thumb && d->preview_dirty &&
            d->last_y8 && d->last_w > 0 && d->last_h > 0) {
            a7_scanner_y8_to_rgb565_thumb(d->last_y8, d->last_w, d->last_h, d->last_w,
                                          d->thumb_buf, DEMO_THUMB_W, DEMO_THUMB_H);
            d->preview_dirty = false;
            refresh_pv = true;
        }
        pthread_mutex_unlock(&d->scan_mu);

        if (refresh_pv) {
            if (d->scan_hint) lv_obj_add_flag(d->scan_hint, LV_OBJ_FLAG_HIDDEN);
            if (d->scan_img) {
                lv_obj_remove_flag(d->scan_img, LV_OBJ_FLAG_HIDDEN);
                lv_obj_invalidate(d->scan_img);
            }
            if (is_rec && frames > 0) {
                char pbuf[32];
                snprintf(pbuf, sizeof(pbuf), "扫词 %u帧", frames);
                set_scan_pill(d, pbuf, UI_COL_GREEN);
            }
        }

        /* 10s multi-line continuation countdown & auto-finalize */
        if (!d_is_ocr_busy(d) && !d->scan_recording && !d->pen_down && !d->pending_pen_start &&
            a7_scan_session_is_pending(d->scan_sess)) {
            uint32_t rem = a7_scan_session_remaining_ms(d->scan_sess, now_ms);
            if (rem == 0u) {
                trigger_session_finalize(d);
            } else {
                char pbuf[32];
                snprintf(pbuf, sizeof(pbuf), "续扫 %u.%us", rem / 1000u, (rem % 1000u) / 100u);
                set_scan_pill(d, pbuf, UI_COL_ORANGE);
            }
        }
    }

    /* Streaming ALSA recording step */
    if (d->voice_recording && d->rec) {
        int rms = 0;
        int n = a7_audio_rec_step(d->rec, 2, &rms);
        if (n > 0 && d->voice_bar) {
            lv_bar_set_value(d->voice_bar, rms, LV_ANIM_OFF);
        }
        uint64_t el = (now_ms >= d->rec_start_ms) ? (now_ms - d->rec_start_ms) : 0u;
        if (d->voice_timer_lbl) {
            lv_label_set_text_fmt(d->voice_timer_lbl, "00:%02u.%u / 15.0s",
                                  (unsigned)(el / 1000u), (unsigned)((el % 1000u) / 100u));
        }
        if (el >= DEMO_MAX_REC_MS) {
            stop_voice_rec_and_recognize(d);
        }
    }

    /* Poll intermediate multi-line stroke completion */
    bool got_stroke = false;
    bool stroke_ok = false;
    a7_scan_stroke_t *ssum = NULL;
    pthread_mutex_lock(&d->mu);
    if (d->stroke_done) {
        ssum = (a7_scan_stroke_t *)calloc(1, sizeof(*ssum));
        if (ssum) {
            *ssum = d->last_stroke_sum;
        }
        stroke_ok = d->stroke_ok;
        d->stroke_done = false;
        got_stroke = true;
    }
    pthread_mutex_unlock(&d->mu);

    if (got_stroke) {
        sync_scan_controls(d);
        uint32_t cnt = a7_scan_session_stroke_count(d->scan_sess);
        if (stroke_ok && ssum && ssum->dup_skipped) {
            a7_app_toast(d->app, "已过滤重复扫描，可继续扫下一行", 1400);
            if (d->scan_meta_lbl) {
                lv_label_set_text_fmt(d->scan_meta_lbl,
                                      "多行续扫中 · 已扫%u条(刚过滤重复) · 10s内继续或点完成",
                                      cnt);
            }
        } else if (stroke_ok && ssum) {
            if (d->scan_meta_lbl) {
                lv_label_set_text_fmt(d->scan_meta_lbl,
                                      "多行续扫中 · 已扫%u条(%s %ux%u) · 10s内继续或点完成",
                                      cnt, a7_strip_kind_name(ssum->kind), ssum->img.w, ssum->img.h);
            }
            if (d->scan_res_lbl) {
                const char *txt = ssum->fmt_text[0] ? ssum->fmt_text :
                                  (ssum->raw_text[0] ? ssum->raw_text : "[已捕获配图，将右对齐至下部]");
                lv_label_set_text(d->scan_res_lbl, txt);
                lv_obj_set_style_text_color(d->scan_res_lbl, UI_COLOR(UI_COL_TEXT), 0);
            }
        } else {
            a7_app_toast(d->app, "本次扫描为空，已忽略", 1200);
        }
        free(ssum);
        update_status_badge(d);
    }

    /* Poll finalized study payload */
    bool got_final = false;
    a7_study_payload_t *pl = NULL;
    pthread_mutex_lock(&d->mu);
    if (d->final_done) {
        pl = (a7_study_payload_t *)calloc(1, sizeof(*pl));
        if (pl) {
            *pl = d->pending_payload;
            memset(&d->pending_payload, 0, sizeof(d->pending_payload));
            d->final_done = false;
            got_final = true;
        }
    }
    pthread_mutex_unlock(&d->mu);

    if (got_final && pl) {
        a7_study_payload_free(&d->last_payload);
        d->last_payload = *pl;
        d->has_payload = pl->ok;
        sync_scan_controls(d);

        if (pl->stitched_img.data && pl->stitched_img.w > 0 && pl->stitched_img.h > 0) {
            a7_scan_gray_to_rgb565_fit(pl->stitched_img.data, pl->stitched_img.w, pl->stitched_img.h,
                                       d->thumb_buf, DEMO_THUMB_W, DEMO_THUMB_H, 0x10A2u);
            d->showing_stitched_thumb = true;
            if (d->scan_hint) lv_obj_add_flag(d->scan_hint, LV_OBJ_FLAG_HIDDEN);
            if (d->scan_img) {
                lv_obj_remove_flag(d->scan_img, LV_OBJ_FLAG_HIDDEN);
                lv_obj_invalidate(d->scan_img);
            }
            set_scan_pill(d, "点看拼图", UI_COL_BLUE);
        } else {
            set_scan_pill(d, "等待压笔", UI_COL_SURFACE_HI);
        }

        if (d->scan_meta_lbl) {
            lv_label_set_text_fmt(d->scan_meta_lbl,
                                  "%s · %u行+%u图 · %ux%u · %ums",
                                  a7_ocr_format_name(pl->format),
                                  pl->text_line_count, pl->figure_count,
                                  pl->stitched_img.w, pl->stitched_img.h, pl->elapsed_ms);
        }
        if (d->scan_res_lbl) {
            if (pl->ok && pl->formatted_text[0] != '\0') {
                lv_label_set_text(d->scan_res_lbl, pl->formatted_text);
                lv_obj_set_style_text_color(d->scan_res_lbl, UI_COLOR(UI_COL_TEXT), 0);
            } else {
                lv_label_set_text(d->scan_res_lbl, pl->error[0] ? pl->error : "未识别到文字，请重试");
                lv_obj_set_style_text_color(d->scan_res_lbl, UI_COLOR(UI_COL_ORANGE), 0);
            }
        }
        free(pl);
        update_status_badge(d);
    }

    /* Poll single-frame OCR completion */
    bool got_single = false;
    a7_ocr_result_t *sres = NULL;
    pthread_mutex_lock(&d->mu);
    if (d->single_done) {
        sres = (a7_ocr_result_t *)malloc(sizeof(*sres));
        if (sres) {
            *sres = d->single_res;
            d->single_done = false;
            got_single = true;
        }
    }
    pthread_mutex_unlock(&d->mu);

    if (got_single && sres) {
        set_scan_pill(d, "等待压笔", UI_COL_SURFACE_HI);
        if (d->scan_meta_lbl) {
            lv_label_set_text_fmt(d->scan_meta_lbl, "%s(%s) · 单帧 · %ums",
                                  sres->provider_name[0] ? sres->provider_name : "OCR",
                                  a7_ocr_format_name(sres->format), sres->elapsed_ms);
        }
        if (d->scan_res_lbl) {
            if (sres->ok && sres->text[0] != '\0') {
                lv_label_set_text(d->scan_res_lbl, sres->text);
                lv_obj_set_style_text_color(d->scan_res_lbl, UI_COLOR(UI_COL_TEXT), 0);
            } else {
                lv_label_set_text(d->scan_res_lbl, sres->error[0] ? sres->error : "未识别到文字");
                lv_obj_set_style_text_color(d->scan_res_lbl, UI_COLOR(UI_COL_ORANGE), 0);
            }
        }
        free(sres);
        update_status_badge(d);
    }

    /* If user pressed pen while previous OCR was busy, seamlessly begin recording now */
    if (d->pen_down && d->pending_pen_start && !d_is_ocr_busy(d) && !d->scan_recording) {
        d->pending_pen_start = false;
        start_pen_scan(d);
    }

    /* Poll ASR worker completion */
    bool got_asr = false;
    a7_asr_result_t *ares = NULL;
    pthread_mutex_lock(&d->mu);
    if (d->asr_done) {
        ares = (a7_asr_result_t *)malloc(sizeof(*ares));
        if (ares) {
            *ares = d->asr_res;
            d->asr_done = false;
            got_asr = true;
        }
    }
    pthread_mutex_unlock(&d->mu);

    if (got_asr && ares) {
        sync_voice_btn(d);
        if (d->voice_meta_lbl) {
            lv_label_set_text_fmt(d->voice_meta_lbl, "%s · %.1fs · %ums",
                                  ares->provider_name[0] ? ares->provider_name : "ASR",
                                  (double)d->last_rec_dur_ms / 1000.0, ares->elapsed_ms);
        }
        if (d->voice_res_lbl) {
            if (ares->ok && ares->text[0] != '\0') {
                lv_label_set_text(d->voice_res_lbl, ares->text);
                lv_obj_set_style_text_color(d->voice_res_lbl, UI_COLOR(UI_COL_TEXT), 0);
            } else {
                lv_label_set_text(d->voice_res_lbl, ares->error[0] ? ares->error : "识别失败");
                lv_obj_set_style_text_color(d->voice_res_lbl, UI_COLOR(UI_COL_ORANGE), 0);
            }
        }
        free(ares);
        update_status_badge(d);
    }
}

/* ---------------- UI Builders ---------------- */

static lv_obj_t *make_action_btn(lv_obj_t *parent, const char *txt, uint32_t bg,
                                 lv_event_cb_t cb, void *ud, lv_obj_t **out_lbl) {
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_height(btn, 28);
    lv_obj_set_flex_grow(btn, 1);
    ui_style_button(btn, bg, UI_COL_TEXT, 14);
    lv_obj_set_style_pad_hor(btn, 4, 0);
    ui_anim_bind_press_feedback(btn);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, ud);
    lv_obj_t *lbl = lv_label_create(btn);
    lv_label_set_text(lbl, txt);
    lv_obj_set_style_text_font(lbl, UI_FONT_14, 0);
    lv_obj_center(lbl);
    if (out_lbl) *out_lbl = lbl;
    return btn;
}

static void build_ui(demo_ctx_t *d) {
    lv_obj_t *tc = a7_app_topbar_center(d->app);
    d->tab_scan_btn = lv_button_create(tc);
    lv_obj_set_size(d->tab_scan_btn, 72, 22);
    ui_style_button(d->tab_scan_btn, UI_COL_BLUE, UI_COL_TEXT, 11);
    lv_obj_add_event_cb(d->tab_scan_btn, on_tab_scan_clicked, LV_EVENT_CLICKED, d);
    lv_obj_t *tsl = lv_label_create(d->tab_scan_btn);
    lv_label_set_text(tsl, "扫词");
    lv_obj_set_style_text_font(tsl, UI_FONT_14, 0);
    lv_obj_center(tsl);

    d->tab_voice_btn = lv_button_create(tc);
    lv_obj_set_size(d->tab_voice_btn, 72, 22);
    ui_style_button(d->tab_voice_btn, UI_COL_SURFACE, UI_COL_TEXT, 11);
    lv_obj_add_event_cb(d->tab_voice_btn, on_tab_voice_clicked, LV_EVENT_CLICKED, d);
    lv_obj_t *tvl = lv_label_create(d->tab_voice_btn);
    lv_label_set_text(tvl, "语音");
    lv_obj_set_style_text_font(tvl, UI_FONT_14, 0);
    lv_obj_center(tvl);

    lv_obj_t *body = a7_app_content(d->app);

    /* ===== Page 1: Scan OCR & Study Capture ===== */
    memset(&d->thumb_dsc, 0, sizeof(d->thumb_dsc));
    d->thumb_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    d->thumb_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    d->thumb_dsc.header.w = DEMO_THUMB_W;
    d->thumb_dsc.header.h = DEMO_THUMB_H;
    d->thumb_dsc.header.stride = DEMO_THUMB_W * 2;
    d->thumb_dsc.data_size = sizeof(d->thumb_buf);
    d->thumb_dsc.data = (const uint8_t *)d->thumb_buf;

    d->modal_buf = (uint16_t *)calloc((size_t)DEMO_MODAL_IMG_W * DEMO_MODAL_IMG_H, sizeof(uint16_t));
    memset(&d->modal_dsc, 0, sizeof(d->modal_dsc));
    d->modal_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    d->modal_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    d->modal_dsc.header.w = DEMO_MODAL_IMG_W;
    d->modal_dsc.header.h = DEMO_MODAL_IMG_H;
    d->modal_dsc.header.stride = DEMO_MODAL_IMG_W * 2;
    d->modal_dsc.data_size = (uint32_t)(DEMO_MODAL_IMG_W * DEMO_MODAL_IMG_H * 2);
    d->modal_dsc.data = (const uint8_t *)d->modal_buf;

    d->page_scan = lv_obj_create(body);
    ui_style_clear_container(d->page_scan);
    lv_obj_set_pos(d->page_scan, 0, 0);
    lv_obj_set_size(d->page_scan, UI_W, UI_CONTENT_H);
    lv_obj_set_style_pad_hor(d->page_scan, 8, 0);
    lv_obj_set_style_pad_ver(d->page_scan, 6, 0);
    lv_obj_set_style_pad_column(d->page_scan, 8, 0);
    lv_obj_set_flex_flow(d->page_scan, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(d->page_scan, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *view_card = lv_obj_create(d->page_scan);
    ui_style_card(view_card, 16);
    lv_obj_remove_flag(view_card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(view_card, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(view_card, 126, 132);
    lv_obj_set_style_pad_all(view_card, 6, 0);
    lv_obj_set_style_clip_corner(view_card, true, 0);
    lv_obj_add_event_cb(view_card, on_view_card_clicked, LV_EVENT_CLICKED, d);

    d->scan_img = lv_image_create(view_card);
    lv_image_set_src(d->scan_img, &d->thumb_dsc);
    lv_obj_set_size(d->scan_img, DEMO_THUMB_W, DEMO_THUMB_H);
    lv_obj_center(d->scan_img);
    lv_obj_add_flag(d->scan_img, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(d->scan_img, LV_OBJ_FLAG_CLICKABLE);

    d->scan_hint = lv_label_create(view_card);
    lv_label_set_text(d->scan_hint, "扫描头\n就绪中");
    lv_obj_set_style_text_font(d->scan_hint, UI_FONT_14, 0);
    lv_obj_set_style_text_color(d->scan_hint, UI_COLOR(UI_COL_MUTED), 0);
    lv_obj_set_style_text_align(d->scan_hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(d->scan_hint);

    d->scan_pill = lv_obj_create(view_card);
    ui_style_clear_container(d->scan_pill);
    lv_obj_set_size(d->scan_pill, LV_SIZE_CONTENT, 20);
    lv_obj_align(d->scan_pill, LV_ALIGN_BOTTOM_MID, 0, -2);
    lv_obj_set_style_bg_color(d->scan_pill, UI_COLOR(UI_COL_SURFACE_HI), 0);
    lv_obj_set_style_bg_opa(d->scan_pill, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(d->scan_pill, 10, 0);
    lv_obj_set_style_pad_hor(d->scan_pill, 7, 0);
    lv_obj_remove_flag(d->scan_pill, LV_OBJ_FLAG_CLICKABLE);
    d->scan_pill_lbl = lv_label_create(d->scan_pill);
    lv_label_set_text(d->scan_pill_lbl, "等待压笔");
    lv_obj_set_style_text_font(d->scan_pill_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(d->scan_pill_lbl, UI_COLOR(UI_COL_TEXT), 0);
    lv_obj_center(d->scan_pill_lbl);

    lv_obj_t *scan_right = lv_obj_create(d->page_scan);
    ui_style_card(scan_right, 16);
    lv_obj_remove_flag(scan_right, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(scan_right, 490, 132);
    lv_obj_set_style_pad_hor(scan_right, 10, 0);
    lv_obj_set_style_pad_ver(scan_right, 6, 0);
    lv_obj_set_flex_flow(scan_right, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(scan_right, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    d->scan_meta_lbl = lv_label_create(scan_right);
    lv_obj_set_width(d->scan_meta_lbl, 470);
    lv_label_set_long_mode(d->scan_meta_lbl, LV_LABEL_LONG_DOT);
    lv_label_set_text(d->scan_meta_lbl,
                      a7_ocr_is_npu_ready(d->ocr)
                          ? "离线NPU · 长条拼接 · 多行10s续扫与数学格式可开关"
                          : "NPU 模型未就绪（运行 deploy_ocr_assets.ps1）");
    lv_obj_set_style_text_font(d->scan_meta_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(d->scan_meta_lbl, UI_COLOR(UI_COL_BLUE), 0);

    lv_obj_t *scan_box = lv_obj_create(scan_right);
    ui_style_clear_container(scan_box);
    lv_obj_set_size(scan_box, 470, 62);
    lv_obj_set_style_bg_color(scan_box, UI_COLOR(UI_COL_BG), 0);
    lv_obj_set_style_bg_opa(scan_box, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(scan_box, 10, 0);
    lv_obj_set_style_pad_all(scan_box, 6, 0);
    lv_obj_add_flag(scan_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(scan_box, LV_DIR_VER);

    d->scan_res_lbl = lv_label_create(scan_box);
    lv_obj_set_width(d->scan_res_lbl, 454);
    lv_label_set_long_mode(d->scan_res_lbl, LV_LABEL_LONG_WRAP);
    lv_label_set_text(d->scan_res_lbl, "压笔扫纸面文字/公式；多行模式下10秒内可续扫与附扫配图");
    lv_obj_set_style_text_font(d->scan_res_lbl, &a7_font_cn_full_18, 0);
    lv_obj_set_style_text_color(d->scan_res_lbl, UI_COLOR(UI_COL_MUTED), 0);

    lv_obj_t *scan_btns = lv_obj_create(scan_right);
    ui_style_clear_container(scan_btns);
    lv_obj_set_size(scan_btns, 470, 28);
    lv_obj_set_flex_flow(scan_btns, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(scan_btns, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(scan_btns, 4, 0);

    d->btn_multi = make_action_btn(scan_btns, "多行", UI_COL_SURFACE_HI,
                                   on_multi_toggle_clicked, d, &d->lbl_multi);
    d->btn_tenline = make_action_btn(scan_btns, "十行", UI_COL_SURFACE_HI,
                                     on_tenline_toggle_clicked, d, &d->lbl_tenline);
    d->btn_math = make_action_btn(scan_btns, "数:关", UI_COL_SURFACE_HI,
                                  on_math_toggle_clicked, d, &d->lbl_math);
    d->btn_fig = make_action_btn(scan_btns, "配图", UI_COL_SURFACE_HI,
                                 on_fig_mark_clicked, d, &d->lbl_fig);
    d->btn_primary = make_action_btn(scan_btns, "单帧", UI_COL_BLUE,
                                     on_primary_scan_clicked, d, &d->lbl_primary);
    d->scan_led_btn = make_action_btn(scan_btns, "灯:关", UI_COL_SURFACE_HI,
                                      on_led_clicked, d, &d->scan_led_lbl);
    (void)make_action_btn(scan_btns, "清空", UI_COL_BTN_SEC, on_scan_clear_clicked, d, NULL);
    sync_scan_controls(d);

    /* Fullscreen stitched image modal overlay */
    d->img_modal = lv_obj_create(lv_screen_active());
    ui_style_clear_container(d->img_modal);
    lv_obj_set_pos(d->img_modal, 0, 0);
    lv_obj_set_size(d->img_modal, UI_W, UI_H);
    lv_obj_set_style_bg_color(d->img_modal, UI_COLOR(0x0B0D12u), 0);
    lv_obj_set_style_bg_opa(d->img_modal, LV_OPA_COVER, 0);
    lv_obj_add_flag(d->img_modal, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(d->img_modal, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(d->img_modal, on_img_modal_close, LV_EVENT_CLICKED, d);

    d->img_modal_info = lv_label_create(d->img_modal);
    lv_obj_set_pos(d->img_modal_info, 12, 6);
    lv_obj_set_width(d->img_modal_info, UI_W - 24);
    lv_label_set_long_mode(d->img_modal_info, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(d->img_modal_info, UI_FONT_14, 0);
    lv_obj_set_style_text_color(d->img_modal_info, UI_COLOR(UI_COL_BLUE), 0);

    d->img_modal_pic = lv_image_create(d->img_modal);
    lv_image_set_src(d->img_modal_pic, &d->modal_dsc);
    lv_obj_set_pos(d->img_modal_pic, (UI_W - DEMO_MODAL_IMG_W) / 2, 34);
    lv_obj_set_size(d->img_modal_pic, DEMO_MODAL_IMG_W, DEMO_MODAL_IMG_H);
    lv_obj_remove_flag(d->img_modal_pic, LV_OBJ_FLAG_CLICKABLE);

    /* ===== Page 2: Voice ASR ===== */
    d->page_voice = lv_obj_create(body);
    ui_style_clear_container(d->page_voice);
    lv_obj_set_pos(d->page_voice, 0, 0);
    lv_obj_set_size(d->page_voice, UI_W, UI_CONTENT_H);
    lv_obj_set_style_pad_hor(d->page_voice, 10, 0);
    lv_obj_set_style_pad_ver(d->page_voice, 6, 0);
    lv_obj_set_style_pad_column(d->page_voice, 10, 0);
    lv_obj_set_flex_flow(d->page_voice, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(d->page_voice, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *voice_left = lv_obj_create(d->page_voice);
    ui_style_card(voice_left, 18);
    lv_obj_remove_flag(voice_left, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(voice_left, 188, 132);
    lv_obj_set_style_pad_all(voice_left, 10, 0);
    lv_obj_set_flex_flow(voice_left, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(voice_left, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    d->voice_btn = lv_button_create(voice_left);
    lv_obj_set_size(d->voice_btn, 168, 52);
    ui_style_button(d->voice_btn, UI_COL_BLUE, UI_COL_TEXT, 18);
    ui_anim_bind_press_feedback(d->voice_btn);
    lv_obj_add_event_cb(d->voice_btn, on_voice_btn_clicked, LV_EVENT_CLICKED, d);
    d->voice_btn_lbl = lv_label_create(d->voice_btn);
    lv_label_set_text(d->voice_btn_lbl, "点按开始说话");
    lv_obj_set_style_text_font(d->voice_btn_lbl, UI_FONT_18, 0);
    lv_obj_center(d->voice_btn_lbl);

    d->voice_bar = lv_bar_create(voice_left);
    lv_obj_set_size(d->voice_bar, 168, 12);
    lv_bar_set_range(d->voice_bar, 0, 100);
    lv_bar_set_value(d->voice_bar, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(d->voice_bar, UI_COLOR(UI_COL_BG), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(d->voice_bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(d->voice_bar, 6, LV_PART_MAIN);
    lv_obj_set_style_bg_color(d->voice_bar, UI_COLOR(UI_COL_GREEN), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(d->voice_bar, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_radius(d->voice_bar, 6, LV_PART_INDICATOR);

    d->voice_timer_lbl = lv_label_create(voice_left);
    lv_label_set_text(d->voice_timer_lbl, "长按物理语音键说话");
    lv_obj_set_style_text_font(d->voice_timer_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(d->voice_timer_lbl, UI_COLOR(UI_COL_MUTED), 0);

    lv_obj_t *voice_right = lv_obj_create(d->page_voice);
    ui_style_card(voice_right, 18);
    lv_obj_remove_flag(voice_right, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(voice_right, 422, 132);
    lv_obj_set_style_pad_hor(voice_right, 12, 0);
    lv_obj_set_style_pad_ver(voice_right, 8, 0);
    lv_obj_set_flex_flow(voice_right, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(voice_right, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    d->voice_meta_lbl = lv_label_create(voice_right);
    lv_obj_set_width(d->voice_meta_lbl, 398);
    lv_label_set_long_mode(d->voice_meta_lbl, LV_LABEL_LONG_DOT);
    lv_label_set_text(d->voice_meta_lbl,
                      d->asr_cfg.provider == A7_ASR_PROVIDER_YOUDAO_WS
                          ? "原生有道云端 ASR 已就绪 · 16kHz 中英双语免Key"
                          : (a7_asr_config_is_ready(&d->asr_cfg)
                                 ? "ASR 已就绪 · 16kHz 单声道 WAV"
                                 : "仅录音模式 · 编辑 /userdata/a7os/asr.conf"));
    lv_obj_set_style_text_font(d->voice_meta_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(d->voice_meta_lbl, UI_COLOR(UI_COL_BLUE), 0);

    lv_obj_t *voice_box = lv_obj_create(voice_right);
    ui_style_clear_container(voice_box);
    lv_obj_set_size(voice_box, 398, 58);
    lv_obj_set_style_bg_color(voice_box, UI_COLOR(UI_COL_BG), 0);
    lv_obj_set_style_bg_opa(voice_box, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(voice_box, 12, 0);
    lv_obj_set_style_pad_all(voice_box, 8, 0);
    lv_obj_add_flag(voice_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(voice_box, LV_DIR_VER);

    d->voice_res_lbl = lv_label_create(voice_box);
    lv_obj_set_width(d->voice_res_lbl, 378);
    lv_label_set_long_mode(d->voice_res_lbl, LV_LABEL_LONG_WRAP);
    lv_label_set_text(d->voice_res_lbl, "按住物理语音键或点左侧按钮说话");
    lv_obj_set_style_text_font(d->voice_res_lbl, &a7_font_cn_full_18, 0);
    lv_obj_set_style_text_color(d->voice_res_lbl, UI_COLOR(UI_COL_MUTED), 0);

    lv_obj_t *voice_btns = lv_obj_create(voice_right);
    ui_style_clear_container(voice_btns);
    lv_obj_set_size(voice_btns, 398, 28);
    lv_obj_set_flex_flow(voice_btns, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(voice_btns, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(voice_btns, 8, 0);

    (void)make_action_btn(voice_btns, "回放", UI_COL_GREEN, on_play_clicked, d, NULL);
    (void)make_action_btn(voice_btns, "重识", UI_COL_ORANGE, on_retry_asr_clicked, d, NULL);
    (void)make_action_btn(voice_btns, "清空", UI_COL_BTN_SEC, on_voice_clear_clicked, d, NULL);
}

int main(int argc, char **argv) {
    demo_mode_t init_mode = MODE_SCAN;
    bool open_shade = false;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--mode") == 0 && i + 1 < argc) {
            if (strcmp(argv[i + 1], "voice") == 0) init_mode = MODE_VOICE;
            i++;
        } else if (strcmp(argv[i], "--shade") == 0) {
            open_shade = true;
        }
    }

    memset(&g_demo, 0, sizeof(g_demo));
    pthread_mutex_init(&g_demo.mu, NULL);
    pthread_mutex_init(&g_demo.scan_mu, NULL);

    (void)a7_ocr_config_ensure_template(A7OS_OCR_CONF_PATH);
    (void)a7_ocr_config_load(A7OS_OCR_CONF_PATH, &g_demo.ocr_cfg);
    g_demo.ocr = a7_ocr_init(&g_demo.ocr_cfg);
    a7_scan_options_from_ocr_cfg(&g_demo.ocr_cfg, &g_demo.scan_opt);
    g_demo.scan_sess = a7_scan_session_create(g_demo.ocr, &g_demo.scan_opt);

    (void)a7_asr_config_ensure_template(A7OS_ASR_CONF_PATH);
    (void)a7_asr_config_load(A7OS_ASR_CONF_PATH, &g_demo.asr_cfg);
    g_demo.voice_has_wav = (access(DEMO_WAV_PATH, R_OK) == 0);

    a7_app_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.app_id = "demo-scan-voice";
    cfg.title = "扫词语音";
    cfg.voice_raw_mode = true;
    cfg.idle_timeout_sec = 180;
    cfg.on_key = on_app_key;
    cfg.on_tick = on_app_tick;
    cfg.user_data = &g_demo;

    g_demo.app = a7_app_init(&cfg);
    if (!g_demo.app) {
        fprintf(stderr, "demo-scan-voice: a7_app_init failed\n");
        bool used_npu = g_demo.ocr && a7_ocr_is_npu_ready(g_demo.ocr);
        a7_scan_session_destroy(g_demo.scan_sess);
        a7_ocr_deinit(g_demo.ocr);
        pthread_mutex_destroy(&g_demo.scan_mu);
        pthread_mutex_destroy(&g_demo.mu);
        if (used_npu) {
            fflush(NULL);
            _exit(1);
        }
        return 1;
    }

    build_ui(&g_demo);
    switch_mode(&g_demo, init_mode);
    if (open_shade) {
        a7_app_open_shade(g_demo.app, false);
    }

    int rc = a7_app_run(g_demo.app);

    if (g_demo.rec) {
        a7_audio_rec_abort(g_demo.rec);
        g_demo.rec = NULL;
    }
    stop_scanner(&g_demo);
    (void)a7_scanner_set_led(0);
    pthread_mutex_lock(&g_demo.mu);
    bool workers_busy = g_demo.ocr_busy || g_demo.asr_busy || g_demo.play_busy;
    pthread_mutex_unlock(&g_demo.mu);
    a7_app_deinit(g_demo.app);
    if (workers_busy) {
        /* Detached OCR/ASR/playback worker still alive; skip destroying shared state */
        fflush(NULL);
        _exit(rc);
    }
    a7_study_payload_free(&g_demo.last_payload);
    a7_study_payload_free(&g_demo.pending_payload);
    a7_scan_session_destroy(g_demo.scan_sess);
    free(g_demo.modal_buf);
    free(g_demo.last_y8);
    a7_ocr_deinit(g_demo.ocr);
    pthread_mutex_destroy(&g_demo.scan_mu);
    pthread_mutex_destroy(&g_demo.mu);
    /* Bypass uClibc __cxa_atexit destructors of dlopen'd proprietary C++ NPU libs */
    fflush(NULL);
    _exit(rc);
}
