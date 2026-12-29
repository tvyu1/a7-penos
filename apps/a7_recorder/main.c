/*
 * A7-PenOS Native App: 录音笔记 (a7-recorder)
 *
 * MIUIX Dark ultra-wide (640x172, UI_CONTENT_H=144) Classroom Voice Recorder
 * & One-Tap ASR Note App:
 *  - Saves 16kHz 16-bit mono WAV files to:
 *      /userdisk/a7os/recordings/rec_YYYYMMDD_HHMMSS.wav
 *  - Topbar: 2 pill tabs (录音 | 列表) + dynamic status pill
 *      (就绪 / 录音中 / 播放中 / 转写中)
 *  - Tab 0 (录音):
 *      * Left card (340x134): large MM:SS.d timer (&lv_font_montserrat_22 scaled 2x),
 *        animated RMS level lv_bar (0..100 from a7_audio_rec_step),
 *        status subtitle, and tappable latest/transcript strip
 *      * Right card (276x134): big pill 开始录音 / 停止保存 button,
 *        plus 回放最新 and 一键转文字 (detached pthread ASR -> .txt sidecar +
 *        a7_notes_save under tag "笔记")
 *  - Tab 1 (列表):
 *      * Left scrollable file list (252x134): scans /userdisk/a7os/recordings
 *        for .wav files newest-first (capped at 48 files) with filename,
 *        size & est. duration
 *      * Right detail & transcript card (364x134): filename + duration +
 *        scrollable transcript preview (&a7_font_cn_full_18) + 播放 / 转文字 / 删除
 *  - Physical Voice key (voice_raw_mode = true): short press on Tab 0 toggles
 *    recording; clean ALSA capture/playback teardown on exit.
 *
 * Pure C11, strictly zero <ctype.h> usage.
 */

#include "a7os/app.h"
#include "a7os/asr.h"
#include "a7os/audio.h"
#include "a7os/clipboard.h"
#include "a7os/notes.h"
#include "a7os/notify.h"
#include "ui/ui_anim.h"
#include "ui/ui_theme.h"

#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define REC_DIR_PATH        "/userdisk/a7os/recordings"
#define REC_SAMPLE_RATE     16000
#define REC_BYTES_PER_SEC   32000ULL
#define REC_MAX_FILES       48u
#define REC_MIN_SAVE_MS     200u
#define REC_VOICE_LONG_MS   800u
#define REC_TXT_PREVIEW_MAX 2048u

typedef enum {
    TAB_RECORD = 0,
    TAB_LIST   = 1,
} rec_tab_t;

typedef struct {
    char     name[96];
    char     path[256];
    uint64_t size_bytes;
    uint32_t est_sec;
    time_t   mtime;
    bool     has_txt;
} rec_entry_t;

typedef struct {
    a7_app_t       *app;
    rec_tab_t       active_tab;

    /* Topbar tabs */
    lv_obj_t       *tab_btns[2];

    /* Tab pages */
    lv_obj_t       *page_rec;
    lv_obj_t       *page_list;

    /* Tab 0 (录音) widgets */
    lv_obj_t       *rec_dot;
    lv_obj_t       *timer_lbl;
    lv_obj_t       *rms_bar;
    lv_obj_t       *rms_lbl;
    lv_obj_t       *rec_sub_lbl;
    lv_obj_t       *rec_prev_box;
    lv_obj_t       *rec_prev_lbl;
    lv_obj_t       *btn_rec;
    lv_obj_t       *lbl_rec;
    lv_obj_t       *btn_play_latest;
    lv_obj_t       *lbl_play_latest;
    lv_obj_t       *btn_asr_latest;
    lv_obj_t       *lbl_asr_latest;

    /* Tab 1 (列表) widgets */
    lv_obj_t       *list_box;
    lv_obj_t       *det_name_lbl;
    lv_obj_t       *det_meta_lbl;
    lv_obj_t       *det_scroll;
    lv_obj_t       *det_text_lbl;
    lv_obj_t       *det_btn_play;
    lv_obj_t       *det_lbl_play;
    lv_obj_t       *det_btn_asr;
    lv_obj_t       *det_lbl_asr;
    lv_obj_t       *det_btn_del;

    /* Modals */
    lv_obj_t       *txt_modal;
    lv_obj_t       *txt_modal_title;
    lv_obj_t       *txt_modal_body;
    lv_obj_t       *del_modal;
    lv_obj_t       *del_modal_title;

    /* Recording state (main thread via streaming a7_audio_rec_step) */
    a7_audio_rec_t *rec;
    bool            recording;
    uint64_t        rec_start_ms;
    uint64_t        last_disp_tenth;
    int             rms_disp;
    char            cur_wav_path[256];
    char            cur_wav_name[96];

    /* Latest saved recording & transcript */
    char            latest_wav_path[256];
    char            latest_wav_name[96];
    uint32_t        latest_dur_ms;
    char            latest_transcript[REC_TXT_PREVIEW_MAX];

    /* File list model */
    rec_entry_t     files[REC_MAX_FILES];
    size_t          file_count;
    int             sel_idx;

    /* Physical voice key tracking */
    bool            voice_key_down;
    uint64_t        voice_key_down_ms;

    /* Background worker coordination (playback + ASR) */
    pthread_mutex_t mu;
    volatile bool   play_cancel;
    bool            play_busy;
    bool            play_done;
    bool            play_ok;
    char            play_path[256];

    bool            asr_busy;
    bool            asr_done;
    bool            asr_from_tab0;
    char            asr_wav_path[256];
    char            asr_wav_name[96];
    a7_asr_result_t asr_res;
} rec_ctx_t;

typedef struct {
    rec_ctx_t *ctx;
    char       path[256];
} play_job_t;

typedef struct {
    rec_ctx_t *ctx;
    char       wav_path[256];
    char       wav_name[96];
    bool       from_tab0;
} asr_job_t;

static rec_ctx_t g_rec;

/* ---------------- Pure ASCII & Path Helpers (zero <ctype.h>) ---------------- */

static char ascii_lower(char ch) {
    if (ch >= 'A' && ch <= 'Z') {
        return (char)(ch + ('a' - 'A'));
    }
    return ch;
}

static bool has_wav_ext(const char *name) {
    if (!name) return false;
    size_t len = strlen(name);
    if (len < 5u) return false;
    return name[len - 4u] == '.' &&
           ascii_lower(name[len - 3u]) == 'w' &&
           ascii_lower(name[len - 2u]) == 'a' &&
           ascii_lower(name[len - 1u]) == 'v';
}

static void trim_right_ws(char *s) {
    if (!s) return;
    size_t len = strlen(s);
    while (len > 0u) {
        char ch = s[len - 1u];
        if (ch == '\n' || ch == '\r' || ch == ' ' || ch == '\t') {
            s[len - 1u] = '\0';
            len--;
        } else {
            break;
        }
    }
}

static bool mkdir_p(const char *path) {
    if (!path || path[0] == '\0') return false;
    char tmp[256];
    int n = snprintf(tmp, sizeof(tmp), "%s", path);
    if (n <= 0 || (size_t)n >= sizeof(tmp)) return false;

    for (char *p = tmp + 1; *p != '\0'; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
                return false;
            }
            *p = '/';
        }
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
        return false;
    }
    return true;
}

static void make_txt_sidecar_path(const char *wav_path, char *out, size_t out_sz) {
    if (!wav_path || !out || out_sz < 6u) {
        if (out && out_sz > 0u) out[0] = '\0';
        return;
    }
    size_t len = strlen(wav_path);
    if (len >= 4u && has_wav_ext(wav_path)) {
        size_t stem = len - 4u;
        if (stem + 5u > out_sz) stem = out_sz - 5u;
        memcpy(out, wav_path, stem);
        memcpy(out + stem, ".txt", 5u);
    } else {
        snprintf(out, out_sz, "%s.txt", wav_path);
    }
}

static bool load_sidecar_txt(const char *wav_path, char *out, size_t out_sz) {
    if (!wav_path || !out || out_sz < 2u) return false;
    out[0] = '\0';
    char txt_path[280];
    make_txt_sidecar_path(wav_path, txt_path, sizeof(txt_path));
    FILE *fp = fopen(txt_path, "rb");
    if (!fp) return false;
    size_t got = fread(out, 1, out_sz - 1u, fp);
    fclose(fp);
    out[got] = '\0';
    trim_right_ws(out);
    return out[0] != '\0';
}

static bool save_sidecar_txt(const char *wav_path, const char *text) {
    if (!wav_path || !text || text[0] == '\0') return false;
    char txt_path[280];
    make_txt_sidecar_path(wav_path, txt_path, sizeof(txt_path));
    FILE *fp = fopen(txt_path, "wb");
    if (!fp) return false;
    size_t len = strlen(text);
    bool ok = (fwrite(text, 1, len, fp) == len);
    if (fclose(fp) != 0) ok = false;
    return ok;
}

static void format_size_str(uint64_t bytes, char *out, size_t out_sz) {
    if (bytes >= 1024ULL * 1024ULL) {
        uint64_t tenths = (bytes * 10ULL) / (1024ULL * 1024ULL);
        snprintf(out, out_sz, "%u.%uMB",
                 (unsigned)(tenths / 10ULL), (unsigned)(tenths % 10ULL));
    } else {
        unsigned kb = (unsigned)((bytes + 512ULL) / 1024ULL);
        if (kb == 0u && bytes > 0u) kb = 1u;
        snprintf(out, out_sz, "%uKB", kb);
    }
}

