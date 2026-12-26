/*
 * A7-PenOS Example App: 扫词语音示例 (demo-scan-voice)
 *
 * Demonstrates the A7-PenOS App SDK (liba7app + liba7hal):
 *  - Universal HyperOS/MIUIX pull-down shade (top-edge drag or tap status badge)
 *  - Mode 1 (扫词): Dedicated 100fps calibrated SC2356 capture thread feeding
 *                   official RV1106 NPU libYoudaoStitch.so + single-frame OCR.
 *  - Mode 2 (语音): ALSA 16kHz mono streaming WAV recording + live RMS meter
 *                   + physical Voice key Push-To-Talk (>=300ms) + configurable ASR + playback.
 */
#include "a7os/app.h"
#include "a7os/asr.h"
#include "a7os/audio.h"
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

#define DEMO_THUMB_W       114
#define DEMO_THUMB_H       114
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

    a7_scanner_t   *scanner;
    a7_ocr_t       *ocr;
    a7_ocr_config_t ocr_cfg;
    uint16_t        thumb_buf[DEMO_THUMB_W * DEMO_THUMB_H];
    lv_image_dsc_t  thumb_dsc;
    lv_obj_t       *scan_img;
    lv_obj_t       *scan_hint;
    lv_obj_t       *scan_pill;
    lv_obj_t       *scan_pill_lbl;
    lv_obj_t       *scan_meta_lbl;
    lv_obj_t       *scan_res_lbl;
    lv_obj_t       *scan_led_btn;
    lv_obj_t       *scan_led_lbl;

    bool            scan_recording;
    bool            scan_led_manual;
    uint32_t        scan_frames;
    uint32_t        last_w;
    uint32_t        last_h;
    uint8_t        *last_y8;
    size_t          last_y8_cap;
    bool            preview_dirty;
    uint64_t        last_preview_ms;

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

    /* Background worker coordination (OCR / ASR / Playback) */
    pthread_mutex_t mu;
    bool            ocr_busy;
    bool            ocr_done;
    a7_ocr_result_t ocr_res;

    bool            asr_busy;
    bool            asr_done;
    a7_asr_result_t asr_res;

    bool            play_busy;
} demo_ctx_t;

static demo_ctx_t g_demo;

