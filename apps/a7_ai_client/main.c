/*
 * A7-PenOS Flagship Native AI Client (a7-ai-client)
 *
 * 640x172 RGB565 LVGL 9.2 application built on liba7app + liba7hal:
 *  - 28px Topbar: 1-tap scene switcher (搜题/翻译/词汇/问答), live state & timer pill,
 *    plus 会话 / 新聊 / 设置 compact buttons.
 *  - Explicit 8-state machine:
 *      IDLE / SCANNING / STITCHING / THINKING / STREAMING / DONE / ERROR / CANCELLED
 *  - Background OpenAI-compatible SSE streaming worker with instant curl cancellation
 *    and 85ms throttled incremental rendering of ONLY the active assistant bubble.
 *  - Rich Markdown + 2D Unicode LaTeX math (a7_ai_md_render_into) + collapsible
 *    reasoning_content trace (collapsed by default; subtle single-line excerpt while thinking).
 *  - Smart auto-scroll with floating "↓ 回到底部" button when scrolled up.
 *  - Multimodal input: hardware pen-tip multi-line 10s scan stitching + math OCR +
 *    recent scan PNG picker + fullscreen stitched PNG preview + Pinyin soft keyboard +
 *    hardware Voice key PTT / on-screen ASR voice follow-up.
 *  - Multi-session JSON persistence (/userdisk/a7os/ai_sessions) + Settings modal
 *    (provider presets, async /v1/models picker, 4-level reasoning_effort, scan toggles).
 *
 * Stack & RAM Discipline:
 *  - Main app state and large transfer structs allocated on heap (< 4 KiB per stack frame).
 *  - Zero <ctype.h> usage (uClibc-ng safe).
 */
#include "a7os/ai.h"
#include "a7os/ai_client_core.h"
#include "a7os/app.h"
#include "a7os/asr.h"
#include "a7os/audio.h"
#include "a7os/ime.h"
#include "a7os/ocr.h"
#include "a7os/scan_session.h"
#include "a7os/scanner.h"
#include "lvgl/src/libs/lodepng/lodepng.h"
#include "ui/ui_anim.h"
#include "ui/ui_theme.h"

#include <dirent.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* ---------------- Constants ---------------- */

#define AI_STREAM_THROTTLE_MS  85u
#define AI_MAX_SCAN_FRAMES     420u
#define AI_MAX_CONTEXT_MSGS    40u
#define AI_MAX_HISTORY_IMAGES  6u
#define AI_BAL_CACHE_TTL_MS    300000u
#define AI_MODAL_IMG_W         600
#define AI_MODAL_IMG_H         124
#define AI_MAX_IMG_FILE_BYTES  (8u * 1024u * 1024u)
#define AI_WAV_PATH            "/tmp/a7_ai_client_voice.wav"
#define AI_TTS_WAV_PATH        "/tmp/a7_ai_tts.wav"
#define AI_TTS_MAX_BYTES       8192u
#define AI_MAX_REC_MS          15000u
#define AI_PTT_HOLD_MS         300u
#define AI_MAX_RECENT_SCANS    24u

/* High-contrast paper reading canvas palette (pairs with dark_mode=false MD renderer) */
#define COL_CHAT_BG            0xF2F4F8u
#define COL_AI_CARD_BG         0xFFFFFFu
#define COL_AI_CARD_BORDER     0xDCE3EEu
#define COL_USER_BUBBLE_BG     0xE6ECFFu
#define COL_USER_BUBBLE_BD     0xC7D4FEu
#define COL_USER_TEXT          0x161E31u
#define COL_THINK_BG           0xF1F5F9u
#define COL_THINK_BODY_BG      0xF8FAFCu
#define COL_THINK_TEXT         0x64748Bu
#define COL_INPUT_BG           0xFFFFFFu
#define COL_INPUT_BOX_BG       0xF1F5F9u
#define COL_ATTACH_BG          0xEEF2FFu
#define COL_ATTACH_BD          0xC7D2FEu
#define COL_ACCENT_INDIGO      0x6366F1u

/* ---------------- State Machine ---------------- */

typedef enum {
    AI_ST_IDLE = 0,
    AI_ST_SCANNING,
    AI_ST_STITCHING,
    AI_ST_THINKING,
    AI_ST_STREAMING,
    AI_ST_DONE,
    AI_ST_ERROR,
    AI_ST_CANCELLED,
} ai_state_t;

typedef struct {
    lv_obj_t *hdr_btn;
    lv_obj_t *hdr_lbl;
    lv_obj_t *body_box;
    lv_obj_t *body_lbl;
    uint32_t  think_ms;
    bool      expanded;
    bool      is_live;
} think_fold_t;

typedef struct {
    lv_obj_t *hdr_btn;
    lv_obj_t *hdr_lbl;
    lv_obj_t *body_box;
    size_t    count;
    bool      expanded;
} source_fold_t;

typedef struct {
    size_t    msg_idx;
    lv_obj_t *btn;
    lv_obj_t *lbl;
} tts_btn_ctx_t;

typedef struct {
    char     filename[96];
    char     png_path[256];
    char     json_path[256];
    char     preview[128];
    uint32_t w;
    uint32_t h;
} recent_scan_t;

typedef struct {
    const char *label;
    const char *base_url;
    const char *model;
    const char *vision_model;
} ai_preset_t;

static const ai_preset_t g_presets[] = {
    { "OpenAI",   "https://api.openai.com/v1",                                   "gpt-4o-mini",                 "gpt-4o-mini" },
    { "DeepSeek", "https://api.deepseek.com/v1",                                 "deepseek-flash",              "deepseek-flash" },
    { "千问",     "https://dashscope.aliyuncs.com/compatible-mode/v1",           "qwen-plus",                   "qwen-vl-plus" },
    { "硅基",     "https://api.siliconflow.cn/v1",                               "Qwen/Qwen2.5-7B-Instruct",    "Qwen/Qwen2-VL-72B-Instruct" },
    { "Gemini",   "https://generativelanguage.googleapis.com/v1beta/openai",     "gemini-2.5-flash",            "gemini-2.5-flash" },
    { "Ollama",   "http://192.168.1.10:11434/v1",                                "qwen2.5:7b",                  "" },
};

typedef enum {
    IME_TARGET_DRAFT = 0,
    IME_TARGET_BASE_URL,
    IME_TARGET_API_KEY,
    IME_TARGET_MODEL,
    IME_TARGET_VISION_MODEL,
} ime_target_t;

typedef struct ai_client {
    a7_app_t *app;

    /* State machine */
    ai_state_t state;
    uint64_t   req_start_ms;
    uint64_t   think_start_ms;
    uint64_t   think_end_ms;
    uint32_t   last_elapsed_ms;
    uint64_t   last_status_tick_ms;
    uint32_t   req_gen;

    /* AI & ASR & OCR configs */
    a7_ai_config_t    ai_cfg;
    a7_ai_config_t    edit_cfg;
    a7_asr_config_t   asr_cfg;
    a7_ocr_config_t   ocr_cfg;
    a7_scan_options_t scan_opt;
    bool              send_image_default;

    /* Active chat session */
    a7_ai_session_t sess;

    /* Scanner + OCR + Session */
    pthread_mutex_t    scan_mu;
    pthread_t          cap_thread;
    bool               cap_thread_active;
    volatile bool      cap_run;
    a7_scanner_t      *scanner;
    a7_ocr_t          *ocr;
    a7_scan_session_t *scan_sess;
    bool               scan_recording;
    bool               pen_down;
    bool               pending_pen_start;
    bool               scan_led_manual;
    uint32_t           scan_frames;
    uint32_t           last_cam_w;
    uint32_t           last_cam_h;
    uint8_t           *last_y8;
    size_t             last_y8_cap;

    /* Pending multimodal attachment & draft input */
    char     draft_text[4096];
    char     pending_image_path[256];
    uint32_t pending_img_w;
    uint32_t pending_img_h;
    uint32_t pending_ocr_chars;
    bool     attach_send_image;

    /* Voice ASR */
    a7_audio_rec_t *rec;
    bool            voice_recording;
    uint64_t        rec_start_ms;
    bool            voice_key_down;
    uint64_t        voice_key_down_ms;
    bool            voice_key_ptt_started;

    /* Shared worker mutex */
    pthread_mutex_t mu;

    /* OCR async completion */
    bool                ocr_busy;
    bool                stroke_done;
    bool                stroke_ok;
    a7_scan_stroke_t   *stroke_sum;
    bool                final_done;
    a7_study_payload_t *pending_payload;
    bool                single_done;
    a7_ocr_result_t    *single_res;

    /* AI streaming worker state */
    bool          ai_busy;
    volatile bool cancel_req;
    uint32_t      worker_gen;
    bool          stream_dirty;
    bool          stream_content_dirty;
    bool          stream_reason_dirty;
    bool          stream_done;
    bool          stream_ok;
    bool          stream_cancelled;
    uint32_t      stream_elapsed_ms;
    uint32_t      stream_first_ms;
    int           stream_tokens;
    int           stream_prompt_tokens;
    int           stream_cache_hit;
    int           stream_cache_miss;
    char          stream_model_used[96];
    char          stream_finish_reason[32];
    char          stream_title[128];
    size_t        stream_source_count;
    a7_ai_source_t stream_sources[A7_AI_MAX_SOURCES];
    char          stream_err[256];
    char         *stream_content;
    size_t        stream_content_len;
    char         *stream_reasoning;
    size_t        stream_reasoning_len;
    char          stream_tool_event[64];
    bool          stream_tool_dirty;
    uint64_t      last_stream_render_ms;

    /* Async TTS speech playback state */
    bool           tts_busy;
    volatile bool  tts_cancel;
    bool           tts_done;
    bool           tts_ok;
    bool           tts_was_cancelled;
    char           tts_err[160];
    tts_btn_ctx_t *tts_active_ctx;
    lv_obj_t      *last_regen_btn;

    /* Async DeepSeek Cloud OCR state */
    bool                cloud_ocr_busy;
    bool                cloud_ocr_done;
    bool                cloud_ocr_silent;
    uint32_t            cloud_ocr_gen;
    uint32_t            cloud_ocr_done_gen;
    a7_ai_ocr_result_t *cloud_ocr_res;

    /* Async DeepSeek Balance & Peak/Off-Peak pricing state */
    bool                bal_busy;
    bool                bal_done;
    bool                bal_has_data;
    bool                bal_silent;
    a7_ai_balance_t     bal_info;
    a7_ai_balance_t    *bal_res;
    uint64_t            bal_last_fetch_ms;
    uint64_t            last_pricing_tick_ms;

    /* Async model fetch state */
    bool                models_busy;
    bool                models_done;
    a7_ai_model_list_t *models_res;
    bool                model_pick_for_vision;

    /* ASR async completion */
    bool             asr_busy;
    bool             asr_done;
    a7_asr_result_t *asr_res;

    /* Topbar widgets */
    lv_obj_t *btn_scene;
    lv_obj_t *lbl_scene;
    lv_obj_t *pill_state;
    lv_obj_t *dot_state;
    lv_obj_t *lbl_state;
    lv_obj_t *pill_ds_info;
    lv_obj_t *lbl_ds_info;

    /* Main chat layout widgets */
    lv_obj_t *chat_list;
    lv_obj_t *btn_scroll_bottom;
    bool      auto_scroll;
    bool      programmatic_scroll;

    /* Live streaming assistant bubble handles */
    lv_obj_t     *live_card;
    think_fold_t *live_think_fold;
    lv_obj_t     *live_body_cont;
    lv_obj_t     *live_meta_lbl;

    /* Scan continuation banner */
    lv_obj_t *scan_banner;
    lv_obj_t *scan_banner_lbl;
    lv_obj_t *scan_banner_fig_btn;
    lv_obj_t *scan_banner_fig_lbl;

    /* Attachment bar */
    lv_obj_t *attach_bar;
    lv_obj_t *attach_info_lbl;
    lv_obj_t *attach_ocr_btn;
    lv_obj_t *attach_ocr_lbl;
    lv_obj_t *attach_vision_btn;
    lv_obj_t *attach_vision_lbl;

    /* Bottom input bar */
    lv_obj_t *btn_scan;
    lv_obj_t *lbl_scan;
    lv_obj_t *btn_voice;
    lv_obj_t *lbl_voice;
    lv_obj_t *input_box;
    lv_obj_t *input_lbl;
    lv_obj_t *btn_send;
    lv_obj_t *lbl_send;

    /* Floating overlays & modals */
    lv_obj_t     *scene_overlay;
    lv_obj_t     *scan_menu_overlay;
    lv_obj_t     *scan_pick_modal;
    recent_scan_t recent_scans[AI_MAX_RECENT_SCANS];
    size_t        recent_scan_count;

    lv_obj_t     *img_modal;
    lv_obj_t     *img_modal_pic;
    lv_obj_t     *img_modal_info;
    uint16_t     *modal_buf;
    lv_image_dsc_t modal_dsc;

    lv_obj_t            *sess_modal;
    lv_obj_t            *sess_list;
    lv_obj_t            *sess_hdr_lbl;
    a7_ai_session_meta_t sess_metas[A7_AI_SESSION_MAX_FILES];
    size_t               sess_meta_count;
    char                 pending_del_id[40];

    lv_obj_t *cfg_modal;
    lv_obj_t *cfg_ds_card;
    lv_obj_t *cfg_ds_bal_lbl;
    lv_obj_t *cfg_ds_refresh_btn;
    lv_obj_t *cfg_ds_refresh_lbl;
    lv_obj_t *cfg_ds_period_badge;
    lv_obj_t *cfg_ds_period_lbl;
    lv_obj_t *cfg_ds_hint_lbl;
    lv_obj_t *cfg_ds_price_lbl;
    lv_obj_t *cfg_url_lbl;
    lv_obj_t *cfg_key_lbl;
    lv_obj_t *cfg_model_lbl;
    lv_obj_t *cfg_vmodel_lbl;
    lv_obj_t *cfg_fetch_btn;
    lv_obj_t *cfg_fetch_lbl;
    lv_obj_t *cfg_effort_btns[5];
    lv_obj_t *cfg_tog_search_btn;
    lv_obj_t *cfg_tog_search_lbl;
    lv_obj_t *cfg_tog_fetch_btn;
    lv_obj_t *cfg_tog_fetch_lbl;
    lv_obj_t *cfg_tog_cocr_btn;
    lv_obj_t *cfg_tog_cocr_lbl;
    lv_obj_t *cfg_tog_casr_btn;
    lv_obj_t *cfg_tog_casr_lbl;
    lv_obj_t *cfg_voice_stella_btn;
    lv_obj_t *cfg_voice_tide_btn;
    lv_obj_t *cfg_tog_img_btn;
    lv_obj_t *cfg_tog_img_lbl;
    lv_obj_t *cfg_tog_multi_btn;
    lv_obj_t *cfg_tog_multi_lbl;
    lv_obj_t *cfg_tog_ten_btn;
    lv_obj_t *cfg_tog_ten_lbl;

    lv_obj_t *model_modal;
    lv_obj_t *model_target_btn;
    lv_obj_t *model_target_lbl;

    lv_obj_t    *active_ime;
    ime_target_t ime_target;
} ai_client_t;

static ai_client_t *g_ai = NULL;

/* ---------------- Pure-C Helpers (Zero <ctype.h>) ---------------- */