static void format_dur_mmss(uint32_t sec, char *out, size_t out_sz) {
    unsigned mm = sec / 60u;
    unsigned ss = sec % 60u;
    snprintf(out, out_sz, "%02u:%02u", mm, ss);
}

static void format_timer_tenth(uint64_t ms, char *out, size_t out_sz) {
    uint64_t tenths = ms / 100ULL;
    unsigned d = (unsigned)(tenths % 10ULL);
    uint64_t total_sec = tenths / 10ULL;
    unsigned ss = (unsigned)(total_sec % 60ULL);
    unsigned mm = (unsigned)(total_sec / 60ULL);
    snprintf(out, out_sz, "%02u:%02u.%u", mm, ss, d);
}

static void build_new_wav_path(char *out_path, size_t path_sz,
                               char *out_name, size_t name_sz) {
    time_t now_s = time(NULL);
    struct tm tm_v;
    memset(&tm_v, 0, sizeof(tm_v));
    if (!localtime_r(&now_s, &tm_v)) {
        tm_v.tm_year = 126;
        tm_v.tm_mon = 0;
        tm_v.tm_mday = 1;
    }

    char base[64];
    snprintf(base, sizeof(base), "rec_%04d%02d%02d_%02d%02d%02d",
             tm_v.tm_year + 1900, tm_v.tm_mon + 1, tm_v.tm_mday,
             tm_v.tm_hour, tm_v.tm_min, tm_v.tm_sec);

    snprintf(out_name, name_sz, "%s.wav", base);
    snprintf(out_path, path_sz, "%s/%s", REC_DIR_PATH, out_name);

    for (unsigned idx = 1u; idx <= 99u && access(out_path, F_OK) == 0; idx++) {
        snprintf(out_name, name_sz, "%s_%02u.wav", base, idx);
        snprintf(out_path, path_sz, "%s/%s", REC_DIR_PATH, out_name);
    }
}

/* ---------------- File Scanner (newest-first, max 48) ---------------- */

static int cmp_rec_entry_desc(const void *a, const void *b) {
    const rec_entry_t *ea = (const rec_entry_t *)a;
    const rec_entry_t *eb = (const rec_entry_t *)b;
    if (eb->mtime > ea->mtime) return 1;
    if (eb->mtime < ea->mtime) return -1;
    return strcmp(eb->name, ea->name);
}

static const rec_entry_t *selected_entry(const rec_ctx_t *r) {
    if (r->file_count == 0u || r->sel_idx < 0 || (size_t)r->sel_idx >= r->file_count) {
        return NULL;
    }
    return &r->files[r->sel_idx];
}

static void scan_recordings(rec_ctx_t *r, const char *prefer_name) {
    char prev_name[96];
    prev_name[0] = '\0';
    if (prefer_name && prefer_name[0] != '\0') {
        snprintf(prev_name, sizeof(prev_name), "%s", prefer_name);
    } else {
        const rec_entry_t *cur = selected_entry(r);
        if (cur) snprintf(prev_name, sizeof(prev_name), "%s", cur->name);
    }

    (void)mkdir_p(REC_DIR_PATH);
    r->file_count = 0u;

    DIR *dp = opendir(REC_DIR_PATH);
    if (!dp) {
        r->sel_idx = -1;
        return;
    }

    /* Gather all matching .wav entries (sort full set, then keep top REC_MAX_FILES) */
    rec_entry_t *all = (rec_entry_t *)calloc(256u, sizeof(*all));
    if (!all) {
        closedir(dp);
        r->sel_idx = -1;
        return;
    }
    size_t total = 0u;

    struct dirent *de = NULL;
    while ((de = readdir(dp)) != NULL && total < 256u) {
        if (de->d_name[0] == '.') continue;
        if (!has_wav_ext(de->d_name)) continue;
        if (strlen(de->d_name) >= sizeof(all[0].name)) continue;

        char full[256];
        int pn = snprintf(full, sizeof(full), "%s/%s", REC_DIR_PATH, de->d_name);
        if (pn <= 0 || (size_t)pn >= sizeof(full)) continue;

        struct stat st;
        if (stat(full, &st) != 0 || !S_ISREG(st.st_mode)) continue;

        rec_entry_t *e = &all[total++];
        memset(e, 0, sizeof(*e));
        snprintf(e->name, sizeof(e->name), "%.95s", de->d_name);
        snprintf(e->path, sizeof(e->path), "%s", full);
        e->size_bytes = (st.st_size > 0) ? (uint64_t)st.st_size : 0ULL;
        e->est_sec = (uint32_t)(e->size_bytes / REC_BYTES_PER_SEC);
        e->mtime = st.st_mtime;

        char txt_p[280];
        make_txt_sidecar_path(full, txt_p, sizeof(txt_p));
        e->has_txt = (access(txt_p, R_OK) == 0);
    }
    closedir(dp);

    if (total > 1u) {
        qsort(all, total, sizeof(all[0]), cmp_rec_entry_desc);
    }

    size_t keep = (total > REC_MAX_FILES) ? REC_MAX_FILES : total;
    for (size_t i = 0u; i < keep; i++) {
        r->files[i] = all[i];
    }
    free(all);
    r->file_count = keep;

    if (r->file_count == 0u) {
        r->sel_idx = -1;
    } else {
        int found = -1;
        if (prev_name[0] != '\0') {
            for (size_t i = 0u; i < r->file_count; i++) {
                if (strcmp(r->files[i].name, prev_name) == 0) {
                    found = (int)i;
                    break;
                }
            }
        }
        if (found >= 0) {
            r->sel_idx = found;
        } else if (r->sel_idx < 0) {
            r->sel_idx = 0;
        } else if ((size_t)r->sel_idx >= r->file_count) {
            r->sel_idx = (int)r->file_count - 1;
        }
    }

    /* Keep latest_wav_path valid if none set yet or deleted */
    if (r->latest_wav_path[0] == '\0' || access(r->latest_wav_path, R_OK) != 0) {
        if (r->file_count > 0u) {
            snprintf(r->latest_wav_path, sizeof(r->latest_wav_path), "%s", r->files[0].path);
            snprintf(r->latest_wav_name, sizeof(r->latest_wav_name), "%s", r->files[0].name);
            r->latest_dur_ms = r->files[0].est_sec * 1000u;
            if (!load_sidecar_txt(r->latest_wav_path, r->latest_transcript,
                                  sizeof(r->latest_transcript))) {
                r->latest_transcript[0] = '\0';
            }
        } else {
            r->latest_wav_path[0] = '\0';
            r->latest_wav_name[0] = '\0';
            r->latest_dur_ms = 0u;
            r->latest_transcript[0] = '\0';
        }
    }
}

/* ---------------- Forward Declarations ---------------- */

static void sync_all_ui(rec_ctx_t *r);
static void rebuild_list_ui(rec_ctx_t *r);
static void refresh_detail_ui(rec_ctx_t *r);

/* ---------------- State Query Helpers ---------------- */

static bool is_play_busy(rec_ctx_t *r) {
    pthread_mutex_lock(&r->mu);
    bool b = r->play_busy;
    pthread_mutex_unlock(&r->mu);
    return b;
}

static bool is_asr_busy(rec_ctx_t *r) {
    pthread_mutex_lock(&r->mu);
    bool b = r->asr_busy;
    pthread_mutex_unlock(&r->mu);
    return b;
}

static void update_status_pill(rec_ctx_t *r) {
    if (!r->app) return;
    if (r->recording) {
        a7_app_set_status(r->app, "录音中", UI_COL_RED);
    } else if (is_asr_busy(r)) {
        a7_app_set_status(r->app, "转写中", UI_COL_BLUE);
    } else if (is_play_busy(r)) {
        a7_app_set_status(r->app, "播放中", UI_COL_GREEN);
    } else {
        a7_app_set_status(r->app, "就绪", UI_COL_MUTED);
    }
}

static void update_rms_ui(rec_ctx_t *r, int pct, bool animate) {
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    if (r->rms_bar) {
        uint32_t col = UI_COL_GREEN;
        if (pct >= 80) col = UI_COL_RED;
        else if (pct >= 50) col = UI_COL_ORANGE;
        lv_obj_set_style_bg_color(r->rms_bar, UI_COLOR(col), LV_PART_INDICATOR);
        lv_bar_set_value(r->rms_bar, pct, animate ? LV_ANIM_ON : LV_ANIM_OFF);
    }
    if (r->rms_lbl) {
        char buf[12];
        snprintf(buf, sizeof(buf), "%d%%", pct);
        lv_label_set_text(r->rms_lbl, buf);
    }
}