static void update_status_badge(demo_ctx_t *d) {
    if (d->mode == MODE_SCAN) {
        if (d->ocr_busy) {
            a7_app_set_status(d->app, "识别中", UI_COL_BLUE);
        } else if (d->scan_recording) {
            a7_app_set_status(d->app, "扫词中", UI_COL_GREEN);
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
        if (d->asr_busy) {
            a7_app_set_status(d->app, "转写中", UI_COL_BLUE);
        } else if (d->voice_recording) {
            a7_app_set_status(d->app, "录音中", UI_COL_RED);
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
    lv_label_set_text(d->scan_led_lbl, on ? "补光:开" : "补光:关");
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
    } else if (d->asr_busy) {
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
        is_rec = d->scan_recording && !d->ocr_busy;

        if (is_rec && d->scan_frames < DEMO_MAX_SCAN_FRM) {
            (void)a7_ocr_scan_push_y8(d->ocr, f.data, f.stride);
            d->scan_frames++;
        }

        uint64_t now = a7_app_now_ms();
        uint64_t pv_gap = is_rec ? 90u : 55u;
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
            usleep(40000); /* Idle preview ~20fps to keep CPU cool */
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

static void *ocr_finish_worker(void *arg) {
    demo_ctx_t *d = (demo_ctx_t *)arg;
    a7_ocr_result_t res;
    (void)a7_ocr_scan_finish(d->ocr, &res);

    pthread_mutex_lock(&d->mu);
    d->ocr_res = res;
    d->ocr_busy = false;
    d->ocr_done = true;
    pthread_mutex_unlock(&d->mu);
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
    a7_ocr_result_t res;
    (void)a7_ocr_recognize_y8(d->ocr, job->buf, job->w, job->h, job->w, &res);
    free(job->buf);
    free(job);

    pthread_mutex_lock(&d->mu);
    d->ocr_res = res;
    d->ocr_busy = false;
    d->ocr_done = true;
    pthread_mutex_unlock(&d->mu);
    return NULL;
}

static void *asr_worker(void *arg) {
    demo_ctx_t *d = (demo_ctx_t *)arg;
    a7_asr_config_t cfg;
    (void)a7_asr_config_load(A7OS_ASR_CONF_PATH, &cfg);
    a7_asr_result_t res;
    (void)a7_asr_recognize_wav(&cfg, DEMO_WAV_PATH, &res);

    pthread_mutex_lock(&d->mu);
    d->asr_cfg = cfg;
    d->asr_res = res;
    d->asr_busy = false;
    d->asr_done = true;
    pthread_mutex_unlock(&d->mu);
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

static void start_pen_scan(demo_ctx_t *d) {
    if (d->ocr_busy || d->scan_recording) return;
    if (d->mode != MODE_SCAN) {
        switch_mode(d, MODE_SCAN);
    }
    ensure_scanner_started(d);
    if (!d->scanner) {
        a7_app_toast(d->app, "扫描头未就绪", 1500);
        return;
    }

    (void)a7_scanner_set_led(255);
    sync_led_btn(d);

    pthread_mutex_lock(&d->scan_mu);
    uint32_t w = d->last_w ? d->last_w : 288u;
    uint32_t h = d->last_h ? d->last_h : 360u;
    bool ok = a7_ocr_scan_begin(d->ocr, w, h, d->ocr_cfg.right_hand);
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

    set_scan_pill(d, "识别中...", UI_COL_BLUE);
    update_status_badge(d);

    pthread_t th;
    if (pthread_create(&th, NULL, ocr_finish_worker, d) == 0) {
        pthread_detach(th);
    } else {
        pthread_mutex_lock(&d->mu);
        d->ocr_busy = false;
        pthread_mutex_unlock(&d->mu);
        set_scan_pill(d, "等待压笔", UI_COL_SURFACE_HI);
        update_status_badge(d);
    }
}

static void on_single_ocr_clicked(lv_event_t *e) {
    demo_ctx_t *d = (demo_ctx_t *)lv_event_get_user_data(e);
    if (d->ocr_busy || d->scan_recording) return;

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

static void on_led_clicked(lv_event_t *e) {
    demo_ctx_t *d = (demo_ctx_t *)lv_event_get_user_data(e);
    bool next = !(a7_scanner_get_led() > 0);
    d->scan_led_manual = next;
    (void)a7_scanner_set_led(next ? 255 : 0);
    sync_led_btn(d);
}

static void on_scan_clear_clicked(lv_event_t *e) {
    demo_ctx_t *d = (demo_ctx_t *)lv_event_get_user_data(e);
    if (d->scan_res_lbl) {
        lv_label_set_text(d->scan_res_lbl, "按压笔头匀速滑动纸面文字，或点下方「单帧识别」");
        lv_obj_set_style_text_color(d->scan_res_lbl, UI_COLOR(UI_COL_MUTED), 0);
    }
}

/* ---------------- Voice Actions ---------------- */

static void start_asr_job(demo_ctx_t *d) {
    if (d->asr_busy || !d->voice_has_wav) return;
    pthread_mutex_lock(&d->mu);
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
    if (d->voice_recording || d->asr_busy) return;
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
    if (d->asr_busy) return;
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
        start_pen_scan(d);
        break;
    case A7_KEY_SCAN_UP:
        finish_pen_scan(d);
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
            a7_app_quit(app);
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

    /* Update LVGL viewfinder thumbnail from 100fps capture thread without blocking it */
    if (d->mode == MODE_SCAN) {
        bool refresh_pv = false;
        bool is_rec = false;
        uint32_t frames = 0;

        pthread_mutex_lock(&d->scan_mu);
        is_rec = d->scan_recording;
        frames = d->scan_frames;
        if (d->preview_dirty && d->last_y8 && d->last_w > 0 && d->last_h > 0) {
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

    /* Poll OCR worker completion */
    bool got_ocr = false;
    a7_ocr_result_t ores;
    pthread_mutex_lock(&d->mu);
    if (d->ocr_done) {
        ores = d->ocr_res;
        d->ocr_done = false;
        got_ocr = true;
    }
    pthread_mutex_unlock(&d->mu);

    if (got_ocr) {
        set_scan_pill(d, "等待压笔", UI_COL_SURFACE_HI);
        if (d->scan_meta_lbl) {
            lv_label_set_text_fmt(d->scan_meta_lbl, "%s · %u帧 · %ums",
                                  ores.provider_name[0] ? ores.provider_name : "OCR",
                                  ores.frame_count, ores.elapsed_ms);
        }
        if (d->scan_res_lbl) {
            if (ores.ok && ores.text[0] != '\0') {
                lv_label_set_text(d->scan_res_lbl, ores.text);
                lv_obj_set_style_text_color(d->scan_res_lbl, UI_COLOR(UI_COL_TEXT), 0);
            } else {
                lv_label_set_text(d->scan_res_lbl,
                                  ores.error[0] ? ores.error : "未识别到文字，请重试");
                lv_obj_set_style_text_color(d->scan_res_lbl, UI_COLOR(UI_COL_ORANGE), 0);
            }
        }
        update_status_badge(d);
    }

    /* Poll ASR worker completion */
    bool got_asr = false;
    a7_asr_result_t ares;
    pthread_mutex_lock(&d->mu);
    if (d->asr_done) {
        ares = d->asr_res;
        d->asr_done = false;
        got_asr = true;
    }
    pthread_mutex_unlock(&d->mu);

    if (got_asr) {
        sync_voice_btn(d);
        if (d->voice_meta_lbl) {
            lv_label_set_text_fmt(d->voice_meta_lbl, "%s · %.1fs · %ums",
                                  ares.provider_name[0] ? ares.provider_name : "ASR",
                                  (double)d->last_rec_dur_ms / 1000.0, ares.elapsed_ms);
        }
        if (d->voice_res_lbl) {
            if (ares.ok && ares.text[0] != '\0') {
                lv_label_set_text(d->voice_res_lbl, ares.text);
                lv_obj_set_style_text_color(d->voice_res_lbl, UI_COLOR(UI_COL_TEXT), 0);
            } else {
                lv_label_set_text(d->voice_res_lbl,
                                  ares.error[0] ? ares.error : "识别失败");
                lv_obj_set_style_text_color(d->voice_res_lbl, UI_COLOR(UI_COL_ORANGE), 0);
            }
        }
        update_status_badge(d);
    }
}

/* ---------------- UI Builders ---------------- */

static lv_obj_t *make_action_btn(lv_obj_t *parent, const char *txt, uint32_t bg,
                                 lv_event_cb_t cb, void *ud, lv_obj_t **out_lbl) {
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_height(btn, 30);
    lv_obj_set_flex_grow(btn, 1);
    ui_style_button(btn, bg, UI_COL_TEXT, 15);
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

    /* ===== Page 1: Scan OCR ===== */
    memset(&d->thumb_dsc, 0, sizeof(d->thumb_dsc));
    d->thumb_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    d->thumb_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    d->thumb_dsc.header.w = DEMO_THUMB_W;
    d->thumb_dsc.header.h = DEMO_THUMB_H;
    d->thumb_dsc.header.stride = DEMO_THUMB_W * 2;
    d->thumb_dsc.data_size = sizeof(d->thumb_buf);
    d->thumb_dsc.data = (const uint8_t *)d->thumb_buf;

    d->page_scan = lv_obj_create(body);
    ui_style_clear_container(d->page_scan);
    lv_obj_set_pos(d->page_scan, 0, 0);
    lv_obj_set_size(d->page_scan, UI_W, UI_CONTENT_H);
    lv_obj_set_style_pad_hor(d->page_scan, 10, 0);
    lv_obj_set_style_pad_ver(d->page_scan, 6, 0);
    lv_obj_set_style_pad_column(d->page_scan, 10, 0);
    lv_obj_set_flex_flow(d->page_scan, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(d->page_scan, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *view_card = lv_obj_create(d->page_scan);
    ui_style_card(view_card, 18);
    lv_obj_remove_flag(view_card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(view_card, 126, 132);
    lv_obj_set_style_pad_all(view_card, 6, 0);
    lv_obj_set_style_clip_corner(view_card, true, 0);

    d->scan_img = lv_image_create(view_card);
    lv_image_set_src(d->scan_img, &d->thumb_dsc);
    lv_obj_set_size(d->scan_img, DEMO_THUMB_W, DEMO_THUMB_H);
    lv_obj_center(d->scan_img);
    lv_obj_add_flag(d->scan_img, LV_OBJ_FLAG_HIDDEN);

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
    lv_obj_set_style_pad_hor(d->scan_pill, 8, 0);
    d->scan_pill_lbl = lv_label_create(d->scan_pill);
    lv_label_set_text(d->scan_pill_lbl, "等待压笔");
    lv_obj_set_style_text_font(d->scan_pill_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(d->scan_pill_lbl, UI_COLOR(UI_COL_TEXT), 0);
    lv_obj_center(d->scan_pill_lbl);

    lv_obj_t *scan_right = lv_obj_create(d->page_scan);
    ui_style_card(scan_right, 18);
    lv_obj_remove_flag(scan_right, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(scan_right, 484, 132);
    lv_obj_set_style_pad_hor(scan_right, 12, 0);
    lv_obj_set_style_pad_ver(scan_right, 8, 0);
    lv_obj_set_flex_flow(scan_right, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(scan_right, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    d->scan_meta_lbl = lv_label_create(scan_right);
    lv_obj_set_width(d->scan_meta_lbl, 460);
    lv_label_set_text(d->scan_meta_lbl,
                      a7_ocr_is_npu_ready(d->ocr)
                          ? "官方离线 NPU OCR · 100fps 校准拼接"
                          : "NPU 模型未就绪（运行 deploy_ocr_assets.ps1）");
    lv_obj_set_style_text_font(d->scan_meta_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(d->scan_meta_lbl, UI_COLOR(UI_COL_BLUE), 0);

    lv_obj_t *scan_box = lv_obj_create(scan_right);
    ui_style_clear_container(scan_box);
    lv_obj_set_size(scan_box, 460, 58);
    lv_obj_set_style_bg_color(scan_box, UI_COLOR(UI_COL_BG), 0);
    lv_obj_set_style_bg_opa(scan_box, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(scan_box, 12, 0);
    lv_obj_set_style_pad_all(scan_box, 8, 0);
    lv_obj_add_flag(scan_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(scan_box, LV_DIR_VER);

    d->scan_res_lbl = lv_label_create(scan_box);
    lv_obj_set_width(d->scan_res_lbl, 440);
    lv_label_set_long_mode(d->scan_res_lbl, LV_LABEL_LONG_WRAP);
    lv_label_set_text(d->scan_res_lbl, "按压笔头匀速滑动纸面文字，或点下方「单帧识别」");
    lv_obj_set_style_text_font(d->scan_res_lbl, &a7_font_cn_full_18, 0);
    lv_obj_set_style_text_color(d->scan_res_lbl, UI_COLOR(UI_COL_MUTED), 0);

    lv_obj_t *scan_btns = lv_obj_create(scan_right);
    ui_style_clear_container(scan_btns);
    lv_obj_set_size(scan_btns, 460, 30);
    lv_obj_set_flex_flow(scan_btns, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(scan_btns, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(scan_btns, 8, 0);

    (void)make_action_btn(scan_btns, "单帧识别", UI_COL_BLUE, on_single_ocr_clicked, d, NULL);
    d->scan_led_btn = make_action_btn(scan_btns, "补光:关", UI_COL_SURFACE_HI,
                                      on_led_clicked, d, &d->scan_led_lbl);
    (void)make_action_btn(scan_btns, "清空", UI_COL_BTN_SEC, on_scan_clear_clicked, d, NULL);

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
                      a7_asr_config_is_ready(&d->asr_cfg)
                          ? "ASR 已就绪 · 16kHz 单声道 WAV"
                          : "仅录音模式 · 编辑 /userdata/a7os/asr.conf 接入API");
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
    lv_obj_set_size(voice_btns, 398, 30);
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
        a7_ocr_deinit(g_demo.ocr);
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
    free(g_demo.last_y8);
    a7_ocr_deinit(g_demo.ocr);
    a7_app_deinit(g_demo.app);
    pthread_mutex_destroy(&g_demo.scan_mu);
    pthread_mutex_destroy(&g_demo.mu);
    /* Bypass uClibc __cxa_atexit destructors of dlopen'd proprietary C++ NPU libs */
    fflush(NULL);
    _exit(rc);
}