static void copy_str(char *dst, size_t dst_sz, const char *src) {
    if (!dst || dst_sz == 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t n = strlen(src);
    if (n >= dst_sz) n = dst_sz - 1u;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void append_str_cap(char *dst, size_t cap, size_t *len, const char *src) {
    if (!dst || !len || !src || !src[0] || cap < 2u) return;
    if (*len + 1u >= cap) return;
    size_t slen = strlen(src);
    size_t avail = cap - 1u - *len;
    if (slen > avail) slen = avail;
    memcpy(dst + *len, src, slen);
    *len += slen;
    dst[*len] = '\0';
}

static uint32_t utf8_char_count(const char *s) {
    if (!s) return 0;
    uint32_t cnt = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if ((*p & 0xC0u) != 0x80u) cnt++;
    }
    return cnt;
}

/* Extract tail of UTF-8 string as single line (max_chars codepoints, UTF-8 safe) */
static void utf8_tail_excerpt(const char *src, size_t src_len, size_t max_chars,
                              char *out, size_t out_sz) {
    if (!out || out_sz < 2u) return;
    out[0] = '\0';
    if (!src || src_len == 0) return;

    /* Walk backward up to max_chars UTF-8 lead bytes */
    size_t start = src_len;
    size_t chars = 0;
    while (start > 0 && chars < max_chars) {
        start--;
        if (((unsigned char)src[start] & 0xC0u) != 0x80u) {
            chars++;
        }
    }
    /* Ensure start sits on a UTF-8 character boundary */
    while (start < src_len && ((unsigned char)src[start] & 0xC0u) == 0x80u) {
        start++;
    }

    size_t w = 0;
    if (start > 0 && out_sz > 4u) {
        out[w++] = '.';
        out[w++] = '.';
        out[w++] = '.';
    }
    for (size_t i = start; i < src_len && w + 1u < out_sz; i++) {
        unsigned char ch = (unsigned char)src[i];
        if (ch == '\n' || ch == '\r' || ch == '\t') {
            if (w > 0 && out[w - 1u] != ' ') out[w++] = ' ';
        } else if (ch >= 0x20u) {
            out[w++] = (char)ch;
        }
    }
    /* Avoid splitting a multi-byte char at end of out buffer */
    while (w > 0 && ((unsigned char)out[w - 1u] & 0xC0u) == 0x80u) {
        /* If trailing byte is part of incomplete sequence, rewind to lead byte */
        size_t j = w - 1u;
        while (j > 0 && ((unsigned char)out[j] & 0xC0u) == 0x80u) j--;
        unsigned char lead = (unsigned char)out[j];
        size_t expected = (lead >= 0xF0u) ? 4u : ((lead >= 0xE0u) ? 3u : ((lead >= 0xC0u) ? 2u : 1u));
        if (w - j < expected) {
            w = j;
        }
        break;
    }
    out[w] = '\0';
}

static const char *scene_short_name(a7_ai_scene_t scene) {
    switch (scene) {
    case A7_AI_SCENE_SOLVE:     return "搜题";
    case A7_AI_SCENE_TRANSLATE: return "翻译";
    case A7_AI_SCENE_VOCAB:     return "词汇";
    case A7_AI_SCENE_FREE:
    default:                    return "问答";
    }
}

static uint32_t scene_badge_color(a7_ai_scene_t scene) {
    switch (scene) {
    case A7_AI_SCENE_SOLVE:     return COL_ACCENT_INDIGO;
    case A7_AI_SCENE_TRANSLATE: return UI_COL_BLUE;
    case A7_AI_SCENE_VOCAB:     return UI_COL_GREEN;
    case A7_AI_SCENE_FREE:
    default:                    return UI_COL_PURPLE;
    }
}

static bool extract_json_str_simple(const char *json, const char *key,
                                    char *out, size_t out_sz) {
    if (!json || !key || !out || out_sz < 2u) return false;
    char pat[80];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (!p) return false;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == ':') p++;
    if (*p != '"') return false;
    p++;
    size_t w = 0;
    while (*p && *p != '"' && w + 1u < out_sz) {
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

static bool probe_png_dims(const char *path, uint32_t *out_w, uint32_t *out_h) {
    if (!path || !path[0]) return false;
    FILE *fp = fopen(path, "rb");
    if (!fp) return false;
    uint8_t hdr[24];
    size_t n = fread(hdr, 1, sizeof(hdr), fp);
    fclose(fp);
    static const uint8_t k_sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    if (n < 24u || memcmp(hdr, k_sig, 8u) != 0 || memcmp(hdr + 12u, "IHDR", 4u) != 0) {
        return false;
    }
    uint32_t w = ((uint32_t)hdr[16] << 24) | ((uint32_t)hdr[17] << 16) |
                 ((uint32_t)hdr[18] << 8)  | (uint32_t)hdr[19];
    uint32_t h = ((uint32_t)hdr[20] << 24) | ((uint32_t)hdr[21] << 16) |
                 ((uint32_t)hdr[22] << 8)  | (uint32_t)hdr[23];
    if (w == 0 || h == 0 || w > 6000u || h > 6000u) return false;
    if (out_w) *out_w = w;
    if (out_h) *out_h = h;
    return true;
}

/* Forward declarations */
static void update_state_ui(ai_client_t *c, uint64_t now_ms);
static void sync_deepseek_topbar_ui(ai_client_t *c);
static void sync_input_bar_ui(ai_client_t *c);
static void sync_attach_bar_ui(ai_client_t *c);
static void sync_scan_banner_ui(ai_client_t *c, uint64_t now_ms);
static void rebuild_chat_list(ai_client_t *c);
static void send_user_message(ai_client_t *c, const char *override_text);
static void regenerate_last_reply(ai_client_t *c);
static void stop_tts_playback(ai_client_t *c, bool show_toast);
static void launch_balance_fetch(ai_client_t *c, bool use_edit_cfg, bool silent);
static void launch_cloud_ocr(ai_client_t *c, const char *img_path, bool silent);
static void open_settings_modal(ai_client_t *c);
static void open_session_modal(ai_client_t *c);
static void open_image_preview_modal(ai_client_t *c, const char *path);
static void open_scan_picker_modal(ai_client_t *c);
static void open_model_picker_modal(ai_client_t *c, const a7_ai_model_list_t *list);
static void close_transient_menus(ai_client_t *c);
static void sync_settings_ui(ai_client_t *c);
static void open_ime_for(ai_client_t *c, ime_target_t target, const char *title,
                         const char *initial, const char *placeholder,
                         size_t max_len, bool pwd);
static void close_settings_modal(ai_client_t *c);
static void close_session_modal(ai_client_t *c);
static void close_model_modal(ai_client_t *c);

/* ---------------- Scroll Helpers ---------------- */

static void scroll_chat_to_bottom(ai_client_t *c) {
    if (!c || !c->chat_list) return;
    c->programmatic_scroll = true;
    lv_obj_update_layout(c->chat_list);
    int32_t bot = lv_obj_get_scroll_bottom(c->chat_list);
    if (bot > 0) {
        lv_obj_scroll_to_y(c->chat_list, lv_obj_get_scroll_y(c->chat_list) + bot, LV_ANIM_OFF);
    }
    c->programmatic_scroll = false;
    if (c->btn_scroll_bottom) {
        lv_obj_add_flag(c->btn_scroll_bottom, LV_OBJ_FLAG_HIDDEN);
    }
}

static void on_chat_scroll_event(lv_event_t *e) {
    ai_client_t *c = (ai_client_t *)lv_event_get_user_data(e);
    if (!c || !c->chat_list || c->programmatic_scroll) return;

    int32_t bot = lv_obj_get_scroll_bottom(c->chat_list);
    if (bot > 24) {
        c->auto_scroll = false;
        if (c->btn_scroll_bottom) {
            lv_obj_remove_flag(c->btn_scroll_bottom, LV_OBJ_FLAG_HIDDEN);
        }
    } else if (bot <= 12) {
        c->auto_scroll = true;
        if (c->btn_scroll_bottom) {
            lv_obj_add_flag(c->btn_scroll_bottom, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

static void on_scroll_bottom_click(lv_event_t *e) {
    ai_client_t *c = (ai_client_t *)lv_event_get_user_data(e);
    if (!c) return;
    c->auto_scroll = true;
    scroll_chat_to_bottom(c);
}

/* ---------------- Compact Button Factory ---------------- */

static lv_obj_t *make_btn(lv_obj_t *parent, int32_t w, int32_t h,
                          const char *text, uint32_t bg, uint32_t fg,
                          int32_t radius, lv_event_cb_t cb, void *ud,
                          lv_obj_t **out_lbl) {
    lv_obj_t *btn = lv_button_create(parent);
    if (w > 0) lv_obj_set_width(btn, w);
    else lv_obj_set_width(btn, LV_SIZE_CONTENT);
    lv_obj_set_height(btn, h);
    ui_style_button(btn, bg, fg, radius);
    if (w <= 0) lv_obj_set_style_pad_hor(btn, 8, 0);
    if (cb) lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, ud);

    lv_obj_t *lbl = lv_label_create(btn);
    lv_obj_set_style_text_font(lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(lbl, UI_COLOR(fg), 0);
    lv_label_set_text(lbl, text ? text : "");
    lv_obj_center(lbl);
    if (out_lbl) *out_lbl = lbl;
    return btn;
}

/* ---------------- Topbar State & Scene UI ---------------- */

static void sync_scene_pill_ui(ai_client_t *c) {
    if (!c || !c->btn_scene || !c->lbl_scene) return;
    char txt[32];
    snprintf(txt, sizeof(txt), "%s", scene_short_name(c->sess.scene));
    lv_label_set_text(c->lbl_scene, txt);
    lv_obj_set_style_bg_color(c->btn_scene, UI_COLOR(scene_badge_color(c->sess.scene)), 0);
}

static void sync_deepseek_topbar_ui(ai_client_t *c) {
    if (!c || !c->pill_ds_info || !c->lbl_ds_info) return;
    if (!a7_ai_is_deepseek_url(c->ai_cfg.base_url)) {
        lv_obj_add_flag(c->pill_ds_info, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_obj_remove_flag(c->pill_ds_info, LV_OBJ_FLAG_HIDDEN);

    a7_ai_pricing_info_t pi;
    a7_ai_deepseek_pricing_now(c->ai_cfg.model, (int64_t)time(NULL), &pi);

    char txt[48];
    const char *short_p = pi.is_peak ? "峰" : "谷";
    if (c->bal_has_data && c->bal_info.total_balance[0] != '\0') {
        const char *sym = (strcmp(c->bal_info.currency, "USD") == 0) ? "$" : "¥";
        snprintf(txt, sizeof(txt), "%s·%s%s", short_p, sym, c->bal_info.total_balance);
    } else {
        snprintf(txt, sizeof(txt), "%s", pi.is_peak ? "高峰" : "谷5折");
    }
    lv_obj_set_style_bg_color(c->pill_ds_info,
                              UI_COLOR(pi.is_peak ? UI_COL_TINT_ORANGE : UI_COL_TINT_GREEN), 0);
    lv_label_set_text(c->lbl_ds_info, txt);
}

static void update_state_ui(ai_client_t *c, uint64_t now_ms) {
    if (!c || !c->lbl_state || !c->dot_state) return;

    char txt[48];
    uint32_t dot_col = UI_COL_GREEN;
    uint32_t bg_col  = UI_COL_TINT_GREEN;

    pthread_mutex_lock(&c->mu);
    bool cloud_ocr_b = c->cloud_ocr_busy;
    char tool_ev[64];
    copy_str(tool_ev, sizeof(tool_ev), c->stream_tool_event);
    pthread_mutex_unlock(&c->mu);

    if (c->voice_recording) {
        uint32_t sec10 = (uint32_t)((now_ms >= c->rec_start_ms ? now_ms - c->rec_start_ms : 0) / 100u);
        snprintf(txt, sizeof(txt), "语音 %u.%us", (unsigned)(sec10 / 10u), (unsigned)(sec10 % 10u));
        dot_col = UI_COL_RED;
        bg_col  = 0x331414u;
    } else if (c->asr_busy) {
        snprintf(txt, sizeof(txt), "语音转写");
        dot_col = UI_COL_BLUE;
        bg_col  = UI_COL_TINT_INDIGO;
    } else if (cloud_ocr_b) {
        snprintf(txt, sizeof(txt), "云端OCR");
        dot_col = UI_COL_BLUE;
        bg_col  = UI_COL_TINT_INDIGO;
    } else {
        switch (c->state) {
        case AI_ST_IDLE:
            if (c->scan_sess && a7_scan_session_is_pending(c->scan_sess)) {
                uint32_t rem = a7_scan_session_remaining_ms(c->scan_sess, now_ms);
                snprintf(txt, sizeof(txt), "续扫 %u.%us",
                         (unsigned)(rem / 1000u), (unsigned)((rem % 1000u) / 100u));
                dot_col = UI_COL_ORANGE;
                bg_col  = UI_COL_TINT_ORANGE;
            } else {
                snprintf(txt, sizeof(txt), "就绪");
                dot_col = UI_COL_GREEN;
                bg_col  = UI_COL_TINT_GREEN;
            }
            break;
        case AI_ST_SCANNING:
            snprintf(txt, sizeof(txt), "扫描中");
            dot_col = UI_COL_GREEN;
            bg_col  = UI_COL_TINT_GREEN;
            break;
        case AI_ST_STITCHING:
            snprintf(txt, sizeof(txt), "拼接中");
            dot_col = UI_COL_BLUE;
            bg_col  = UI_COL_TINT_INDIGO;
            break;
        case AI_ST_THINKING: {
            if (tool_ev[0] != '\0') {
                if (strstr(tool_ev, "搜索") != NULL) {
                    snprintf(txt, sizeof(txt), "联网搜索中");
                    dot_col = UI_COL_BLUE;
                    bg_col  = UI_COL_TINT_INDIGO;
                } else if (strstr(tool_ev, "抓取") != NULL || strstr(tool_ev, "网页") != NULL) {
                    snprintf(txt, sizeof(txt), "抓取网页中");
                    dot_col = UI_COL_BLUE;
                    bg_col  = UI_COL_TINT_INDIGO;
                } else if (strstr(tool_ev, "完成") != NULL) {
                    snprintf(txt, sizeof(txt), "检索完成");
                    dot_col = UI_COL_GREEN;
                    bg_col  = UI_COL_TINT_GREEN;
                } else {
                    snprintf(txt, sizeof(txt), "%.24s", tool_ev);
                    dot_col = UI_COL_BLUE;
                    bg_col  = UI_COL_TINT_INDIGO;
                }
            } else {
                uint64_t base = c->think_start_ms ? c->think_start_ms : c->req_start_ms;
                uint32_t el = (now_ms >= base) ? (uint32_t)(now_ms - base) : 0u;
                snprintf(txt, sizeof(txt), "思考 %u.%us",
                         (unsigned)(el / 1000u), (unsigned)((el % 1000u) / 100u));
                dot_col = COL_ACCENT_INDIGO;
                bg_col  = UI_COL_TINT_INDIGO;
            }
            break;
        }
        case AI_ST_STREAMING: {
            if (tool_ev[0] != '\0' && strstr(tool_ev, "完成") == NULL) {
                if (strstr(tool_ev, "搜索") != NULL) snprintf(txt, sizeof(txt), "联网搜索中");
                else if (strstr(tool_ev, "抓取") != NULL) snprintf(txt, sizeof(txt), "抓取网页中");
                else snprintf(txt, sizeof(txt), "%.24s", tool_ev);
            } else {
                uint32_t el = (now_ms >= c->req_start_ms) ? (uint32_t)(now_ms - c->req_start_ms) : 0u;
                snprintf(txt, sizeof(txt), "生成中 %u.%us",
                         (unsigned)(el / 1000u), (unsigned)((el % 1000u) / 100u));
            }
            dot_col = UI_COL_BLUE;
            bg_col  = UI_COL_TINT_INDIGO;
            break;
        }
        case AI_ST_DONE:
            if (c->last_elapsed_ms > 0) {
                snprintf(txt, sizeof(txt), "已完成 %u.%us",
                         (unsigned)(c->last_elapsed_ms / 1000u),
                         (unsigned)((c->last_elapsed_ms % 1000u) / 100u));
            } else {
                snprintf(txt, sizeof(txt), "已完成");
            }
            dot_col = UI_COL_GREEN;
            bg_col  = UI_COL_TINT_GREEN;
            break;
        case AI_ST_CANCELLED:
            snprintf(txt, sizeof(txt), "已中断");
            dot_col = UI_COL_ORANGE;
            bg_col  = UI_COL_TINT_ORANGE;
            break;
        case AI_ST_ERROR:
        default:
            snprintf(txt, sizeof(txt), "错误");
            dot_col = UI_COL_RED;
            bg_col  = 0x331414u;
            break;
        }
    }

    lv_obj_set_style_bg_color(c->dot_state, UI_COLOR(dot_col), 0);
    lv_obj_set_style_bg_color(c->pill_state, UI_COLOR(bg_col), 0);
    lv_label_set_text(c->lbl_state, txt);
}

static void sync_input_bar_ui(ai_client_t *c) {
    if (!c) return;

    bool busy_ai = (c->state == AI_ST_THINKING || c->state == AI_ST_STREAMING);
    if (c->btn_send && c->lbl_send) {
        if (busy_ai) {
            lv_obj_set_style_bg_color(c->btn_send, UI_COLOR(UI_COL_RED), 0);
            lv_label_set_text(c->lbl_send, "停止");
        } else {
            lv_obj_set_style_bg_color(c->btn_send, UI_COLOR(COL_ACCENT_INDIGO), 0);
            lv_label_set_text(c->lbl_send, "发送");
        }
    }

    if (c->btn_scan && c->lbl_scan) {
        bool pending = (c->scan_sess && a7_scan_session_is_pending(c->scan_sess));
        if (c->scan_recording) {
            lv_obj_set_style_bg_color(c->btn_scan, UI_COLOR(UI_COL_GREEN), 0);
            lv_label_set_text(c->lbl_scan, "扫描中");
        } else if (c->state == AI_ST_STITCHING) {
            lv_obj_set_style_bg_color(c->btn_scan, UI_COLOR(UI_COL_BLUE), 0);
            lv_label_set_text(c->lbl_scan, "拼接中");
        } else if (pending) {
            lv_obj_set_style_bg_color(c->btn_scan, UI_COLOR(UI_COL_ORANGE), 0);
            lv_label_set_text(c->lbl_scan, "完成扫");
        } else {
            lv_obj_set_style_bg_color(c->btn_scan, UI_COLOR(UI_COL_BLUE), 0);
            lv_label_set_text(c->lbl_scan, "扫图");
        }
    }

    if (c->btn_voice && c->lbl_voice) {
        if (c->voice_recording) {
            lv_obj_set_style_bg_color(c->btn_voice, UI_COLOR(UI_COL_RED), 0);
            lv_label_set_text(c->lbl_voice, "停录");
        } else if (c->asr_busy) {
            lv_obj_set_style_bg_color(c->btn_voice, UI_COLOR(UI_COL_BLUE), 0);
            lv_label_set_text(c->lbl_voice, "转写");
        } else {
            lv_obj_set_style_bg_color(c->btn_voice, UI_COLOR(0xE2E8F0u), 0);
            lv_obj_set_style_text_color(c->lbl_voice, UI_COLOR(0x1E293Bu), 0);
            lv_label_set_text(c->lbl_voice, "语音");
        }
        if (c->voice_recording || c->asr_busy) {
            lv_obj_set_style_text_color(c->lbl_voice, UI_COLOR(UI_COL_TEXT), 0);
        }
    }

    if (c->input_lbl) {
        if (c->draft_text[0] != '\0') {
            char flat[160];
            size_t w = 0;
            for (size_t i = 0; c->draft_text[i] && w + 1u < sizeof(flat); i++) {
                char ch = c->draft_text[i];
                flat[w++] = (ch == '\n' || ch == '\r') ? ' ' : ch;
            }
            flat[w] = '\0';
            lv_obj_set_style_text_color(c->input_lbl, UI_COLOR(0x0F172Au), 0);
            lv_label_set_text(c->input_lbl, flat);
        } else {
            lv_obj_set_style_text_color(c->input_lbl, UI_COLOR(0x64748Bu), 0);
            lv_label_set_text(c->input_lbl, "点此输入 / 压笔扫题 / 长按语音键...");
        }
    }
}

static void sync_attach_bar_ui(ai_client_t *c) {
    if (!c || !c->attach_bar) return;
    if (c->pending_image_path[0] == '\0') {
        lv_obj_add_flag(c->attach_bar, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_obj_remove_flag(c->attach_bar, LV_OBJ_FLAG_HIDDEN);
    char info[128];
    if (c->pending_img_w > 0 && c->pending_img_h > 0 && c->pending_ocr_chars > 0) {
        snprintf(info, sizeof(info), "📎 拼接图 %u×%u · 已识别 %u 字",
                 (unsigned)c->pending_img_w, (unsigned)c->pending_img_h,
                 (unsigned)c->pending_ocr_chars);
    } else if (c->pending_img_w > 0 && c->pending_img_h > 0) {
        snprintf(info, sizeof(info), "📎 拼接图 %u×%u",
                 (unsigned)c->pending_img_w, (unsigned)c->pending_img_h);
    } else {
        snprintf(info, sizeof(info), "📎 扫描拼接图已就绪");
    }
    lv_label_set_text(c->attach_info_lbl, info);
    if (c->attach_ocr_btn && c->attach_ocr_lbl) {
        pthread_mutex_lock(&c->mu);
        bool cocr_busy = c->cloud_ocr_busy;
        pthread_mutex_unlock(&c->mu);
        lv_obj_set_style_bg_color(c->attach_ocr_btn,
                                  UI_COLOR(cocr_busy ? UI_COL_ORANGE : UI_COL_GREEN), 0);
        lv_label_set_text(c->attach_ocr_lbl, cocr_busy ? "识别中" : "云OCR");
    }
    lv_obj_set_style_bg_color(c->attach_vision_btn,
                              UI_COLOR(c->attach_send_image ? COL_ACCENT_INDIGO : 0x94A3B8u), 0);
    lv_label_set_text(c->attach_vision_lbl, c->attach_send_image ? "原图:开" : "原图:关");
}

static void sync_scan_banner_ui(ai_client_t *c, uint64_t now_ms) {
    if (!c || !c->scan_banner) return;
    bool pending = (c->scan_sess && a7_scan_session_is_pending(c->scan_sess));
    bool show = c->scan_recording || pending || (c->state == AI_ST_STITCHING);
    if (!show) {
        lv_obj_add_flag(c->scan_banner, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_obj_remove_flag(c->scan_banner, LV_OBJ_FLAG_HIDDEN);

    char msg[128];
    if (c->scan_recording) {
        pthread_mutex_lock(&c->scan_mu);
        uint32_t frms = c->scan_frames;
        pthread_mutex_unlock(&c->scan_mu);
        snprintf(msg, sizeof(msg), "● 正在扫描题目... (%u 帧) 松笔自动识别", (unsigned)frms);
    } else if (c->state == AI_ST_STITCHING) {
        snprintf(msg, sizeof(msg), "● 正在拼接图像与 OCR 识别...");
    } else {
        uint32_t cnt = a7_scan_session_stroke_count(c->scan_sess);
        uint32_t rem = a7_scan_session_remaining_ms(c->scan_sess, now_ms);
        snprintf(msg, sizeof(msg), "多行续扫 · 已扫 %u 条 · 剩 %u.%us 可继续压笔",
                 (unsigned)cnt, (unsigned)(rem / 1000u), (unsigned)((rem % 1000u) / 100u));
    }
    lv_label_set_text(c->scan_banner_lbl, msg);

    if (c->scan_banner_fig_btn && c->scan_banner_fig_lbl && c->scan_sess) {
        bool fig = (a7_scan_session_get_next_kind(c->scan_sess) == A7_STRIP_KIND_FIGURE);
        lv_obj_set_style_bg_color(c->scan_banner_fig_btn,
                                  UI_COLOR(fig ? UI_COL_ORANGE : 0x475569u), 0);
        lv_label_set_text(c->scan_banner_fig_lbl, fig ? "下条:配图" : "配图");
    }
}

/* ---------------- Scanner Capture & OCR Workers ---------------- */

static void *scanner_capture_thread(void *arg) {
    ai_client_t *c = (ai_client_t *)arg;
    while (c->cap_run) {
        a7_scanner_frame_t f;
        memset(&f, 0, sizeof(f));
        if (!a7_scanner_grab(c->scanner, &f, 30)) continue;

        pthread_mutex_lock(&c->scan_mu);
        pthread_mutex_lock(&c->mu);
        bool ocr_b = c->ocr_busy;
        pthread_mutex_unlock(&c->mu);

        bool is_rec = c->scan_recording && !ocr_b;
        if (is_rec && c->scan_frames < AI_MAX_SCAN_FRAMES && c->scan_sess) {
            (void)a7_scan_session_push_y8(c->scan_sess, f.data, f.stride);
            c->scan_frames++;
        }

        size_t need = (size_t)f.width * (size_t)f.height;
        if (need > 0 && need <= 640u * 480u) {
            if (c->last_y8_cap < need) {
                uint8_t *nb = (uint8_t *)realloc(c->last_y8, need);
                if (nb) {
                    c->last_y8 = nb;
                    c->last_y8_cap = need;
                }
            }
            if (c->last_y8 && c->last_y8_cap >= need) {
                if (f.stride == f.width) {
                    memcpy(c->last_y8, f.data, need);
                } else {
                    for (uint32_t y = 0; y < f.height; y++) {
                        memcpy(c->last_y8 + (size_t)y * f.width,
                               f.data + (size_t)y * f.stride, f.width);
                    }
                }
                c->last_cam_w = f.width;
                c->last_cam_h = f.height;
            }
        }
        pthread_mutex_unlock(&c->scan_mu);

        a7_scanner_release(c->scanner, &f);
        if (!is_rec) usleep(45000);
    }
    return NULL;
}

static void ensure_scanner_started(ai_client_t *c) {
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

static void stop_scanner(ai_client_t *c) {
    if (c->cap_thread_active) {
        c->cap_run = false;
        pthread_join(c->cap_thread, NULL);
        c->cap_thread_active = false;
    }
    if (c->scanner) {
        a7_scanner_close(c->scanner);
        c->scanner = NULL;
    }
}

static void *stroke_end_worker(void *arg) {
    ai_client_t *c = (ai_client_t *)arg;
    a7_scan_stroke_t *sum = (a7_scan_stroke_t *)calloc(1, sizeof(*sum));
    bool ok = false;
    if (sum && c->scan_sess) {
        ok = a7_scan_session_end_stroke(c->scan_sess, a7_app_now_ms(), sum);
    }
    pthread_mutex_lock(&c->mu);
    free(c->stroke_sum);
    c->stroke_sum = sum;
    c->stroke_ok = ok;
    c->stroke_done = true;
    c->ocr_busy = false;
    pthread_mutex_unlock(&c->mu);
    return NULL;
}

static void *finalize_worker(void *arg) {
    ai_client_t *c = (ai_client_t *)arg;
    a7_study_payload_t *pl = (a7_study_payload_t *)calloc(1, sizeof(*pl));
    if (pl && c->scan_sess) {
        (void)a7_scan_session_finalize(c->scan_sess, pl);
    }
    pthread_mutex_lock(&c->mu);
    if (c->pending_payload) {
        a7_study_payload_free(c->pending_payload);
        free(c->pending_payload);
    }
    c->pending_payload = pl;
    c->final_done = true;
    c->ocr_busy = false;
    pthread_mutex_unlock(&c->mu);
    return NULL;
}

typedef struct {
    ai_client_t *c;
    uint8_t     *y8;
    uint32_t     w;
    uint32_t     h;
} single_ocr_job_t;

static void *single_ocr_worker(void *arg) {
    single_ocr_job_t *job = (single_ocr_job_t *)arg;
    ai_client_t *c = job->c;
    a7_ocr_result_t *res = (a7_ocr_result_t *)calloc(1, sizeof(*res));
    if (res && c->ocr) {
        (void)a7_ocr_recognize_y8(c->ocr, job->y8, job->w, job->h, job->w, res);
    }
    free(job->y8);
    free(job);

    pthread_mutex_lock(&c->mu);
    free(c->single_res);
    c->single_res = res;
    c->single_done = true;
    c->ocr_busy = false;
    pthread_mutex_unlock(&c->mu);
    return NULL;
}

static void launch_scan_finalize(ai_client_t *c) {
    pthread_mutex_lock(&c->mu);
    if (c->ocr_busy || !c->scan_sess || a7_scan_session_stroke_count(c->scan_sess) == 0) {
        pthread_mutex_unlock(&c->mu);
        return;
    }
    c->ocr_busy = true;
    pthread_mutex_unlock(&c->mu);

    if (c->state != AI_ST_THINKING && c->state != AI_ST_STREAMING) {
        c->state = AI_ST_STITCHING;
    }
    sync_input_bar_ui(c);
    sync_scan_banner_ui(c, a7_app_now_ms());
    update_state_ui(c, a7_app_now_ms());

    pthread_t th;
    if (pthread_create(&th, NULL, finalize_worker, c) == 0) {
        pthread_detach(th);
    } else {
        pthread_mutex_lock(&c->mu);
        c->ocr_busy = false;
        pthread_mutex_unlock(&c->mu);
    }
}

static void start_pen_scan(ai_client_t *c) {
    c->pen_down = true;
    close_transient_menus(c);
    ensure_scanner_started(c);
    if (!c->scanner) {
        a7_app_toast(c->app, "扫描头未就绪", 1400);
        return;
    }

    a7_scanner_set_led(255);

    pthread_mutex_lock(&c->mu);
    bool busy = c->ocr_busy;
    pthread_mutex_unlock(&c->mu);
    if (busy) {
        c->pending_pen_start = true;
        return;
    }
    if (c->scan_recording) return;

    c->pending_pen_start = false;
    uint32_t w = c->last_cam_w ? c->last_cam_w : 288u;
    uint32_t h = c->last_cam_h ? c->last_cam_h : 360u;

    pthread_mutex_lock(&c->scan_mu);
    c->scan_frames = 0;
    if (c->scan_sess && a7_scan_session_begin_stroke(c->scan_sess, w, h)) {
        c->scan_recording = true;
    }
    pthread_mutex_unlock(&c->scan_mu);

    if (c->scan_recording) {
        if (c->state != AI_ST_THINKING && c->state != AI_ST_STREAMING) {
            c->state = AI_ST_SCANNING;
        }
        uint64_t now = a7_app_now_ms();
        sync_input_bar_ui(c);
        sync_scan_banner_ui(c, now);
        update_state_ui(c, now);
    }
}

static void stop_pen_scan(ai_client_t *c) {
    c->pen_down = false;
    c->pending_pen_start = false;
    if (!c->scan_led_manual) {
        a7_scanner_set_led(0);
    }

    pthread_mutex_lock(&c->scan_mu);
    bool was_rec = c->scan_recording;
    uint32_t frms = c->scan_frames;
    c->scan_recording = false;
    pthread_mutex_unlock(&c->scan_mu);

    if (!was_rec) return;
    uint64_t now = a7_app_now_ms();
    if (frms < 3u) {
        if (c->state == AI_ST_SCANNING) c->state = AI_ST_IDLE;
        a7_app_toast(c->app, "扫幅过短，请重新压笔滑动", 1200);
        sync_input_bar_ui(c);
        sync_scan_banner_ui(c, now);
        update_state_ui(c, now);
        return;
    }

    pthread_mutex_lock(&c->mu);
    c->ocr_busy = true;
    pthread_mutex_unlock(&c->mu);

    if (c->state != AI_ST_THINKING && c->state != AI_ST_STREAMING) {
        c->state = AI_ST_STITCHING;
    }
    sync_input_bar_ui(c);
    sync_scan_banner_ui(c, now);
    update_state_ui(c, now);

    pthread_t th;
    if (pthread_create(&th, NULL, stroke_end_worker, c) == 0) {
        pthread_detach(th);
    } else {
        pthread_mutex_lock(&c->mu);
        c->ocr_busy = false;
        pthread_mutex_unlock(&c->mu);
    }
}

static void trigger_single_frame_ocr(ai_client_t *c) {
    ensure_scanner_started(c);
    if (!c->scanner) {
        a7_app_toast(c->app, "扫描头未就绪", 1400);
        return;
    }
    pthread_mutex_lock(&c->mu);
    if (c->ocr_busy) {
        pthread_mutex_unlock(&c->mu);
        return;
    }
    pthread_mutex_unlock(&c->mu);

    pthread_mutex_lock(&c->scan_mu);
    uint32_t w = c->last_cam_w;
    uint32_t h = c->last_cam_h;
    uint8_t *copy = NULL;
    if (c->last_y8 && w > 0 && h > 0) {
        size_t sz = (size_t)w * (size_t)h;
        copy = (uint8_t *)malloc(sz);
        if (copy) memcpy(copy, c->last_y8, sz);
    }
    pthread_mutex_unlock(&c->scan_mu);

    if (!copy) {
        a7_app_toast(c->app, "尚未采集到画面，请先压笔扫描", 1400);
        return;
    }

    single_ocr_job_t *job = (single_ocr_job_t *)calloc(1, sizeof(*job));
    if (!job) {
        free(copy);
        return;
    }
    job->c = c;
    job->y8 = copy;
    job->w = w;
    job->h = h;

    pthread_mutex_lock(&c->mu);
    c->ocr_busy = true;
    pthread_mutex_unlock(&c->mu);
    if (c->state != AI_ST_THINKING && c->state != AI_ST_STREAMING) {
        c->state = AI_ST_STITCHING;
    }
    update_state_ui(c, a7_app_now_ms());

    pthread_t th;
    if (pthread_create(&th, NULL, single_ocr_worker, job) == 0) {
        pthread_detach(th);
    } else {
        free(job->y8);
        free(job);
        pthread_mutex_lock(&c->mu);
        c->ocr_busy = false;
        pthread_mutex_unlock(&c->mu);
    }
}

/* ---------------- Voice ASR Workers (DeepSeek Cloud ASR -> Local/Youdao Fallback) ---------------- */

typedef struct {
    ai_client_t     *c;
    a7_ai_config_t   ai_cfg;
    a7_asr_config_t  asr_cfg;
} asr_job_t;

static void *asr_worker(void *arg) {
    asr_job_t *job = (asr_job_t *)arg;
    ai_client_t *c = job->c;
    a7_asr_result_t *res = (a7_asr_result_t *)calloc(1, sizeof(*res));
    if (res) {
        bool ds_ok = false;
        char ds_err[128] = {0};
        if (job->ai_cfg.cloud_asr &&
            a7_ai_is_deepseek_url(job->ai_cfg.base_url) &&
            a7_ai_config_is_ready(&job->ai_cfg)) {
            a7_ai_asr_result_t *ds = (a7_ai_asr_result_t *)calloc(1, sizeof(*ds));
            if (ds) {
                if (a7_ai_deepseek_asr(&job->ai_cfg, AI_WAV_PATH, ds) && ds->ok && ds->text[0]) {
                    res->ok = true;
                    res->elapsed_ms = ds->elapsed_ms;
                    copy_str(res->text, sizeof(res->text), ds->text);
                    ds_ok = true;
                } else {
                    copy_str(ds_err, sizeof(ds_err), ds->error);
                }
                free(ds);
            }
        }
        if (!ds_ok) {
            (void)a7_asr_recognize_wav(&job->asr_cfg, AI_WAV_PATH, res);
            if (!res->ok && res->error[0] == '\0' && ds_err[0] != '\0') {
                snprintf(res->error, sizeof(res->error), "云ASR失败: %.100s", ds_err);
            }
        }
    }
    free(job);
    pthread_mutex_lock(&c->mu);
    free(c->asr_res);
    c->asr_res = res;
    c->asr_done = true;
    c->asr_busy = false;
    pthread_mutex_unlock(&c->mu);
    return NULL;
}

static void start_voice_record(ai_client_t *c) {
    pthread_mutex_lock(&c->mu);
    bool busy = c->asr_busy;
    pthread_mutex_unlock(&c->mu);
    if (busy || c->voice_recording) return;

    c->rec = a7_audio_rec_start(AI_WAV_PATH, 16000);
    if (!c->rec) {
        a7_app_toast(c->app, "麦克风打开失败", 1500);
        return;
    }
    c->voice_recording = true;
    c->rec_start_ms = a7_app_now_ms();
    sync_input_bar_ui(c);
    update_state_ui(c, c->rec_start_ms);
    a7_app_toast(c->app, "请说话，松开语音键发送...", 1200);
}

static void stop_voice_record(ai_client_t *c) {
    if (!c->voice_recording) return;
    c->voice_recording = false;
    uint32_t dur_ms = 0;
    if (c->rec) {
        (void)a7_audio_rec_stop(c->rec, &dur_ms);
        c->rec = NULL;
    }
    sync_input_bar_ui(c);
    if (dur_ms < 260u) {
        a7_app_toast(c->app, "语音太短，请长按重说", 1200);
        update_state_ui(c, a7_app_now_ms());
        return;
    }

    asr_job_t *job = (asr_job_t *)calloc(1, sizeof(*job));
    if (!job) return;
    job->c = c;
    job->ai_cfg = c->ai_cfg;
    job->asr_cfg = c->asr_cfg;

    pthread_mutex_lock(&c->mu);
    c->asr_busy = true;
    pthread_mutex_unlock(&c->mu);
    sync_input_bar_ui(c);
    update_state_ui(c, a7_app_now_ms());

    pthread_t th;
    if (pthread_create(&th, NULL, asr_worker, job) == 0) {
        pthread_detach(th);
    } else {
        free(job);
        pthread_mutex_lock(&c->mu);
        c->asr_busy = false;
        pthread_mutex_unlock(&c->mu);
        sync_input_bar_ui(c);
    }
}

/* ---------------- Reasoning Collapse & Message Bubble Builders ---------------- */

static void update_think_fold_header(think_fold_t *tf, bool active_thinking,
                                     uint32_t elapsed_ms, const char *excerpt) {
    if (!tf || !tf->hdr_lbl) return;
    char hdr[160];
    if (active_thinking) {
        if (excerpt && excerpt[0]) {
            snprintf(hdr, sizeof(hdr), "%s 思考中 %u.%us · %s",
                     tf->expanded ? "▼" : "▶",
                     (unsigned)(elapsed_ms / 1000u),
                     (unsigned)((elapsed_ms % 1000u) / 100u),
                     excerpt);
        } else {
            snprintf(hdr, sizeof(hdr), "%s 思考中 %u.%us...",
                     tf->expanded ? "▼" : "▶",
                     (unsigned)(elapsed_ms / 1000u),
                     (unsigned)((elapsed_ms % 1000u) / 100u));
        }
    } else {
        uint32_t ms = tf->think_ms ? tf->think_ms : elapsed_ms;
        if (ms > 0) {
            snprintf(hdr, sizeof(hdr), "%s 思考过程 · %u.%us",
                     tf->expanded ? "▼" : "▶",
                     (unsigned)(ms / 1000u),
                     (unsigned)((ms % 1000u) / 100u));
        } else {
            snprintf(hdr, sizeof(hdr), "%s 思考过程", tf->expanded ? "▼" : "▶");
        }
    }
    lv_label_set_text(tf->hdr_lbl, hdr);
}

static void on_think_hdr_click(lv_event_t *e) {
    think_fold_t *tf = (think_fold_t *)lv_event_get_user_data(e);
    if (!tf || !tf->body_box) return;
    tf->expanded = !tf->expanded;
    if (tf->expanded) {
        lv_obj_remove_flag(tf->body_box, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(tf->body_box, LV_OBJ_FLAG_HIDDEN);
    }
    bool active_thinking = (tf->is_live && g_ai && g_ai->state == AI_ST_THINKING);
    uint32_t el = tf->think_ms;
    if (active_thinking && g_ai) {
        uint64_t now = a7_app_now_ms();
        uint64_t base = g_ai->think_start_ms ? g_ai->think_start_ms : g_ai->req_start_ms;
        el = (now >= base) ? (uint32_t)(now - base) : 0u;
    }
    update_think_fold_header(tf, active_thinking, el, NULL);
}

static void on_think_hdr_delete(lv_event_t *e) {
    think_fold_t *tf = (think_fold_t *)lv_event_get_user_data(e);
    if (!tf) return;
    if (g_ai && g_ai->live_think_fold == tf) {
        g_ai->live_think_fold = NULL;
    }
    free(tf);
}

static void on_user_img_tag_click(lv_event_t *e) {
    const char *path = (const char *)lv_event_get_user_data(e);
    if (g_ai && path && path[0]) {
        open_image_preview_modal(g_ai, path);
    }
}

static void on_ptr_free_delete(lv_event_t *e) {
    void *p = lv_event_get_user_data(e);
    free(p);
}

/* ---------------- Reference Sources Fold & TTS / Regenerate Action Bar ---------------- */

static void on_source_hdr_click(lv_event_t *e) {
    source_fold_t *sf = (source_fold_t *)lv_event_get_user_data(e);
    if (!sf || !sf->body_box || !sf->hdr_lbl) return;
    sf->expanded = !sf->expanded;
    if (sf->expanded) {
        lv_obj_remove_flag(sf->body_box, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(sf->body_box, LV_OBJ_FLAG_HIDDEN);
    }
    char hdr[48];
    snprintf(hdr, sizeof(hdr), "%s 参考来源 (%u)",
             sf->expanded ? "▼" : "▶", (unsigned)sf->count);
    lv_label_set_text(sf->hdr_lbl, hdr);
}

static void on_source_hdr_delete(lv_event_t *e) {
    source_fold_t *sf = (source_fold_t *)lv_event_get_user_data(e);
    free(sf);
}

static void add_assistant_sources_card(lv_obj_t *card,
                                       const a7_ai_source_t *sources,
                                       size_t count) {
    if (!card || !sources || count == 0) return;
    if (count > A7_AI_MAX_SOURCES) count = A7_AI_MAX_SOURCES;

    source_fold_t *sf = (source_fold_t *)calloc(1, sizeof(*sf));
    if (!sf) return;
    sf->count = count;
    sf->expanded = false;

    sf->hdr_btn = lv_button_create(card);
    lv_obj_set_width(sf->hdr_btn, LV_PCT(100));
    lv_obj_set_height(sf->hdr_btn, 22);
    ui_style_button(sf->hdr_btn, COL_THINK_BG, COL_THINK_TEXT, 6);
    lv_obj_set_style_pad_hor(sf->hdr_btn, 7, 0);
    lv_obj_add_event_cb(sf->hdr_btn, on_source_hdr_click, LV_EVENT_CLICKED, sf);
    lv_obj_add_event_cb(sf->hdr_btn, on_source_hdr_delete, LV_EVENT_DELETE, sf);

    sf->hdr_lbl = lv_label_create(sf->hdr_btn);
    lv_obj_set_width(sf->hdr_lbl, 580);
    lv_label_set_long_mode(sf->hdr_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(sf->hdr_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(sf->hdr_lbl, UI_COLOR(COL_THINK_TEXT), 0);
    lv_obj_align(sf->hdr_lbl, LV_ALIGN_LEFT_MID, 0, 0);
    lv_label_set_text_fmt(sf->hdr_lbl, "▶ 参考来源 (%u)", (unsigned)count);

    sf->body_box = lv_obj_create(card);
    lv_obj_set_width(sf->body_box, LV_PCT(100));
    lv_obj_set_height(sf->body_box, LV_SIZE_CONTENT);
    lv_obj_remove_flag(sf->body_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(sf->body_box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(sf->body_box, 2, 0);
    lv_obj_set_style_bg_color(sf->body_box, UI_COLOR(COL_THINK_BODY_BG), 0);
    lv_obj_set_style_bg_opa(sf->body_box, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(sf->body_box, UI_COLOR(0xCBD5E1u), 0);
    lv_obj_set_style_border_width(sf->body_box, 2, 0);
    lv_obj_set_style_border_side(sf->body_box, LV_BORDER_SIDE_LEFT, 0);
    lv_obj_set_style_radius(sf->body_box, 4, 0);
    lv_obj_set_style_pad_hor(sf->body_box, 7, 0);
    lv_obj_set_style_pad_ver(sf->body_box, 4, 0);
    lv_obj_set_style_shadow_width(sf->body_box, 0, 0);
    lv_obj_add_flag(sf->body_box, LV_OBJ_FLAG_HIDDEN);

    for (size_t i = 0; i < count; i++) {
        const a7_ai_source_t *s = &sources[i];
        char line[224];
        if (s->site_name[0] && s->title[0]) {
            snprintf(line, sizeof(line), "%u. %s · %s",
                     (unsigned)(i + 1u), s->site_name, s->title);
        } else if (s->title[0]) {
            snprintf(line, sizeof(line), "%u. %s", (unsigned)(i + 1u), s->title);
        } else if (s->site_name[0]) {
            snprintf(line, sizeof(line), "%u. %s · %s",
                     (unsigned)(i + 1u), s->site_name, s->url);
        } else {
            snprintf(line, sizeof(line), "%u. %s", (unsigned)(i + 1u), s->url);
        }
        lv_obj_t *lbl = lv_label_create(sf->body_box);
        lv_obj_set_width(lbl, LV_PCT(100));
        lv_label_set_long_mode(lbl, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_font(lbl, UI_FONT_14, 0);
        lv_obj_set_style_text_color(lbl, UI_COLOR(COL_THINK_TEXT), 0);
        lv_obj_set_style_text_line_space(lbl, 1, 0);
        lv_label_set_text(lbl, line);
    }
}

typedef struct {
    ai_client_t   *c;
    a7_ai_config_t cfg;
    char          *text;
} tts_job_t;

static void set_tts_btn_visual(tts_btn_ctx_t *ctx, bool playing) {
    if (!ctx || !ctx->btn || !ctx->lbl) return;
    if (playing) {
        lv_obj_set_style_bg_color(ctx->btn, UI_COLOR(UI_COL_RED), 0);
        lv_obj_set_style_text_color(ctx->lbl, UI_COLOR(UI_COL_TEXT), 0);
        lv_label_set_text(ctx->lbl, "停读");
    } else {
        lv_obj_set_style_bg_color(ctx->btn, UI_COLOR(0xE2E8F0u), 0);
        lv_obj_set_style_text_color(ctx->lbl, UI_COLOR(0x1E293Bu), 0);
        lv_label_set_text(ctx->lbl, "朗读");
    }
}

static void stop_tts_playback(ai_client_t *c, bool show_toast) {
    if (!c) return;
    pthread_mutex_lock(&c->mu);
    bool was_busy = c->tts_busy;
    pthread_mutex_unlock(&c->mu);
    c->tts_cancel = true;
    if (c->tts_active_ctx) {
        set_tts_btn_visual(c->tts_active_ctx, false);
        c->tts_active_ctx = NULL;
    }
    if (was_busy && show_toast) {
        a7_app_toast(c->app, "已停止朗读", 900);
    }
}

static void *tts_worker(void *arg) {
    tts_job_t *job = (tts_job_t *)arg;
    ai_client_t *c = job->c;

    char err[160] = {0};
    bool ok = a7_ai_tts_to_file(&job->cfg, job->text, NULL, "wav",
                                AI_TTS_WAV_PATH, err, sizeof(err));
    bool cancelled = c->tts_cancel;
    if (ok && !cancelled) {
        bool play_ok = a7_audio_play_wav_ex(AI_TTS_WAV_PATH, &c->tts_cancel);
        cancelled = c->tts_cancel;
        if (!play_ok && !cancelled) {
            ok = false;
            snprintf(err, sizeof(err), "音频播放失败");
        }
    }

    free(job->text);
    free(job);

    pthread_mutex_lock(&c->mu);
    c->tts_ok = ok;
    c->tts_was_cancelled = cancelled;
    copy_str(c->tts_err, sizeof(c->tts_err), err);
    c->tts_done = true;
    c->tts_busy = false;
    pthread_mutex_unlock(&c->mu);
    return NULL;
}

static void on_tts_btn_click(lv_event_t *e) {
    ai_client_t *c = g_ai;
    tts_btn_ctx_t *ctx = (tts_btn_ctx_t *)lv_event_get_user_data(e);
    if (!c || !ctx) return;

    pthread_mutex_lock(&c->mu);
    bool busy = c->tts_busy;
    pthread_mutex_unlock(&c->mu);

    if (busy) {
        bool same = (c->tts_active_ctx == ctx);
        stop_tts_playback(c, same);
        if (!same) {
            a7_app_toast(c->app, "已停止上一条朗读，请再点一次朗读", 1100);
        }
        return;
    }

    if (ctx->msg_idx >= c->sess.msg_count) return;
    const char *src = c->sess.msgs[ctx->msg_idx].content;
    if (!src || src[0] == '\0') {
        a7_app_toast(c->app, "当前回复无可朗读文本", 1100);
        return;
    }

    (void)a7_ai_config_load(A7OS_AI_CONF_PATH, &c->ai_cfg);
    if (!a7_ai_config_is_ready(&c->ai_cfg)) {
        a7_app_toast(c->app, "请先配置 AI 接口与 API Key", 1500);
        return;
    }

    size_t slen = strlen(src);
    if (slen > AI_TTS_MAX_BYTES) {
        slen = AI_TTS_MAX_BYTES;
        while (slen > 0 && ((unsigned char)src[slen] & 0xC0u) == 0x80u) slen--;
    }
    char *tdup = (char *)malloc(slen + 1u);
    tts_job_t *job = (tts_job_t *)calloc(1, sizeof(*job));
    if (!tdup || !job) {
        free(tdup);
        free(job);
        a7_app_toast(c->app, "内存不足", 1100);
        return;
    }
    memcpy(tdup, src, slen);
    tdup[slen] = '\0';
    job->c = c;
    job->cfg = c->ai_cfg;
    job->text = tdup;

    pthread_mutex_lock(&c->mu);
    c->tts_busy = true;
    c->tts_cancel = false;
    c->tts_done = false;
    c->tts_ok = false;
    c->tts_was_cancelled = false;
    c->tts_err[0] = '\0';
    pthread_mutex_unlock(&c->mu);

    c->tts_active_ctx = ctx;
    set_tts_btn_visual(ctx, true);

    pthread_t th;
    if (pthread_create(&th, NULL, tts_worker, job) == 0) {
        pthread_detach(th);
    } else {
        free(job->text);
        free(job);
        pthread_mutex_lock(&c->mu);
        c->tts_busy = false;
        pthread_mutex_unlock(&c->mu);
        c->tts_active_ctx = NULL;
        set_tts_btn_visual(ctx, false);
        a7_app_toast(c->app, "启动朗读线程失败", 1200);
    }
}

static void on_tts_btn_delete(lv_event_t *e) {
    tts_btn_ctx_t *ctx = (tts_btn_ctx_t *)lv_event_get_user_data(e);
    if (!ctx) return;
    if (g_ai && g_ai->tts_active_ctx == ctx) {
        g_ai->tts_active_ctx = NULL;
    }
    free(ctx);
}

static void on_regen_btn_click(lv_event_t *e) {
    ai_client_t *c = (ai_client_t *)lv_event_get_user_data(e);
    regenerate_last_reply(c);
}

static void on_regen_btn_delete(lv_event_t *e) {
    lv_obj_t *btn = lv_event_get_target(e);
    if (g_ai && g_ai->last_regen_btn == btn) {
        g_ai->last_regen_btn = NULL;
    }
}

static void add_assistant_action_bar(ai_client_t *c, lv_obj_t *card,
                                     size_t msg_idx, bool show_regen) {
    if (!c || !card) return;
    bool show_tts = (msg_idx < c->sess.msg_count &&
                     c->sess.msgs[msg_idx].content &&
                     c->sess.msgs[msg_idx].content[0] != '\0');
    if (!show_tts && !show_regen) return;

    lv_obj_t *bar = lv_obj_create(card);
    ui_style_clear_container(bar);
    lv_obj_set_width(bar, LV_PCT(100));
    lv_obj_set_height(bar, 22);
    lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(bar, 6, 0);

    if (show_tts) {
        tts_btn_ctx_t *ctx = (tts_btn_ctx_t *)calloc(1, sizeof(*ctx));
        if (ctx) {
            ctx->msg_idx = msg_idx;
            ctx->btn = make_btn(bar, 54, 20, "朗读", 0xE2E8F0u, 0x1E293Bu, 6,
                                on_tts_btn_click, ctx, &ctx->lbl);
            lv_obj_add_event_cb(ctx->btn, on_tts_btn_delete, LV_EVENT_DELETE, ctx);
        }
    }

    if (show_regen) {
        if (c->last_regen_btn) {
            lv_obj_add_flag(c->last_regen_btn, LV_OBJ_FLAG_HIDDEN);
            c->last_regen_btn = NULL;
        }
        lv_obj_t *rbtn = make_btn(bar, 54, 20, "重答", 0xE2E8F0u, 0x1E293Bu, 6,
                                  on_regen_btn_click, c, NULL);
        lv_obj_add_event_cb(rbtn, on_regen_btn_delete, LV_EVENT_DELETE, NULL);
        c->last_regen_btn = rbtn;
    }
}

static void add_user_bubble(ai_client_t *c, const char *text, const char *image_path) {
    if (!c || !c->chat_list) return;

    lv_obj_t *row = lv_obj_create(c->chat_list);
    ui_style_clear_container(row);
    lv_obj_set_width(row, LV_PCT(100));
    lv_obj_set_height(row, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    lv_obj_t *card = lv_obj_create(row);
    lv_obj_set_width(card, LV_SIZE_CONTENT);
    lv_obj_set_style_max_width(card, 520, 0);
    lv_obj_set_height(card, LV_SIZE_CONTENT);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(card, 3, 0);
    lv_obj_set_style_bg_color(card, UI_COLOR(COL_USER_BUBBLE_BG), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(card, UI_COLOR(COL_USER_BUBBLE_BD), 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_radius(card, 10, 0);
    lv_obj_set_style_pad_hor(card, 9, 0);
    lv_obj_set_style_pad_ver(card, 5, 0);
    lv_obj_set_style_shadow_width(card, 0, 0);

    if (image_path && image_path[0] != '\0') {
        char *path_dup = strdup(image_path);
        if (path_dup) {
            lv_obj_t *tag = lv_button_create(card);
            lv_obj_set_size(tag, LV_SIZE_CONTENT, 20);
            ui_style_button(tag, COL_ACCENT_INDIGO, UI_COL_TEXT, 6);
            lv_obj_set_style_pad_hor(tag, 7, 0);
            lv_obj_add_event_cb(tag, on_user_img_tag_click, LV_EVENT_CLICKED, path_dup);
            lv_obj_add_event_cb(tag, on_ptr_free_delete, LV_EVENT_DELETE, path_dup);

            lv_obj_t *tl = lv_label_create(tag);
            lv_obj_set_style_text_font(tl, UI_FONT_14, 0);
            lv_obj_set_style_text_color(tl, UI_COLOR(UI_COL_TEXT), 0);
            lv_label_set_text(tl, "📎 扫描拼接图 (点看)");
            lv_obj_center(tl);
        }
    }

    if (text && text[0] != '\0') {
        lv_obj_t *lbl = lv_label_create(card);
        lv_obj_set_width(lbl, LV_SIZE_CONTENT);
        lv_obj_set_style_max_width(lbl, 500, 0);
        lv_label_set_long_mode(lbl, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_font(lbl, UI_FONT_14, 0);
        lv_obj_set_style_text_color(lbl, UI_COLOR(COL_USER_TEXT), 0);
        lv_obj_set_style_text_line_space(lbl, 2, 0);
        lv_label_set_text(lbl, text);
    }
}

static think_fold_t *create_assistant_bubble(ai_client_t *c,
                                             const char *content,
                                             const char *reasoning,
                                             const a7_ai_source_t *sources,
                                             size_t source_count,
                                             uint32_t think_ms,
                                             int tokens,
                                             int prompt_tokens,
                                             int cache_hit_tokens,
                                             size_t msg_idx,
                                             bool show_regen,
                                             bool is_live,
                                             lv_obj_t **out_card,
                                             lv_obj_t **out_body,
                                             lv_obj_t **out_meta) {
    if (!c || !c->chat_list) return NULL;

    lv_obj_t *card = lv_obj_create(c->chat_list);
    lv_obj_set_width(card, 616);
    lv_obj_set_height(card, LV_SIZE_CONTENT);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(card, 4, 0);
    lv_obj_set_style_bg_color(card, UI_COLOR(COL_AI_CARD_BG), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(card, UI_COLOR(COL_AI_CARD_BORDER), 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_radius(card, 10, 0);
    lv_obj_set_style_pad_hor(card, 9, 0);
    lv_obj_set_style_pad_ver(card, 6, 0);
    lv_obj_set_style_shadow_width(card, 0, 0);

    think_fold_t *tf = NULL;
    bool has_reason = (reasoning && reasoning[0] != '\0');
    if (is_live || has_reason) {
        tf = (think_fold_t *)calloc(1, sizeof(*tf));
        if (tf) {
            tf->think_ms = think_ms;
            tf->expanded = false; /* Always collapsed by default */
            tf->is_live = is_live;

            tf->hdr_btn = lv_button_create(card);
            lv_obj_set_width(tf->hdr_btn, LV_PCT(100));
            lv_obj_set_height(tf->hdr_btn, 22);
            ui_style_button(tf->hdr_btn, COL_THINK_BG, COL_THINK_TEXT, 6);
            lv_obj_set_style_pad_hor(tf->hdr_btn, 7, 0);
            lv_obj_add_event_cb(tf->hdr_btn, on_think_hdr_click, LV_EVENT_CLICKED, tf);
            lv_obj_add_event_cb(tf->hdr_btn, on_think_hdr_delete, LV_EVENT_DELETE, tf);

            tf->hdr_lbl = lv_label_create(tf->hdr_btn);
            lv_obj_set_width(tf->hdr_lbl, 580);
            lv_label_set_long_mode(tf->hdr_lbl, LV_LABEL_LONG_DOT);
            lv_obj_set_style_text_font(tf->hdr_lbl, UI_FONT_14, 0);
            lv_obj_set_style_text_color(tf->hdr_lbl, UI_COLOR(COL_THINK_TEXT), 0);
            lv_obj_align(tf->hdr_lbl, LV_ALIGN_LEFT_MID, 0, 0);

            tf->body_box = lv_obj_create(card);
            lv_obj_set_width(tf->body_box, LV_PCT(100));
            lv_obj_set_height(tf->body_box, LV_SIZE_CONTENT);
            lv_obj_remove_flag(tf->body_box, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_set_style_bg_color(tf->body_box, UI_COLOR(COL_THINK_BODY_BG), 0);
            lv_obj_set_style_bg_opa(tf->body_box, LV_OPA_COVER, 0);
            lv_obj_set_style_border_color(tf->body_box, UI_COLOR(0xCBD5E1u), 0);
            lv_obj_set_style_border_width(tf->body_box, 2, 0);
            lv_obj_set_style_border_side(tf->body_box, LV_BORDER_SIDE_LEFT, 0);
            lv_obj_set_style_radius(tf->body_box, 4, 0);
            lv_obj_set_style_pad_hor(tf->body_box, 7, 0);
            lv_obj_set_style_pad_ver(tf->body_box, 4, 0);
            lv_obj_set_style_shadow_width(tf->body_box, 0, 0);
            lv_obj_add_flag(tf->body_box, LV_OBJ_FLAG_HIDDEN);

            tf->body_lbl = lv_label_create(tf->body_box);
            lv_obj_set_width(tf->body_lbl, LV_PCT(100));
            lv_label_set_long_mode(tf->body_lbl, LV_LABEL_LONG_WRAP);
            lv_obj_set_style_text_font(tf->body_lbl, UI_FONT_14, 0);
            lv_obj_set_style_text_color(tf->body_lbl, UI_COLOR(COL_THINK_TEXT), 0);
            lv_obj_set_style_text_line_space(tf->body_lbl, 1, 0);
            lv_label_set_text(tf->body_lbl, has_reason ? reasoning : "");

            if (is_live && !has_reason) {
                update_think_fold_header(tf, true, 0, NULL);
            } else {
                update_think_fold_header(tf, false, think_ms, NULL);
            }
        }
    }

    lv_obj_t *body = lv_obj_create(card);
    ui_style_clear_container(body);
    lv_obj_set_width(body, LV_PCT(100));
    lv_obj_set_height(body, LV_SIZE_CONTENT);

    if (content && content[0] != '\0') {
        a7_ai_md_render_into(body, content, false);
    } else if (is_live) {
        lv_obj_t *wait_lbl = lv_label_create(body);
        lv_obj_set_style_text_font(wait_lbl, UI_FONT_14, 0);
        lv_obj_set_style_text_color(wait_lbl, UI_COLOR(0x94A3B8u), 0);
        lv_label_set_text(wait_lbl, "正在连接模型...");
    }

    if (!is_live && sources && source_count > 0) {
        add_assistant_sources_card(card, sources, source_count);
    }

    lv_obj_t *meta = NULL;
    if (is_live || tokens > 0) {
        meta = lv_label_create(card);
        lv_obj_set_style_text_font(meta, UI_FONT_14, 0);
        lv_obj_set_style_text_color(meta, UI_COLOR(0x94A3B8u), 0);
        if (tokens > 0) {
            char mbuf[96];
            if (cache_hit_tokens > 0 && prompt_tokens > 0) {
                int pct = (cache_hit_tokens * 100) / prompt_tokens;
                if (pct > 100) pct = 100;
                snprintf(mbuf, sizeof(mbuf), "%d tok · 缓存%d%%", tokens, pct);
            } else {
                snprintf(mbuf, sizeof(mbuf), "%d tok", tokens);
            }
            lv_label_set_text(meta, mbuf);
        } else {
            lv_obj_add_flag(meta, LV_OBJ_FLAG_HIDDEN);
        }
    }

    if (!is_live) {
        add_assistant_action_bar(c, card, msg_idx, show_regen);
    }

    if (out_card) *out_card = card;
    if (out_body) *out_body = body;
    if (out_meta) *out_meta = meta;
    return tf;
}

/* ---------------- Empty-State Guide (Non-Clickable, Zero Accidental Taps) ---------------- */

static void render_empty_scene_prompts(ai_client_t *c) {
    const char *subtitle = "自由问答 · 支持 Markdown、表格与 2D 数学公式";
    switch (c->sess.scene) {
    case A7_AI_SCENE_SOLVE:
        subtitle = "搜题模式 · 压笔多行扫题自动拼图，支持分式 2D 排版";
        break;
    case A7_AI_SCENE_TRANSLATE:
        subtitle = "中英翻译 · 自动判断语向，提炼高频地道搭配";
        break;
    case A7_AI_SCENE_VOCAB:
        subtitle = "词汇精讲 · 音标释义、词根记忆、例句与辨析";
        break;
    default:
        break;
    }

    lv_obj_t *box = lv_obj_create(c->chat_list);
    ui_style_clear_container(box);
    lv_obj_set_width(box, LV_PCT(100));
    lv_obj_set_height(box, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(box, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_top(box, 26, 0);
    lv_obj_set_style_pad_row(box, 6, 0);

    lv_obj_t *hdr = lv_label_create(box);
    lv_obj_set_style_text_font(hdr, UI_FONT_14, 0);
    lv_obj_set_style_text_color(hdr, UI_COLOR(0x334155u), 0);
    lv_label_set_text(hdr, subtitle);

    lv_obj_t *hint = lv_label_create(box);
    lv_obj_set_style_text_font(hint, UI_FONT_14, 0);
    lv_obj_set_style_text_color(hint, UI_COLOR(0x94A3B8u), 0);
    lv_label_set_text(hint, "压笔扫题 · 长按语音键提问 · 点击底部输入框开始对话");
}

static void rebuild_chat_list(ai_client_t *c) {
    if (!c || !c->chat_list) return;
    c->live_card = NULL;
    c->live_think_fold = NULL;
    c->live_body_cont = NULL;
    c->live_meta_lbl = NULL;
    c->tts_active_ctx = NULL;
    c->last_regen_btn = NULL;
    lv_obj_clean(c->chat_list);

    if (c->sess.msg_count == 0) {
        render_empty_scene_prompts(c);
        c->auto_scroll = true;
        if (c->btn_scroll_bottom) lv_obj_add_flag(c->btn_scroll_bottom, LV_OBJ_FLAG_HIDDEN);
        return;
    }

    size_t last_assistant_idx = SIZE_MAX;
    for (size_t i = c->sess.msg_count; i > 0; i--) {
        if (c->sess.msgs[i - 1u].role == A7_AI_ROLE_ASSISTANT) {
            last_assistant_idx = i - 1u;
            break;
        }
    }

    for (size_t i = 0; i < c->sess.msg_count; i++) {
        const a7_ai_chat_msg_t *m = &c->sess.msgs[i];
        if (m->role == A7_AI_ROLE_USER) {
            add_user_bubble(c, m->content, m->image_path);
        } else if (m->role == A7_AI_ROLE_ASSISTANT) {
            (void)create_assistant_bubble(c, m->content, m->reasoning,
                                          m->sources, m->source_count,
                                          m->think_ms, m->tokens,
                                          m->prompt_tokens, m->cache_hit_tokens,
                                          i, (i == last_assistant_idx), false,
                                          NULL, NULL, NULL);
        }
    }

    c->auto_scroll = true;
    scroll_chat_to_bottom(c);
}

/* ---------------- OpenAI SSE Streaming Worker ---------------- */

typedef struct {
    ai_client_t    *c;
    uint32_t        gen;
    a7_ai_config_t  cfg;
    a7_ai_message_t msgs[A7_AI_MAX_MESSAGES];
    char           *owned_texts[A7_AI_MAX_MESSAGES];
    char           *owned_imgs[A7_AI_MAX_MESSAGES];
    size_t          msg_count;
    bool            enable_title;
} ai_stream_job_t;

typedef struct {
    ai_client_t *c;
    uint32_t     gen;
} ai_delta_ud_t;

static void free_stream_job(ai_stream_job_t *job) {
    if (!job) return;
    for (size_t i = 0; i < job->msg_count; i++) {
        free(job->owned_texts[i]);
        free(job->owned_imgs[i]);
    }
    free(job);
}

static bool on_ai_stream_delta(const a7_ai_delta_t *delta, void *ud) {
    ai_delta_ud_t *du = (ai_delta_ud_t *)ud;
    ai_client_t *c = du->c;
    if (c->cancel_req || du->gen != c->req_gen) return false;

    uint64_t now = a7_app_now_ms();
    pthread_mutex_lock(&c->mu);
    if (du->gen != c->req_gen || c->cancel_req) {
        pthread_mutex_unlock(&c->mu);
        return false;
    }
    if (delta->tool_event && delta->tool_event[0]) {
        copy_str(c->stream_tool_event, sizeof(c->stream_tool_event), delta->tool_event);
        c->stream_dirty = true;
        c->stream_tool_dirty = true;
    }
    if (delta->title && delta->title[0]) {
        size_t tlen = strlen(c->stream_title);
        append_str_cap(c->stream_title, sizeof(c->stream_title), &tlen, delta->title);
    }
    if (delta->reasoning_content && delta->reasoning_content[0]) {
        if (c->think_start_ms == 0) c->think_start_ms = now;
        if (strstr(c->stream_tool_event, "完成") != NULL) {
            c->stream_tool_event[0] = '\0';
        }
        append_str_cap(c->stream_reasoning, A7_AI_MSG_MAX_BYTES,
                       &c->stream_reasoning_len, delta->reasoning_content);
        c->stream_dirty = true;
        c->stream_reason_dirty = true;
    }
    if (delta->content && delta->content[0]) {
        if (c->stream_reasoning_len > 0 && c->think_end_ms == 0) {
            c->think_end_ms = now;
        }
        c->stream_tool_event[0] = '\0';
        append_str_cap(c->stream_content, A7_AI_MSG_MAX_BYTES,
                       &c->stream_content_len, delta->content);
        c->stream_dirty = true;
        c->stream_content_dirty = true;
    }
    pthread_mutex_unlock(&c->mu);
    return !c->cancel_req && (du->gen == c->req_gen);
}

static void *ai_stream_worker(void *arg) {
    ai_stream_job_t *job = (ai_stream_job_t *)arg;
    ai_client_t *c = job->c;

    a7_ai_request_t req;
    a7_ai_request_init(&req);
    req.messages = job->msgs;
    req.message_count = job->msg_count;
    req.stream = 1;
    req.reasoning_effort = job->cfg.reasoning_effort;
    req.enable_web_search = job->cfg.web_search ? 1 : 0;
    req.enable_web_fetch = job->cfg.web_fetch ? 1 : 0;
    req.enable_title = job->enable_title;

    a7_ai_result_t *res = (a7_ai_result_t *)calloc(1, sizeof(*res));
    ai_delta_ud_t du;
    du.c = c;
    du.gen = job->gen;

    bool ok = false;
    if (res) {
        ok = a7_ai_chat_complete(&job->cfg, &req, on_ai_stream_delta, &du, res);
    }

    pthread_mutex_lock(&c->mu);
    if (job->gen == c->req_gen) {
        if (res) {
            if (res->content && res->content[0] && c->stream_content_len == 0) {
                append_str_cap(c->stream_content, A7_AI_MSG_MAX_BYTES,
                               &c->stream_content_len, res->content);
                c->stream_content_dirty = true;
            }
            if (res->reasoning_content && res->reasoning_content[0] && c->stream_reasoning_len == 0) {
                append_str_cap(c->stream_reasoning, A7_AI_MSG_MAX_BYTES,
                               &c->stream_reasoning_len, res->reasoning_content);
                c->stream_reason_dirty = true;
            }
            c->stream_ok = ok;
            c->stream_cancelled = res->cancelled || c->cancel_req;
            c->stream_elapsed_ms = res->elapsed_ms;
            c->stream_first_ms = res->first_token_ms;
            c->stream_tokens = res->total_tokens;
            c->stream_prompt_tokens = res->prompt_tokens;
            c->stream_cache_hit = res->prompt_cache_hit_tokens;
            c->stream_cache_miss = res->prompt_cache_miss_tokens;
            copy_str(c->stream_model_used, sizeof(c->stream_model_used),
                     res->model_used[0] ? res->model_used : job->cfg.model);
            copy_str(c->stream_finish_reason, sizeof(c->stream_finish_reason), res->finish_reason);
            if (res->title[0] != '\0') {
                copy_str(c->stream_title, sizeof(c->stream_title), res->title);
            }
            c->stream_source_count = (res->source_count <= A7_AI_MAX_SOURCES)
                                         ? res->source_count
                                         : A7_AI_MAX_SOURCES;
            if (c->stream_source_count > 0) {
                memcpy(c->stream_sources, res->sources,
                       c->stream_source_count * sizeof(a7_ai_source_t));
            }
            copy_str(c->stream_err, sizeof(c->stream_err), res->error);
        } else {
            c->stream_ok = false;
            c->stream_cancelled = c->cancel_req;
            c->stream_finish_reason[0] = '\0';
            c->stream_source_count = 0;
            copy_str(c->stream_err, sizeof(c->stream_err), "内存不足");
        }
        c->stream_dirty = true;
        c->stream_done = true;
        c->ai_busy = false;
    }
    pthread_mutex_unlock(&c->mu);

    if (res) {
        a7_ai_result_free(res);
        free(res);
    }
    free_stream_job(job);
    return NULL;
}

static void cancel_active_stream(ai_client_t *c, bool bump_gen) {
    if (!c) return;
    c->cancel_req = true;
    if (bump_gen) {
        stop_tts_playback(c, false);
        pthread_mutex_lock(&c->mu);
        c->req_gen++;
        c->ai_busy = false;
        c->stream_dirty = false;
        c->stream_done = false;
        pthread_mutex_unlock(&c->mu);
        if (c->state == AI_ST_THINKING || c->state == AI_ST_STREAMING) {
            c->state = AI_ST_IDLE;
        }
    }
}

static void launch_stream_for_session(ai_client_t *c, const char *img_path) {
    if (!c || c->sess.msg_count == 0) return;

    c->live_think_fold = create_assistant_bubble(c, "", "", NULL, 0, 0, 0, 0, 0,
                                                 SIZE_MAX, false, true,
                                                 &c->live_card, &c->live_body_cont, &c->live_meta_lbl);

    /* Prepare multi-turn request job on heap (system + up to 12 turns + DeepSeek latest_reminder) */
    ai_stream_job_t *job = (ai_stream_job_t *)calloc(1, sizeof(*job));
    if (!job) {
        a7_app_toast(c->app, "内存不足，无法发起请求", 1600);
        return;
    }
    job->c = c;
    job->cfg = c->ai_cfg;
    bool is_deepseek = a7_ai_is_deepseek_url(job->cfg.base_url);
    /* Enable DeepSeek auto conversation title on the first turn */
    job->enable_title = (c->sess.msg_count == 1u);

    /* System prompt from active scene */
    const char *sys_p = a7_ai_scene_prompt(c->sess.scene);
    job->owned_texts[0] = strdup(sys_p ? sys_p : "");
    job->msgs[0].role = A7_AI_ROLE_SYSTEM;
    job->msgs[0].content = job->owned_texts[0];
    job->msg_count = 1u;

    /* KV Cache friendly append-only window: never slide prefix on every turn.
     * Only drop in coarse 10-message chunks aligned to a user turn when > 40 msgs. */
    size_t start_idx = 0u;
    if (c->sess.msg_count > AI_MAX_CONTEXT_MSGS) {
        size_t over = c->sess.msg_count - AI_MAX_CONTEXT_MSGS;
        size_t drop = ((over + 9u) / 10u) * 10u;
        if (drop < c->sess.msg_count) start_idx = drop;
        while (start_idx < c->sess.msg_count && c->sess.msgs[start_idx].role != A7_AI_ROLE_USER) {
            start_idx++;
        }
    }
    size_t last_user_idx = SIZE_MAX;
    for (size_t i = c->sess.msg_count; i > start_idx; i--) {
        if (c->sess.msgs[i - 1u].role == A7_AI_ROLE_USER) {
            last_user_idx = i - 1u;
            break;
        }
    }

    const size_t max_slots = A7_AI_MAX_MESSAGES;
    size_t imgs_attached = 0u;
    for (size_t i = start_idx; i < c->sess.msg_count && job->msg_count < max_slots; i++) {
        const a7_ai_chat_msg_t *m = &c->sess.msgs[i];
        if (m->role != A7_AI_ROLE_USER && m->role != A7_AI_ROLE_ASSISTANT) continue;

        /* DeepSeek official KV Cache rule (latest_reminder.md):
         * Replay deterministic per-turn latest_reminder immediately before EVERY user message
         * using that message's immutable timestamp_ms so multi-turn prefix stays 100% cache-hit! */
        if (is_deepseek && m->role == A7_AI_ROLE_USER && job->msg_count + 1u < max_slots) {
            char rem[96];
            int64_t ts_sec = (m->timestamp_ms > 0) ? (int64_t)(m->timestamp_ms / 1000ULL)
                                                   : (int64_t)time(NULL);
            a7_ai_format_latest_reminder(ts_sec, "", rem, sizeof(rem));
            char *rdup = strdup(rem);
            if (rdup) {
                size_t rslot = job->msg_count++;
                job->owned_texts[rslot] = rdup;
                job->msgs[rslot].role = A7_AI_ROLE_LATEST_REMINDER;
                job->msgs[rslot].content = rdup;
            }
        }

        char *dup = strdup(m->content ? m->content : "");
        if (!dup) continue;
        size_t slot = job->msg_count++;
        job->owned_texts[slot] = dup;
        job->msgs[slot].role = m->role;
        job->msgs[slot].content = dup;
        /* KV Cache prefix preservation: keep historical scan images in the active prefix
         * (backed by deterministic /tmp/a7_ai_imgcache Data-URIs) so multi-turn follow-ups
         * never mutate earlier turns and keep DeepSeek KV Cache hits intact! */
        const char *m_img = (i == last_user_idx && img_path && img_path[0] != '\0')
                                ? img_path
                                : m->image_path;
        if (m->role == A7_AI_ROLE_USER && m_img && m_img[0] != '\0' &&
            (i == last_user_idx || imgs_attached < AI_MAX_HISTORY_IMAGES) &&
            access(m_img, R_OK) == 0) {
            job->owned_imgs[slot] = strdup(m_img);
            if (job->owned_imgs[slot]) {
                job->msgs[slot].image_path = job->owned_imgs[slot];
                job->msgs[slot].image_detail = "auto";
                imgs_attached++;
            }
        }
    }

    uint64_t now = a7_app_now_ms();
    pthread_mutex_lock(&c->mu);
    c->req_gen++;
    job->gen = c->req_gen;
    c->ai_busy = true;
    c->cancel_req = false;
    c->stream_dirty = false;
    c->stream_content_dirty = false;
    c->stream_reason_dirty = false;
    c->stream_tool_dirty = false;
    c->stream_tool_event[0] = '\0';
    c->stream_done = false;
    c->stream_tokens = 0;
    c->stream_prompt_tokens = 0;
    c->stream_cache_hit = 0;
    c->stream_cache_miss = 0;
    c->stream_ok = false;
    c->stream_cancelled = false;
    c->stream_content_len = 0;
    c->stream_reasoning_len = 0;
    if (c->stream_content) c->stream_content[0] = '\0';
    if (c->stream_reasoning) c->stream_reasoning[0] = '\0';
    c->stream_err[0] = '\0';
    c->stream_model_used[0] = '\0';
    c->stream_finish_reason[0] = '\0';
    c->stream_title[0] = '\0';
    c->stream_source_count = 0;
    c->req_start_ms = now;
    c->think_start_ms = now;
    c->think_end_ms = 0;
    c->last_stream_render_ms = 0;
    pthread_mutex_unlock(&c->mu);

    c->state = AI_ST_THINKING;
    c->auto_scroll = true;
    sync_input_bar_ui(c);
    update_state_ui(c, now);
    scroll_chat_to_bottom(c);

    pthread_t th;
    if (pthread_create(&th, NULL, ai_stream_worker, job) == 0) {
        pthread_detach(th);
    } else {
        free_stream_job(job);
        pthread_mutex_lock(&c->mu);
        c->ai_busy = false;
        pthread_mutex_unlock(&c->mu);
        c->state = AI_ST_ERROR;
        sync_input_bar_ui(c);
        update_state_ui(c, a7_app_now_ms());
    }
}

static void regenerate_last_reply(ai_client_t *c) {
    if (!c) return;
    if (c->state == AI_ST_THINKING || c->state == AI_ST_STREAMING) {
        a7_app_toast(c->app, "正在生成中，请先停止", 1100);
        return;
    }
    stop_tts_playback(c, false);

    (void)a7_ai_config_load(A7OS_AI_CONF_PATH, &c->ai_cfg);
    if (!a7_ai_config_is_ready(&c->ai_cfg)) {
        a7_app_toast(c->app, "请先配置 AI 接口地址与 API Key", 1800);
        open_settings_modal(c);
        return;
    }

    if (c->sess.msg_count == 0) return;
    if (c->sess.msgs[c->sess.msg_count - 1u].role == A7_AI_ROLE_ASSISTANT) {
        (void)a7_ai_session_pop_last(&c->sess);
    }
    if (c->sess.msg_count == 0 ||
        c->sess.msgs[c->sess.msg_count - 1u].role != A7_AI_ROLE_USER) {
        a7_app_toast(c->app, "未找到上一条用户提问", 1200);
        return;
    }

    char img_path[256];
    copy_str(img_path, sizeof(img_path),
             c->sess.msgs[c->sess.msg_count - 1u].image_path);
    (void)a7_ai_store_save(NULL, &c->sess);
    rebuild_chat_list(c);
    launch_stream_for_session(c, img_path);
}

static void send_user_message(ai_client_t *c, const char *override_text) {
    if (!c) return;
    close_transient_menus(c);

    if (c->state == AI_ST_THINKING || c->state == AI_ST_STREAMING) {
        c->cancel_req = true;
        a7_app_toast(c->app, "正在中断生成...", 1000);
        return;
    }
    stop_tts_playback(c, false);

    (void)a7_ai_config_load(A7OS_AI_CONF_PATH, &c->ai_cfg);
    if (!a7_ai_config_is_ready(&c->ai_cfg)) {
        a7_app_toast(c->app, "请先配置 AI 接口地址与 API Key", 1800);
        open_settings_modal(c);
        return;
    }

    const char *src_text = (override_text && override_text[0]) ? override_text : c->draft_text;
    char user_text_buf[512];
    const char *final_text = src_text;

    bool has_img = (c->pending_image_path[0] != '\0' && c->attach_send_image &&
                    access(c->pending_image_path, R_OK) == 0);
    if ((!final_text || final_text[0] == '\0') && !has_img) {
        a7_app_toast(c->app, "请输入内容或压笔扫题", 1200);
        return;
    }
    if (!final_text || final_text[0] == '\0') {
        switch (c->sess.scene) {
        case A7_AI_SCENE_SOLVE:
            copy_str(user_text_buf, sizeof(user_text_buf), "请结合扫描图片完整识别并分步求解该题目。");
            break;
        case A7_AI_SCENE_TRANSLATE:
            copy_str(user_text_buf, sizeof(user_text_buf), "请识别并翻译这张扫描图片中的内容。");
            break;
        case A7_AI_SCENE_VOCAB:
            copy_str(user_text_buf, sizeof(user_text_buf), "请识别图片中的核心英文词汇并进行精讲。");
            break;
        default:
            copy_str(user_text_buf, sizeof(user_text_buf), "请识别并解读这张扫描图片中的内容。");
            break;
        }
        final_text = user_text_buf;
    }

    char img_path[256];
    copy_str(img_path, sizeof(img_path), has_img ? c->pending_image_path : "");

    /* Clear empty-state welcome view if this is the first message */
    if (c->sess.msg_count == 0) {
        lv_obj_clean(c->chat_list);
    }

    /* Persist user message immediately */
    (void)a7_ai_session_append_msg(&c->sess, A7_AI_ROLE_USER, final_text, NULL,
                                   img_path[0] ? img_path : NULL, 0, 0);
    (void)a7_ai_store_save(NULL, &c->sess);

    /* Clear draft & pending attachment */
    c->draft_text[0] = '\0';
    c->pending_image_path[0] = '\0';
    c->pending_img_w = 0;
    c->pending_img_h = 0;
    c->pending_ocr_chars = 0;
    pthread_mutex_lock(&c->mu);
    c->cloud_ocr_gen++;
    pthread_mutex_unlock(&c->mu);
    sync_attach_bar_ui(c);

    /* Append user bubble & start live assistant stream */
    add_user_bubble(c, final_text, img_path[0] ? img_path : NULL);
    launch_stream_for_session(c, img_path);
}

/* ---------------- Async Model List Fetch Worker ---------------- */

typedef struct {
    ai_client_t   *c;
    a7_ai_config_t cfg;
} fetch_models_job_t;

static void *fetch_models_worker(void *arg) {
    fetch_models_job_t *job = (fetch_models_job_t *)arg;
    ai_client_t *c = job->c;
    a7_ai_model_list_t *list = (a7_ai_model_list_t *)calloc(1, sizeof(*list));
    if (list) {
        (void)a7_ai_list_models(&job->cfg, list);
    }
    pthread_mutex_lock(&c->mu);
    free(c->models_res);
    c->models_res = list;
    c->models_done = true;
    c->models_busy = false;
    pthread_mutex_unlock(&c->mu);
    free(job);
    return NULL;
}

/* ---------------- Async DeepSeek Balance & Cloud OCR Workers ---------------- */

typedef struct {
    ai_client_t   *c;
    a7_ai_config_t cfg;
    bool           silent;
} balance_job_t;

static void *balance_worker(void *arg) {
    balance_job_t *job = (balance_job_t *)arg;
    ai_client_t *c = job->c;
    a7_ai_balance_t *bal = (a7_ai_balance_t *)calloc(1, sizeof(*bal));
    if (bal) {
        (void)a7_ai_deepseek_balance(&job->cfg, bal);
    }
    pthread_mutex_lock(&c->mu);
    free(c->bal_res);
    c->bal_res = bal;
    c->bal_silent = job->silent;
    c->bal_done = true;
    c->bal_busy = false;
    pthread_mutex_unlock(&c->mu);
    free(job);
    return NULL;
}

static void launch_balance_fetch(ai_client_t *c, bool use_edit_cfg, bool silent) {
    if (!c) return;
    const a7_ai_config_t *src_cfg = use_edit_cfg ? &c->edit_cfg : &c->ai_cfg;
    if (!a7_ai_is_deepseek_url(src_cfg->base_url) || !a7_ai_config_is_ready(src_cfg)) {
        if (!silent) {
            a7_app_toast(c->app, "请先选择 DeepSeek 并配置 API Key", 1500);
        }
        return;
    }

    uint64_t now = a7_app_now_ms();
    if (silent && c->bal_has_data && c->bal_last_fetch_ms > 0 &&
        now < c->bal_last_fetch_ms + AI_BAL_CACHE_TTL_MS) {
        return;
    }

    pthread_mutex_lock(&c->mu);
    if (c->bal_busy) {
        pthread_mutex_unlock(&c->mu);
        return;
    }
    c->bal_busy = true;
    pthread_mutex_unlock(&c->mu);

    if (c->cfg_ds_refresh_lbl) {
        lv_label_set_text(c->cfg_ds_refresh_lbl, "查询中");
    }

    balance_job_t *job = (balance_job_t *)calloc(1, sizeof(*job));
    if (!job) {
        pthread_mutex_lock(&c->mu);
        c->bal_busy = false;
        pthread_mutex_unlock(&c->mu);
        return;
    }
    job->c = c;
    job->cfg = *src_cfg;
    job->silent = silent;

    pthread_t th;
    if (pthread_create(&th, NULL, balance_worker, job) == 0) {
        pthread_detach(th);
    } else {
        free(job);
        pthread_mutex_lock(&c->mu);
        c->bal_busy = false;
        pthread_mutex_unlock(&c->mu);
        if (c->cfg_ds_refresh_lbl) lv_label_set_text(c->cfg_ds_refresh_lbl, "刷新余额");
    }
}

typedef struct {
    ai_client_t   *c;
    a7_ai_config_t cfg;
    char           image_path[256];
    char           purpose[32];
    uint32_t       gen;
    bool           silent;
} cloud_ocr_job_t;

static void *cloud_ocr_worker(void *arg) {
    cloud_ocr_job_t *job = (cloud_ocr_job_t *)arg;
    ai_client_t *c = job->c;
    a7_ai_ocr_result_t *res = (a7_ai_ocr_result_t *)calloc(1, sizeof(*res));
    if (res) {
        (void)a7_ai_deepseek_ocr(&job->cfg, job->image_path, job->purpose, res);
    }
    pthread_mutex_lock(&c->mu);
    if (c->cloud_ocr_res) {
        a7_ai_ocr_result_free(c->cloud_ocr_res);
        free(c->cloud_ocr_res);
    }
    c->cloud_ocr_res = res;
    c->cloud_ocr_done_gen = job->gen;
    c->cloud_ocr_silent = job->silent;
    c->cloud_ocr_done = true;
    c->cloud_ocr_busy = false;
    pthread_mutex_unlock(&c->mu);
    free(job);
    return NULL;
}

static void launch_cloud_ocr(ai_client_t *c, const char *img_path, bool silent) {
    if (!c || !img_path || img_path[0] == '\0' || access(img_path, R_OK) != 0) {
        if (!silent && c) a7_app_toast(c->app, "当前无可用扫描图片", 1300);
        return;
    }
    if (!a7_ai_is_deepseek_url(c->ai_cfg.base_url) || !a7_ai_config_is_ready(&c->ai_cfg)) {
        if (!silent) a7_app_toast(c->app, "云OCR 需要配置 DeepSeek API Key", 1600);
        return;
    }

    pthread_mutex_lock(&c->mu);
    if (c->cloud_ocr_busy) {
        pthread_mutex_unlock(&c->mu);
        if (!silent) a7_app_toast(c->app, "云端 OCR 正在识别中...", 1000);
        return;
    }
    c->cloud_ocr_busy = true;
    c->cloud_ocr_gen++;
    uint32_t gen = c->cloud_ocr_gen;
    pthread_mutex_unlock(&c->mu);

    sync_attach_bar_ui(c);
    update_state_ui(c, a7_app_now_ms());
    if (!silent) a7_app_toast(c->app, "正在调用 DeepSeek 云OCR...", 1200);

    cloud_ocr_job_t *job = (cloud_ocr_job_t *)calloc(1, sizeof(*job));
    if (!job) {
        pthread_mutex_lock(&c->mu);
        c->cloud_ocr_busy = false;
        pthread_mutex_unlock(&c->mu);
        sync_attach_bar_ui(c);
        return;
    }
    job->c = c;
    job->cfg = c->ai_cfg;
    copy_str(job->image_path, sizeof(job->image_path), img_path);
    copy_str(job->purpose, sizeof(job->purpose),
             (c->sess.scene == A7_AI_SCENE_SOLVE) ? "rich_layout_recognition" : "text_recognition");
    job->gen = gen;
    job->silent = silent;

    pthread_t th;
    if (pthread_create(&th, NULL, cloud_ocr_worker, job) == 0) {
        pthread_detach(th);
    } else {
        free(job);
        pthread_mutex_lock(&c->mu);
        c->cloud_ocr_busy = false;
        pthread_mutex_unlock(&c->mu);
        sync_attach_bar_ui(c);
    }
}

/* ---------------- Fullscreen Stitched PNG Preview Modal ---------------- */

typedef int (*client_zlib_uncompress_fn)(unsigned char *dest, unsigned long *destLen,
                                         const unsigned char *source, unsigned long sourceLen);

static pthread_once_t g_client_zlib_once = PTHREAD_ONCE_INIT;
static client_zlib_uncompress_fn g_client_z_uncomp = NULL;

static void init_client_zlib_sym(void) {
    void *h = dlopen("libz.so.1", RTLD_LAZY);
    if (!h) h = dlopen("/usr/lib/libz.so.1", RTLD_LAZY);
    if (h) {
        g_client_z_uncomp = (client_zlib_uncompress_fn)dlsym(h, "uncompress");
    }
}

static uint32_t png_read_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

static int png_paeth_pred(int a, int b, int c) {
    int p = a + b - c;
    int pa = p - a; if (pa < 0) pa = -pa;
    int pb = p - b; if (pb < 0) pb = -pb;
    int pc = p - c; if (pc < 0) pc = -pc;
    if (pa <= pb && pa <= pc) return a;
    if (pb <= pc) return b;
    return c;
}

/* Direct 8-bit grayscale PNG decoder via libz.so.1 (1 byte/pixel on system heap, bypasses 2 MiB LVGL pool) */
static bool decode_gray_png_zlib(const uint8_t *png, size_t len,
                                 uint8_t **out_gray, uint32_t *out_w, uint32_t *out_h) {
    (void)pthread_once(&g_client_zlib_once, init_client_zlib_sym);
    if (!g_client_z_uncomp || !png || len < 33u) return false;

    static const uint8_t k_sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    if (memcmp(png, k_sig, 8u) != 0) return false;

    uint32_t w = 0, h = 0;
    uint8_t depth = 0, ctype = 0, interlace = 0;
    uint8_t *idat = NULL;
    size_t idat_len = 0, idat_cap = 0;

    size_t off = 8u;
    while (off + 12u <= len) {
        uint32_t clen = png_read_be32(png + off);
        if (clen > len - off - 12u) break;
        const uint8_t *tag = png + off + 4u;
        const uint8_t *cdata = png + off + 8u;

        if (memcmp(tag, "IHDR", 4u) == 0 && clen >= 13u) {
            w = png_read_be32(cdata);
            h = png_read_be32(cdata + 4u);
            depth = cdata[8];
            ctype = cdata[9];
            interlace = cdata[12];
            if (depth != 8u || ctype != 0u || interlace != 0u ||
                w == 0 || h == 0 || w > 4800u || h > 4096u ||
                (uint64_t)w * (uint64_t)h > 16000000ULL) {
                free(idat);
                return false;
            }
        } else if (memcmp(tag, "IDAT", 4u) == 0 && clen > 0) {
            if (idat_len + clen > idat_cap) {
                size_t ncap = idat_cap ? (idat_cap * 2u) : ((size_t)clen + 4096u);
                while (ncap < idat_len + clen) ncap *= 2u;
                if (ncap > 24u * 1024u * 1024u) {
                    free(idat);
                    return false;
                }
                uint8_t *nb = (uint8_t *)realloc(idat, ncap);
                if (!nb) {
                    free(idat);
                    return false;
                }
                idat = nb;
                idat_cap = ncap;
            }
            memcpy(idat + idat_len, cdata, clen);
            idat_len += clen;
        } else if (memcmp(tag, "IEND", 4u) == 0) {
            break;
        }
        off += 12u + clen;
    }

    if (w == 0 || h == 0 || !idat || idat_len == 0) {
        free(idat);
        return false;
    }

    size_t raw_sz = (size_t)h * ((size_t)w + 1u);
    uint8_t *infl = (uint8_t *)malloc(raw_sz);
    if (!infl) {
        free(idat);
        return false;
    }
    unsigned long dest_len = (unsigned long)raw_sz;
    int rc = g_client_z_uncomp(infl, &dest_len, idat, (unsigned long)idat_len);
    free(idat);
    if (rc != 0 || dest_len < raw_sz) {
        free(infl);
        return false;
    }

    uint8_t *y8 = (uint8_t *)malloc((size_t)w * (size_t)h);
    if (!y8) {
        free(infl);
        return false;
    }

    for (uint32_t y = 0; y < h; y++) {
        const uint8_t *sr = infl + (size_t)y * ((size_t)w + 1u);
        uint8_t filt = sr[0];
        uint8_t *dr = y8 + (size_t)y * (size_t)w;
        const uint8_t *pr = (y > 0) ? (y8 + (size_t)(y - 1u) * (size_t)w) : NULL;
        for (uint32_t x = 0; x < w; x++) {
            int v = sr[x + 1u];
            int a = (x > 0) ? dr[x - 1u] : 0;
            int b = pr ? pr[x] : 0;
            int c = (x > 0 && pr) ? pr[x - 1u] : 0;
            switch (filt) {
            case 0: dr[x] = (uint8_t)v; break;
            case 1: dr[x] = (uint8_t)((v + a) & 0xFF); break;
            case 2: dr[x] = (uint8_t)((v + b) & 0xFF); break;
            case 3: dr[x] = (uint8_t)((v + ((a + b) >> 1)) & 0xFF); break;
            case 4: dr[x] = (uint8_t)((v + png_paeth_pred(a, b, c)) & 0xFF); break;
            default:
                free(infl);
                free(y8);
                return false;
            }
        }
    }
    free(infl);
    *out_gray = y8;
    *out_w = w;
    *out_h = h;
    return true;
}

static bool pgm_next_uint(const uint8_t *raw, size_t len, size_t *pos, uint32_t *out_val) {
    size_t p = *pos;
    while (p < len) {
        if (raw[p] == '#') {
            while (p < len && raw[p] != '\n') p++;
        } else if (raw[p] == ' ' || raw[p] == '\t' || raw[p] == '\r' || raw[p] == '\n') {
            p++;
        } else {
            break;
        }
    }
    if (p >= len || raw[p] < '0' || raw[p] > '9') return false;
    uint32_t v = 0;
    while (p < len && raw[p] >= '0' && raw[p] <= '9') {
        if (v <= 65535u) v = v * 10u + (uint32_t)(raw[p] - '0');
        p++;
    }
    *pos = p;
    *out_val = v;
    return true;
}

static bool decode_pgm_to_gray(const uint8_t *raw, size_t len,
                               uint8_t **out_gray, uint32_t *out_w, uint32_t *out_h) {
    if (!raw || len < 8u || raw[0] != 'P' || (raw[1] != '5' && raw[1] != '2')) return false;
    bool is_ascii = (raw[1] == '2');
    size_t pos = 2u;
    uint32_t w = 0, h = 0, maxv = 0;
    if (!pgm_next_uint(raw, len, &pos, &w) ||
        !pgm_next_uint(raw, len, &pos, &h) ||
        !pgm_next_uint(raw, len, &pos, &maxv)) {
        return false;
    }
    if (w == 0 || h == 0 || maxv == 0 || maxv > 255u ||
        w > 4800u || h > 4096u || (uint64_t)w * (uint64_t)h > 16000000ULL) {
        return false;
    }

    size_t npix = (size_t)w * (size_t)h;
    uint8_t *g = (uint8_t *)malloc(npix);
    if (!g) return false;

    if (!is_ascii) {
        if (pos >= len) { free(g); return false; }
        pos++; /* Single whitespace delimiter after maxval */
        if ((uint64_t)npix > (uint64_t)(len - pos)) {
            free(g);
            return false;
        }
        memcpy(g, raw + pos, npix);
        if (maxv != 255u) {
            for (size_t i = 0; i < npix; i++) {
                g[i] = (uint8_t)(((uint32_t)g[i] * 255u) / maxv);
            }
        }
    } else {
        for (size_t i = 0; i < npix; i++) {
            uint32_t pv = 0;
            if (!pgm_next_uint(raw, len, &pos, &pv)) {
                free(g);
                return false;
            }
            if (pv > maxv) pv = maxv;
            g[i] = (maxv == 255u) ? (uint8_t)pv : (uint8_t)((pv * 255u) / maxv);
        }
    }

    *out_gray = g;
    *out_w = w;
    *out_h = h;
    return true;
}

static bool load_image_to_rgb565(const char *path, uint16_t *dst, int dst_w, int dst_h,
                                 uint32_t *out_w, uint32_t *out_h) {
    if (!path || !path[0] || !dst) return false;
    FILE *fp = fopen(path, "rb");
    if (!fp) return false;
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return false;
    }
    long fsz = ftell(fp);
    if (fsz <= 0 || (size_t)fsz > AI_MAX_IMG_FILE_BYTES) {
        fclose(fp);
        return false;
    }
    rewind(fp);
    uint8_t *raw = (uint8_t *)malloc((size_t)fsz);
    if (!raw) {
        fclose(fp);
        return false;
    }
    size_t got = fread(raw, 1, (size_t)fsz, fp);
    fclose(fp);
    if (got != (size_t)fsz) {
        free(raw);
        return false;
    }

    static const uint8_t k_png_sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    bool ok = false;

    if (got >= 24u && memcmp(raw, k_png_sig, 8u) == 0 && memcmp(raw + 12u, "IHDR", 4u) == 0) {
        /* 1. Fast path: 8-bit grayscale PNG direct decode via libz.so.1 (system malloc, up to 4800x4096 / 16M px) */
        uint8_t *gray = NULL;
        uint32_t gw = 0, gh = 0;
        if (decode_gray_png_zlib(raw, got, &gray, &gw, &gh)) {
            a7_scan_gray_to_rgb565_fit(gray, gw, gh, dst, dst_w, dst_h, 0x10A2u);
            free(gray);
            if (out_w) *out_w = gw;
            if (out_h) *out_h = gh;
            ok = true;
        } else {
            /* 2. Fallback for RGB/RGBA/palette PNG: lodepng_decode32 (uses lv_malloc -> free via lv_free) */
            uint32_t iw = png_read_be32(raw + 16u);
            uint32_t ih = png_read_be32(raw + 20u);
            if (iw > 0 && ih > 0 && iw <= 4800u && ih <= 4096u &&
                (uint64_t)iw * (uint64_t)ih <= 2400000ULL) {
                unsigned char *rgba = NULL;
                unsigned pw = 0, ph = 0;
                unsigned err = lodepng_decode32(&rgba, &pw, &ph, raw, got);
                if (err == 0 && rgba && pw > 0 && ph > 0 &&
                    (uint64_t)pw * (uint64_t)ph <= 2400000ULL) {
                    gray = (uint8_t *)malloc((size_t)pw * (size_t)ph);
                    if (gray) {
                        for (unsigned y = 0; y < ph; y++) {
                            const uint8_t *row = rgba + (size_t)y * (size_t)pw * 4u;
                            uint8_t *grow = gray + (size_t)y * (size_t)pw;
                            for (unsigned x = 0; x < pw; x++) {
                                uint32_t r = row[x * 4u + 0u];
                                uint32_t g = row[x * 4u + 1u];
                                uint32_t b = row[x * 4u + 2u];
                                grow[x] = (uint8_t)((77u * r + 150u * g + 29u * b) >> 8);
                            }
                        }
                        a7_scan_gray_to_rgb565_fit(gray, pw, ph, dst, dst_w, dst_h, 0x10A2u);
                        free(gray);
                        if (out_w) *out_w = pw;
                        if (out_h) *out_h = ph;
                        ok = true;
                    }
                }
                if (rgba) lv_free(rgba);
            }
        }
    } else {
        uint8_t *gray = NULL;
        uint32_t gw = 0, gh = 0;
        if (decode_pgm_to_gray(raw, got, &gray, &gw, &gh)) {
            a7_scan_gray_to_rgb565_fit(gray, gw, gh, dst, dst_w, dst_h, 0x10A2u);
            free(gray);
            if (out_w) *out_w = gw;
            if (out_h) *out_h = gh;
            ok = true;
        }
    }

    free(raw);
    return ok;
}

static void on_close_img_modal(lv_event_t *e) {
    ai_client_t *c = (ai_client_t *)lv_event_get_user_data(e);
    if (c && c->img_modal) {
        lv_obj_add_flag(c->img_modal, LV_OBJ_FLAG_HIDDEN);
    }
}

static void open_image_preview_modal(ai_client_t *c, const char *path) {
    if (!c || !path || !path[0]) return;
    if (!c->modal_buf) {
        c->modal_buf = (uint16_t *)calloc((size_t)AI_MODAL_IMG_W * (size_t)AI_MODAL_IMG_H, sizeof(uint16_t));
        if (!c->modal_buf) {
            a7_app_toast(c->app, "预览显存不足", 1400);
            return;
        }
        c->modal_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
        c->modal_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
        c->modal_dsc.header.w = AI_MODAL_IMG_W;
        c->modal_dsc.header.h = AI_MODAL_IMG_H;
        c->modal_dsc.header.stride = AI_MODAL_IMG_W * 2u;
        c->modal_dsc.data_size = (uint32_t)((size_t)AI_MODAL_IMG_W * (size_t)AI_MODAL_IMG_H * 2u);
        c->modal_dsc.data = (const uint8_t *)c->modal_buf;
    }

    uint32_t iw = 0, ih = 0;
    if (!load_image_to_rgb565(path, c->modal_buf, AI_MODAL_IMG_W, AI_MODAL_IMG_H, &iw, &ih)) {
        a7_app_toast(c->app, "无法解码扫描图片", 1400);
        return;
    }

    char info[96];
    snprintf(info, sizeof(info), "拼接图预览 (%u × %u) · 点击任意处关闭",
             (unsigned)iw, (unsigned)ih);
    lv_label_set_text(c->img_modal_info, info);
    lv_image_set_src(c->img_modal_pic, &c->modal_dsc);
    lv_obj_invalidate(c->img_modal_pic);
    lv_obj_remove_flag(c->img_modal, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(c->img_modal);
}

/* ---------------- Transient Overlays (Scene Bar & Scan Quick Bar) ---------------- */

static void close_transient_menus(ai_client_t *c) {
    if (!c) return;
    if (c->scene_overlay) {
        lv_obj_delete(c->scene_overlay);
        c->scene_overlay = NULL;
    }
    if (c->scan_menu_overlay) {
        lv_obj_delete(c->scan_menu_overlay);
        c->scan_menu_overlay = NULL;
    }
}

static void on_scene_pick_click(lv_event_t *e) {
    ai_client_t *c = g_ai;
    if (!c) return;
    a7_ai_scene_t sc = (a7_ai_scene_t)(intptr_t)lv_event_get_user_data(e);
    close_transient_menus(c);

    if (c->sess.scene != sc) {
        c->sess.scene = sc;
        (void)a7_ai_store_save(NULL, &c->sess);
        sync_scene_pill_ui(c);
        if (c->sess.msg_count == 0) {
            rebuild_chat_list(c);
        }
        char tip[64];
        snprintf(tip, sizeof(tip), "已切换场景：%s", a7_ai_scene_name(sc));
        a7_app_toast(c->app, tip, 1200);
    }
}

static void on_scene_overlay_bg_click(lv_event_t *e) {
    ai_client_t *c = (ai_client_t *)lv_event_get_user_data(e);
    if (lv_event_get_target(e) == c->scene_overlay) {
        close_transient_menus(c);
    }
}

static void open_scene_switcher(ai_client_t *c) {
    if (!c) return;
    if (c->scene_overlay) {
        close_transient_menus(c);
        return;
    }
    close_transient_menus(c);

    lv_obj_t *ov = lv_obj_create(lv_layer_top());
    ui_style_clear_container(ov);
    lv_obj_set_pos(ov, 0, UI_TOPBAR_H);
    lv_obj_set_size(ov, UI_W, UI_CONTENT_H);
    lv_obj_set_style_bg_color(ov, UI_COLOR(0x000000u), 0);
    lv_obj_set_style_bg_opa(ov, LV_OPA_40, 0);
    lv_obj_add_flag(ov, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(ov, on_scene_overlay_bg_click, LV_EVENT_CLICKED, c);
    c->scene_overlay = ov;

    lv_obj_t *bar = lv_obj_create(ov);
    ui_style_card(bar, 12);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(bar, 100, 4);
    lv_obj_set_size(bar, 440, 38);
    lv_obj_set_style_bg_color(bar, UI_COLOR(UI_COL_MODAL), 0);
    lv_obj_set_style_border_width(bar, 1, 0);
    lv_obj_set_style_border_color(bar, UI_COLOR(0x3A3A44u), 0);
    lv_obj_set_style_pad_hor(bar, 8, 0);
    lv_obj_set_style_pad_ver(bar, 5, 0);
    lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    for (int i = 0; i < (int)A7_AI_SCENE_COUNT; i++) {
        a7_ai_scene_t sc = (a7_ai_scene_t)i;
        bool active = (c->sess.scene == sc);
        make_btn(bar, 100, 26, a7_ai_scene_name(sc),
                 active ? scene_badge_color(sc) : UI_COL_SURFACE_HI,
                 UI_COL_TEXT, 10, on_scene_pick_click, (void *)(intptr_t)i, NULL);
    }
}

/* ---------------- Scan Quick Menu & Recent Scan Picker ---------------- */

static int cmp_recent_scan_desc(const void *a, const void *b) {
    const recent_scan_t *ra = (const recent_scan_t *)a;
    const recent_scan_t *rb = (const recent_scan_t *)b;
    return strcmp(rb->filename, ra->filename);
}

static void on_close_scan_picker(lv_event_t *e) {
    ai_client_t *c = (ai_client_t *)lv_event_get_user_data(e);
    if (c && c->scan_pick_modal) {
        lv_obj_delete(c->scan_pick_modal);
        c->scan_pick_modal = NULL;
    }
}

static void on_recent_scan_row_click(lv_event_t *e) {
    ai_client_t *c = g_ai;
    size_t idx = (size_t)(uintptr_t)lv_event_get_user_data(e);
    if (!c || idx >= c->recent_scan_count) return;

    const recent_scan_t *it = &c->recent_scans[idx];
    copy_str(c->pending_image_path, sizeof(c->pending_image_path), it->png_path);
    c->pending_img_w = it->w;
    c->pending_img_h = it->h;
    c->attach_send_image = c->send_image_default;
    pthread_mutex_lock(&c->mu);
    c->cloud_ocr_gen++;
    pthread_mutex_unlock(&c->mu);

    /* Load full OCR text from sibling JSON bundle if present */
    char *ocr_txt = NULL;
    if (it->json_path[0] && access(it->json_path, R_OK) == 0) {
        FILE *fp = fopen(it->json_path, "rb");
        if (fp) {
            char *jbuf = (char *)calloc(1, 16384u);
            if (jbuf) {
                size_t rn = fread(jbuf, 1, 16383u, fp);
                jbuf[rn] = '\0';
                ocr_txt = (char *)calloc(1, 4096u);
                if (ocr_txt) {
                    if (!extract_json_str_simple(jbuf, "formatted_text", ocr_txt, 4096u)) {
                        (void)extract_json_str_simple(jbuf, "plain_text", ocr_txt, 4096u);
                    }
                }
                free(jbuf);
            }
            fclose(fp);
        }
    }

    if (ocr_txt && ocr_txt[0]) {
        copy_str(c->draft_text, sizeof(c->draft_text), ocr_txt);
        c->pending_ocr_chars = utf8_char_count(ocr_txt);
    } else {
        c->pending_ocr_chars = 0;
    }
    free(ocr_txt);

    if (c->scan_pick_modal) {
        lv_obj_delete(c->scan_pick_modal);
        c->scan_pick_modal = NULL;
    }
    sync_attach_bar_ui(c);
    sync_input_bar_ui(c);
    a7_app_toast(c->app, "已挂载历史扫描拼接图", 1200);
}

static void open_scan_picker_modal(ai_client_t *c) {
    if (!c) return;
    close_transient_menus(c);
    if (c->scan_pick_modal) {
        lv_obj_delete(c->scan_pick_modal);
        c->scan_pick_modal = NULL;
    }

    c->recent_scan_count = 0;
    DIR *dp = opendir(A7_SCAN_DEFAULT_SAVE_DIR);
    if (dp) {
        struct dirent *ent;
        while ((ent = readdir(dp)) != NULL && c->recent_scan_count < AI_MAX_RECENT_SCANS) {
            size_t nl = strlen(ent->d_name);
            if (nl < 5u || strcmp(ent->d_name + nl - 4u, ".png") != 0) continue;

            recent_scan_t *it = &c->recent_scans[c->recent_scan_count];
            memset(it, 0, sizeof(*it));
            copy_str(it->filename, sizeof(it->filename), ent->d_name);
            snprintf(it->png_path, sizeof(it->png_path), "%s/%s",
                     A7_SCAN_DEFAULT_SAVE_DIR, ent->d_name);

            char stem[96];
            copy_str(stem, sizeof(stem), ent->d_name);
            if (nl >= 4u && nl - 4u < sizeof(stem)) stem[nl - 4u] = '\0';
            snprintf(it->json_path, sizeof(it->json_path), "%s/%s.json",
                     A7_SCAN_DEFAULT_SAVE_DIR, stem);

            (void)probe_png_dims(it->png_path, &it->w, &it->h);

            FILE *fp = fopen(it->json_path, "rb");
            if (fp) {
                char head[1536];
                size_t rn = fread(head, 1, sizeof(head) - 1u, fp);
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
            c->recent_scan_count++;
        }
        closedir(dp);
    }
    if (c->recent_scan_count > 1u) {
        qsort(c->recent_scans, c->recent_scan_count, sizeof(recent_scan_t), cmp_recent_scan_desc);
    }

    lv_obj_t *bg = lv_obj_create(lv_layer_top());
    ui_style_clear_container(bg);
    lv_obj_set_pos(bg, 0, 0);
    lv_obj_set_size(bg, UI_W, UI_H);
    lv_obj_set_style_bg_color(bg, UI_COLOR(0x000000u), 0);
    lv_obj_set_style_bg_opa(bg, LV_OPA_70, 0);
    lv_obj_add_flag(bg, LV_OBJ_FLAG_CLICKABLE);
    c->scan_pick_modal = bg;

    lv_obj_t *card = lv_obj_create(bg);
    ui_style_card(card, 14);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(card, 616, 156);
    lv_obj_center(card);
    lv_obj_set_style_bg_color(card, UI_COLOR(UI_COL_MODAL), 0);
    lv_obj_set_style_pad_all(card, 8, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(card, 6, 0);

    lv_obj_t *hdr = lv_obj_create(card);
    ui_style_clear_container(hdr);
    lv_obj_set_size(hdr, LV_PCT(100), 24);
    lv_obj_set_flex_flow(hdr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(hdr, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *title = lv_label_create(hdr);
    lv_obj_set_style_text_font(title, UI_FONT_14, 0);
    lv_obj_set_style_text_color(title, UI_COLOR(UI_COL_TEXT), 0);
    lv_label_set_text_fmt(title, "选择历史扫描拼接图 (%u)", (unsigned)c->recent_scan_count);

    make_btn(hdr, 56, 22, "关闭", UI_COL_SURFACE_HI, UI_COL_TEXT, 8,
             on_close_scan_picker, c, NULL);

    lv_obj_t *list = lv_obj_create(card);
    ui_style_clear_container(list);
    lv_obj_set_width(list, LV_PCT(100));
    lv_obj_set_flex_grow(list, 1);
    lv_obj_add_flag(list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(list, 5, 0);

    if (c->recent_scan_count == 0) {
        lv_obj_t *empty = lv_label_create(list);
        lv_obj_set_style_text_font(empty, UI_FONT_14, 0);
        lv_obj_set_style_text_color(empty, UI_COLOR(UI_COL_MUTED), 0);
        lv_label_set_text(empty, "暂无历史扫描拼接图（/userdisk/a7os/scans/ 为空）。请按压笔尖滑动扫题。");
        return;
    }

    for (size_t i = 0; i < c->recent_scan_count; i++) {
        const recent_scan_t *it = &c->recent_scans[i];
        lv_obj_t *row = lv_button_create(list);
        lv_obj_set_size(row, LV_PCT(100), 30);
        ui_style_button(row, UI_COL_SURFACE_ROW, UI_COL_TEXT, 8);
        lv_obj_set_style_pad_hor(row, 8, 0);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_add_event_cb(row, on_recent_scan_row_click, LV_EVENT_CLICKED, (void *)(uintptr_t)i);

        lv_obj_t *pl = lv_label_create(row);
        lv_obj_set_width(pl, 460);
        lv_label_set_long_mode(pl, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_font(pl, UI_FONT_14, 0);
        lv_obj_set_style_text_color(pl, UI_COLOR(UI_COL_TEXT), 0);
        lv_label_set_text(pl, it->preview);

        lv_obj_t *dl = lv_label_create(row);
        lv_obj_set_style_text_font(dl, UI_FONT_14, 0);
        lv_obj_set_style_text_color(dl, UI_COLOR(UI_COL_MUTED), 0);
        if (it->w > 0 && it->h > 0) {
            lv_label_set_text_fmt(dl, "%u×%u", (unsigned)it->w, (unsigned)it->h);
        } else {
            lv_label_set_text(dl, "PNG");
        }
    }
}

static void on_scan_menu_bg_click(lv_event_t *e) {
    ai_client_t *c = (ai_client_t *)lv_event_get_user_data(e);
    if (lv_event_get_target(e) == c->scan_menu_overlay) {
        close_transient_menus(c);
    }
}

static void on_scan_menu_action(lv_event_t *e) {
    ai_client_t *c = g_ai;
    int act = (int)(intptr_t)lv_event_get_user_data(e);
    if (!c) return;
    close_transient_menus(c);

    if (act == 0) {
        /* Prompt hardware pen tip + ensure scanner ready */
        ensure_scanner_started(c);
        a7_app_toast(c->app, "请按压笔尖滑动扫题（支持多行10s拼接）", 1800);
    } else if (act == 1) {
        trigger_single_frame_ocr(c);
    } else if (act == 2) {
        open_scan_picker_modal(c);
    } else if (act == 3) {
        c->scan_led_manual = !c->scan_led_manual;
        a7_scanner_set_led(c->scan_led_manual ? 200 : 0);
        a7_app_toast(c->app, c->scan_led_manual ? "扫描补光灯已开" : "扫描补光灯已关", 1000);
    }
}

static void open_scan_quick_menu(ai_client_t *c) {
    if (!c) return;
    if (c->scan_sess && a7_scan_session_is_pending(c->scan_sess)) {
        launch_scan_finalize(c);
        return;
    }
    if (c->scan_menu_overlay) {
        close_transient_menus(c);
        return;
    }
    close_transient_menus(c);

    lv_obj_t *ov = lv_obj_create(lv_layer_top());
    ui_style_clear_container(ov);
    lv_obj_set_pos(ov, 0, UI_TOPBAR_H);
    lv_obj_set_size(ov, UI_W, UI_CONTENT_H);
    lv_obj_set_style_bg_color(ov, UI_COLOR(0x000000u), 0);
    lv_obj_set_style_bg_opa(ov, LV_OPA_30, 0);
    lv_obj_add_flag(ov, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(ov, on_scan_menu_bg_click, LV_EVENT_CLICKED, c);
    c->scan_menu_overlay = ov;

    lv_obj_t *bar = lv_obj_create(ov);
    ui_style_card(bar, 12);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(bar, 8, UI_CONTENT_H - 68);
    lv_obj_set_size(bar, 456, 36);
    lv_obj_set_style_bg_color(bar, UI_COLOR(UI_COL_MODAL), 0);
    lv_obj_set_style_border_width(bar, 1, 0);
    lv_obj_set_style_border_color(bar, UI_COLOR(0x3A3A44u), 0);
    lv_obj_set_style_pad_hor(bar, 8, 0);
    lv_obj_set_style_pad_ver(bar, 4, 0);
    lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    make_btn(bar, 108, 26, "压笔多行扫", UI_COL_BLUE,       UI_COL_TEXT, 8, on_scan_menu_action, (void *)(intptr_t)0, NULL);
    make_btn(bar,  96, 26, "单帧识别",   COL_ACCENT_INDIGO, UI_COL_TEXT, 8, on_scan_menu_action, (void *)(intptr_t)1, NULL);
    make_btn(bar, 120, 26, "选最近拼接图", UI_COL_GREEN,    UI_COL_TEXT, 8, on_scan_menu_action, (void *)(intptr_t)2, NULL);
    make_btn(bar,  96, 26, c->scan_led_manual ? "补光:开" : "补光:关",
             c->scan_led_manual ? 0xD48806u : UI_COL_SURFACE_HI,
             UI_COL_TEXT, 8, on_scan_menu_action, (void *)(intptr_t)3, NULL);
}

/* ---------------- Session Manager Modal ---------------- */

static void refresh_session_modal_list(ai_client_t *c);

static void close_session_modal(ai_client_t *c) {
    if (c && c->sess_modal) {
        lv_obj_delete(c->sess_modal);
        c->sess_modal = NULL;
        c->sess_list = NULL;
        c->sess_hdr_lbl = NULL;
        c->pending_del_id[0] = '\0';
    }
}

static void on_close_session_modal(lv_event_t *e) {
    close_session_modal((ai_client_t *)lv_event_get_user_data(e));
}

static void start_new_session(ai_client_t *c, bool close_modal) {
    if (!c) return;
    cancel_active_stream(c, true);
    if (c->sess.msg_count == 0) {
        if (close_modal && c->sess_modal) {
            close_session_modal(c);
        }
        a7_app_toast(c->app, "当前已是新会话", 1000);
        return;
    }
    a7_ai_scene_t cur_sc = c->sess.scene;
    a7_ai_session_free(&c->sess);
    (void)a7_ai_store_create(NULL, cur_sc, NULL, &c->sess);
    sync_scene_pill_ui(c);
    rebuild_chat_list(c);
    sync_input_bar_ui(c);
    update_state_ui(c, a7_app_now_ms());
    if (close_modal && c->sess_modal) {
        close_session_modal(c);
    }
    a7_app_toast(c->app, "已创建新会话", 1100);
}

static void on_sess_new_click(lv_event_t *e) {
    ai_client_t *c = (ai_client_t *)lv_event_get_user_data(e);
    start_new_session(c, true);
}

static void on_sess_clear_click(lv_event_t *e) {
    ai_client_t *c = (ai_client_t *)lv_event_get_user_data(e);
    if (!c) return;
    cancel_active_stream(c, true);
    a7_ai_session_clear(&c->sess);
    (void)a7_ai_store_save(NULL, &c->sess);
    rebuild_chat_list(c);
    sync_input_bar_ui(c);
    update_state_ui(c, a7_app_now_ms());
    refresh_session_modal_list(c);
    a7_app_toast(c->app, "已清空当前会话", 1100);
}

static void on_sess_select_click(lv_event_t *e) {
    ai_client_t *c = g_ai;
    size_t idx = (size_t)(uintptr_t)lv_event_get_user_data(e);
    if (!c || idx >= c->sess_meta_count) return;

    const char *target_id = c->sess_metas[idx].id;
    if (strcmp(target_id, c->sess.id) != 0) {
        cancel_active_stream(c, true);
        char old_empty_id[40];
        old_empty_id[0] = '\0';
        if (c->sess.msg_count == 0 && c->sess.id[0] != '\0') {
            copy_str(old_empty_id, sizeof(old_empty_id), c->sess.id);
        }
        a7_ai_session_t loaded;
        memset(&loaded, 0, sizeof(loaded));
        if (a7_ai_store_load(NULL, target_id, &loaded)) {
            a7_ai_session_free(&c->sess);
            c->sess = loaded;
            if (old_empty_id[0] != '\0') {
                (void)a7_ai_store_delete(NULL, old_empty_id);
            }
            sync_scene_pill_ui(c);
            rebuild_chat_list(c);
            sync_input_bar_ui(c);
            update_state_ui(c, a7_app_now_ms());
        } else {
            a7_app_toast(c->app, "会话加载失败", 1400);
        }
    }
    if (c->sess_modal) {
        lv_obj_delete(c->sess_modal);
        c->sess_modal = NULL;
        c->sess_list = NULL;
        c->sess_hdr_lbl = NULL;
    }
}

static void on_sess_del_click(lv_event_t *e) {
    ai_client_t *c = g_ai;
    size_t idx = (size_t)(uintptr_t)lv_event_get_user_data(e);
    if (!c || idx >= c->sess_meta_count) return;

    const char *del_id = c->sess_metas[idx].id;
    if (strcmp(c->pending_del_id, del_id) != 0) {
        copy_str(c->pending_del_id, sizeof(c->pending_del_id), del_id);
        refresh_session_modal_list(c);
        a7_app_toast(c->app, "再次点击确认删除该会话", 1400);
        return;
    }

    c->pending_del_id[0] = '\0';
    bool is_current = (strcmp(del_id, c->sess.id) == 0);
    (void)a7_ai_store_delete(NULL, del_id);

    if (is_current) {
        cancel_active_stream(c, true);
        a7_ai_session_meta_t tmp[4];
        size_t rem = a7_ai_store_list(NULL, tmp, 4u);
        a7_ai_session_free(&c->sess);
        if (rem > 0 && a7_ai_store_load(NULL, tmp[0].id, &c->sess)) {
            /* Loaded next available session */
        } else {
            (void)a7_ai_store_create(NULL, A7_AI_SCENE_SOLVE, NULL, &c->sess);
        }
        sync_scene_pill_ui(c);
        rebuild_chat_list(c);
        sync_input_bar_ui(c);
        update_state_ui(c, a7_app_now_ms());
    }
    refresh_session_modal_list(c);
    a7_app_toast(c->app, "已删除会话", 1000);
}

static void refresh_session_modal_list(ai_client_t *c) {
    if (!c || !c->sess_list) return;
    lv_obj_clean(c->sess_list);
    c->sess_meta_count = a7_ai_store_list(NULL, c->sess_metas, A7_AI_SESSION_MAX_FILES);

    if (c->sess_hdr_lbl) {
        lv_label_set_text_fmt(c->sess_hdr_lbl, "会话历史 (%u)", (unsigned)c->sess_meta_count);
    }

    if (c->sess_meta_count == 0) {
        lv_obj_t *empty = lv_label_create(c->sess_list);
        lv_obj_set_style_text_font(empty, UI_FONT_14, 0);
        lv_obj_set_style_text_color(empty, UI_COLOR(UI_COL_MUTED), 0);
        lv_label_set_text(empty, "暂无历史会话，点击「+ 新会话」开始对话");
        return;
    }

    for (size_t i = 0; i < c->sess_meta_count; i++) {
        const a7_ai_session_meta_t *m = &c->sess_metas[i];
        bool is_cur = (strcmp(m->id, c->sess.id) == 0);
        bool confirm_del = (strcmp(m->id, c->pending_del_id) == 0);

        lv_obj_t *row = lv_obj_create(c->sess_list);
        ui_style_clear_container(row);
        lv_obj_set_size(row, LV_PCT(100), 32);
        lv_obj_set_style_bg_color(row, UI_COLOR(is_cur ? UI_COL_SURFACE_HI : UI_COL_SURFACE_ROW), 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(row, 8, 0);
        if (is_cur) {
            lv_obj_set_style_border_width(row, 1, 0);
            lv_obj_set_style_border_color(row, UI_COLOR(COL_ACCENT_INDIGO), 0);
        }
        lv_obj_set_style_pad_hor(row, 6, 0);
        lv_obj_set_style_pad_column(row, 6, 0);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(row, on_sess_select_click, LV_EVENT_CLICKED, (void *)(uintptr_t)i);

        /* Scene badge */
        lv_obj_t *badge = lv_obj_create(row);
        ui_style_clear_container(badge);
        lv_obj_set_size(badge, 42, 20);
        lv_obj_set_style_bg_color(badge, UI_COLOR(scene_badge_color(m->scene)), 0);
        lv_obj_set_style_bg_opa(badge, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(badge, 6, 0);
        lv_obj_remove_flag(badge, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t *bl = lv_label_create(badge);
        lv_obj_set_style_text_font(bl, UI_FONT_14, 0);
        lv_obj_set_style_text_color(bl, UI_COLOR(UI_COL_TEXT), 0);
        lv_label_set_text(bl, scene_short_name(m->scene));
        lv_obj_center(bl);

        /* Title */
        lv_obj_t *tl = lv_label_create(row);
        lv_obj_set_flex_grow(tl, 1);
        lv_label_set_long_mode(tl, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_font(tl, UI_FONT_14, 0);
        lv_obj_set_style_text_color(tl, UI_COLOR(UI_COL_TEXT), 0);
        lv_label_set_text_fmt(tl, "%s%s", is_cur ? "[当前] " : "",
                              m->title[0] ? m->title : a7_ai_scene_name(m->scene));

        /* Message count */
        lv_obj_t *cl = lv_label_create(row);
        lv_obj_set_style_text_font(cl, UI_FONT_14, 0);
        lv_obj_set_style_text_color(cl, UI_COLOR(UI_COL_MUTED), 0);
        lv_label_set_text_fmt(cl, "%u条", (unsigned)m->msg_count);

        /* Safe delete button */
        make_btn(row, confirm_del ? 56 : 44, 22,
                 confirm_del ? "确认?" : "删除",
                 confirm_del ? UI_COL_RED : UI_COL_BTN_SEC,
                 UI_COL_TEXT, 6, on_sess_del_click, (void *)(uintptr_t)i, NULL);
    }
}

static void open_session_modal(ai_client_t *c) {
    if (!c) return;
    close_transient_menus(c);
    if (c->sess_modal) {
        lv_obj_delete(c->sess_modal);
        c->sess_modal = NULL;
    }
    c->pending_del_id[0] = '\0';

    lv_obj_t *bg = lv_obj_create(lv_layer_top());
    ui_style_clear_container(bg);
    lv_obj_set_pos(bg, 0, 0);
    lv_obj_set_size(bg, UI_W, UI_H);
    lv_obj_set_style_bg_color(bg, UI_COLOR(0x000000u), 0);
    lv_obj_set_style_bg_opa(bg, LV_OPA_70, 0);
    lv_obj_add_flag(bg, LV_OBJ_FLAG_CLICKABLE);
    c->sess_modal = bg;

    lv_obj_t *card = lv_obj_create(bg);
    ui_style_card(card, 14);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(card, 616, 158);
    lv_obj_center(card);
    lv_obj_set_style_bg_color(card, UI_COLOR(UI_COL_MODAL), 0);
    lv_obj_set_style_pad_all(card, 8, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(card, 6, 0);

    lv_obj_t *hdr = lv_obj_create(card);
    ui_style_clear_container(hdr);
    lv_obj_set_size(hdr, LV_PCT(100), 24);
    lv_obj_set_flex_flow(hdr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(hdr, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    c->sess_hdr_lbl = lv_label_create(hdr);
    lv_obj_set_style_text_font(c->sess_hdr_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(c->sess_hdr_lbl, UI_COLOR(UI_COL_TEXT), 0);
    lv_label_set_text(c->sess_hdr_lbl, "会话历史");

    lv_obj_t *acts = lv_obj_create(hdr);
    ui_style_clear_container(acts);
    lv_obj_set_size(acts, LV_SIZE_CONTENT, 24);
    lv_obj_set_flex_flow(acts, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(acts, 6, 0);

    make_btn(acts, 72, 22, "+ 新会话", COL_ACCENT_INDIGO, UI_COL_TEXT, 8, on_sess_new_click, c, NULL);
    make_btn(acts, 74, 22, "清空当前", UI_COL_ORANGE,     UI_COL_TEXT, 8, on_sess_clear_click, c, NULL);
    make_btn(acts, 52, 22, "关闭",     UI_COL_SURFACE_HI, UI_COL_TEXT, 8, on_close_session_modal, c, NULL);

    c->sess_list = lv_obj_create(card);
    ui_style_clear_container(c->sess_list);
    lv_obj_set_width(c->sess_list, LV_PCT(100));
    lv_obj_set_flex_grow(c->sess_list, 1);
    lv_obj_add_flag(c->sess_list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(c->sess_list, LV_DIR_VER);
    lv_obj_set_flex_flow(c->sess_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(c->sess_list, 5, 0);

    refresh_session_modal_list(c);
}

/* ---------------- IME Integration ---------------- */

static void on_ime_done(bool confirmed, const char *text, void *ud) {
    ai_client_t *c = (ai_client_t *)ud;
    if (!c) return;
    c->active_ime = NULL;
    if (!confirmed) return;

    const char *val = text ? text : "";
    switch (c->ime_target) {
    case IME_TARGET_DRAFT:
        copy_str(c->draft_text, sizeof(c->draft_text), val);
        sync_input_bar_ui(c);
        break;
    case IME_TARGET_BASE_URL:
        copy_str(c->edit_cfg.base_url, sizeof(c->edit_cfg.base_url), val);
        sync_settings_ui(c);
        break;
    case IME_TARGET_API_KEY:
        copy_str(c->edit_cfg.api_key, sizeof(c->edit_cfg.api_key), val);
        sync_settings_ui(c);
        break;
    case IME_TARGET_MODEL:
        copy_str(c->edit_cfg.model, sizeof(c->edit_cfg.model), val);
        sync_settings_ui(c);
        break;
    case IME_TARGET_VISION_MODEL:
        copy_str(c->edit_cfg.vision_model, sizeof(c->edit_cfg.vision_model), val);
        sync_settings_ui(c);
        break;
    default:
        break;
    }
}

static void open_ime_for(ai_client_t *c, ime_target_t target, const char *title,
                         const char *initial, const char *placeholder,
                         size_t max_len, bool pwd) {
    if (!c) return;
    if (c->active_ime) {
        a7_ime_close(c->active_ime);
        c->active_ime = NULL;
    }
    c->ime_target = target;
    a7_ime_opts_t opt;
    memset(&opt, 0, sizeof(opt));
    opt.title = title;
    opt.initial_text = initial;
    opt.placeholder = placeholder;
    opt.max_len = max_len;
    opt.password_mode = pwd;
    opt.on_done = on_ime_done;
    opt.user_data = c;
    c->active_ime = a7_ime_open(lv_layer_top(), &opt);
}

/* ---------------- Model Picker Sub-Modal ---------------- */

static void close_model_modal(ai_client_t *c) {
    if (c && c->model_modal) {
        lv_obj_delete(c->model_modal);
        c->model_modal = NULL;
        c->model_target_btn = NULL;
        c->model_target_lbl = NULL;
    }
}

static void on_close_model_modal(lv_event_t *e) {
    close_model_modal((ai_client_t *)lv_event_get_user_data(e));
}

static void on_model_target_toggle(lv_event_t *e) {
    ai_client_t *c = (ai_client_t *)lv_event_get_user_data(e);
    if (!c) return;
    c->model_pick_for_vision = !c->model_pick_for_vision;
    if (c->model_target_btn && c->model_target_lbl) {
        lv_obj_set_style_bg_color(c->model_target_btn,
                                  UI_COLOR(c->model_pick_for_vision ? UI_COL_ORANGE : COL_ACCENT_INDIGO), 0);
        lv_label_set_text(c->model_target_lbl,
                          c->model_pick_for_vision ? "目标: 视觉模型" : "目标: 对话模型");
    }
}

static void on_model_item_click(lv_event_t *e) {
    ai_client_t *c = g_ai;
    const char *mid = (const char *)lv_event_get_user_data(e);
    if (!c || !mid || !mid[0]) return;

    if (c->model_pick_for_vision) {
        copy_str(c->edit_cfg.vision_model, sizeof(c->edit_cfg.vision_model), mid);
    } else {
        copy_str(c->edit_cfg.model, sizeof(c->edit_cfg.model), mid);
    }
    sync_settings_ui(c);

    char tip[128];
    snprintf(tip, sizeof(tip), "已设为%s: %.64s",
             c->model_pick_for_vision ? "视觉模型" : "对话模型", mid);
    a7_app_toast(c->app, tip, 1400);

    if (c->model_modal) {
        lv_obj_delete(c->model_modal);
        c->model_modal = NULL;
        c->model_target_btn = NULL;
        c->model_target_lbl = NULL;
    }
}

static void open_model_picker_modal(ai_client_t *c, const a7_ai_model_list_t *list) {
    if (!c || !list) return;
    if (c->model_modal) {
        lv_obj_delete(c->model_modal);
        c->model_modal = NULL;
    }
    c->model_pick_for_vision = false;

    lv_obj_t *bg = lv_obj_create(lv_layer_top());
    ui_style_clear_container(bg);
    lv_obj_set_pos(bg, 0, 0);
    lv_obj_set_size(bg, UI_W, UI_H);
    lv_obj_set_style_bg_color(bg, UI_COLOR(0x000000u), 0);
    lv_obj_set_style_bg_opa(bg, LV_OPA_70, 0);
    lv_obj_add_flag(bg, LV_OBJ_FLAG_CLICKABLE);
    c->model_modal = bg;

    lv_obj_t *card = lv_obj_create(bg);
    ui_style_card(card, 14);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(card, 616, 158);
    lv_obj_center(card);
    lv_obj_set_style_bg_color(card, UI_COLOR(UI_COL_MODAL), 0);
    lv_obj_set_style_pad_all(card, 8, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(card, 6, 0);

    lv_obj_t *hdr = lv_obj_create(card);
    ui_style_clear_container(hdr);
    lv_obj_set_size(hdr, LV_PCT(100), 24);
    lv_obj_set_flex_flow(hdr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(hdr, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *title = lv_label_create(hdr);
    lv_obj_set_style_text_font(title, UI_FONT_14, 0);
    lv_obj_set_style_text_color(title, UI_COLOR(UI_COL_TEXT), 0);
    lv_label_set_text_fmt(title, "可用模型 (%u) · 耗时 %ums",
                          (unsigned)list->count, (unsigned)list->elapsed_ms);

    lv_obj_t *acts = lv_obj_create(hdr);
    ui_style_clear_container(acts);
    lv_obj_set_size(acts, LV_SIZE_CONTENT, 24);
    lv_obj_set_flex_flow(acts, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(acts, 6, 0);

    c->model_target_btn = make_btn(acts, 118, 22, "目标: 对话模型",
                                   COL_ACCENT_INDIGO, UI_COL_TEXT, 8,
                                   on_model_target_toggle, c, &c->model_target_lbl);
    make_btn(acts, 52, 22, "关闭", UI_COL_SURFACE_HI, UI_COL_TEXT, 8,
             on_close_model_modal, c, NULL);

    lv_obj_t *scroll = lv_obj_create(card);
    ui_style_clear_container(scroll);
    lv_obj_set_width(scroll, LV_PCT(100));
    lv_obj_set_flex_grow(scroll, 1);
    lv_obj_add_flag(scroll, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(scroll, LV_DIR_VER);
    lv_obj_set_flex_flow(scroll, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(scroll, 4, 0);

    if (list->count == 0) {
        lv_obj_t *empty = lv_label_create(scroll);
        lv_obj_set_style_text_font(empty, UI_FONT_14, 0);
        lv_obj_set_style_text_color(empty, UI_COLOR(UI_COL_MUTED), 0);
        lv_label_set_text(empty, "接口返回成功，但模型列表为空。");
        return;
    }

    for (size_t i = 0; i < list->count; i++) {
        char *dup = strdup(list->ids[i]);
        if (!dup) continue;
        bool is_cur = (strcmp(dup, c->edit_cfg.model) == 0);
        lv_obj_t *row = lv_button_create(scroll);
        lv_obj_set_size(row, LV_PCT(100), 28);
        ui_style_button(row, is_cur ? UI_COL_TINT_INDIGO : UI_COL_SURFACE_ROW, UI_COL_TEXT, 8);
        lv_obj_set_style_pad_hor(row, 10, 0);
        if (is_cur) {
            lv_obj_set_style_border_width(row, 1, 0);
            lv_obj_set_style_border_color(row, UI_COLOR(COL_ACCENT_INDIGO), 0);
        }
        lv_obj_add_event_cb(row, on_model_item_click, LV_EVENT_CLICKED, dup);
        lv_obj_add_event_cb(row, on_ptr_free_delete, LV_EVENT_DELETE, dup);

        lv_obj_t *lbl = lv_label_create(row);
        lv_obj_set_width(lbl, 560);
        lv_label_set_long_mode(lbl, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_font(lbl, UI_FONT_14, 0);
        lv_obj_set_style_text_color(lbl, UI_COLOR(UI_COL_TEXT), 0);
        lv_obj_align(lbl, LV_ALIGN_LEFT_MID, 0, 0);
        lv_label_set_text_fmt(lbl, "%s%s", is_cur ? "✓ " : "", dup);
    }
}

/* ---------------- Settings Modal ---------------- */

static const char *k_effort_vals[5]   = { "off", "low", "medium", "high", "max" };
static const char *k_effort_labels[5] = { "关闭", "低", "中", "高", "极高" };

static int effort_to_idx(const char *s) {
    if (!s || s[0] == '\0' || strcmp(s, "off") == 0) return 0;
    if (strcmp(s, "low") == 0) return 1;
    if (strcmp(s, "medium") == 0) return 2;
    if (strcmp(s, "high") == 0) return 3;
    if (strcmp(s, "max") == 0) return 4;
    return 0;
}

static void sync_settings_ui(ai_client_t *c) {
    if (!c || !c->cfg_modal) return;

    /* DeepSeek Balance & Peak/Off-Peak pricing card */
    if (c->cfg_ds_card) {
        a7_ai_pricing_info_t pi;
        a7_ai_deepseek_pricing_now(c->edit_cfg.model, (int64_t)time(NULL), &pi);

        if (c->cfg_ds_bal_lbl) {
            char btxt[160];
            pthread_mutex_lock(&c->mu);
            bool b_busy = c->bal_busy;
            pthread_mutex_unlock(&c->mu);
            if (b_busy && !c->bal_has_data) {
                snprintf(btxt, sizeof(btxt), "DeepSeek 余额：查询中...");
            } else if (c->bal_has_data && c->bal_info.total_balance[0]) {
                const char *sym = (strcmp(c->bal_info.currency, "USD") == 0) ? "$" : "¥";
                snprintf(btxt, sizeof(btxt), "余额 %s%s（充值 %s%s · 赠送 %s%s）",
                         sym, c->bal_info.total_balance,
                         sym, c->bal_info.topped_up_balance,
                         sym, c->bal_info.granted_balance);
            } else if (a7_ai_is_deepseek_url(c->edit_cfg.base_url) &&
                       a7_ai_config_is_ready(&c->edit_cfg)) {
                snprintf(btxt, sizeof(btxt), "DeepSeek 余额：点右侧「刷新余额」查询");
            } else {
                snprintf(btxt, sizeof(btxt), "DeepSeek 实时计价（配置 Key 后可查余额）");
            }
            lv_label_set_text(c->cfg_ds_bal_lbl, btxt);
        }
        if (c->cfg_ds_refresh_lbl) {
            pthread_mutex_lock(&c->mu);
            bool b_busy = c->bal_busy;
            pthread_mutex_unlock(&c->mu);
            lv_label_set_text(c->cfg_ds_refresh_lbl, b_busy ? "查询中" : "刷新余额");
        }
        if (c->cfg_ds_period_badge && c->cfg_ds_period_lbl) {
            lv_obj_set_style_bg_color(c->cfg_ds_period_badge,
                                      UI_COLOR(pi.is_peak ? UI_COL_ORANGE : UI_COL_GREEN), 0);
            char plbl[48];
            snprintf(plbl, sizeof(plbl), "当前：%s", pi.period_label);
            lv_label_set_text(c->cfg_ds_period_lbl, plbl);
        }
        if (c->cfg_ds_hint_lbl) {
            char htxt[96];
            snprintf(htxt, sizeof(htxt), "北京时间 %02d:%02d · %s",
                     pi.beijing_hour, pi.beijing_min, pi.next_switch_hint);
            lv_label_set_text(c->cfg_ds_hint_lbl, htxt);
        }
        if (c->cfg_ds_price_lbl) {
            char ptxt[224];
            snprintf(ptxt, sizeof(ptxt),
                     "%s (元/百万tok)  谷时: 命中¥%.2f 输入¥%.2f 输出¥%.2f  |  峰时: 命中¥%.2f 输入¥%.2f 输出¥%.2f\n"
                     "联网搜索/抓取免工具费 · 云OCR ¥1.5/千页 · 云ASR ¥0.39/时",
                     pi.model_tier,
                     pi.offpeak_hit_price, pi.offpeak_miss_price, pi.offpeak_output_price,
                     pi.peak_hit_price, pi.peak_miss_price, pi.peak_output_price);
            lv_label_set_text(c->cfg_ds_price_lbl, ptxt);
        }
    }

    if (c->cfg_url_lbl) {
        lv_label_set_text(c->cfg_url_lbl,
                          c->edit_cfg.base_url[0] ? c->edit_cfg.base_url : "点击输入 Base URL");
    }
    if (c->cfg_key_lbl) {
        char masked[64];
        a7_ai_config_mask_key(c->edit_cfg.api_key, masked, sizeof(masked));
        lv_label_set_text(c->cfg_key_lbl, masked);
    }
    if (c->cfg_model_lbl) {
        lv_label_set_text(c->cfg_model_lbl,
                          c->edit_cfg.model[0] ? c->edit_cfg.model : "点击输入或获取模型");
    }
    if (c->cfg_vmodel_lbl) {
        lv_label_set_text(c->cfg_vmodel_lbl,
                          c->edit_cfg.vision_model[0] ? c->edit_cfg.vision_model : "(同对话模型)");
    }

    int eidx = effort_to_idx(c->edit_cfg.reasoning_effort);
    for (int i = 0; i < 5; i++) {
        if (!c->cfg_effort_btns[i]) continue;
        lv_obj_set_style_bg_color(c->cfg_effort_btns[i],
                                  UI_COLOR(i == eidx ? COL_ACCENT_INDIGO : UI_COL_SURFACE_HI), 0);
    }

    if (c->cfg_tog_search_btn && c->cfg_tog_search_lbl) {
        lv_obj_set_style_bg_color(c->cfg_tog_search_btn,
                                  UI_COLOR(c->edit_cfg.web_search ? UI_COL_BLUE : UI_COL_SURFACE_HI), 0);
        lv_label_set_text(c->cfg_tog_search_lbl, c->edit_cfg.web_search ? "联网搜索:开" : "联网搜索:关");
    }
    if (c->cfg_tog_fetch_btn && c->cfg_tog_fetch_lbl) {
        lv_obj_set_style_bg_color(c->cfg_tog_fetch_btn,
                                  UI_COLOR(c->edit_cfg.web_fetch ? UI_COL_BLUE : UI_COL_SURFACE_HI), 0);
        lv_label_set_text(c->cfg_tog_fetch_lbl, c->edit_cfg.web_fetch ? "网页抓取:开" : "网页抓取:关");
    }
    if (c->cfg_tog_cocr_btn && c->cfg_tog_cocr_lbl) {
        lv_obj_set_style_bg_color(c->cfg_tog_cocr_btn,
                                  UI_COLOR(c->edit_cfg.cloud_ocr ? UI_COL_GREEN : UI_COL_SURFACE_HI), 0);
        lv_label_set_text(c->cfg_tog_cocr_lbl, c->edit_cfg.cloud_ocr ? "云OCR:开" : "云OCR:关");
    }
    if (c->cfg_tog_casr_btn && c->cfg_tog_casr_lbl) {
        lv_obj_set_style_bg_color(c->cfg_tog_casr_btn,
                                  UI_COLOR(c->edit_cfg.cloud_asr ? COL_ACCENT_INDIGO : UI_COL_SURFACE_HI), 0);
        lv_label_set_text(c->cfg_tog_casr_lbl, c->edit_cfg.cloud_asr ? "云ASR:开" : "云ASR:关");
    }

    bool is_tide = (strcmp(c->edit_cfg.tts_voice, "tide") == 0);
    if (c->cfg_voice_stella_btn) {
        lv_obj_set_style_bg_color(c->cfg_voice_stella_btn,
                                  UI_COLOR(!is_tide ? COL_ACCENT_INDIGO : UI_COL_SURFACE_HI), 0);
    }
    if (c->cfg_voice_tide_btn) {
        lv_obj_set_style_bg_color(c->cfg_voice_tide_btn,
                                  UI_COLOR(is_tide ? COL_ACCENT_INDIGO : UI_COL_SURFACE_HI), 0);
    }

    if (c->cfg_tog_img_btn && c->cfg_tog_img_lbl) {
        lv_obj_set_style_bg_color(c->cfg_tog_img_btn,
                                  UI_COLOR(c->send_image_default ? UI_COL_GREEN : UI_COL_SURFACE_HI), 0);
        lv_label_set_text(c->cfg_tog_img_lbl, c->send_image_default ? "视觉附原图:开" : "视觉附原图:关");
    }
    if (c->cfg_tog_multi_btn && c->cfg_tog_multi_lbl) {
        lv_obj_set_style_bg_color(c->cfg_tog_multi_btn,
                                  UI_COLOR(c->scan_opt.multi_line ? UI_COL_BLUE : UI_COL_SURFACE_HI), 0);
        lv_label_set_text(c->cfg_tog_multi_lbl, c->scan_opt.multi_line ? "多行扫描(10s):开" : "多行扫描(10s):关");
    }
    if (c->cfg_tog_ten_btn && c->cfg_tog_ten_lbl) {
        lv_obj_set_style_bg_color(c->cfg_tog_ten_btn,
                                  UI_COLOR(c->scan_opt.ten_line_mode ? COL_ACCENT_INDIGO : UI_COL_SURFACE_HI), 0);
        lv_label_set_text(c->cfg_tog_ten_lbl, c->scan_opt.ten_line_mode ? "一目十行:开" : "一目十行:关");
    }
}

static void close_settings_modal(ai_client_t *c) {
    if (c && c->cfg_modal) {
        lv_obj_delete(c->cfg_modal);
        c->cfg_modal = NULL;
        c->cfg_ds_card = NULL;
        c->cfg_ds_bal_lbl = NULL;
        c->cfg_ds_refresh_btn = NULL;
        c->cfg_ds_refresh_lbl = NULL;
        c->cfg_ds_period_badge = NULL;
        c->cfg_ds_period_lbl = NULL;
        c->cfg_ds_hint_lbl = NULL;
        c->cfg_ds_price_lbl = NULL;
        c->cfg_url_lbl = NULL;
        c->cfg_key_lbl = NULL;
        c->cfg_model_lbl = NULL;
        c->cfg_vmodel_lbl = NULL;
        c->cfg_fetch_btn = NULL;
        c->cfg_fetch_lbl = NULL;
        c->cfg_tog_search_btn = NULL;
        c->cfg_tog_search_lbl = NULL;
        c->cfg_tog_fetch_btn = NULL;
        c->cfg_tog_fetch_lbl = NULL;
        c->cfg_tog_cocr_btn = NULL;
        c->cfg_tog_cocr_lbl = NULL;
        c->cfg_tog_casr_btn = NULL;
        c->cfg_tog_casr_lbl = NULL;
        c->cfg_voice_stella_btn = NULL;
        c->cfg_voice_tide_btn = NULL;
        c->cfg_tog_img_btn = NULL;
        c->cfg_tog_img_lbl = NULL;
        c->cfg_tog_multi_btn = NULL;
        c->cfg_tog_multi_lbl = NULL;
        c->cfg_tog_ten_btn = NULL;
        c->cfg_tog_ten_lbl = NULL;
        for (int i = 0; i < 5; i++) c->cfg_effort_btns[i] = NULL;
    }
}

static void on_close_settings_modal(lv_event_t *e) {
    close_settings_modal((ai_client_t *)lv_event_get_user_data(e));
}

static void on_cfg_save_click(lv_event_t *e) {
    ai_client_t *c = (ai_client_t *)lv_event_get_user_data(e);
    if (!c) return;

    c->ai_cfg = c->edit_cfg;
    bool ok = a7_ai_config_save(A7OS_AI_CONF_PATH, &c->ai_cfg);

    c->ocr_cfg.multi_line = c->scan_opt.multi_line;
    c->ocr_cfg.ten_line_mode = c->scan_opt.ten_line_mode;
    c->ocr_cfg.multi_line_window_ms = (int)c->scan_opt.window_ms;
    c->ocr_cfg.math_mode = c->scan_opt.math_mode;
    c->ocr_cfg.save_stitched_img = c->scan_opt.save_images;
    if (c->scan_sess) a7_scan_session_set_options(c->scan_sess, &c->scan_opt);
    (void)a7_ocr_config_save(A7OS_OCR_CONF_PATH, &c->ocr_cfg);

    c->attach_send_image = c->send_image_default;
    sync_attach_bar_ui(c);
    sync_deepseek_topbar_ui(c);
    if (a7_ai_is_deepseek_url(c->ai_cfg.base_url) && a7_ai_config_is_ready(&c->ai_cfg)) {
        launch_balance_fetch(c, false, true);
    }

    on_close_settings_modal(e);
    a7_app_toast(c->app, ok ? "配置已保存到 /userdata/a7os/ai.conf" : "保存失败，请检查权限", 1600);
}

static void on_cfg_refresh_bal_click(lv_event_t *e) {
    ai_client_t *c = (ai_client_t *)lv_event_get_user_data(e);
    launch_balance_fetch(c, true, false);
}

static void on_cfg_ds_tool_click(lv_event_t *e) {
    ai_client_t *c = g_ai;
    int which = (int)(intptr_t)lv_event_get_user_data(e);
    if (!c) return;
    if (which == 0) c->edit_cfg.web_search = !c->edit_cfg.web_search;
    else if (which == 1) c->edit_cfg.web_fetch = !c->edit_cfg.web_fetch;
    else if (which == 2) c->edit_cfg.cloud_ocr = !c->edit_cfg.cloud_ocr;
    else if (which == 3) c->edit_cfg.cloud_asr = !c->edit_cfg.cloud_asr;
    sync_settings_ui(c);
}

static void on_cfg_voice_click(lv_event_t *e) {
    ai_client_t *c = g_ai;
    int which = (int)(intptr_t)lv_event_get_user_data(e);
    if (!c) return;
    copy_str(c->edit_cfg.tts_voice, sizeof(c->edit_cfg.tts_voice),
             (which == 1) ? "tide" : "stella");
    sync_settings_ui(c);
}

static void on_cfg_preset_click(lv_event_t *e) {
    ai_client_t *c = g_ai;
    size_t idx = (size_t)(uintptr_t)lv_event_get_user_data(e);
    if (!c || idx >= sizeof(g_presets) / sizeof(g_presets[0])) return;

    copy_str(c->edit_cfg.base_url, sizeof(c->edit_cfg.base_url), g_presets[idx].base_url);
    copy_str(c->edit_cfg.model, sizeof(c->edit_cfg.model), g_presets[idx].model);
    copy_str(c->edit_cfg.vision_model, sizeof(c->edit_cfg.vision_model), g_presets[idx].vision_model);
    if (a7_ai_is_deepseek_url(c->edit_cfg.base_url) &&
        (c->edit_cfg.tts_voice[0] == '\0' || strcmp(c->edit_cfg.tts_voice, "alloy") == 0)) {
        copy_str(c->edit_cfg.tts_voice, sizeof(c->edit_cfg.tts_voice), "stella");
    }
    sync_settings_ui(c);

    char tip[64];
    snprintf(tip, sizeof(tip), "已应用 %s 预设", g_presets[idx].label);
    a7_app_toast(c->app, tip, 1100);
}

static void on_cfg_field_click(lv_event_t *e) {
    ai_client_t *c = g_ai;
    ime_target_t tgt = (ime_target_t)(intptr_t)lv_event_get_user_data(e);
    if (!c) return;

    switch (tgt) {
    case IME_TARGET_BASE_URL:
        open_ime_for(c, tgt, "API Base URL", c->edit_cfg.base_url,
                     "https://api.openai.com/v1", sizeof(c->edit_cfg.base_url) - 1u, false);
        break;
    case IME_TARGET_API_KEY:
        open_ime_for(c, tgt, "API Key", c->edit_cfg.api_key,
                     "sk-...", sizeof(c->edit_cfg.api_key) - 1u, true);
        break;
    case IME_TARGET_MODEL:
        open_ime_for(c, tgt, "当前对话模型", c->edit_cfg.model,
                     "gpt-4o-mini / deepseek-chat", sizeof(c->edit_cfg.model) - 1u, false);
        break;
    case IME_TARGET_VISION_MODEL:
        open_ime_for(c, tgt, "视觉模型 (留空同对话模型)", c->edit_cfg.vision_model,
                     "gpt-4o-mini / qwen-vl-plus", sizeof(c->edit_cfg.vision_model) - 1u, false);
        break;
    default:
        break;
    }
}

static void on_cfg_fetch_models_click(lv_event_t *e) {
    ai_client_t *c = (ai_client_t *)lv_event_get_user_data(e);
    if (!c) return;
    if (!c->edit_cfg.base_url[0]) {
        a7_app_toast(c->app, "请先填写 Base URL", 1400);
        return;
    }

    pthread_mutex_lock(&c->mu);
    if (c->models_busy) {
        pthread_mutex_unlock(&c->mu);
        return;
    }
    c->models_busy = true;
    pthread_mutex_unlock(&c->mu);

    if (c->cfg_fetch_lbl) lv_label_set_text(c->cfg_fetch_lbl, "获取中...");

    fetch_models_job_t *job = (fetch_models_job_t *)calloc(1, sizeof(*job));
    if (!job) {
        pthread_mutex_lock(&c->mu);
        c->models_busy = false;
        pthread_mutex_unlock(&c->mu);
        return;
    }
    job->c = c;
    job->cfg = c->edit_cfg;

    pthread_t th;
    if (pthread_create(&th, NULL, fetch_models_worker, job) == 0) {
        pthread_detach(th);
    } else {
        free(job);
        pthread_mutex_lock(&c->mu);
        c->models_busy = false;
        pthread_mutex_unlock(&c->mu);
        if (c->cfg_fetch_lbl) lv_label_set_text(c->cfg_fetch_lbl, "获取模型");
    }
}

static void on_cfg_effort_click(lv_event_t *e) {
    ai_client_t *c = g_ai;
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (!c || idx < 0 || idx > 4) return;
    copy_str(c->edit_cfg.reasoning_effort, sizeof(c->edit_cfg.reasoning_effort), k_effort_vals[idx]);
    sync_settings_ui(c);
}

static void on_cfg_toggle_click(lv_event_t *e) {
    ai_client_t *c = g_ai;
    int which = (int)(intptr_t)lv_event_get_user_data(e);
    if (!c) return;
    if (which == 0) {
        c->send_image_default = !c->send_image_default;
    } else if (which == 1) {
        c->scan_opt.multi_line = !c->scan_opt.multi_line;
        if (c->scan_opt.multi_line && c->scan_opt.window_ms < 2000u) {
            c->scan_opt.window_ms = A7_SCAN_DEFAULT_WINDOW_MS;
        }
    } else if (which == 2) {
        c->scan_opt.ten_line_mode = !c->scan_opt.ten_line_mode;
    }
    sync_settings_ui(c);
}

static lv_obj_t *make_cfg_field_row(lv_obj_t *parent, const char *name,
                                    ime_target_t tgt, lv_obj_t **out_val_lbl,
                                    lv_obj_t *extra_parent_out[1]) {
    lv_obj_t *row = lv_obj_create(parent);
    ui_style_clear_container(row);
    lv_obj_set_size(row, LV_PCT(100), 26);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 6, 0);

    lv_obj_t *nl = lv_label_create(row);
    lv_obj_set_width(nl, 68);
    lv_obj_set_style_text_font(nl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(nl, UI_COLOR(UI_COL_MUTED), 0);
    lv_label_set_text(nl, name);

    lv_obj_t *box = lv_button_create(row);
    lv_obj_set_flex_grow(box, 1);
    lv_obj_set_height(box, 24);
    ui_style_button(box, UI_COL_SURFACE_ROW, UI_COL_TEXT, 6);
    lv_obj_set_style_pad_hor(box, 8, 0);
    lv_obj_add_event_cb(box, on_cfg_field_click, LV_EVENT_CLICKED, (void *)(intptr_t)tgt);

    lv_obj_t *vl = lv_label_create(box);
    lv_obj_set_width(vl, LV_PCT(100));
    lv_label_set_long_mode(vl, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(vl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(vl, UI_COLOR(UI_COL_TEXT), 0);
    lv_obj_align(vl, LV_ALIGN_LEFT_MID, 0, 0);
    if (out_val_lbl) *out_val_lbl = vl;
    if (extra_parent_out) extra_parent_out[0] = row;
    return row;
}

static void open_settings_modal(ai_client_t *c) {
    if (!c) return;
    close_transient_menus(c);
    if (c->cfg_modal) {
        lv_obj_delete(c->cfg_modal);
        c->cfg_modal = NULL;
    }

    (void)a7_ai_config_load(A7OS_AI_CONF_PATH, &c->ai_cfg);
    c->edit_cfg = c->ai_cfg;

    lv_obj_t *bg = lv_obj_create(lv_layer_top());
    ui_style_clear_container(bg);
    lv_obj_set_pos(bg, 0, 0);
    lv_obj_set_size(bg, UI_W, UI_H);
    lv_obj_set_style_bg_color(bg, UI_COLOR(0x000000u), 0);
    lv_obj_set_style_bg_opa(bg, LV_OPA_70, 0);
    lv_obj_add_flag(bg, LV_OBJ_FLAG_CLICKABLE);
    c->cfg_modal = bg;

    lv_obj_t *card = lv_obj_create(bg);
    ui_style_card(card, 14);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(card, 624, 162);
    lv_obj_center(card);
    lv_obj_set_style_bg_color(card, UI_COLOR(UI_COL_MODAL), 0);
    lv_obj_set_style_pad_all(card, 7, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(card, 5, 0);

    /* Header bar */
    lv_obj_t *hdr = lv_obj_create(card);
    ui_style_clear_container(hdr);
    lv_obj_set_size(hdr, LV_PCT(100), 24);
    lv_obj_set_flex_flow(hdr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(hdr, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *title = lv_label_create(hdr);
    lv_obj_set_style_text_font(title, UI_FONT_14, 0);
    lv_obj_set_style_text_color(title, UI_COLOR(UI_COL_TEXT), 0);
    lv_label_set_text(title, "AI 助手设置 · /userdata/a7os/ai.conf");

    lv_obj_t *hacts = lv_obj_create(hdr);
    ui_style_clear_container(hacts);
    lv_obj_set_size(hacts, LV_SIZE_CONTENT, 24);
    lv_obj_set_flex_flow(hacts, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(hacts, 6, 0);

    make_btn(hacts, 76, 22, "保存配置", UI_COL_GREEN,      UI_COL_TEXT, 8, on_cfg_save_click, c, NULL);
    make_btn(hacts, 48, 22, "关闭",     UI_COL_SURFACE_HI, UI_COL_TEXT, 8, on_close_settings_modal, c, NULL);

    /* Scrollable settings body */
    lv_obj_t *body = lv_obj_create(card);
    ui_style_clear_container(body);
    lv_obj_set_width(body, LV_PCT(100));
    lv_obj_set_flex_grow(body, 1);
    lv_obj_add_flag(body, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(body, LV_DIR_VER);
    lv_obj_set_flex_flow(body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(body, 5, 0);
    lv_obj_set_style_pad_right(body, 4, 0);

    /* 0. DeepSeek Balance & Peak/Off-Peak Pricing Card */
    c->cfg_ds_card = lv_obj_create(body);
    lv_obj_set_width(c->cfg_ds_card, LV_PCT(100));
    lv_obj_set_height(c->cfg_ds_card, LV_SIZE_CONTENT);
    lv_obj_remove_flag(c->cfg_ds_card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(c->cfg_ds_card, UI_COLOR(UI_COL_SURFACE_ROW), 0);
    lv_obj_set_style_bg_opa(c->cfg_ds_card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(c->cfg_ds_card, 1, 0);
    lv_obj_set_style_border_color(c->cfg_ds_card, UI_COLOR(0x334155u), 0);
    lv_obj_set_style_radius(c->cfg_ds_card, 8, 0);
    lv_obj_set_style_pad_hor(c->cfg_ds_card, 8, 0);
    lv_obj_set_style_pad_ver(c->cfg_ds_card, 5, 0);
    lv_obj_set_style_pad_row(c->cfg_ds_card, 3, 0);
    lv_obj_set_flex_flow(c->cfg_ds_card, LV_FLEX_FLOW_COLUMN);

    lv_obj_t *ds_r1 = lv_obj_create(c->cfg_ds_card);
    ui_style_clear_container(ds_r1);
    lv_obj_set_size(ds_r1, LV_PCT(100), 22);
    lv_obj_set_flex_flow(ds_r1, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(ds_r1, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    c->cfg_ds_bal_lbl = lv_label_create(ds_r1);
    lv_obj_set_flex_grow(c->cfg_ds_bal_lbl, 1);
    lv_label_set_long_mode(c->cfg_ds_bal_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(c->cfg_ds_bal_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(c->cfg_ds_bal_lbl, UI_COLOR(UI_COL_TEXT), 0);

    c->cfg_ds_refresh_btn = make_btn(ds_r1, 76, 20, "刷新余额",
                                     UI_COL_BLUE, UI_COL_TEXT, 7,
                                     on_cfg_refresh_bal_click, c, &c->cfg_ds_refresh_lbl);

    lv_obj_t *ds_r2 = lv_obj_create(c->cfg_ds_card);
    ui_style_clear_container(ds_r2);
    lv_obj_set_size(ds_r2, LV_PCT(100), 20);
    lv_obj_set_flex_flow(ds_r2, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(ds_r2, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(ds_r2, 8, 0);

    c->cfg_ds_period_badge = lv_obj_create(ds_r2);
    ui_style_clear_container(c->cfg_ds_period_badge);
    lv_obj_set_size(c->cfg_ds_period_badge, LV_SIZE_CONTENT, 18);
    lv_obj_set_style_bg_color(c->cfg_ds_period_badge, UI_COLOR(UI_COL_GREEN), 0);
    lv_obj_set_style_bg_opa(c->cfg_ds_period_badge, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(c->cfg_ds_period_badge, 6, 0);
    lv_obj_set_style_pad_hor(c->cfg_ds_period_badge, 6, 0);
    c->cfg_ds_period_lbl = lv_label_create(c->cfg_ds_period_badge);
    lv_obj_set_style_text_font(c->cfg_ds_period_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(c->cfg_ds_period_lbl, UI_COLOR(UI_COL_TEXT), 0);
    lv_obj_center(c->cfg_ds_period_lbl);

    c->cfg_ds_hint_lbl = lv_label_create(ds_r2);
    lv_obj_set_flex_grow(c->cfg_ds_hint_lbl, 1);
    lv_label_set_long_mode(c->cfg_ds_hint_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(c->cfg_ds_hint_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(c->cfg_ds_hint_lbl, UI_COLOR(UI_COL_MUTED), 0);

    c->cfg_ds_price_lbl = lv_label_create(c->cfg_ds_card);
    lv_obj_set_width(c->cfg_ds_price_lbl, LV_PCT(100));
    lv_label_set_long_mode(c->cfg_ds_price_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(c->cfg_ds_price_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(c->cfg_ds_price_lbl, UI_COLOR(0xCBD5E1u), 0);
    lv_obj_set_style_text_line_space(c->cfg_ds_price_lbl, 2, 0);

    /* 1. Provider quick preset row */
    lv_obj_t *prow = lv_obj_create(body);
    ui_style_clear_container(prow);
    lv_obj_set_size(prow, LV_PCT(100), 24);
    lv_obj_set_flex_flow(prow, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(prow, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *plbl = lv_label_create(prow);
    lv_obj_set_width(plbl, 68);
    lv_obj_set_style_text_font(plbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(plbl, UI_COLOR(UI_COL_MUTED), 0);
    lv_label_set_text(plbl, "服务商");

    lv_obj_t *pbtns = lv_obj_create(prow);
    ui_style_clear_container(pbtns);
    lv_obj_set_flex_grow(pbtns, 1);
    lv_obj_set_height(pbtns, 24);
    lv_obj_set_flex_flow(pbtns, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(pbtns, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    size_t n_presets = sizeof(g_presets) / sizeof(g_presets[0]);
    for (size_t i = 0; i < n_presets; i++) {
        make_btn(pbtns, 82, 22, g_presets[i].label,
                 UI_COL_SURFACE_HI, UI_COL_TEXT, 7,
                 on_cfg_preset_click, (void *)(uintptr_t)i, NULL);
    }

    /* 2. API Base URL / Key / Model (+ Fetch) / Vision Model */
    (void)make_cfg_field_row(body, "Base URL", IME_TARGET_BASE_URL, &c->cfg_url_lbl, NULL);
    (void)make_cfg_field_row(body, "API Key",  IME_TARGET_API_KEY,  &c->cfg_key_lbl, NULL);

    lv_obj_t *mrow_ref[1] = {NULL};
    (void)make_cfg_field_row(body, "对话模型", IME_TARGET_MODEL, &c->cfg_model_lbl, mrow_ref);
    if (mrow_ref[0]) {
        c->cfg_fetch_btn = make_btn(mrow_ref[0], 84, 24, "获取模型",
                                    COL_ACCENT_INDIGO, UI_COL_TEXT, 7,
                                    on_cfg_fetch_models_click, c, &c->cfg_fetch_lbl);
    }

    (void)make_cfg_field_row(body, "视觉模型", IME_TARGET_VISION_MODEL, &c->cfg_vmodel_lbl, NULL);

    /* 3. Reasoning effort 5-level segmented selector (off/low/medium/high/max) */
    lv_obj_t *erow = lv_obj_create(body);
    ui_style_clear_container(erow);
    lv_obj_set_size(erow, LV_PCT(100), 26);
    lv_obj_set_flex_flow(erow, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(erow, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(erow, 6, 0);

    lv_obj_t *elbl = lv_label_create(erow);
    lv_obj_set_width(elbl, 68);
    lv_obj_set_style_text_font(elbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(elbl, UI_COLOR(UI_COL_MUTED), 0);
    lv_label_set_text(elbl, "思考强度");

    for (int i = 0; i < 5; i++) {
        c->cfg_effort_btns[i] = make_btn(erow, 72, 22, k_effort_labels[i],
                                         UI_COL_SURFACE_HI, UI_COL_TEXT, 11,
                                         on_cfg_effort_click, (void *)(intptr_t)i, NULL);
    }

    /* 3b. DeepSeek Cloud Tools 4-toggle row */
    lv_obj_t *drow = lv_obj_create(body);
    ui_style_clear_container(drow);
    lv_obj_set_size(drow, LV_PCT(100), 26);
    lv_obj_set_flex_flow(drow, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(drow, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(drow, 5, 0);

    lv_obj_t *dlbl = lv_label_create(drow);
    lv_obj_set_width(dlbl, 68);
    lv_obj_set_style_text_font(dlbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(dlbl, UI_COLOR(UI_COL_MUTED), 0);
    lv_label_set_text(dlbl, "云端工具");

    c->cfg_tog_search_btn = make_btn(drow, 114, 22, "联网搜索:开", UI_COL_BLUE, UI_COL_TEXT, 8,
                                     on_cfg_ds_tool_click, (void *)(intptr_t)0, &c->cfg_tog_search_lbl);
    c->cfg_tog_fetch_btn  = make_btn(drow, 114, 22, "网页抓取:开", UI_COL_BLUE, UI_COL_TEXT, 8,
                                     on_cfg_ds_tool_click, (void *)(intptr_t)1, &c->cfg_tog_fetch_lbl);
    c->cfg_tog_cocr_btn   = make_btn(drow, 102, 22, "云OCR:开", UI_COL_GREEN, UI_COL_TEXT, 8,
                                     on_cfg_ds_tool_click, (void *)(intptr_t)2, &c->cfg_tog_cocr_lbl);
    c->cfg_tog_casr_btn   = make_btn(drow, 102, 22, "云ASR:开", COL_ACCENT_INDIGO, UI_COL_TEXT, 8,
                                     on_cfg_ds_tool_click, (void *)(intptr_t)3, &c->cfg_tog_casr_lbl);

    /* 3c. DeepSeek TTS voice selector (stella / tide) */
    lv_obj_t *vrow = lv_obj_create(body);
    ui_style_clear_container(vrow);
    lv_obj_set_size(vrow, LV_PCT(100), 26);
    lv_obj_set_flex_flow(vrow, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(vrow, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(vrow, 6, 0);

    lv_obj_t *vlbl = lv_label_create(vrow);
    lv_obj_set_width(vlbl, 68);
    lv_obj_set_style_text_font(vlbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(vlbl, UI_COLOR(UI_COL_MUTED), 0);
    lv_label_set_text(vlbl, "朗读音色");

    c->cfg_voice_stella_btn = make_btn(vrow, 152, 22, "海星女声(stella)", COL_ACCENT_INDIGO, UI_COL_TEXT, 8,
                                       on_cfg_voice_click, (void *)(intptr_t)0, NULL);
    c->cfg_voice_tide_btn   = make_btn(vrow, 140, 22, "暗潮男声(tide)", UI_COL_SURFACE_HI, UI_COL_TEXT, 8,
                                       on_cfg_voice_click, (void *)(intptr_t)1, NULL);

    /* 4. Scan & Multimodal toggles */
    lv_obj_t *trow = lv_obj_create(body);
    ui_style_clear_container(trow);
    lv_obj_set_size(trow, LV_PCT(100), 26);
    lv_obj_set_flex_flow(trow, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(trow, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(trow, 6, 0);

    lv_obj_t *tlbl = lv_label_create(trow);
    lv_obj_set_width(tlbl, 68);
    lv_obj_set_style_text_font(tlbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(tlbl, UI_COLOR(UI_COL_MUTED), 0);
    lv_label_set_text(tlbl, "扫描多模态");

    c->cfg_tog_img_btn   = make_btn(trow, 134, 22, "视觉附原图:开", UI_COL_GREEN, UI_COL_TEXT, 8,
                                    on_cfg_toggle_click, (void *)(intptr_t)0, &c->cfg_tog_img_lbl);
    c->cfg_tog_multi_btn = make_btn(trow, 148, 22, "多行扫描(10s):开", UI_COL_BLUE, UI_COL_TEXT, 8,
                                    on_cfg_toggle_click, (void *)(intptr_t)1, &c->cfg_tog_multi_lbl);
    c->cfg_tog_ten_btn   = make_btn(trow, 114, 22, "一目十行:开", COL_ACCENT_INDIGO, UI_COL_TEXT, 8,
                                    on_cfg_toggle_click, (void *)(intptr_t)2, &c->cfg_tog_ten_lbl);

    sync_settings_ui(c);
}

/* ---------------- Main Bar & Banner Callbacks ---------------- */

static void on_topbar_scene_click(lv_event_t *e) {
    open_scene_switcher((ai_client_t *)lv_event_get_user_data(e));
}

static void on_topbar_sess_click(lv_event_t *e) {
    open_session_modal((ai_client_t *)lv_event_get_user_data(e));
}

static void on_topbar_new_click(lv_event_t *e) {
    start_new_session((ai_client_t *)lv_event_get_user_data(e), false);
}

static void on_topbar_cfg_click(lv_event_t *e) {
    open_settings_modal((ai_client_t *)lv_event_get_user_data(e));
}

static void on_scan_btn_click(lv_event_t *e) {
    open_scan_quick_menu((ai_client_t *)lv_event_get_user_data(e));
}

static void on_voice_btn_click(lv_event_t *e) {
    ai_client_t *c = (ai_client_t *)lv_event_get_user_data(e);
    if (!c) return;
    if (c->voice_recording) {
        stop_voice_record(c);
    } else {
        start_voice_record(c);
    }
}

static void on_input_box_click(lv_event_t *e) {
    ai_client_t *c = (ai_client_t *)lv_event_get_user_data(e);
    if (!c) return;
    close_transient_menus(c);
    pthread_mutex_lock(&c->mu);
    c->cloud_ocr_gen++;
    pthread_mutex_unlock(&c->mu);
    open_ime_for(c, IME_TARGET_DRAFT, "输入提问或编辑 OCR 文本",
                 c->draft_text, "支持中文拼音 / 英文 / 数学式",
                 sizeof(c->draft_text) - 1u, false);
}

static void on_send_btn_click(lv_event_t *e) {
    ai_client_t *c = (ai_client_t *)lv_event_get_user_data(e);
    send_user_message(c, NULL);
}

static void on_attach_preview_click(lv_event_t *e) {
    ai_client_t *c = (ai_client_t *)lv_event_get_user_data(e);
    if (c && c->pending_image_path[0]) {
        open_image_preview_modal(c, c->pending_image_path);
    }
}

static void on_attach_cloud_ocr_click(lv_event_t *e) {
    ai_client_t *c = (ai_client_t *)lv_event_get_user_data(e);
    if (c && c->pending_image_path[0]) {
        launch_cloud_ocr(c, c->pending_image_path, false);
    }
}

static void on_attach_vision_toggle(lv_event_t *e) {
    ai_client_t *c = (ai_client_t *)lv_event_get_user_data(e);
    if (!c) return;
    c->attach_send_image = !c->attach_send_image;
    sync_attach_bar_ui(c);
}

static void on_attach_clear_click(lv_event_t *e) {
    ai_client_t *c = (ai_client_t *)lv_event_get_user_data(e);
    if (!c) return;
    c->pending_image_path[0] = '\0';
    c->pending_img_w = 0;
    c->pending_img_h = 0;
    c->pending_ocr_chars = 0;
    pthread_mutex_lock(&c->mu);
    c->cloud_ocr_gen++;
    pthread_mutex_unlock(&c->mu);
    sync_attach_bar_ui(c);
}

static void on_scan_banner_finish_click(lv_event_t *e) {
    launch_scan_finalize((ai_client_t *)lv_event_get_user_data(e));
}

static void on_scan_banner_fig_click(lv_event_t *e) {
    ai_client_t *c = (ai_client_t *)lv_event_get_user_data(e);
    if (!c || !c->scan_sess) return;
    bool cur = (a7_scan_session_get_next_kind(c->scan_sess) == A7_STRIP_KIND_FIGURE);
    a7_scan_session_set_next_kind(c->scan_sess, cur ? A7_STRIP_KIND_AUTO : A7_STRIP_KIND_FIGURE);
    sync_scan_banner_ui(c, a7_app_now_ms());
}

static void on_scan_banner_cancel_click(lv_event_t *e) {
    ai_client_t *c = (ai_client_t *)lv_event_get_user_data(e);
    if (!c) return;
    if (c->scan_sess) a7_scan_session_reset(c->scan_sess);
    if (c->state == AI_ST_SCANNING || c->state == AI_ST_STITCHING) c->state = AI_ST_IDLE;
    uint64_t now = a7_app_now_ms();
    sync_scan_banner_ui(c, now);
    sync_input_bar_ui(c);
    update_state_ui(c, now);
}

/* ---------------- Physical Hardware Keys ---------------- */

static void on_app_key(a7_app_t *app, a7_key_event_t ev, void *ud) {
    (void)app;
    ai_client_t *c = (ai_client_t *)ud;
    if (!c) return;

    if (ev == A7_KEY_SCAN_DOWN) {
        start_pen_scan(c);
    } else if (ev == A7_KEY_SCAN_UP) {
        stop_pen_scan(c);
    } else if (ev == A7_KEY_VOICE_DOWN) {
        c->voice_key_down = true;
        c->voice_key_down_ms = a7_app_now_ms();
        c->voice_key_ptt_started = false;
    } else if (ev == A7_KEY_VOICE_UP) {
        bool was_ptt = c->voice_key_ptt_started;
        c->voice_key_down = false;
        c->voice_key_ptt_started = false;
        if (was_ptt) {
            stop_voice_record(c);
        } else {
            /* Short voice key press closes active modal or exits app */
            if (c->active_ime) {
                a7_ime_close(c->active_ime);
                c->active_ime = NULL;
            } else if (c->img_modal && !lv_obj_has_flag(c->img_modal, LV_OBJ_FLAG_HIDDEN)) {
                lv_obj_add_flag(c->img_modal, LV_OBJ_FLAG_HIDDEN);
            } else if (c->model_modal) {
                close_model_modal(c);
            } else if (c->cfg_modal) {
                close_settings_modal(c);
            } else if (c->sess_modal) {
                close_session_modal(c);
            } else if (c->scan_pick_modal) {
                lv_obj_delete(c->scan_pick_modal);
                c->scan_pick_modal = NULL;
            } else if (c->scene_overlay || c->scan_menu_overlay) {
                close_transient_menus(c);
            } else {
                a7_app_quit(c->app);
            }
        }
    }
}

/* ---------------- Main Tick Loop (85ms Stream Throttle + Async Dispatch) ---------------- */

static void handle_stream_tick(ai_client_t *c, uint64_t now_ms) {
    pthread_mutex_lock(&c->mu);
    bool dirty = c->stream_dirty;
    bool done  = c->stream_done;
    bool do_refresh = dirty && (done || now_ms >= c->last_stream_render_ms + AI_STREAM_THROTTLE_MS);

    bool content_dirty = false;
    bool reason_dirty  = false;
    bool tool_dirty    = false;
    char *content_snap = NULL;
    char *reason_snap  = NULL;
    size_t content_len = 0;
    size_t reason_len  = 0;

    bool ok = false;
    bool cancelled = false;
    uint32_t elapsed_ms = 0;
    int tokens = 0;
    int prompt_tokens = 0;
    int cache_hit = 0;
    int cache_miss = 0;
    char model_used[96];
    char finish_reason[32];
    char gen_title[128];
    char err_msg[256];
    char tool_ev[64];
    a7_ai_source_t *sources_snap = NULL;
    size_t source_count = 0;
    model_used[0] = '\0';
    finish_reason[0] = '\0';
    gen_title[0] = '\0';
    err_msg[0] = '\0';
    tool_ev[0] = '\0';
    uint64_t t_start = c->think_start_ms;
    uint64_t t_end   = c->think_end_ms;
    uint64_t r_start = c->req_start_ms;

    if (do_refresh) {
        c->stream_dirty = false;
        content_dirty = c->stream_content_dirty;
        reason_dirty  = c->stream_reason_dirty;
        tool_dirty    = c->stream_tool_dirty;
        c->stream_content_dirty = false;
        c->stream_reason_dirty  = false;
        c->stream_tool_dirty    = false;
        copy_str(tool_ev, sizeof(tool_ev), c->stream_tool_event);

        content_len = c->stream_content_len;
        reason_len  = c->stream_reasoning_len;
        if (content_len > 0 && (content_dirty || done)) {
            content_snap = (char *)malloc(content_len + 1u);
            if (content_snap) {
                memcpy(content_snap, c->stream_content, content_len + 1u);
            }
        }
        if (reason_len > 0 && (reason_dirty || done || content_dirty)) {
            reason_snap = (char *)malloc(reason_len + 1u);
            if (reason_snap) {
                memcpy(reason_snap, c->stream_reasoning, reason_len + 1u);
            }
        }
        if (done) {
            c->stream_done = false;
            c->stream_tool_event[0] = '\0';
            ok = c->stream_ok;
            cancelled = c->stream_cancelled;
            elapsed_ms = c->stream_elapsed_ms;
            tokens = c->stream_tokens;
            prompt_tokens = c->stream_prompt_tokens;
            cache_hit = c->stream_cache_hit;
            cache_miss = c->stream_cache_miss;
            copy_str(model_used, sizeof(model_used), c->stream_model_used);
            copy_str(finish_reason, sizeof(finish_reason), c->stream_finish_reason);
            copy_str(gen_title, sizeof(gen_title), c->stream_title);
            copy_str(err_msg, sizeof(err_msg), c->stream_err);
            source_count = c->stream_source_count;
            if (source_count > A7_AI_MAX_SOURCES) source_count = A7_AI_MAX_SOURCES;
            if (source_count > 0) {
                sources_snap = (a7_ai_source_t *)calloc(source_count, sizeof(a7_ai_source_t));
                if (sources_snap) {
                    memcpy(sources_snap, c->stream_sources,
                           source_count * sizeof(a7_ai_source_t));
                } else {
                    source_count = 0;
                }
            }
        }
    }
    pthread_mutex_unlock(&c->mu);

    if (!do_refresh) return;
    c->last_stream_render_ms = now_ms;

    /* State transition THINKING -> STREAMING on first content token */
    if (!done && content_len > 0 && c->state == AI_ST_THINKING) {
        c->state = AI_ST_STREAMING;
    }
    if (!done && tool_dirty) {
        update_state_ui(c, now_ms);
    }

    uint32_t think_ms = 0;
    if (reason_len > 0) {
        uint64_t end_t = t_end ? t_end : now_ms;
        uint64_t beg_t = t_start ? t_start : r_start;
        if (end_t >= beg_t) think_ms = (uint32_t)(end_t - beg_t);
    }

    /* Update ONLY the last active assistant bubble */
    if (c->live_think_fold) {
        if (!done && content_len == 0 && tool_ev[0] != '\0' && strstr(tool_ev, "完成") == NULL) {
            char thdr[96];
            snprintf(thdr, sizeof(thdr), "▶ %s", tool_ev);
            lv_label_set_text(c->live_think_fold->hdr_lbl, thdr);
            lv_obj_remove_flag(c->live_think_fold->hdr_btn, LV_OBJ_FLAG_HIDDEN);
        } else if (reason_len > 0) {
            c->live_think_fold->think_ms = think_ms;
            bool still_thinking = (!done && content_len == 0);
            char excerpt[80];
            excerpt[0] = '\0';
            if (still_thinking && reason_snap) {
                utf8_tail_excerpt(reason_snap, reason_len, 22u, excerpt, sizeof(excerpt));
            }
            update_think_fold_header(c->live_think_fold, still_thinking, think_ms, excerpt);
            if (reason_snap && (c->live_think_fold->expanded || done)) {
                lv_label_set_text(c->live_think_fold->body_lbl, reason_snap);
            }
            lv_obj_remove_flag(c->live_think_fold->hdr_btn, LV_OBJ_FLAG_HIDDEN);
        } else if (done) {
            /* No reasoning returned by model: hide reasoning fold bar cleanly */
            lv_obj_add_flag(c->live_think_fold->hdr_btn, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(c->live_think_fold->body_box, LV_OBJ_FLAG_HIDDEN);
        } else {
            uint32_t el = (now_ms >= r_start) ? (uint32_t)(now_ms - r_start) : 0u;
            update_think_fold_header(c->live_think_fold, true, el,
                                     tool_ev[0] ? tool_ev : NULL);
        }
    }

    if (c->live_body_cont && content_snap && (content_dirty || done)) {
        a7_ai_md_render_into(c->live_body_cont, content_snap, false);
    }

    if (done) {
        c->last_elapsed_ms = elapsed_ms ? elapsed_ms
                                        : ((now_ms >= r_start) ? (uint32_t)(now_ms - r_start) : 0u);
        bool is_filtered = (!cancelled) &&
                           (strcmp(finish_reason, "content_filter") == 0 ||
                            strcmp(finish_reason, "refusal") == 0);
        if (cancelled) {
            c->state = AI_ST_CANCELLED;
        } else if (ok || is_filtered) {
            c->state = AI_ST_DONE;
        } else {
            c->state = AI_ST_ERROR;
        }

        if (is_filtered) {
            static const char *k_filter_tip = "该内容触发模型安全审核，请调整提问后重试。";
            if (content_len > 0 && content_snap) {
                size_t new_len = content_len + 2u + strlen(k_filter_tip);
                char *merged = (char *)malloc(new_len + 1u);
                if (merged) {
                    snprintf(merged, new_len + 1u, "%s\n\n%s", content_snap, k_filter_tip);
                    free(content_snap);
                    content_snap = merged;
                    content_len = strlen(content_snap);
                }
            } else {
                free(content_snap);
                content_snap = strdup(k_filter_tip);
                content_len = content_snap ? strlen(content_snap) : 0u;
            }
            if (c->live_body_cont && content_snap) {
                a7_ai_md_render_into(c->live_body_cont, content_snap, false);
            }
        } else if (!ok && !cancelled && content_len == 0 && c->live_body_cont) {
            char errmd[384];
            snprintf(errmd, sizeof(errmd),
                     "**请求失败**：%s\n\n请检查 Wi-Fi 连接或在右上角「设置」中确认 Base URL、API Key 与模型名称。",
                     err_msg[0] ? err_msg : "网络或接口错误");
            a7_ai_md_render_into(c->live_body_cont, errmd, false);
        } else if (cancelled && content_len == 0 && c->live_body_cont) {
            a7_ai_md_render_into(c->live_body_cont, "*已中止本次生成*", false);
        }

        if (c->live_meta_lbl) {
            char meta[192];
            if (cancelled) {
                snprintf(meta, sizeof(meta), "已中断 · %u.%us",
                         (unsigned)(c->last_elapsed_ms / 1000u),
                         (unsigned)((c->last_elapsed_ms % 1000u) / 100u));
            } else if (is_filtered) {
                snprintf(meta, sizeof(meta), "安全审核 · %u.%us",
                         (unsigned)(c->last_elapsed_ms / 1000u),
                         (unsigned)((c->last_elapsed_ms % 1000u) / 100u));
            } else if (ok) {
                int c_hit = cache_hit;
                int c_tot = prompt_tokens > 0
                                ? prompt_tokens
                                : (c_hit + cache_miss);
                int c_pct = (c_hit > 0 && c_tot > 0) ? ((c_hit * 100) / c_tot) : 0;
                if (c_pct > 100) c_pct = 100;
                if (tokens > 0 && c_hit > 0) {
                    snprintf(meta, sizeof(meta), "%s · %u.%us · %d tok · 缓存%d%%",
                             model_used[0] ? model_used : c->ai_cfg.model,
                             (unsigned)(c->last_elapsed_ms / 1000u),
                             (unsigned)((c->last_elapsed_ms % 1000u) / 100u),
                             tokens, c_pct);
                } else if (tokens > 0) {
                    snprintf(meta, sizeof(meta), "%s · %u.%us · %d tok",
                             model_used[0] ? model_used : c->ai_cfg.model,
                             (unsigned)(c->last_elapsed_ms / 1000u),
                             (unsigned)((c->last_elapsed_ms % 1000u) / 100u),
                             tokens);
                } else {
                    snprintf(meta, sizeof(meta), "%s · %u.%us",
                             model_used[0] ? model_used : c->ai_cfg.model,
                             (unsigned)(c->last_elapsed_ms / 1000u),
                             (unsigned)((c->last_elapsed_ms % 1000u) / 100u));
                }
            } else {
                snprintf(meta, sizeof(meta), "错误 · %.48s", err_msg[0] ? err_msg : "请求失败");
            }
            lv_label_set_text(c->live_meta_lbl, meta);
            lv_obj_remove_flag(c->live_meta_lbl, LV_OBJ_FLAG_HIDDEN);
        }

        if (c->live_think_fold) {
            c->live_think_fold->is_live = false;
        }

        /* Update session title if DeepSeek returned a generated conversation title */
        bool title_updated = false;
        if (gen_title[0] != '\0') {
            size_t tlen = strlen(gen_title);
            if (tlen >= sizeof(c->sess.title)) {
                tlen = sizeof(c->sess.title) - 1u;
                while (tlen > 0 && ((unsigned char)gen_title[tlen] & 0xC0u) == 0x80u) tlen--;
            }
            if (tlen > 0) {
                memcpy(c->sess.title, gen_title, tlen);
                c->sess.title[tlen] = '\0';
                title_updated = true;
            }
        }

        /* Persist completed/partial assistant reply & sources to disk */
        size_t saved_idx = SIZE_MAX;
        if (content_len > 0 || reason_len > 0) {
            if (a7_ai_session_append_msg(&c->sess, A7_AI_ROLE_ASSISTANT,
                                         content_snap ? content_snap : "",
                                         reason_snap,
                                         NULL, think_ms, tokens) &&
                c->sess.msg_count > 0) {
                saved_idx = c->sess.msg_count - 1u;
                int eff_pt = prompt_tokens > 0 ? prompt_tokens : (cache_hit + cache_miss);
                if (eff_pt > 0 || cache_hit > 0) {
                    (void)a7_ai_session_set_msg_cache_stats(&c->sess, saved_idx, eff_pt, cache_hit);
                }
                if (sources_snap && source_count > 0) {
                    (void)a7_ai_session_set_msg_sources(&c->sess, saved_idx,
                                                        sources_snap, source_count);
                }
            }
            (void)a7_ai_store_save(NULL, &c->sess);
        } else if (title_updated) {
            (void)a7_ai_store_save(NULL, &c->sess);
        }

        /* Attach collapsible reference sources card + [朗读]/[重答] action bar to completed bubble */
        if (c->live_card) {
            if (sources_snap && source_count > 0) {
                add_assistant_sources_card(c->live_card, sources_snap, source_count);
            }
            if (c->live_meta_lbl) {
                lv_obj_move_foreground(c->live_meta_lbl);
            }
            add_assistant_action_bar(c, c->live_card, saved_idx, true);
        }

        c->live_card = NULL;
        c->live_think_fold = NULL;
        c->live_body_cont = NULL;
        c->live_meta_lbl = NULL;

        sync_input_bar_ui(c);
        update_state_ui(c, now_ms);
    }

    if (c->auto_scroll) {
        scroll_chat_to_bottom(c);
    }

    free(sources_snap);
    free(content_snap);
    free(reason_snap);
}

static void on_app_tick(a7_app_t *app, uint64_t now_ms, void *ud) {
    (void)app;
    ai_client_t *c = (ai_client_t *)ud;
    if (!c) return;

    /* 1. Hardware Voice key PTT hold (>= 300ms) */
    if (c->voice_key_down && !c->voice_key_ptt_started &&
        now_ms >= c->voice_key_down_ms + AI_PTT_HOLD_MS) {
        c->voice_key_ptt_started = true;
        start_voice_record(c);
    }
    if (c->voice_recording && c->rec) {
        (void)a7_audio_rec_step(c->rec, 0, NULL);
        if (now_ms >= c->rec_start_ms + AI_MAX_REC_MS) {
            stop_voice_record(c);
        }
    }

    /* 2. Collect async OCR / Models / ASR completions */
    pthread_mutex_lock(&c->mu);
    bool stroke_done = c->stroke_done;
    bool stroke_ok   = c->stroke_ok;
    a7_scan_stroke_t *stroke_sum = NULL;
    if (stroke_done) {
        stroke_sum = c->stroke_sum;
        c->stroke_sum = NULL;
        c->stroke_done = false;
    }

    bool final_done = c->final_done;
    a7_study_payload_t *fin_pl = NULL;
    if (final_done) {
        fin_pl = c->pending_payload;
        c->pending_payload = NULL;
        c->final_done = false;
    }

    bool single_done = c->single_done;
    a7_ocr_result_t *single_res = NULL;
    if (single_done) {
        single_res = c->single_res;
        c->single_res = NULL;
        c->single_done = false;
    }

    bool models_done = c->models_done;
    a7_ai_model_list_t *models_res = NULL;
    if (models_done) {
        models_res = c->models_res;
        c->models_res = NULL;
        c->models_done = false;
    }

    bool asr_done = c->asr_done;
    a7_asr_result_t *asr_res = NULL;
    if (asr_done) {
        asr_res = c->asr_res;
        c->asr_res = NULL;
        c->asr_done = false;
    }

    bool bal_done = c->bal_done;
    bool bal_silent = c->bal_silent;
    a7_ai_balance_t *bal_res = NULL;
    if (bal_done) {
        bal_res = c->bal_res;
        c->bal_res = NULL;
        c->bal_done = false;
    }

    bool cloud_ocr_done = c->cloud_ocr_done;
    bool cloud_ocr_silent = c->cloud_ocr_silent;
    uint32_t cloud_ocr_done_gen = c->cloud_ocr_done_gen;
    uint32_t cloud_ocr_cur_gen = c->cloud_ocr_gen;
    a7_ai_ocr_result_t *cloud_ocr_res = NULL;
    if (cloud_ocr_done) {
        cloud_ocr_res = c->cloud_ocr_res;
        c->cloud_ocr_res = NULL;
        c->cloud_ocr_done = false;
    }

    bool tts_done = c->tts_done;
    bool tts_ok = false;
    bool tts_was_cancelled = false;
    char tts_err[160];
    tts_err[0] = '\0';
    if (tts_done) {
        tts_ok = c->tts_ok;
        tts_was_cancelled = c->tts_was_cancelled;
        copy_str(tts_err, sizeof(tts_err), c->tts_err);
        c->tts_done = false;
    }

    bool ocr_busy_now = c->ocr_busy;
    pthread_mutex_unlock(&c->mu);

    if (stroke_done) {
        if (stroke_ok && stroke_sum) {
            if (!c->scan_opt.multi_line) {
                launch_scan_finalize(c);
            } else {
                const char *txt = stroke_sum->fmt_text[0] ? stroke_sum->fmt_text : stroke_sum->raw_text;
                if (txt[0] && c->active_ime) {
                    a7_ime_append_text(c->active_ime, txt);
                }
                if (c->state == AI_ST_STITCHING || c->state == AI_ST_SCANNING) {
                    c->state = AI_ST_IDLE;
                }
            }
        } else {
            if (c->state == AI_ST_STITCHING || c->state == AI_ST_SCANNING) {
                c->state = AI_ST_IDLE;
            }
            a7_app_toast(c->app, "未识别到清晰文字，可重扫", 1200);
        }
        free(stroke_sum);
        sync_scan_banner_ui(c, now_ms);
        sync_input_bar_ui(c);
        update_state_ui(c, now_ms);
        if (c->pending_pen_start && c->pen_down && !ocr_busy_now) {
            start_pen_scan(c);
        }
    }

    if (final_done && fin_pl) {
        if (c->state == AI_ST_STITCHING || c->state == AI_ST_SCANNING) {
            c->state = AI_ST_IDLE;
        }
        if (fin_pl->ok) {
            const char *txt = fin_pl->formatted_text[0] ? fin_pl->formatted_text : fin_pl->plain_text;
            if (fin_pl->image_png_path[0]) {
                copy_str(c->pending_image_path, sizeof(c->pending_image_path), fin_pl->image_png_path);
                c->pending_img_w = fin_pl->stitched_img.w;
                c->pending_img_h = fin_pl->stitched_img.h;
                if (c->pending_img_w == 0) {
                    (void)probe_png_dims(c->pending_image_path, &c->pending_img_w, &c->pending_img_h);
                }
                c->attach_send_image = c->send_image_default;
            }
            c->pending_ocr_chars = utf8_char_count(txt);
            if (txt[0]) {
                if (c->active_ime) {
                    a7_ime_append_text(c->active_ime, txt);
                } else {
                    copy_str(c->draft_text, sizeof(c->draft_text), txt);
                }
            }
            sync_attach_bar_ui(c);
            sync_input_bar_ui(c);
            if (c->ai_cfg.cloud_ocr &&
                a7_ai_is_deepseek_url(c->ai_cfg.base_url) &&
                a7_ai_config_is_ready(&c->ai_cfg) &&
                c->pending_image_path[0] != '\0' &&
                !c->active_ime) {
                launch_cloud_ocr(c, c->pending_image_path, true);
                a7_app_toast(c->app, "拼接完成，云端OCR同步精校中...", 1500);
            } else {
                a7_app_toast(c->app, "扫描拼接完成，点「发送」立即提问", 1500);
            }
        } else {
            a7_app_toast(c->app, fin_pl->error[0] ? fin_pl->error : "扫描拼接失败", 1500);
        }
        a7_study_payload_free(fin_pl);
        free(fin_pl);
        sync_scan_banner_ui(c, now_ms);
        sync_input_bar_ui(c);
        update_state_ui(c, now_ms);
        if (c->pending_pen_start && c->pen_down && !ocr_busy_now) {
            start_pen_scan(c);
        }
    }

    if (single_done) {
        if (c->state == AI_ST_STITCHING) c->state = AI_ST_IDLE;
        if (single_res && single_res->ok && single_res->text[0]) {
            if (c->active_ime) {
                a7_ime_append_text(c->active_ime, single_res->text);
            } else {
                copy_str(c->draft_text, sizeof(c->draft_text), single_res->text);
            }
            a7_app_toast(c->app, "单帧识别已填入输入框", 1200);
        } else {
            a7_app_toast(c->app, "单帧未识别出文字", 1200);
        }
        free(single_res);
        sync_input_bar_ui(c);
        update_state_ui(c, now_ms);
    }

    /* Multi-line 10s continuation countdown */
    if (!c->scan_recording && !ocr_busy_now && c->scan_sess &&
        a7_scan_session_is_pending(c->scan_sess)) {
        if (a7_scan_session_should_finalize(c->scan_sess, now_ms)) {
            launch_scan_finalize(c);
        } else if (now_ms >= c->last_status_tick_ms + 200u) {
            sync_scan_banner_ui(c, now_ms);
        }
    }

    /* 3. Handle AI SSE stream with 85ms throttle */
    handle_stream_tick(c, now_ms);

    /* 4. Handle async /v1/models result */
    if (models_done) {
        if (c->cfg_fetch_lbl) lv_label_set_text(c->cfg_fetch_lbl, "获取模型");
        if (models_res && models_res->ok) {
            open_model_picker_modal(c, models_res);
        } else {
            char msg[160];
            snprintf(msg, sizeof(msg), "获取模型失败(%d): %.64s",
                     models_res ? models_res->http_status : 0,
                     (models_res && models_res->error[0]) ? models_res->error : "网络/鉴权错误");
            a7_app_toast(c->app, msg, 2200);
        }
        free(models_res);
    }

    /* 5. Handle voice ASR result */
    if (asr_done) {
        sync_input_bar_ui(c);
        update_state_ui(c, now_ms);
        if (asr_res && asr_res->ok && asr_res->text[0]) {
            if (c->active_ime) {
                a7_ime_append_text(c->active_ime, asr_res->text);
            } else if (c->draft_text[0] == '\0' &&
                       c->state != AI_ST_THINKING && c->state != AI_ST_STREAMING &&
                       !c->cfg_modal && !c->sess_modal) {
                a7_app_toast(c->app, asr_res->text, 1400);
                send_user_message(c, asr_res->text);
            } else {
                size_t cur_len = strlen(c->draft_text);
                if (cur_len > 0 && cur_len + 1u < sizeof(c->draft_text)) {
                    c->draft_text[cur_len++] = ' ';
                    c->draft_text[cur_len] = '\0';
                }
                append_str_cap(c->draft_text, sizeof(c->draft_text), &cur_len, asr_res->text);
                sync_input_bar_ui(c);
                a7_app_toast(c->app, "语音文字已填入输入框", 1200);
            }
        } else {
            a7_app_toast(c->app,
                         (asr_res && asr_res->error[0]) ? asr_res->error : "语音识别失败",
                         1600);
        }
        free(asr_res);
    }

    /* 5b. Handle DeepSeek Balance query result */
    if (bal_done) {
        if (bal_res && bal_res->ok) {
            c->bal_info = *bal_res;
            c->bal_has_data = true;
            c->bal_last_fetch_ms = now_ms;
            sync_deepseek_topbar_ui(c);
            sync_settings_ui(c);
            if (!bal_silent) {
                const char *sym = (strcmp(bal_res->currency, "USD") == 0) ? "$" : "¥";
                char msg[96];
                snprintf(msg, sizeof(msg), "余额已刷新：%s%s", sym, bal_res->total_balance);
                a7_app_toast(c->app, msg, 1400);
            }
        } else {
            sync_settings_ui(c);
            if (!bal_silent) {
                char msg[160];
                snprintf(msg, sizeof(msg), "查询余额失败: %.80s",
                         (bal_res && bal_res->error[0]) ? bal_res->error : "网络或鉴权错误");
                a7_app_toast(c->app, msg, 1800);
            }
        }
        free(bal_res);
    }

    /* 5c. Handle DeepSeek Cloud OCR result */
    if (cloud_ocr_done) {
        sync_attach_bar_ui(c);
        update_state_ui(c, now_ms);
        if (cloud_ocr_res && cloud_ocr_res->ok && cloud_ocr_res->text && cloud_ocr_res->text[0]) {
            if (cloud_ocr_done_gen == cloud_ocr_cur_gen && !c->active_ime &&
                c->pending_image_path[0] != '\0') {
                copy_str(c->draft_text, sizeof(c->draft_text), cloud_ocr_res->text);
                c->pending_ocr_chars = utf8_char_count(c->draft_text);
                sync_attach_bar_ui(c);
                sync_input_bar_ui(c);
                a7_app_toast(c->app,
                             cloud_ocr_silent ? "DeepSeek 云OCR精校完成" : "DeepSeek 云OCR识别完成",
                             1400);
            }
        } else if (!cloud_ocr_silent) {
            char msg[160];
            snprintf(msg, sizeof(msg), "云OCR失败: %.80s",
                     (cloud_ocr_res && cloud_ocr_res->error[0]) ? cloud_ocr_res->error : "识别失败");
            a7_app_toast(c->app, msg, 1800);
        }
        if (cloud_ocr_res) {
            a7_ai_ocr_result_free(cloud_ocr_res);
            free(cloud_ocr_res);
        }
    }

    /* 5c2. Handle async TTS speech playback completion */
    if (tts_done) {
        if (c->tts_active_ctx) {
            set_tts_btn_visual(c->tts_active_ctx, false);
            c->tts_active_ctx = NULL;
        }
        if (!tts_ok && !tts_was_cancelled) {
            char msg[192];
            snprintf(msg, sizeof(msg), "朗读失败: %.120s",
                     tts_err[0] ? tts_err : "语音合成或播放失败");
            a7_app_toast(c->app, msg, 1800);
        }
    }

    /* 5d. Refresh DeepSeek Beijing peak/off-peak badge every 30s */
    if (now_ms >= c->last_pricing_tick_ms + 30000u) {
        c->last_pricing_tick_ms = now_ms;
        sync_deepseek_topbar_ui(c);
        if (c->cfg_modal) sync_settings_ui(c);
    }

    /* 6. Periodic live elapsed timer refresh in topbar (5Hz) */
    if (now_ms >= c->last_status_tick_ms + 200u) {
        c->last_status_tick_ms = now_ms;
        if (c->state == AI_ST_THINKING || c->state == AI_ST_STREAMING ||
            c->voice_recording || c->scan_recording ||
            (c->scan_sess && a7_scan_session_is_pending(c->scan_sess))) {
            update_state_ui(c, now_ms);
            if (c->scan_recording) {
                sync_scan_banner_ui(c, now_ms);
            }
            if (c->state == AI_ST_THINKING && c->live_think_fold) {
                uint64_t base = c->think_start_ms ? c->think_start_ms : c->req_start_ms;
                uint32_t el = (now_ms >= base) ? (uint32_t)(now_ms - base) : 0u;
                pthread_mutex_lock(&c->mu);
                size_t rlen = c->stream_reasoning_len;
                char ex[80];
                char tev[64];
                ex[0] = '\0';
                copy_str(tev, sizeof(tev), c->stream_tool_event);
                if (rlen > 0) {
                    utf8_tail_excerpt(c->stream_reasoning, rlen, 22u, ex, sizeof(ex));
                }
                pthread_mutex_unlock(&c->mu);
                if (tev[0] != '\0' && strstr(tev, "完成") == NULL) {
                    char thdr[96];
                    snprintf(thdr, sizeof(thdr), "▶ %s", tev);
                    lv_label_set_text(c->live_think_fold->hdr_lbl, thdr);
                } else {
                    update_think_fold_header(c->live_think_fold, true, el, ex);
                }
            }
        }
    }
}

/* ---------------- UI Construction (640x172) ---------------- */

static void build_ui(ai_client_t *c) {
    /* 1. Compact Topbar Center (h=24, x=140..576) */
    a7_app_set_status(c->app, "控制", UI_COL_MUTED);

    lv_obj_t *tb = a7_app_topbar_center(c->app);
    lv_obj_set_size(tb, 444, 24);
    lv_obj_align(tb, LV_ALIGN_LEFT_MID, 136, 0);
    lv_obj_set_flex_flow(tb, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(tb, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(tb, 4, 0);

    lv_obj_t *tb_left = lv_obj_create(tb);
    ui_style_clear_container(tb_left);
    lv_obj_set_size(tb_left, 306, 24);
    lv_obj_set_style_clip_corner(tb_left, true, 0);
    lv_obj_set_flex_flow(tb_left, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(tb_left, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(tb_left, 4, 0);

    /* Scene capsule button */
    c->btn_scene = make_btn(tb_left, 48, 22, "搜题", COL_ACCENT_INDIGO, UI_COL_TEXT, 11,
                            on_topbar_scene_click, c, &c->lbl_scene);

    /* State + elapsed indicator capsule */
    c->pill_state = lv_obj_create(tb_left);
    ui_style_clear_container(c->pill_state);
    lv_obj_set_size(c->pill_state, LV_SIZE_CONTENT, 20);
    lv_obj_set_style_bg_color(c->pill_state, UI_COLOR(UI_COL_TINT_GREEN), 0);
    lv_obj_set_style_bg_opa(c->pill_state, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(c->pill_state, 10, 0);
    lv_obj_set_style_pad_hor(c->pill_state, 7, 0);
    lv_obj_set_style_pad_column(c->pill_state, 4, 0);
    lv_obj_set_flex_flow(c->pill_state, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(c->pill_state, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    c->dot_state = lv_obj_create(c->pill_state);
    ui_style_clear_container(c->dot_state);
    lv_obj_set_size(c->dot_state, 6, 6);
    lv_obj_set_style_radius(c->dot_state, 3, 0);
    lv_obj_set_style_bg_color(c->dot_state, UI_COLOR(UI_COL_GREEN), 0);
    lv_obj_set_style_bg_opa(c->dot_state, LV_OPA_COVER, 0);

    c->lbl_state = lv_label_create(c->pill_state);
    lv_obj_set_style_text_font(c->lbl_state, UI_FONT_14, 0);
    lv_obj_set_style_text_color(c->lbl_state, UI_COLOR(UI_COL_TEXT), 0);
    lv_label_set_text(c->lbl_state, "就绪");

    /* DeepSeek real-time Peak/Off-Peak & Balance capsule (clickable -> settings) */
    c->pill_ds_info = lv_button_create(tb_left);
    lv_obj_set_size(c->pill_ds_info, LV_SIZE_CONTENT, 20);
    ui_style_button(c->pill_ds_info, UI_COL_TINT_GREEN, UI_COL_TEXT, 10);
    lv_obj_set_style_pad_hor(c->pill_ds_info, 6, 0);
    lv_obj_add_event_cb(c->pill_ds_info, on_topbar_cfg_click, LV_EVENT_CLICKED, c);
    c->lbl_ds_info = lv_label_create(c->pill_ds_info);
    lv_obj_set_style_text_font(c->lbl_ds_info, UI_FONT_14, 0);
    lv_obj_set_style_text_color(c->lbl_ds_info, UI_COLOR(UI_COL_TEXT), 0);
    lv_label_set_text(c->lbl_ds_info, "谷时5折");
    lv_obj_center(c->lbl_ds_info);

    /* Right 3 compact utility buttons: 会话 / 新聊 / 设置 (explicit 134px so never clipped!) */
    lv_obj_t *tb_right = lv_obj_create(tb);
    ui_style_clear_container(tb_right);
    lv_obj_set_size(tb_right, 134, 24);
    lv_obj_set_flex_flow(tb_right, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(tb_right, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(tb_right, 4, 0);

    make_btn(tb_right, 42, 22, "会话", UI_COL_SURFACE_HI, UI_COL_TEXT, 10, on_topbar_sess_click, c, NULL);
    make_btn(tb_right, 42, 22, "新聊", UI_COL_SURFACE_HI, UI_COL_TEXT, 10, on_topbar_new_click,  c, NULL);
    make_btn(tb_right, 42, 22, "设置", UI_COL_SURFACE_HI, UI_COL_TEXT, 10, on_topbar_cfg_click,  c, NULL);

    /* 2. Main Content Container (640 x 144) */
    lv_obj_t *root = a7_app_content(c->app);
    lv_obj_set_style_bg_color(root, UI_COLOR(COL_CHAT_BG), 0);
    lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
    lv_obj_set_flex_flow(root, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(root, 0, 0);
    lv_obj_set_style_pad_row(root, 0, 0);

    /* 2a. Chat list (~116px remaining height) */
    c->chat_list = lv_obj_create(root);
    ui_style_clear_container(c->chat_list);
    lv_obj_set_width(c->chat_list, UI_W);
    lv_obj_set_flex_grow(c->chat_list, 1);
    lv_obj_add_flag(c->chat_list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(c->chat_list, LV_OBJ_FLAG_SCROLL_MOMENTUM);
    lv_obj_set_scroll_dir(c->chat_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(c->chat_list, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_flex_flow(c->chat_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_hor(c->chat_list, 8, 0);
    lv_obj_set_style_pad_ver(c->chat_list, 4, 0);
    lv_obj_set_style_pad_row(c->chat_list, 6, 0);
    lv_obj_add_event_cb(c->chat_list, on_chat_scroll_event, LV_EVENT_SCROLL, c);

    /* 2b. Optional multi-line scan countdown banner (h=24, hidden by default) */
    c->scan_banner = lv_obj_create(root);
    ui_style_clear_container(c->scan_banner);
    lv_obj_set_size(c->scan_banner, UI_W, 24);
    lv_obj_set_style_bg_color(c->scan_banner, UI_COLOR(0x1E293Bu), 0);
    lv_obj_set_style_bg_opa(c->scan_banner, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(c->scan_banner, 8, 0);
    lv_obj_set_style_pad_column(c->scan_banner, 5, 0);
    lv_obj_set_flex_flow(c->scan_banner, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(c->scan_banner, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(c->scan_banner, LV_OBJ_FLAG_HIDDEN);

    c->scan_banner_lbl = lv_label_create(c->scan_banner);
    lv_obj_set_flex_grow(c->scan_banner_lbl, 1);
    lv_label_set_long_mode(c->scan_banner_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(c->scan_banner_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(c->scan_banner_lbl, UI_COLOR(UI_COL_TEXT), 0);

    c->scan_banner_fig_btn = make_btn(c->scan_banner, 68, 20, "配图", 0x475569u, UI_COL_TEXT, 6,
                                      on_scan_banner_fig_click, c, &c->scan_banner_fig_lbl);
    make_btn(c->scan_banner, 72, 20, "立即完成", UI_COL_GREEN, UI_COL_TEXT, 6,
             on_scan_banner_finish_click, c, NULL);
    make_btn(c->scan_banner, 44, 20, "取消", UI_COL_RED, UI_COL_TEXT, 6,
             on_scan_banner_cancel_click, c, NULL);

    /* 2c. Optional pending scan attachment bar (h=24, hidden by default) */
    c->attach_bar = lv_obj_create(root);
    ui_style_clear_container(c->attach_bar);
    lv_obj_set_size(c->attach_bar, UI_W, 24);
    lv_obj_set_style_bg_color(c->attach_bar, UI_COLOR(COL_ATTACH_BG), 0);
    lv_obj_set_style_bg_opa(c->attach_bar, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(c->attach_bar, UI_COLOR(COL_ATTACH_BD), 0);
    lv_obj_set_style_border_width(c->attach_bar, 1, 0);
    lv_obj_set_style_border_side(c->attach_bar, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_pad_hor(c->attach_bar, 8, 0);
    lv_obj_set_style_pad_column(c->attach_bar, 5, 0);
    lv_obj_set_flex_flow(c->attach_bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(c->attach_bar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(c->attach_bar, LV_OBJ_FLAG_HIDDEN);

    c->attach_info_lbl = lv_label_create(c->attach_bar);
    lv_obj_set_flex_grow(c->attach_info_lbl, 1);
    lv_label_set_long_mode(c->attach_info_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(c->attach_info_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(c->attach_info_lbl, UI_COLOR(0x312E81u), 0);

    make_btn(c->attach_bar, 48, 20, "看图", UI_COL_BLUE, UI_COL_TEXT, 6,
             on_attach_preview_click, c, NULL);
    c->attach_ocr_btn = make_btn(c->attach_bar, 56, 20, "云OCR", UI_COL_GREEN, UI_COL_TEXT, 6,
                                 on_attach_cloud_ocr_click, c, &c->attach_ocr_lbl);
    c->attach_vision_btn = make_btn(c->attach_bar, 64, 20, "原图:开", COL_ACCENT_INDIGO, UI_COL_TEXT, 6,
                                    on_attach_vision_toggle, c, &c->attach_vision_lbl);
    make_btn(c->attach_bar, 24, 20, "×", 0x94A3B8u, UI_COL_TEXT, 6,
             on_attach_clear_click, c, NULL);

    /* 2d. Compact bottom input bar (h=28) */
    lv_obj_t *ibar = lv_obj_create(root);
    ui_style_clear_container(ibar);
    lv_obj_set_size(ibar, UI_W, 28);
    lv_obj_set_style_bg_color(ibar, UI_COLOR(COL_INPUT_BG), 0);
    lv_obj_set_style_bg_opa(ibar, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(ibar, UI_COLOR(COL_AI_CARD_BORDER), 0);
    lv_obj_set_style_border_width(ibar, 1, 0);
    lv_obj_set_style_border_side(ibar, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_pad_hor(ibar, 6, 0);
    lv_obj_set_style_pad_ver(ibar, 2, 0);
    lv_obj_set_style_pad_column(ibar, 5, 0);
    lv_obj_set_flex_flow(ibar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(ibar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    c->btn_scan = make_btn(ibar, 56, 22, "扫图", UI_COL_BLUE, UI_COL_TEXT, 8,
                           on_scan_btn_click, c, &c->lbl_scan);
    c->btn_voice = make_btn(ibar, 44, 22, "语音", 0xE2E8F0u, 0x1E293Bu, 8,
                            on_voice_btn_click, c, &c->lbl_voice);

    c->input_box = lv_button_create(ibar);
    lv_obj_set_flex_grow(c->input_box, 1);
    lv_obj_set_height(c->input_box, 22);
    ui_style_button(c->input_box, COL_INPUT_BOX_BG, 0x0F172Au, 8);
    lv_obj_set_style_border_width(c->input_box, 1, 0);
    lv_obj_set_style_border_color(c->input_box, UI_COLOR(0xCBD5E1u), 0);
    lv_obj_set_style_pad_hor(c->input_box, 8, 0);
    lv_obj_add_event_cb(c->input_box, on_input_box_click, LV_EVENT_CLICKED, c);

    c->input_lbl = lv_label_create(c->input_box);
    lv_obj_set_width(c->input_lbl, LV_PCT(100));
    lv_label_set_long_mode(c->input_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(c->input_lbl, UI_FONT_14, 0);
    lv_obj_align(c->input_lbl, LV_ALIGN_LEFT_MID, 0, 0);

    c->btn_send = make_btn(ibar, 62, 22, "发送", COL_ACCENT_INDIGO, UI_COL_TEXT, 8,
                           on_send_btn_click, c, &c->lbl_send);

    /* 3. Floating "↓ 回到底部" pill button (child of root with IGNORE_LAYOUT) */
    c->btn_scroll_bottom = make_btn(root, 96, 22, "↓ 回到底部",
                                    0x1E293Bu, UI_COL_TEXT, 11,
                                    on_scroll_bottom_click, c, NULL);
    lv_obj_add_flag(c->btn_scroll_bottom, LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_align(c->btn_scroll_bottom, LV_ALIGN_BOTTOM_RIGHT, -10, -34);
    lv_obj_set_style_bg_opa(c->btn_scroll_bottom, LV_OPA_90, 0);
    lv_obj_add_flag(c->btn_scroll_bottom, LV_OBJ_FLAG_HIDDEN);

    /* 4. Fullscreen Stitched Image Preview Modal (hidden until requested) */
    c->img_modal = lv_obj_create(lv_layer_top());
    lv_obj_set_pos(c->img_modal, 0, 0);
    lv_obj_set_size(c->img_modal, UI_W, UI_H);
    lv_obj_set_style_bg_color(c->img_modal, UI_COLOR(0x000000u), 0);
    lv_obj_set_style_bg_opa(c->img_modal, LV_OPA_90, 0);
    lv_obj_set_style_border_width(c->img_modal, 0, 0);
    lv_obj_set_style_radius(c->img_modal, 0, 0);
    lv_obj_remove_flag(c->img_modal, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(c->img_modal, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(c->img_modal, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(c->img_modal, on_close_img_modal, LV_EVENT_CLICKED, c);

    c->img_modal_info = lv_label_create(c->img_modal);
    lv_obj_set_style_text_font(c->img_modal_info, UI_FONT_14, 0);
    lv_obj_set_style_text_color(c->img_modal_info, UI_COLOR(UI_COL_TEXT), 0);
    lv_obj_align(c->img_modal_info, LV_ALIGN_TOP_MID, 0, 6);

    c->img_modal_pic = lv_image_create(c->img_modal);
    lv_obj_align(c->img_modal_pic, LV_ALIGN_BOTTOM_MID, 0, -8);
    lv_obj_set_size(c->img_modal_pic, AI_MODAL_IMG_W, AI_MODAL_IMG_H);

    sync_scene_pill_ui(c);
    sync_deepseek_topbar_ui(c);
    sync_attach_bar_ui(c);
    sync_input_bar_ui(c);
    update_state_ui(c, a7_app_now_ms());
    rebuild_chat_list(c);
}

/* ---------------- Entry Point ---------------- */

int main(void) {
    g_ai = (ai_client_t *)calloc(1, sizeof(ai_client_t));
    if (!g_ai) return 1;

    pthread_mutex_init(&g_ai->mu, NULL);
    pthread_mutex_init(&g_ai->scan_mu, NULL);

    g_ai->stream_content   = (char *)calloc(1, A7_AI_MSG_MAX_BYTES);
    g_ai->stream_reasoning = (char *)calloc(1, A7_AI_MSG_MAX_BYTES);
    g_ai->auto_scroll = true;
    g_ai->send_image_default = true;
    g_ai->attach_send_image = true;
    g_ai->state = AI_ST_IDLE;

    /* Load AI, OCR & ASR configs */
    (void)a7_ai_config_ensure_template(A7OS_AI_CONF_PATH);
    (void)a7_ai_config_load(A7OS_AI_CONF_PATH, &g_ai->ai_cfg);
    (void)a7_ocr_config_ensure_template(A7OS_OCR_CONF_PATH);
    (void)a7_ocr_config_load(A7OS_OCR_CONF_PATH, &g_ai->ocr_cfg);
    (void)a7_asr_config_ensure_template(A7OS_ASR_CONF_PATH);
    (void)a7_asr_config_load(A7OS_ASR_CONF_PATH, &g_ai->asr_cfg);

    /* Configure scan session: default multi-line 10s + math + save stitched PNG */
    a7_scan_options_from_ocr_cfg(&g_ai->ocr_cfg, &g_ai->scan_opt);
    g_ai->scan_opt.multi_line = true;
    if (g_ai->scan_opt.window_ms < 2000u) g_ai->scan_opt.window_ms = A7_SCAN_DEFAULT_WINDOW_MS;
    g_ai->scan_opt.math_mode = true;
    g_ai->scan_opt.save_images = true;

    g_ai->ocr = a7_ocr_init(&g_ai->ocr_cfg);
    g_ai->scan_sess = a7_scan_session_create(g_ai->ocr, &g_ai->scan_opt);

    /* Load latest saved session or create a fresh Solve session */
    a7_ai_session_meta_t *latest = (a7_ai_session_meta_t *)calloc(1, sizeof(*latest));
    bool loaded = false;
    if (latest && a7_ai_store_list(NULL, latest, 1u) > 0) {
        loaded = a7_ai_store_load(NULL, latest->id, &g_ai->sess);
    }
    free(latest);
    if (!loaded) {
        (void)a7_ai_store_create(NULL, A7_AI_SCENE_SOLVE, NULL, &g_ai->sess);
    }

    a7_app_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.app_id = "ai-client";
    cfg.title = "AI 助手";
    cfg.voice_raw_mode = true;
    cfg.idle_timeout_sec = 180;
    cfg.on_key = on_app_key;
    cfg.on_tick = on_app_tick;
    cfg.user_data = g_ai;

    g_ai->app = a7_app_init(&cfg);
    if (!g_ai->app) {
        if (g_ai->ocr) { fflush(NULL); _exit(1); }
        return 1;
    }

    build_ui(g_ai);
    ensure_scanner_started(g_ai);
    launch_balance_fetch(g_ai, false, true);

    int rc = a7_app_run(g_ai->app);

    /* Clean shutdown */
    g_ai->cancel_req = true;
    g_ai->tts_cancel = true;
    stop_scanner(g_ai);
    a7_scanner_set_led(0);
    if (g_ai->rec) {
        (void)a7_audio_rec_stop(g_ai->rec, NULL);
        g_ai->rec = NULL;
    }

    pthread_mutex_lock(&g_ai->mu);
    bool workers_busy = g_ai->ocr_busy || g_ai->ai_busy || g_ai->asr_busy ||
                        g_ai->models_busy || g_ai->bal_busy || g_ai->cloud_ocr_busy ||
                        g_ai->tts_busy;
    pthread_mutex_unlock(&g_ai->mu);

    a7_app_deinit(g_ai->app);

    /* Avoid uClibc dlclose hang or UAF if OCR NPU or detached workers are active */
    if (g_ai->ocr || workers_busy) {
        fflush(NULL);
        _exit(rc);
    }

    a7_ai_session_free(&g_ai->sess);
    if (g_ai->scan_sess) a7_scan_session_destroy(g_ai->scan_sess);
    if (g_ai->pending_payload) {
        a7_study_payload_free(g_ai->pending_payload);
        free(g_ai->pending_payload);
    }
    if (g_ai->cloud_ocr_res) {
        a7_ai_ocr_result_free(g_ai->cloud_ocr_res);
        free(g_ai->cloud_ocr_res);
    }
    free(g_ai->bal_res);
    free(g_ai->stroke_sum);
    free(g_ai->single_res);
    free(g_ai->models_res);
    free(g_ai->asr_res);
    free(g_ai->last_y8);
    free(g_ai->modal_buf);
    free(g_ai->stream_content);
    free(g_ai->stream_reasoning);
    free(g_ai);
    g_ai = NULL;
    return rc;
}