static void sync_record_tab_ui(rec_ctx_t *r) {
    pthread_mutex_lock(&r->mu);
    bool playing = r->play_busy;
    bool asr_run = r->asr_busy;
    bool asr_tab0 = r->asr_from_tab0;
    pthread_mutex_unlock(&r->mu);
    bool has_latest = (r->latest_wav_path[0] != '\0');

    if (r->rec_dot) {
        lv_obj_set_style_bg_color(r->rec_dot,
                                  UI_COLOR(r->recording ? UI_COL_RED : UI_COL_DIM), 0);
    }
    if (r->timer_lbl) {
        lv_obj_set_style_text_color(r->timer_lbl,
                                    UI_COLOR(r->recording ? UI_COL_TEXT : 0xE5E5EAu), 0);
    }

    if (r->rec_sub_lbl) {
        if (r->recording) {
            char sub[128];
            snprintf(sub, sizeof(sub), "录制中 · %s", r->cur_wav_name);
            lv_label_set_text(r->rec_sub_lbl, sub);
            lv_obj_set_style_text_color(r->rec_sub_lbl, UI_COLOR(UI_COL_RED), 0);
        } else {
            lv_label_set_text(r->rec_sub_lbl, "16kHz WAV · 可按物理语音键开始/停止");
            lv_obj_set_style_text_color(r->rec_sub_lbl, UI_COLOR(UI_COL_MUTED), 0);
        }
    }

    if (r->rec_prev_lbl) {
        if (asr_run && asr_tab0) {
            lv_label_set_text(r->rec_prev_lbl, "正在语音转文字，完成后自动存入笔记...");
            lv_obj_set_style_text_font(r->rec_prev_lbl, UI_FONT_14, 0);
            lv_obj_set_style_text_color(r->rec_prev_lbl, UI_COLOR(UI_COL_BLUE), 0);
        } else if (r->latest_transcript[0] != '\0') {
            lv_label_set_text(r->rec_prev_lbl, r->latest_transcript);
            lv_obj_set_style_text_font(r->rec_prev_lbl, &a7_font_cn_full_18, 0);
            lv_obj_set_style_text_color(r->rec_prev_lbl, UI_COLOR(UI_COL_TEXT), 0);
        } else if (has_latest) {
            char dbuf[16];
            format_dur_mmss(r->latest_dur_ms / 1000u, dbuf, sizeof(dbuf));
            char pbuf[140];
            snprintf(pbuf, sizeof(pbuf), "最新: %s (%s)", r->latest_wav_name, dbuf);
            lv_label_set_text(r->rec_prev_lbl, pbuf);
            lv_obj_set_style_text_font(r->rec_prev_lbl, UI_FONT_14, 0);
            lv_obj_set_style_text_color(r->rec_prev_lbl, UI_COLOR(UI_COL_MUTED), 0);
        } else {
            lv_label_set_text(r->rec_prev_lbl, "最新: 暂无录音（点右侧开始录制）");
            lv_obj_set_style_text_font(r->rec_prev_lbl, UI_FONT_14, 0);
            lv_obj_set_style_text_color(r->rec_prev_lbl, UI_COLOR(UI_COL_DIM), 0);
        }
    }

    if (r->btn_rec && r->lbl_rec) {
        if (r->recording) {
            lv_obj_set_style_bg_color(r->btn_rec, UI_COLOR(UI_COL_ORANGE), 0);
            lv_label_set_text(r->lbl_rec, LV_SYMBOL_STOP " 停止保存");
        } else {
            lv_obj_set_style_bg_color(r->btn_rec, UI_COLOR(UI_COL_RED), 0);
            lv_label_set_text(r->lbl_rec, "● 开始录音");
        }
    }

    if (r->btn_play_latest && r->lbl_play_latest) {
        if (playing) {
            lv_obj_set_style_bg_color(r->btn_play_latest, UI_COLOR(UI_COL_ORANGE), 0);
            lv_label_set_text(r->lbl_play_latest, "停止回放");
            lv_obj_remove_state(r->btn_play_latest, LV_STATE_DISABLED);
        } else {
            lv_obj_set_style_bg_color(r->btn_play_latest, UI_COLOR(UI_COL_GREEN), 0);
            lv_label_set_text(r->lbl_play_latest, "回放最新");
            if (r->recording || !has_latest) {
                lv_obj_add_state(r->btn_play_latest, LV_STATE_DISABLED);
            } else {
                lv_obj_remove_state(r->btn_play_latest, LV_STATE_DISABLED);
            }
        }
    }

    if (r->btn_asr_latest && r->lbl_asr_latest) {
        if (asr_run) {
            lv_obj_set_style_bg_color(r->btn_asr_latest, UI_COLOR(UI_COL_INDIGO), 0);
            lv_label_set_text(r->lbl_asr_latest, "转写中...");
            lv_obj_add_state(r->btn_asr_latest, LV_STATE_DISABLED);
        } else {
            lv_obj_set_style_bg_color(r->btn_asr_latest, UI_COLOR(UI_COL_BLUE), 0);
            lv_label_set_text(r->lbl_asr_latest, "一键转文字");
            if (r->recording || !has_latest) {
                lv_obj_add_state(r->btn_asr_latest, LV_STATE_DISABLED);
            } else {
                lv_obj_remove_state(r->btn_asr_latest, LV_STATE_DISABLED);
            }
        }
    }
}

static void sync_detail_buttons(rec_ctx_t *r) {
    const rec_entry_t *e = selected_entry(r);
    bool playing = is_play_busy(r);
    bool asr_run = is_asr_busy(r);

    if (!e) {
        if (r->det_btn_play) lv_obj_add_state(r->det_btn_play, LV_STATE_DISABLED);
        if (r->det_lbl_play) lv_label_set_text(r->det_lbl_play, "播放");
        if (r->det_btn_asr) lv_obj_add_state(r->det_btn_asr, LV_STATE_DISABLED);
        if (r->det_lbl_asr) lv_label_set_text(r->det_lbl_asr, "转文字");
        if (r->det_btn_del) lv_obj_add_state(r->det_btn_del, LV_STATE_DISABLED);
        return;
    }

    if (r->det_btn_play && r->det_lbl_play) {
        if (playing) {
            lv_obj_set_style_bg_color(r->det_btn_play, UI_COLOR(UI_COL_ORANGE), 0);
            lv_label_set_text(r->det_lbl_play, "停止");
            lv_obj_remove_state(r->det_btn_play, LV_STATE_DISABLED);
        } else {
            lv_obj_set_style_bg_color(r->det_btn_play, UI_COLOR(UI_COL_GREEN), 0);
            lv_label_set_text(r->det_lbl_play, "播放");
            if (r->recording) lv_obj_add_state(r->det_btn_play, LV_STATE_DISABLED);
            else              lv_obj_remove_state(r->det_btn_play, LV_STATE_DISABLED);
        }
    }

    if (r->det_btn_asr && r->det_lbl_asr) {
        if (asr_run) {
            lv_obj_set_style_bg_color(r->det_btn_asr, UI_COLOR(UI_COL_INDIGO), 0);
            lv_label_set_text(r->det_lbl_asr, "转写中");
            lv_obj_add_state(r->det_btn_asr, LV_STATE_DISABLED);
        } else {
            lv_obj_set_style_bg_color(r->det_btn_asr, UI_COLOR(UI_COL_BLUE), 0);
            lv_label_set_text(r->det_lbl_asr, "转文字");
            if (r->recording) lv_obj_add_state(r->det_btn_asr, LV_STATE_DISABLED);
            else              lv_obj_remove_state(r->det_btn_asr, LV_STATE_DISABLED);
        }
    }

    if (r->det_btn_del) {
        if (r->recording || asr_run) lv_obj_add_state(r->det_btn_del, LV_STATE_DISABLED);
        else                         lv_obj_remove_state(r->det_btn_del, LV_STATE_DISABLED);
    }
}

static void sync_all_ui(rec_ctx_t *r) {
    sync_record_tab_ui(r);
    sync_detail_buttons(r);
    update_status_pill(r);
}

/* ---------------- Playback & ASR Background Workers ---------------- */

static void stop_playback(rec_ctx_t *r, bool wait_finish) {
    pthread_mutex_lock(&r->mu);
    r->play_cancel = true;
    pthread_mutex_unlock(&r->mu);
    if (!wait_finish) return;
    for (int i = 0; i < 45; i++) {
        if (!is_play_busy(r)) break;
        usleep(10000);
    }
}

static void *play_worker(void *arg) {
    play_job_t *job = (play_job_t *)arg;
    rec_ctx_t *r = job->ctx;

    bool ok = a7_audio_play_wav_ex(job->path, &r->play_cancel);
    free(job);

    pthread_mutex_lock(&r->mu);
    r->play_ok = ok;
    r->play_busy = false;
    r->play_done = true;
    pthread_mutex_unlock(&r->mu);
    return NULL;
}

static void start_playback(rec_ctx_t *r, const char *wav_path) {
    if (!wav_path || wav_path[0] == '\0') {
        a7_app_toast(r->app, "暂无可播放录音", 1300);
        return;
    }
    if (r->recording) {
        a7_app_toast(r->app, "请先停止当前录音", 1300);
        return;
    }
    if (access(wav_path, R_OK) != 0) {
        a7_app_toast(r->app, "录音文件不存在", 1300);
        return;
    }

    pthread_mutex_lock(&r->mu);
    if (r->play_busy) {
        pthread_mutex_unlock(&r->mu);
        stop_playback(r, false);
        return;
    }
    r->play_busy = true;
    r->play_done = false;
    r->play_ok = false;
    r->play_cancel = false;
    snprintf(r->play_path, sizeof(r->play_path), "%s", wav_path);
    pthread_mutex_unlock(&r->mu);

    play_job_t *job = (play_job_t *)calloc(1, sizeof(*job));
    if (!job) {
        pthread_mutex_lock(&r->mu);
        r->play_busy = false;
        pthread_mutex_unlock(&r->mu);
        return;
    }
    job->ctx = r;
    snprintf(job->path, sizeof(job->path), "%s", wav_path);

    pthread_t th;
    if (pthread_create(&th, NULL, play_worker, job) == 0) {
        pthread_detach(th);
        sync_all_ui(r);
    } else {
        free(job);
        pthread_mutex_lock(&r->mu);
        r->play_busy = false;
        pthread_mutex_unlock(&r->mu);
        a7_app_toast(r->app, "启动播放线程失败", 1400);
    }
}

static void *asr_worker(void *arg) {
    asr_job_t *job = (asr_job_t *)arg;
    rec_ctx_t *r = job->ctx;

    a7_asr_config_t cfg;
    (void)a7_asr_config_load(A7OS_ASR_CONF_PATH, &cfg);

    a7_asr_result_t res;
    memset(&res, 0, sizeof(res));
    (void)a7_asr_recognize_wav(&cfg, job->wav_path, &res);

    pthread_mutex_lock(&r->mu);
    r->asr_res = res;
    r->asr_from_tab0 = job->from_tab0;
    snprintf(r->asr_wav_path, sizeof(r->asr_wav_path), "%s", job->wav_path);
    snprintf(r->asr_wav_name, sizeof(r->asr_wav_name), "%s", job->wav_name);
    r->asr_busy = false;
    r->asr_done = true;
    pthread_mutex_unlock(&r->mu);

    free(job);
    return NULL;
}

static void start_asr_for_wav(rec_ctx_t *r, const char *wav_path,
                              const char *wav_name, bool from_tab0) {
    if (!wav_path || wav_path[0] == '\0') {
        a7_app_toast(r->app, "暂无可转写录音", 1300);
        return;
    }
    if (r->recording) {
        a7_app_toast(r->app, "请先停止录音再转文字", 1300);
        return;
    }
    if (access(wav_path, R_OK) != 0) {
        a7_app_toast(r->app, "录音文件不存在", 1300);
        return;
    }

    pthread_mutex_lock(&r->mu);
    if (r->asr_busy) {
        pthread_mutex_unlock(&r->mu);
        a7_app_toast(r->app, "正在转写中，请稍候", 1200);
        return;
    }
    r->asr_busy = true;
    r->asr_done = false;
    r->asr_from_tab0 = from_tab0;
    pthread_mutex_unlock(&r->mu);

    asr_job_t *job = (asr_job_t *)calloc(1, sizeof(*job));
    if (!job) {
        pthread_mutex_lock(&r->mu);
        r->asr_busy = false;
        pthread_mutex_unlock(&r->mu);
        return;
    }
    job->ctx = r;
    snprintf(job->wav_path, sizeof(job->wav_path), "%s", wav_path);
    snprintf(job->wav_name, sizeof(job->wav_name), "%s",
             (wav_name && wav_name[0]) ? wav_name : wav_path);
    job->from_tab0 = from_tab0;

    pthread_t th;
    if (pthread_create(&th, NULL, asr_worker, job) == 0) {
        pthread_detach(th);
        sync_all_ui(r);
        a7_app_toast(r->app, "正在语音转文字...", 1200);
    } else {
        free(job);
        pthread_mutex_lock(&r->mu);
        r->asr_busy = false;
        pthread_mutex_unlock(&r->mu);
        sync_all_ui(r);
        a7_app_toast(r->app, "启动转写线程失败", 1400);
    }
}

/* ---------------- Recording Control ---------------- */

static void start_recording(rec_ctx_t *r) {
    if (r->recording) return;
    if (is_play_busy(r)) {
        stop_playback(r, true);
    }

    if (!mkdir_p(REC_DIR_PATH)) {
        a7_app_toast(r->app, "无法创建录音目录", 1600);
        return;
    }

    build_new_wav_path(r->cur_wav_path, sizeof(r->cur_wav_path),
                       r->cur_wav_name, sizeof(r->cur_wav_name));

    r->rec = a7_audio_rec_start(r->cur_wav_path, REC_SAMPLE_RATE);
    if (!r->rec) {
        r->cur_wav_path[0] = '\0';
        r->cur_wav_name[0] = '\0';
        a7_app_toast(r->app, "麦克风打开失败", 1600);
        return;
    }

    r->recording = true;
    r->rec_start_ms = a7_app_now_ms();
    r->last_disp_tenth = UINT64_MAX;
    r->rms_disp = 0;

    if (r->timer_lbl) lv_label_set_text(r->timer_lbl, "00:00.0");
    update_rms_ui(r, 4, false);
    sync_all_ui(r);
}

static void stop_recording(rec_ctx_t *r, bool show_toast) {
    if (!r->recording || !r->rec) return;

    uint32_t dur_ms = 0u;
    bool ok = a7_audio_rec_stop(r->rec, &dur_ms);
    r->rec = NULL;
    r->recording = false;
    r->rms_disp = 0;
    update_rms_ui(r, 0, true);

    if (!ok || dur_ms < REC_MIN_SAVE_MS) {
        if (r->cur_wav_path[0] != '\0') {
            (void)unlink(r->cur_wav_path);
        }
        r->cur_wav_path[0] = '\0';
        r->cur_wav_name[0] = '\0';
        if (r->timer_lbl) lv_label_set_text(r->timer_lbl, "00:00.0");
        sync_all_ui(r);
        if (show_toast) {
            a7_app_toast(r->app, "录音过短，未保存", 1300);
        }
        return;
    }

    snprintf(r->latest_wav_path, sizeof(r->latest_wav_path), "%s", r->cur_wav_path);
    snprintf(r->latest_wav_name, sizeof(r->latest_wav_name), "%s", r->cur_wav_name);
    r->latest_dur_ms = dur_ms;
    r->latest_transcript[0] = '\0';

    if (r->timer_lbl) {
        char tbuf[16];
        format_timer_tenth(dur_ms, tbuf, sizeof(tbuf));
        lv_label_set_text(r->timer_lbl, tbuf);
    }

    scan_recordings(r, r->latest_wav_name);
    rebuild_list_ui(r);
    refresh_detail_ui(r);
    sync_all_ui(r);

    if (show_toast) {
        char msg[64];
        snprintf(msg, sizeof(msg), "已保存 %.1fs 录音", (double)dur_ms / 1000.0);
        a7_app_toast(r->app, msg, 1500);
    }
}

/* ---------------- Tab 1 List & Detail Rendering ---------------- */

static void on_list_row_clicked(lv_event_t *e) {
    rec_ctx_t *r = &g_rec;
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (idx < 0 || (size_t)idx >= r->file_count) return;
    r->sel_idx = idx;
    rebuild_list_ui(r);
    refresh_detail_ui(r);
}

static void rebuild_list_ui(rec_ctx_t *r) {
    if (!r->list_box) return;
    lv_obj_clean(r->list_box);

    if (r->file_count == 0u) {
        lv_obj_t *empty = lv_label_create(r->list_box);
        lv_obj_set_width(empty, 232);
        lv_label_set_long_mode(empty, LV_LABEL_LONG_WRAP);
        lv_label_set_text(empty, "暂无录音文件\n切回「录音」页开始录制");
        lv_obj_set_style_text_font(empty, UI_FONT_14, 0);
        lv_obj_set_style_text_color(empty, UI_COLOR(UI_COL_MUTED), 0);
        lv_obj_set_style_text_align(empty, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_pad_top(empty, 36, 0);
        return;
    }

    for (size_t i = 0u; i < r->file_count; i++) {
        const rec_entry_t *e = &r->files[i];
        bool is_sel = ((int)i == r->sel_idx);

        lv_obj_t *row = lv_obj_create(r->list_box);
        ui_style_clear_container(row);
        lv_obj_set_size(row, 238, 38);
        lv_obj_set_style_bg_color(row,
                                  UI_COLOR(is_sel ? UI_COL_SURFACE_HI : UI_COL_SURFACE_ROW), 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(row, 10, 0);
        lv_obj_set_style_pad_hor(row, 8, 0);
        lv_obj_set_style_pad_ver(row, 3, 0);
        lv_obj_set_style_pad_row(row, 1, 0);
        if (is_sel) {
            lv_obj_set_style_border_width(row, 1, 0);
            lv_obj_set_style_border_color(row, UI_COLOR(UI_COL_RED), 0);
        }
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER,
                              LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(row, on_list_row_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)i);

        /* Top row: filename + optional transcript badge */
        lv_obj_t *top_line = lv_obj_create(row);
        ui_style_clear_container(top_line);
        lv_obj_set_size(top_line, 222, 16);
        lv_obj_set_flex_flow(top_line, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(top_line, LV_FLEX_ALIGN_SPACE_BETWEEN,
                              LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(top_line, 4, 0);
        lv_obj_remove_flag(top_line, LV_OBJ_FLAG_CLICKABLE);

        lv_obj_t *nlbl = lv_label_create(top_line);
        lv_obj_set_flex_grow(nlbl, 1);
        lv_label_set_long_mode(nlbl, LV_LABEL_LONG_DOT);
        lv_label_set_text(nlbl, e->name);
        lv_obj_set_style_text_font(nlbl, UI_FONT_14, 0);
        lv_obj_set_style_text_color(nlbl, UI_COLOR(is_sel ? UI_COL_TEXT : 0xDCDCE0u), 0);
        lv_obj_remove_flag(nlbl, LV_OBJ_FLAG_CLICKABLE);

        if (e->has_txt) {
            lv_obj_t *badge = lv_label_create(top_line);
            lv_label_set_text(badge, "文");
            lv_obj_set_style_text_font(badge, UI_FONT_14, 0);
            lv_obj_set_style_text_color(badge, UI_COLOR(UI_COL_GREEN), 0);
            lv_obj_remove_flag(badge, LV_OBJ_FLAG_CLICKABLE);
        }

        /* Bottom row: estimated duration + file size */
        char dbuf[16];
        char sbuf[20];
        char meta[48];
        format_dur_mmss(e->est_sec, dbuf, sizeof(dbuf));
        format_size_str(e->size_bytes, sbuf, sizeof(sbuf));
        snprintf(meta, sizeof(meta), "%s  ·  %s", dbuf, sbuf);

        lv_obj_t *mlbl = lv_label_create(row);
        lv_label_set_text(mlbl, meta);
        lv_obj_set_style_text_font(mlbl, &lv_font_montserrat_12, 0);
        lv_obj_set_style_text_color(mlbl, UI_COLOR(UI_COL_MUTED), 0);
        lv_obj_remove_flag(mlbl, LV_OBJ_FLAG_CLICKABLE);
    }
}

static void refresh_detail_ui(rec_ctx_t *r) {
    const rec_entry_t *e = selected_entry(r);
    if (!e) {
        if (r->det_name_lbl) lv_label_set_text(r->det_name_lbl, "未选择录音");
        if (r->det_meta_lbl) lv_label_set_text(r->det_meta_lbl, "");
        if (r->det_text_lbl) {
            lv_obj_set_style_text_font(r->det_text_lbl, UI_FONT_14, 0);
            lv_label_set_text(r->det_text_lbl,
                              "录音文件保存在 /userdisk/a7os/recordings\n"
                              "支持一键语音转文字并自动归档至「笔记」。");
            lv_obj_set_style_text_color(r->det_text_lbl, UI_COLOR(UI_COL_MUTED), 0);
        }
        sync_detail_buttons(r);
        return;
    }

    if (r->det_name_lbl) {
        lv_label_set_text(r->det_name_lbl, e->name);
    }
    if (r->det_meta_lbl) {
        char dbuf[16];
        char sbuf[20];
        char meta[48];
        format_dur_mmss(e->est_sec, dbuf, sizeof(dbuf));
        format_size_str(e->size_bytes, sbuf, sizeof(sbuf));
        snprintf(meta, sizeof(meta), "%s · %s", dbuf, sbuf);
        lv_label_set_text(r->det_meta_lbl, meta);
    }

    if (r->det_text_lbl) {
        static char txt_buf[REC_TXT_PREVIEW_MAX];
        if (load_sidecar_txt(e->path, txt_buf, sizeof(txt_buf))) {
            lv_obj_set_style_text_font(r->det_text_lbl, &a7_font_cn_full_18, 0);
            lv_label_set_text(r->det_text_lbl, txt_buf);
            lv_obj_set_style_text_color(r->det_text_lbl, UI_COLOR(UI_COL_TEXT), 0);
        } else {
            lv_obj_set_style_text_font(r->det_text_lbl, UI_FONT_14, 0);
            lv_label_set_text(r->det_text_lbl,
                              "尚未转文字，点击下方「转文字」即可识别并自动存入笔记。");
            lv_obj_set_style_text_color(r->det_text_lbl, UI_COLOR(UI_COL_MUTED), 0);
        }
        if (r->det_scroll) lv_obj_scroll_to_y(r->det_scroll, 0, LV_ANIM_OFF);
    }

    sync_detail_buttons(r);
}

/* ---------------- Tab Switching ---------------- */

static void switch_tab(rec_ctx_t *r, rec_tab_t tab) {
    r->active_tab = tab;
    if (tab == TAB_RECORD) {
        if (r->page_rec) lv_obj_remove_flag(r->page_rec, LV_OBJ_FLAG_HIDDEN);
        if (r->page_list) lv_obj_add_flag(r->page_list, LV_OBJ_FLAG_HIDDEN);
    } else {
        if (r->page_rec) lv_obj_add_flag(r->page_rec, LV_OBJ_FLAG_HIDDEN);
        if (r->page_list) lv_obj_remove_flag(r->page_list, LV_OBJ_FLAG_HIDDEN);
        scan_recordings(r, NULL);
        rebuild_list_ui(r);
        refresh_detail_ui(r);
    }

    for (int i = 0; i < 2; i++) {
        if (!r->tab_btns[i]) continue;
        bool active = ((int)tab == i);
        lv_obj_set_style_bg_color(r->tab_btns[i],
                                  UI_COLOR(active ? UI_COL_RED : UI_COL_SURFACE), 0);
    }
    sync_all_ui(r);
}

/* ---------------- Event Handlers ---------------- */

static void on_tab_clicked(lv_event_t *e) {
    rec_ctx_t *r = &g_rec;
    intptr_t idx = (intptr_t)lv_event_get_user_data(e);
    if (idx == 0 || idx == 1) {
        switch_tab(r, (rec_tab_t)idx);
    }
}

static void on_rec_btn_clicked(lv_event_t *e) {
    (void)e;
    rec_ctx_t *r = &g_rec;
    if (r->recording) {
        stop_recording(r, true);
    } else {
        start_recording(r);
    }
}

static void on_play_latest_clicked(lv_event_t *e) {
    (void)e;
    rec_ctx_t *r = &g_rec;
    if (is_play_busy(r)) {
        stop_playback(r, false);
        return;
    }
    start_playback(r, r->latest_wav_path);
}

static void on_asr_latest_clicked(lv_event_t *e) {
    (void)e;
    rec_ctx_t *r = &g_rec;
    start_asr_for_wav(r, r->latest_wav_path, r->latest_wav_name, true);
}

static void on_rec_prev_clicked(lv_event_t *e) {
    (void)e;
    rec_ctx_t *r = &g_rec;
    if (r->latest_transcript[0] == '\0' || !r->txt_modal) return;
    if (r->txt_modal_title) {
        char hdr[160];
        snprintf(hdr, sizeof(hdr), "%.80s · 已存笔记（轻点关闭）",
                 r->latest_wav_name[0] ? r->latest_wav_name : "语音转写");
        lv_label_set_text(r->txt_modal_title, hdr);
    }
    if (r->txt_modal_body) {
        lv_label_set_text(r->txt_modal_body, r->latest_transcript);
    }
    lv_obj_remove_flag(r->txt_modal, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(r->txt_modal);
}

static void on_txt_modal_close(lv_event_t *e) {
    (void)e;
    if (g_rec.txt_modal) lv_obj_add_flag(g_rec.txt_modal, LV_OBJ_FLAG_HIDDEN);
}

static void on_det_play_clicked(lv_event_t *e) {
    (void)e;
    rec_ctx_t *r = &g_rec;
    if (is_play_busy(r)) {
        stop_playback(r, false);
        return;
    }
    const rec_entry_t *ent = selected_entry(r);
    if (!ent) return;
    start_playback(r, ent->path);
}

static void on_det_asr_clicked(lv_event_t *e) {
    (void)e;
    rec_ctx_t *r = &g_rec;
    const rec_entry_t *ent = selected_entry(r);
    if (!ent) return;
    start_asr_for_wav(r, ent->path, ent->name, false);
}

static void on_det_del_clicked(lv_event_t *e) {
    (void)e;
    rec_ctx_t *r = &g_rec;
    const rec_entry_t *ent = selected_entry(r);
    if (!ent || !r->del_modal) return;
    if (r->del_modal_title) {
        char q[128];
        snprintf(q, sizeof(q), "确定删除「%.28s」？", ent->name);
        lv_label_set_text(r->del_modal_title, q);
    }
    lv_obj_remove_flag(r->del_modal, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(r->del_modal);
}

static void on_del_cancel_clicked(lv_event_t *e) {
    (void)e;
    if (g_rec.del_modal) lv_obj_add_flag(g_rec.del_modal, LV_OBJ_FLAG_HIDDEN);
}

static void on_del_confirm_clicked(lv_event_t *e) {
    (void)e;
    rec_ctx_t *r = &g_rec;
    if (r->del_modal) lv_obj_add_flag(r->del_modal, LV_OBJ_FLAG_HIDDEN);

    const rec_entry_t *ent = selected_entry(r);
    if (!ent) return;

    char wav_path[256];
    char txt_path[280];
    snprintf(wav_path, sizeof(wav_path), "%s", ent->path);
    make_txt_sidecar_path(wav_path, txt_path, sizeof(txt_path));

    /* Stop playback first if deleting the currently playing file */
    pthread_mutex_lock(&r->mu);
    bool playing_this = r->play_busy && (strcmp(r->play_path, wav_path) == 0);
    pthread_mutex_unlock(&r->mu);
    if (playing_this) {
        stop_playback(r, true);
    }

    bool ok = (unlink(wav_path) == 0);
    (void)unlink(txt_path);

    if (strcmp(r->latest_wav_path, wav_path) == 0) {
        r->latest_wav_path[0] = '\0';
        r->latest_wav_name[0] = '\0';
        r->latest_dur_ms = 0u;
        r->latest_transcript[0] = '\0';
    }

    scan_recordings(r, NULL);
    rebuild_list_ui(r);
    refresh_detail_ui(r);
    sync_all_ui(r);

    a7_app_toast(r->app, ok ? "已删除录音及文字" : "删除失败", 1300);
}

/* ---------------- App Runtime Callbacks ---------------- */

static void on_app_key(a7_app_t *app, a7_key_event_t ev, void *ud) {
    rec_ctx_t *r = (rec_ctx_t *)ud;

    switch (ev) {
    case A7_KEY_VOICE_DOWN:
        r->voice_key_down = true;
        r->voice_key_down_ms = a7_app_now_ms();
        break;

    case A7_KEY_VOICE_UP:
        if (r->voice_key_down) {
            uint64_t now = a7_app_now_ms();
            uint64_t held_ms = (now >= r->voice_key_down_ms)
                                   ? (now - r->voice_key_down_ms) : 0u;
            r->voice_key_down = false;

            if (r->txt_modal && !lv_obj_has_flag(r->txt_modal, LV_OBJ_FLAG_HIDDEN)) {
                lv_obj_add_flag(r->txt_modal, LV_OBJ_FLAG_HIDDEN);
                break;
            }
            if (r->del_modal && !lv_obj_has_flag(r->del_modal, LV_OBJ_FLAG_HIDDEN)) {
                lv_obj_add_flag(r->del_modal, LV_OBJ_FLAG_HIDDEN);
                break;
            }

            if (r->active_tab == TAB_RECORD) {
                if (held_ms < REC_VOICE_LONG_MS) {
                    /* Short press on Tab 0 toggles recording */
                    if (r->recording) {
                        stop_recording(r, true);
                    } else {
                        start_recording(r);
                    }
                } else if (!r->recording) {
                    a7_app_quit(app);
                }
            } else {
                if (r->recording) {
                    stop_recording(r, true);
                } else if (is_play_busy(r)) {
                    stop_playback(r, false);
                } else {
                    a7_app_quit(app);
                }
            }
        }
        break;

    case A7_KEY_HOME_SHORT:
        a7_app_quit(app);
        break;

    default:
        break;
    }
}

static void utf8_trim_tail_rec(char *s) {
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

static void save_transcript_to_notes(rec_ctx_t *r, const char *wav_name,
                                     const char *text, bool *out_saved) {
    a7_note_t note;
    memset(&note, 0, sizeof(note));
    snprintf(note.tag, sizeof(note.tag), "%s", "笔记");
    snprintf(note.front, sizeof(note.front), "%s", text);
    snprintf(note.back, sizeof(note.back), "来源: 课堂录音 (%s)",
             (wav_name && wav_name[0]) ? wav_name : "rec.wav");
    note.mastered = false;
    bool ok = a7_notes_save(NULL, &note);
    if (out_saved) *out_saved = ok;
    (void)r;
}

static void on_app_tick(a7_app_t *app, uint64_t now_ms, void *ud) {
    (void)app;
    rec_ctx_t *r = (rec_ctx_t *)ud;

    /* 1. Streaming 16kHz ALSA capture & live RMS meter */
    if (r->recording && r->rec) {
        int peak_rms = -1;
        bool io_err = false;
        for (int k = 0; k < 8; k++) {
            int rms = 0;
            int n = a7_audio_rec_step(r->rec, (k == 0) ? 2 : 0, &rms);
            if (n < 0) {
                io_err = true;
                break;
            }
            if (n == 0) break;
            if (rms > peak_rms) peak_rms = rms;
        }

        if (io_err) {
            stop_recording(r, false);
            a7_app_toast(r->app, "录音写入异常，已保存当前内容", 1800);
        } else {
            if (peak_rms >= 0) {
                /* Fast attack, smooth decay VU response */
                if (peak_rms >= r->rms_disp) {
                    r->rms_disp = peak_rms;
                } else {
                    r->rms_disp = (r->rms_disp * 2 + peak_rms) / 3;
                }
                update_rms_ui(r, r->rms_disp, true);
            }

            uint64_t el = (now_ms >= r->rec_start_ms) ? (now_ms - r->rec_start_ms) : 0u;
            uint64_t tenth = el / 100ULL;
            if (tenth != r->last_disp_tenth) {
                r->last_disp_tenth = tenth;
                if (r->timer_lbl) {
                    char tbuf[16];
                    format_timer_tenth(el, tbuf, sizeof(tbuf));
                    lv_label_set_text(r->timer_lbl, tbuf);
                }
            }
        }
    }

    /* 2. Poll playback worker completion */
    bool got_play = false;
    bool play_ok = false;
    bool was_canceled = false;
    pthread_mutex_lock(&r->mu);
    if (r->play_done) {
        got_play = true;
        play_ok = r->play_ok;
        was_canceled = r->play_cancel;
        r->play_done = false;
    }
    pthread_mutex_unlock(&r->mu);

    if (got_play) {
        sync_all_ui(r);
        if (!play_ok && !was_canceled) {
            a7_app_toast(r->app, "播放失败，请检查音频设备", 1500);
        }
    }

    /* 3. Poll ASR worker completion */
    bool got_asr = false;
    bool from_tab0 = false;
    char wav_path[256];
    char wav_name[96];
    a7_asr_result_t *ares = NULL;

    pthread_mutex_lock(&r->mu);
    if (r->asr_done) {
        got_asr = true;
        from_tab0 = r->asr_from_tab0;
        snprintf(wav_path, sizeof(wav_path), "%s", r->asr_wav_path);
        snprintf(wav_name, sizeof(wav_name), "%s", r->asr_wav_name);
        ares = (a7_asr_result_t *)calloc(1, sizeof(*ares));
        if (ares) {
            *ares = r->asr_res;
        }
        r->asr_done = false;
    }
    pthread_mutex_unlock(&r->mu);

    if (got_asr) {
        if (ares && ares->ok && ares->text[0] != '\0') {
            (void)save_sidecar_txt(wav_path, ares->text);
            bool note_ok = false;
            save_transcript_to_notes(r, wav_name, ares->text, &note_ok);

            char clip_buf[A7_CLIP_MAX_TEXT];
            snprintf(clip_buf, sizeof(clip_buf), "%s", ares->text);
            utf8_trim_tail_rec(clip_buf);
            (void)a7_clip_set(clip_buf, "recorder");

            char preview[156];
            size_t pw = 0u;
            for (const char *p = ares->text; *p != '\0' && pw + 1u < sizeof(preview); p++) {
                if (*p == '\r' || *p == '\n' || *p == '\t') {
                    if (pw > 0u && preview[pw - 1u] != ' ') preview[pw++] = ' ';
                } else {
                    preview[pw++] = *p;
                }
            }
            preview[pw] = '\0';
            utf8_trim_tail_rec(preview);
            (void)a7_notify_push(A7_NOTIFY_INFO, "recorder", "录音转写完成",
                                 preview[0] ? preview : wav_name);

            if (from_tab0 || strcmp(r->latest_wav_path, wav_path) == 0) {
                snprintf(r->latest_transcript, sizeof(r->latest_transcript),
                         "%s", ares->text);
            }

            scan_recordings(r, wav_name);
            rebuild_list_ui(r);
            refresh_detail_ui(r);
            sync_all_ui(r);

            a7_app_toast(r->app,
                         note_ok ? "转写完成，已存笔记并复制" : "转写完成，已保存并复制",
                         1800);
        } else {
            sync_all_ui(r);
            a7_app_toast(r->app,
                         (ares && ares->error[0]) ? ares->error : "语音转文字失败",
                         1800);
        }
        free(ares);
    }
}

/* ---------------- UI Builders ---------------- */

static lv_obj_t *make_pill_btn(lv_obj_t *parent, const char *txt, uint32_t bg,
                               int32_t h, int32_t radius, const lv_font_t *font,
                               lv_event_cb_t cb, void *ud, lv_obj_t **out_lbl) {
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_height(btn, h);
    ui_style_button(btn, bg, UI_COL_TEXT, radius);
    lv_obj_set_style_pad_hor(btn, 6, 0);
    ui_anim_bind_press_feedback(btn);
    if (cb) lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, ud);

    lv_obj_t *lbl = lv_label_create(btn);
    lv_label_set_text(lbl, txt);
    lv_obj_set_style_text_font(lbl, font ? font : UI_FONT_14, 0);
    lv_obj_center(lbl);
    if (out_lbl) *out_lbl = lbl;
    return btn;
}

static void build_topbar_tabs(rec_ctx_t *r) {
    lv_obj_t *tc = a7_app_topbar_center(r->app);
    lv_obj_set_width(tc, 168);

    static const char *const k_names[2] = { "录音", "列表" };
    for (int i = 0; i < 2; i++) {
        lv_obj_t *btn = lv_button_create(tc);
        lv_obj_set_size(btn, 74, 22);
        ui_style_button(btn, (i == 0) ? UI_COL_RED : UI_COL_SURFACE, UI_COL_TEXT, 11);
        ui_anim_bind_press_feedback(btn);
        lv_obj_add_event_cb(btn, on_tab_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)i);

        lv_obj_t *lbl = lv_label_create(btn);
        lv_label_set_text(lbl, k_names[i]);
        lv_obj_set_style_text_font(lbl, UI_FONT_14, 0);
        lv_obj_center(lbl);
        r->tab_btns[i] = btn;
    }
}

static void build_tab_record(rec_ctx_t *r, lv_obj_t *body) {
    lv_obj_t *page = lv_obj_create(body);
    ui_style_clear_container(page);
    lv_obj_set_pos(page, 0, 0);
    lv_obj_set_size(page, UI_W, UI_CONTENT_H);
    lv_obj_set_style_pad_hor(page, 8, 0);
    lv_obj_set_style_pad_ver(page, 5, 0);
    lv_obj_set_style_pad_column(page, 8, 0);
    lv_obj_set_flex_flow(page, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(page, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    r->page_rec = page;

    /* Left card: 340x134 */
    lv_obj_t *left_card = lv_obj_create(page);
    ui_style_card(left_card, 16);
    lv_obj_remove_flag(left_card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(left_card, 340, 134);
    lv_obj_set_style_pad_hor(left_card, 12, 0);
    lv_obj_set_style_pad_ver(left_card, 8, 0);
    lv_obj_set_flex_flow(left_card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(left_card, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    /* Timer row with live recording indicator dot */
    lv_obj_t *timer_wrap = lv_obj_create(left_card);
    ui_style_clear_container(timer_wrap);
    lv_obj_set_size(timer_wrap, 316, 48);

    r->rec_dot = lv_obj_create(timer_wrap);
    ui_style_clear_container(r->rec_dot);
    lv_obj_set_size(r->rec_dot, 10, 10);
    lv_obj_set_style_radius(r->rec_dot, 5, 0);
    lv_obj_set_style_bg_color(r->rec_dot, UI_COLOR(UI_COL_DIM), 0);
    lv_obj_set_style_bg_opa(r->rec_dot, LV_OPA_COVER, 0);
    lv_obj_align(r->rec_dot, LV_ALIGN_LEFT_MID, 14, 0);

    r->timer_lbl = lv_label_create(timer_wrap);
    lv_label_set_text(r->timer_lbl, "00:00.0");
    lv_obj_set_style_text_font(r->timer_lbl, &lv_font_montserrat_22, 0);
    lv_obj_set_style_text_color(r->timer_lbl, UI_COLOR(UI_COL_TEXT), 0);
    lv_obj_set_style_text_letter_space(r->timer_lbl, 1, 0);
    lv_obj_set_style_transform_scale(r->timer_lbl, 512, 0); /* 2.0x crisp digits */
    lv_obj_set_style_transform_pivot_x(r->timer_lbl, LV_PCT(50), 0);
    lv_obj_set_style_transform_pivot_y(r->timer_lbl, LV_PCT(50), 0);
    lv_obj_center(r->timer_lbl);

    /* Animated RMS level meter row */
    lv_obj_t *rms_row = lv_obj_create(left_card);
    ui_style_clear_container(rms_row);
    lv_obj_set_size(rms_row, 316, 16);
    lv_obj_set_flex_flow(rms_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(rms_row, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(rms_row, 8, 0);

    r->rms_bar = lv_bar_create(rms_row);
    lv_obj_set_size(r->rms_bar, 274, 10);
    lv_bar_set_range(r->rms_bar, 0, 100);
    lv_bar_set_value(r->rms_bar, 0, LV_ANIM_OFF);
    ui_style_bar(r->rms_bar, UI_COL_GREEN, 5);
    lv_obj_set_style_anim_duration(r->rms_bar, 65, 0);

    r->rms_lbl = lv_label_create(rms_row);
    lv_obj_set_width(r->rms_lbl, 34);
    lv_label_set_text(r->rms_lbl, "0%");
    lv_obj_set_style_text_font(r->rms_lbl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(r->rms_lbl, UI_COLOR(UI_COL_MUTED), 0);
    lv_obj_set_style_text_align(r->rms_lbl, LV_TEXT_ALIGN_RIGHT, 0);

    /* Subtitle */
    r->rec_sub_lbl = lv_label_create(left_card);
    lv_obj_set_width(r->rec_sub_lbl, 316);
    lv_label_set_long_mode(r->rec_sub_lbl, LV_LABEL_LONG_DOT);
    lv_label_set_text(r->rec_sub_lbl, "16kHz WAV · 可按物理语音键开始/停止");
    lv_obj_set_style_text_font(r->rec_sub_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(r->rec_sub_lbl, UI_COLOR(UI_COL_MUTED), 0);
    lv_obj_set_style_text_align(r->rec_sub_lbl, LV_TEXT_ALIGN_CENTER, 0);

    /* Latest file / transcript preview strip (tap to expand full transcript) */
    r->rec_prev_box = lv_obj_create(left_card);
    ui_style_clear_container(r->rec_prev_box);
    lv_obj_set_size(r->rec_prev_box, 316, 26);
    lv_obj_set_style_bg_color(r->rec_prev_box, UI_COLOR(UI_COL_BG), 0);
    lv_obj_set_style_bg_opa(r->rec_prev_box, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(r->rec_prev_box, 8, 0);
    lv_obj_set_style_pad_hor(r->rec_prev_box, 8, 0);
    lv_obj_set_flex_flow(r->rec_prev_box, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r->rec_prev_box, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(r->rec_prev_box, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(r->rec_prev_box, on_rec_prev_clicked, LV_EVENT_CLICKED, NULL);

    r->rec_prev_lbl = lv_label_create(r->rec_prev_box);
    lv_obj_set_width(r->rec_prev_lbl, 300);
    lv_label_set_long_mode(r->rec_prev_lbl, LV_LABEL_LONG_DOT);
    lv_label_set_text(r->rec_prev_lbl, "最新: 暂无录音");
    lv_obj_set_style_text_font(r->rec_prev_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(r->rec_prev_lbl, UI_COLOR(UI_COL_DIM), 0);
    lv_obj_remove_flag(r->rec_prev_lbl, LV_OBJ_FLAG_CLICKABLE);

    /* Right card: 276x134 */
    lv_obj_t *right_card = lv_obj_create(page);
    ui_style_card(right_card, 16);
    lv_obj_remove_flag(right_card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(right_card, 276, 134);
    lv_obj_set_style_pad_all(right_card, 10, 0);
    lv_obj_set_flex_flow(right_card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(right_card, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    /* Big primary record/stop pill button */
    r->btn_rec = make_pill_btn(right_card, "● 开始录音", UI_COL_RED, 62, 31,
                               UI_FONT_18, on_rec_btn_clicked, NULL, &r->lbl_rec);
    lv_obj_set_width(r->btn_rec, 256);

    /* Secondary action row: 回放最新 + 一键转文字 */
    lv_obj_t *act_row = lv_obj_create(right_card);
    ui_style_clear_container(act_row);
    lv_obj_set_size(act_row, 256, 40);
    lv_obj_set_flex_flow(act_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(act_row, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(act_row, 8, 0);

    r->btn_play_latest = make_pill_btn(act_row, "回放最新", UI_COL_GREEN, 40, 14,
                                       UI_FONT_14, on_play_latest_clicked, NULL,
                                       &r->lbl_play_latest);
    lv_obj_set_flex_grow(r->btn_play_latest, 1);

    r->btn_asr_latest = make_pill_btn(act_row, "一键转文字", UI_COL_BLUE, 40, 14,
                                      UI_FONT_14, on_asr_latest_clicked, NULL,
                                      &r->lbl_asr_latest);
    lv_obj_set_flex_grow(r->btn_asr_latest, 1);
}

static void build_tab_list(rec_ctx_t *r, lv_obj_t *body) {
    lv_obj_t *page = lv_obj_create(body);
    ui_style_clear_container(page);
    lv_obj_set_pos(page, 0, 0);
    lv_obj_set_size(page, UI_W, UI_CONTENT_H);
    lv_obj_set_style_pad_hor(page, 8, 0);
    lv_obj_set_style_pad_ver(page, 5, 0);
    lv_obj_set_style_pad_column(page, 8, 0);
    lv_obj_set_flex_flow(page, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(page, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(page, LV_OBJ_FLAG_HIDDEN);
    r->page_list = page;

    /* Left scrollable file list: 252x134 */
    r->list_box = lv_obj_create(page);
    ui_style_card(r->list_box, 14);
    lv_obj_set_size(r->list_box, 252, 134);
    lv_obj_set_style_pad_all(r->list_box, 6, 0);
    lv_obj_set_style_pad_row(r->list_box, 4, 0);
    lv_obj_set_flex_flow(r->list_box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(r->list_box, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(r->list_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(r->list_box, LV_DIR_VER);

    /* Right detail & transcript card: 364x134 */
    lv_obj_t *det_card = lv_obj_create(page);
    ui_style_card(det_card, 14);
    lv_obj_remove_flag(det_card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(det_card, 364, 134);
    lv_obj_set_style_pad_hor(det_card, 8, 0);
    lv_obj_set_style_pad_ver(det_card, 6, 0);
    lv_obj_set_flex_flow(det_card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(det_card, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    /* Detail header: filename + duration/size */
    lv_obj_t *dhdr = lv_obj_create(det_card);
    ui_style_clear_container(dhdr);
    lv_obj_set_size(dhdr, 348, 20);
    lv_obj_set_flex_flow(dhdr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(dhdr, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(dhdr, 6, 0);

    r->det_name_lbl = lv_label_create(dhdr);
    lv_obj_set_flex_grow(r->det_name_lbl, 1);
    lv_label_set_long_mode(r->det_name_lbl, LV_LABEL_LONG_DOT);
    lv_label_set_text(r->det_name_lbl, "未选择录音");
    lv_obj_set_style_text_font(r->det_name_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(r->det_name_lbl, UI_COLOR(UI_COL_TEXT), 0);

    r->det_meta_lbl = lv_label_create(dhdr);
    lv_label_set_text(r->det_meta_lbl, "");
    lv_obj_set_style_text_font(r->det_meta_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(r->det_meta_lbl, UI_COLOR(UI_COL_MUTED), 0);

    /* Scrollable transcript preview (&a7_font_cn_full_18) */
    r->det_scroll = lv_obj_create(det_card);
    ui_style_clear_container(r->det_scroll);
    lv_obj_set_size(r->det_scroll, 348, 68);
    lv_obj_set_style_bg_color(r->det_scroll, UI_COLOR(UI_COL_BG), 0);
    lv_obj_set_style_bg_opa(r->det_scroll, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(r->det_scroll, 10, 0);
    lv_obj_set_style_pad_all(r->det_scroll, 6, 0);
    lv_obj_add_flag(r->det_scroll, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(r->det_scroll, LV_DIR_VER);

    r->det_text_lbl = lv_label_create(r->det_scroll);
    lv_obj_set_width(r->det_text_lbl, 332);
    lv_label_set_long_mode(r->det_text_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(r->det_text_lbl, &a7_font_cn_full_18, 0);
    lv_obj_set_style_text_color(r->det_text_lbl, UI_COLOR(UI_COL_MUTED), 0);

    /* Bottom 3 action buttons: 播放 / 转文字 / 删除 */
    lv_obj_t *act_row = lv_obj_create(det_card);
    ui_style_clear_container(act_row);
    lv_obj_set_size(act_row, 348, 28);
    lv_obj_set_flex_flow(act_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(act_row, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(act_row, 6, 0);

    r->det_btn_play = make_pill_btn(act_row, "播放", UI_COL_GREEN, 28, 14,
                                    UI_FONT_14, on_det_play_clicked, NULL,
                                    &r->det_lbl_play);
    lv_obj_set_flex_grow(r->det_btn_play, 1);

    r->det_btn_asr = make_pill_btn(act_row, "转文字", UI_COL_BLUE, 28, 14,
                                   UI_FONT_14, on_det_asr_clicked, NULL,
                                   &r->det_lbl_asr);
    lv_obj_set_flex_grow(r->det_btn_asr, 1);

    r->det_btn_del = make_pill_btn(act_row, "删除", UI_COL_BTN_SEC, 28, 14,
                                   UI_FONT_14, on_det_del_clicked, NULL, NULL);
    lv_obj_set_flex_grow(r->det_btn_del, 1);
}

static void build_modals(rec_ctx_t *r) {
    lv_obj_t *scr = lv_screen_active();

    /* Fullscreen transcript preview modal (from Tab 0 strip tap) */
    r->txt_modal = lv_obj_create(scr);
    ui_style_clear_container(r->txt_modal);
    lv_obj_set_pos(r->txt_modal, 0, 0);
    lv_obj_set_size(r->txt_modal, UI_W, UI_H);
    lv_obj_set_style_bg_color(r->txt_modal, UI_COLOR(UI_COL_BG), 0);
    lv_obj_set_style_bg_opa(r->txt_modal, LV_OPA_80, 0);
    lv_obj_add_flag(r->txt_modal, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(r->txt_modal, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(r->txt_modal, on_txt_modal_close, LV_EVENT_CLICKED, NULL);

    lv_obj_t *tcard = lv_obj_create(r->txt_modal);
    ui_style_card(tcard, 16);
    lv_obj_set_style_bg_color(tcard, UI_COLOR(UI_COL_MODAL), 0);
    lv_obj_remove_flag(tcard, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(tcard, 580, 144);
    lv_obj_center(tcard);
    lv_obj_set_style_pad_hor(tcard, 12, 0);
    lv_obj_set_style_pad_ver(tcard, 8, 0);
    lv_obj_set_flex_flow(tcard, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(tcard, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    r->txt_modal_title = lv_label_create(tcard);
    lv_obj_set_width(r->txt_modal_title, 556);
    lv_label_set_long_mode(r->txt_modal_title, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(r->txt_modal_title, UI_FONT_14, 0);
    lv_obj_set_style_text_color(r->txt_modal_title, UI_COLOR(UI_COL_BLUE), 0);

    lv_obj_t *tscroll = lv_obj_create(tcard);
    ui_style_clear_container(tscroll);
    lv_obj_set_size(tscroll, 556, 102);
    lv_obj_set_style_bg_color(tscroll, UI_COLOR(UI_COL_BG), 0);
    lv_obj_set_style_bg_opa(tscroll, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(tscroll, 10, 0);
    lv_obj_set_style_pad_all(tscroll, 8, 0);
    lv_obj_add_flag(tscroll, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(tscroll, LV_DIR_VER);

    r->txt_modal_body = lv_label_create(tscroll);
    lv_obj_set_width(r->txt_modal_body, 536);
    lv_label_set_long_mode(r->txt_modal_body, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(r->txt_modal_body, &a7_font_cn_full_18, 0);
    lv_obj_set_style_text_color(r->txt_modal_body, UI_COLOR(UI_COL_TEXT), 0);

    /* Delete confirmation modal */
    r->del_modal = lv_obj_create(scr);
    ui_style_clear_container(r->del_modal);
    lv_obj_set_pos(r->del_modal, 0, 0);
    lv_obj_set_size(r->del_modal, UI_W, UI_H);
    lv_obj_set_style_bg_color(r->del_modal, UI_COLOR(UI_COL_BG), 0);
    lv_obj_set_style_bg_opa(r->del_modal, LV_OPA_70, 0);
    lv_obj_add_flag(r->del_modal, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(r->del_modal, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(r->del_modal, on_del_cancel_clicked, LV_EVENT_CLICKED, NULL);

    lv_obj_t *dcard = lv_obj_create(r->del_modal);
    ui_style_card(dcard, 16);
    lv_obj_set_style_bg_color(dcard, UI_COLOR(UI_COL_MODAL), 0);
    lv_obj_remove_flag(dcard, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(dcard, 320, 102);
    lv_obj_center(dcard);
    lv_obj_set_style_pad_all(dcard, 12, 0);
    lv_obj_set_flex_flow(dcard, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(dcard, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    r->del_modal_title = lv_label_create(dcard);
    lv_obj_set_width(r->del_modal_title, 296);
    lv_label_set_long_mode(r->del_modal_title, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(r->del_modal_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(r->del_modal_title, &a7_font_cn_full_18, 0);
    lv_obj_set_style_text_color(r->del_modal_title, UI_COLOR(UI_COL_TEXT), 0);
    lv_label_set_text(r->del_modal_title, "确定删除该录音？");

    lv_obj_t *dbtns = lv_obj_create(dcard);
    ui_style_clear_container(dbtns);
    lv_obj_set_size(dbtns, 296, 32);
    lv_obj_set_flex_flow(dbtns, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(dbtns, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(dbtns, 12, 0);

    lv_obj_t *btn_c = make_pill_btn(dbtns, "取消", UI_COL_BTN_SEC, 32, 16,
                                    UI_FONT_14, on_del_cancel_clicked, NULL, NULL);
    lv_obj_set_flex_grow(btn_c, 1);

    lv_obj_t *btn_d = make_pill_btn(dbtns, "确认删除", UI_COL_RED, 32, 16,
                                    UI_FONT_14, on_del_confirm_clicked, NULL, NULL);
    lv_obj_set_flex_grow(btn_d, 1);
}

static void build_ui(rec_ctx_t *r) {
    build_topbar_tabs(r);
    lv_obj_t *body = a7_app_content(r->app);
    build_tab_record(r, body);
    build_tab_list(r, body);
    build_modals(r);
}

/* ---------------- Main Entry ---------------- */

int main(int argc, char **argv) {
    rec_tab_t init_tab = TAB_RECORD;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--tab") == 0 && i + 1 < argc) {
            if (strcmp(argv[i + 1], "list") == 0) init_tab = TAB_LIST;
            i++;
        }
    }

    memset(&g_rec, 0, sizeof(g_rec));
    g_rec.sel_idx = -1;
    g_rec.last_disp_tenth = UINT64_MAX;
    pthread_mutex_init(&g_rec.mu, NULL);

    (void)mkdir_p(REC_DIR_PATH);
    (void)a7_asr_config_ensure_template(A7OS_ASR_CONF_PATH);

    a7_app_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.app_id = "a7-recorder";
    cfg.title = "录音笔记";
    cfg.voice_raw_mode = true;
    cfg.idle_timeout_sec = 180;
    cfg.on_key = on_app_key;
    cfg.on_tick = on_app_tick;
    cfg.user_data = &g_rec;

    g_rec.app = a7_app_init(&cfg);
    if (!g_rec.app) {
        fprintf(stderr, "a7-recorder: a7_app_init failed\n");
        pthread_mutex_destroy(&g_rec.mu);
        return 1;
    }

    build_ui(&g_rec);
    scan_recordings(&g_rec, NULL);
    rebuild_list_ui(&g_rec);
    refresh_detail_ui(&g_rec);
    switch_tab(&g_rec, init_tab);

    int rc = a7_app_run(g_rec.app);

    /* Safe ALSA cleanup: finalize/close active capture & drop active playback */
    if (g_rec.recording && g_rec.rec) {
        uint32_t dur_ms = 0u;
        bool ok = a7_audio_rec_stop(g_rec.rec, &dur_ms);
        g_rec.rec = NULL;
        g_rec.recording = false;
        if ((!ok || dur_ms < REC_MIN_SAVE_MS) && g_rec.cur_wav_path[0] != '\0') {
            (void)unlink(g_rec.cur_wav_path);
        }
    }
    if (is_play_busy(&g_rec)) {
        stop_playback(&g_rec, true);
    }

    a7_app_deinit(g_rec.app);

    if (is_play_busy(&g_rec) || is_asr_busy(&g_rec)) {
        /* Detached playback/ASR thread still running; avoid destroying active mutex */
        fflush(NULL);
        _exit(rc);
    }

    pthread_mutex_destroy(&g_rec.mu);
    return rc;
}
