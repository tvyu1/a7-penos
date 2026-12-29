/*
 * A7-PenOS Native App: 错题与笔记 (a7-notes)
 *
 * MIUIX Dark 640x172 (UI_CONTENT_H=144) LVGL 9.2.2 application:
 *  - Topbar center filter pills: 全部 / 错题 / 笔记 / 生词 / 翻卡
 *  - Normal mode:
 *      * Left scrollable list (210x134): tag dot + note title + mastered badge
 *      * Right detail card (408x134): scrollable front/back text + action bar
 *        (已掌握/未掌握, 看图, 语音记, 删除 with confirmation modal)
 *  - Flashcard review mode (翻卡):
 *      * Full-width 620x134 centered study card (tap to flip front <-> back)
 *      * Bottom row: 上一张 / 已掌握 / 仍需复习 / 下一张 + progress counter (3 / 12)
 *  - Anytime physical pen-tip scan (A7_KEY_SCAN_DOWN / A7_KEY_SCAN_UP):
 *      * Captures & OCRs scanned text + stitched PNG and saves as a new "笔记" entry.
 *      * Exits safely via _exit(0) if OCR NPU engine was initialized.
 */
#include "a7os/app.h"
#include "a7os/asr.h"
#include "a7os/audio.h"
#include "a7os/clipboard.h"
#include "a7os/notes.h"
#include "a7os/ocr.h"
#include "a7os/scan_session.h"
#include "a7os/scanner.h"
#include "lvgl/src/libs/lodepng/lodepng.h"
#include "ui/ui_anim.h"
#include "ui/ui_theme.h"

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define NOTES_MAX_ITEMS      256u
#define NOTES_MODAL_IMG_W    600
#define NOTES_MODAL_IMG_H    126
#define NOTES_WAV_PATH       "/tmp/a7_notes_voice.wav"
#define NOTES_MAX_REC_MS     15000u
#define NOTES_PTT_HOLD_MS    300u
#define NOTES_MAX_SCAN_FRM   400u
#define NOTES_MAX_IMG_BYTES  (4u * 1024u * 1024u)

typedef enum {
    FILTER_ALL = 0,
    FILTER_MISTAKE = 1,
    FILTER_NOTE = 2,
    FILTER_WORD = 3,
} notes_filter_t;

typedef struct {
    a7_app_t      *app;

    /* Data model */
    notes_filter_t filter;
    bool           flash_mode;
    bool           flash_flipped;
    a7_note_t      notes[NOTES_MAX_ITEMS];
    size_t         note_count;
    int            sel_idx;

    /* Topbar pills */
    lv_obj_t      *pill_all;
    lv_obj_t      *pill_mistake;
    lv_obj_t      *pill_note;
    lv_obj_t      *pill_word;
    lv_obj_t      *pill_flash;

    /* Normal mode UI */
    lv_obj_t      *page_normal;
    lv_obj_t      *list_box;
    lv_obj_t      *detail_tag_pill;
    lv_obj_t      *detail_tag_lbl;
    lv_obj_t      *detail_title_lbl;
    lv_obj_t      *detail_badge_lbl;
    lv_obj_t      *detail_copy_btn;
    lv_obj_t      *detail_scroll;
    lv_obj_t      *detail_body_lbl;
    lv_obj_t      *btn_master;
    lv_obj_t      *lbl_master;
    lv_obj_t      *btn_img;
    lv_obj_t      *btn_voice;
    lv_obj_t      *lbl_voice;
    lv_obj_t      *btn_del;

    /* Flashcard mode UI */
    lv_obj_t      *page_flash;
    lv_obj_t      *flash_tag_pill;
    lv_obj_t      *flash_tag_lbl;
    lv_obj_t      *flash_side_lbl;
    lv_obj_t      *flash_prog_lbl;
    lv_obj_t      *flash_body_box;
    lv_obj_t      *flash_body_lbl;
    lv_obj_t      *flash_btn_prev;
    lv_obj_t      *flash_btn_ok;
    lv_obj_t      *flash_btn_again;
    lv_obj_t      *flash_btn_next;

    /* Fullscreen image modal */
    lv_obj_t      *img_modal;
    lv_obj_t      *img_modal_info;
    lv_obj_t      *img_modal_pic;
    uint16_t      *modal_buf;
    lv_image_dsc_t modal_dsc;

    /* Delete confirmation modal */
    lv_obj_t      *del_modal;
    lv_obj_t      *del_modal_title;

    /* Scanner & lazy OCR state */
    pthread_mutex_t    scan_mu;
    pthread_t          cap_thread;
    bool               cap_thread_active;
    volatile bool      cap_run;
    a7_scanner_t      *scanner;
    a7_ocr_t          *ocr;
    a7_ocr_config_t    ocr_cfg;
    a7_scan_session_t *scan_sess;
    a7_scan_options_t  scan_opt;
    bool               ocr_inited;
    bool               scan_recording;
    uint32_t           scan_frames;
    uint32_t           last_w;
    uint32_t           last_h;

    /* Voice ASR dictation state */
    a7_asr_config_t    asr_cfg;
    a7_audio_rec_t    *rec;
    bool               voice_recording;
    uint64_t           rec_start_ms;
    bool               voice_key_down;
    uint64_t           voice_key_down_ms;
    bool               voice_key_ptt_started;

    /* Worker sync */
    pthread_mutex_t    mu;
    bool               ocr_busy;
    bool               scan_done;
    a7_study_payload_t pending_payload;
    bool               asr_busy;
    bool               asr_done;
    a7_asr_result_t    asr_res;
} notes_ctx_t;

static notes_ctx_t g_notes;

/* ---------------- Helpers ---------------- */

static const char *filter_to_tag(notes_filter_t f) {
    switch (f) {
    case FILTER_MISTAKE: return "错题";
    case FILTER_NOTE:    return "笔记";
    case FILTER_WORD:    return "生词";
    case FILTER_ALL:
    default:             return "全部";
    }
}

static uint32_t tag_accent_color(const char *tag) {
    if (!tag) return UI_COL_BLUE;
    if (strcmp(tag, "错题") == 0) return UI_COL_ORANGE;
    if (strcmp(tag, "生词") == 0) return UI_COL_GREEN;
    return UI_COL_BLUE;
}

static const a7_note_t *selected_note(const notes_ctx_t *c) {
    if (c->note_count == 0 || c->sel_idx < 0 || (size_t)c->sel_idx >= c->note_count) {
        return NULL;
    }
    return &c->notes[c->sel_idx];
}

static bool is_ocr_busy(notes_ctx_t *c) {
    pthread_mutex_lock(&c->mu);
    bool b = c->ocr_busy;
    pthread_mutex_unlock(&c->mu);
    return b;
}

static bool is_asr_busy(notes_ctx_t *c) {
    pthread_mutex_lock(&c->mu);
    bool b = c->asr_busy;
    pthread_mutex_unlock(&c->mu);
    return b;
}

static void update_status_badge(notes_ctx_t *c) {
    if (is_ocr_busy(c)) {
        a7_app_set_status(c->app, "识别中", UI_COL_BLUE);
    } else if (c->scan_recording) {
        a7_app_set_status(c->app, "扫录中", UI_COL_GREEN);
    } else if (is_asr_busy(c)) {
        a7_app_set_status(c->app, "转写中", UI_COL_BLUE);
    } else if (c->voice_recording) {
        a7_app_set_status(c->app, "录音中", UI_COL_RED);
    } else if (c->flash_mode) {
        a7_app_set_status(c->app, "翻卡中", UI_COL_PURPLE);
    } else {
        char st[24];
        snprintf(st, sizeof(st), "共%u条", (unsigned)c->note_count);
        a7_app_set_status(c->app, st, UI_COL_ORANGE);
    }
}

static void sync_topbar_pills(notes_ctx_t *c) {
    lv_obj_set_style_bg_color(c->pill_all,
                              UI_COLOR((!c->flash_mode && c->filter == FILTER_ALL)
                                           ? UI_COL_BLUE : UI_COL_SURFACE), 0);
    lv_obj_set_style_bg_color(c->pill_mistake,
                              UI_COLOR((!c->flash_mode && c->filter == FILTER_MISTAKE)
                                           ? UI_COL_ORANGE : UI_COL_SURFACE), 0);
    lv_obj_set_style_bg_color(c->pill_note,
                              UI_COLOR((!c->flash_mode && c->filter == FILTER_NOTE)
                                           ? UI_COL_BLUE : UI_COL_SURFACE), 0);
    lv_obj_set_style_bg_color(c->pill_word,
                              UI_COLOR((!c->flash_mode && c->filter == FILTER_WORD)
                                           ? UI_COL_GREEN : UI_COL_SURFACE), 0);
    lv_obj_set_style_bg_color(c->pill_flash,
                              UI_COLOR(c->flash_mode ? UI_COL_PURPLE : UI_COL_SURFACE), 0);
}

static void sync_voice_btn(notes_ctx_t *c) {
    if (!c->btn_voice || !c->lbl_voice) return;
    if (c->voice_recording) {
        lv_obj_set_style_bg_color(c->btn_voice, UI_COLOR(UI_COL_RED), 0);
        lv_label_set_text(c->lbl_voice, "停止录");
    } else if (is_asr_busy(c)) {
        lv_obj_set_style_bg_color(c->btn_voice, UI_COLOR(UI_COL_INDIGO), 0);
        lv_label_set_text(c->lbl_voice, "转写中");
    } else {
        lv_obj_set_style_bg_color(c->btn_voice, UI_COLOR(UI_COL_BLUE), 0);
        lv_label_set_text(c->lbl_voice, "语音记");
    }
}

/* ---------------- Image Decoding (PNG via LodePNG + PGM fallback) ---------------- */

static bool decode_pgm_to_gray(const uint8_t *buf, size_t len,
                               uint8_t **out_gray, uint32_t *out_w, uint32_t *out_h) {
    if (len < 9u || buf[0] != 'P' || buf[1] != '5') return false;
    size_t pos = 2u;
    uint32_t vals[3] = {0, 0, 0};
    for (int k = 0; k < 3; k++) {
        while (pos < len) {
            if (buf[pos] == '#') {
                while (pos < len && buf[pos] != '\n') pos++;
            } else if (buf[pos] == ' ' || buf[pos] == '\t' ||
                       buf[pos] == '\r' || buf[pos] == '\n') {
                pos++;
            } else {
                break;
            }
        }
        if (pos >= len || buf[pos] < '0' || buf[pos] > '9') return false;
        uint32_t v = 0;
        while (pos < len && buf[pos] >= '0' && buf[pos] <= '9') {
            uint32_t d = (uint32_t)(buf[pos] - '0');
            if (v > (65535u - d) / 10u) return false;
            v = v * 10u + d;
            pos++;
        }
        vals[k] = v;
    }
    if (pos >= len) return false;
    pos++; /* single whitespace byte after maxval */
    if (vals[0] == 0 || vals[1] == 0 || vals[0] > 4800u || vals[1] > 4096u || vals[2] == 0) {
        return false;
    }
    size_t need = (size_t)vals[0] * (size_t)vals[1];
    if (pos + need > len) return false;
    uint8_t *g = (uint8_t *)malloc(need);
    if (!g) return false;
    memcpy(g, buf + pos, need);
    *out_gray = g;
    *out_w = vals[0];
    *out_h = vals[1];
    return true;
}

static bool load_image_file_to_rgb565(const char *path,
                                      uint16_t *dst, int dst_w, int dst_h,
                                      uint32_t *out_w, uint32_t *out_h) {
    if (!path || path[0] == '\0' || !dst) return false;
    FILE *fp = fopen(path, "rb");
    if (!fp) return false;
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return false;
    }
    long fsz = ftell(fp);
    if (fsz <= 0 || (size_t)fsz > NOTES_MAX_IMG_BYTES) {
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

    if (got >= 8u && memcmp(raw, k_png_sig, 8u) == 0) {
        /* Guard 90 MiB RAM: validate PNG IHDR dimensions before full RGBA decode */
        if (got >= 24u && memcmp(raw + 12u, "IHDR", 4u) == 0) {
            uint32_t ihdr_w = ((uint32_t)raw[16] << 24) | ((uint32_t)raw[17] << 16) |
                              ((uint32_t)raw[18] << 8)  | (uint32_t)raw[19];
            uint32_t ihdr_h = ((uint32_t)raw[20] << 24) | ((uint32_t)raw[21] << 16) |
                              ((uint32_t)raw[22] << 8)  | (uint32_t)raw[23];
            if (ihdr_w > 0u && ihdr_h > 0u && ihdr_w <= 4800u && ihdr_h <= 4096u &&
                (uint64_t)ihdr_w * (uint64_t)ihdr_h <= 2000000ULL) {
                lv_draw_buf_t *dbuf = NULL;
                unsigned pw = 0, ph = 0;
                unsigned err = lodepng_decode32((unsigned char **)&dbuf, &pw, &ph, raw, got);
                if (err == 0 && dbuf && pw > 0 && ph > 0 && pw <= 4800u && ph <= 4096u &&
                    (uint64_t)pw * (uint64_t)ph <= 2000000ULL) {
                    size_t npx = (size_t)pw * (size_t)ph;
                    uint8_t *gray = (uint8_t *)malloc(npx);
                    if (gray) {
                        uint32_t stride = dbuf->header.stride ? dbuf->header.stride : (pw * 4u);
                        for (unsigned y = 0; y < ph; y++) {
                            const uint8_t *row = dbuf->data + (size_t)y * stride;
                            uint8_t *grow = gray + (size_t)y * pw;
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
                if (dbuf) lv_draw_buf_destroy(dbuf);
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

/* ---------------- UI Refresh ---------------- */

static void refresh_detail_view(notes_ctx_t *c);
static void refresh_flash_view(notes_ctx_t *c);
static void rebuild_list_ui(notes_ctx_t *c);

static void on_list_item_clicked(lv_event_t *e) {
    notes_ctx_t *c = &g_notes;
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (idx < 0 || (size_t)idx >= c->note_count) return;
    c->sel_idx = idx;
    c->flash_flipped = false;
    rebuild_list_ui(c);
    refresh_detail_view(c);
}

static void rebuild_list_ui(notes_ctx_t *c) {
    if (!c->list_box) return;
    lv_obj_clean(c->list_box);

    if (c->note_count == 0) {
        lv_obj_t *empty = lv_label_create(c->list_box);
        lv_obj_set_width(empty, 196);
        lv_label_set_long_mode(empty, LV_LABEL_LONG_WRAP);
        lv_label_set_text(empty, "暂无记录\n压笔扫录或点“语音记”");
        lv_obj_set_style_text_font(empty, UI_FONT_14, 0);
        lv_obj_set_style_text_color(empty, UI_COLOR(UI_COL_MUTED), 0);
        lv_obj_set_style_text_align(empty, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_pad_top(empty, 36, 0);
        return;
    }

    for (size_t i = 0; i < c->note_count; i++) {
        const a7_note_t *n = &c->notes[i];
        bool is_sel = ((int)i == c->sel_idx);

        lv_obj_t *row = lv_obj_create(c->list_box);
        ui_style_clear_container(row);
        lv_obj_set_size(row, 198, 34);
        lv_obj_set_style_bg_color(row, UI_COLOR(is_sel ? UI_COL_SURFACE_HI : UI_COL_SURFACE_ROW), 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(row, 10, 0);
        lv_obj_set_style_pad_hor(row, 7, 0);
        lv_obj_set_style_pad_column(row, 6, 0);
        if (is_sel) {
            lv_obj_set_style_border_width(row, 1, 0);
            lv_obj_set_style_border_color(row, UI_COLOR(tag_accent_color(n->tag)), 0);
        }
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START,
                              LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(row, on_list_item_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)i);

        /* Tag dot */
        lv_obj_t *dot = lv_obj_create(row);
        ui_style_clear_container(dot);
        lv_obj_set_size(dot, 8, 8);
        lv_obj_set_style_radius(dot, 4, 0);
        lv_obj_set_style_bg_color(dot, UI_COLOR(tag_accent_color(n->tag)), 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        lv_obj_remove_flag(dot, LV_OBJ_FLAG_CLICKABLE);

        /* Note title (full GB2312 font) */
        lv_obj_t *tlbl = lv_label_create(row);
        lv_obj_set_flex_grow(tlbl, 1);
        lv_label_set_long_mode(tlbl, LV_LABEL_LONG_DOT);
        lv_label_set_text(tlbl, n->title[0] ? n->title : n->id);
        lv_obj_set_style_text_font(tlbl, &a7_font_cn_full_18, 0);
        lv_obj_set_style_text_color(tlbl, UI_COLOR(is_sel ? UI_COL_TEXT : 0xDCDCE0u), 0);
        lv_obj_remove_flag(tlbl, LV_OBJ_FLAG_CLICKABLE);

        /* Mastered badge */
        if (n->mastered) {
            lv_obj_t *mb = lv_label_create(row);
            lv_label_set_text(mb, LV_SYMBOL_OK);
            lv_obj_set_style_text_font(mb, UI_FONT_14, 0);
            lv_obj_set_style_text_color(mb, UI_COLOR(UI_COL_GREEN), 0);
            lv_obj_remove_flag(mb, LV_OBJ_FLAG_CLICKABLE);
        }
    }
}

static void refresh_detail_view(notes_ctx_t *c) {
    const a7_note_t *n = selected_note(c);
    if (!n) {
        lv_obj_set_style_bg_color(c->detail_tag_pill, UI_COLOR(UI_COL_SURFACE_HI), 0);
        lv_label_set_text(c->detail_tag_lbl, "空");
        lv_label_set_text(c->detail_title_lbl, "错题与笔记");
        lv_label_set_text(c->detail_badge_lbl, "");
        if (c->detail_copy_btn) lv_obj_add_flag(c->detail_copy_btn, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_text_font(c->detail_body_lbl, UI_FONT_14, 0);
        lv_label_set_text(c->detail_body_lbl,
                          "按压笔头随时扫录新笔记，或点击下方“语音记”口述录入。\n"
                          "在搜题应用中收藏的错题也会自动出现在这里。");
        lv_obj_set_style_text_color(c->detail_body_lbl, UI_COLOR(UI_COL_MUTED), 0);
        lv_obj_add_flag(c->btn_img, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_state(c->btn_master, LV_STATE_DISABLED);
        lv_obj_add_state(c->btn_del, LV_STATE_DISABLED);
        lv_label_set_text(c->lbl_master, "已掌握");
        lv_obj_set_style_bg_color(c->btn_master, UI_COLOR(UI_COL_SURFACE_HI), 0);
        return;
    }

    lv_obj_remove_state(c->btn_master, LV_STATE_DISABLED);
    lv_obj_remove_state(c->btn_del, LV_STATE_DISABLED);
    if (c->detail_copy_btn) lv_obj_remove_flag(c->detail_copy_btn, LV_OBJ_FLAG_HIDDEN);

    lv_obj_set_style_bg_color(c->detail_tag_pill, UI_COLOR(tag_accent_color(n->tag)), 0);
    lv_label_set_text(c->detail_tag_lbl, n->tag[0] ? n->tag : "笔记");
    lv_label_set_text(c->detail_title_lbl, n->title[0] ? n->title : n->id);

    if (n->mastered) {
        lv_label_set_text(c->detail_badge_lbl, "已掌握");
        lv_obj_set_style_text_color(c->detail_badge_lbl, UI_COLOR(UI_COL_GREEN), 0);
        lv_label_set_text(c->lbl_master, "已掌握");
        lv_obj_set_style_bg_color(c->btn_master, UI_COLOR(UI_COL_GREEN), 0);
    } else {
        lv_label_set_text(c->detail_badge_lbl, "未掌握");
        lv_obj_set_style_text_color(c->detail_badge_lbl, UI_COLOR(UI_COL_ORANGE), 0);
        lv_label_set_text(c->lbl_master, "标掌握");
        lv_obj_set_style_bg_color(c->btn_master, UI_COLOR(UI_COL_SURFACE_HI), 0);
    }

    /* Combine front + back cleanly in the scrollable body */
    static char body_buf[3200];
    if (n->back[0] != '\0') {
        snprintf(body_buf, sizeof(body_buf), "%s\n──────────\n%s",
                 n->front[0] ? n->front : "(无正面内容)", n->back);
    } else {
        snprintf(body_buf, sizeof(body_buf), "%s",
                 n->front[0] ? n->front : "(无内容)");
    }
    lv_obj_set_style_text_font(c->detail_body_lbl, &a7_font_cn_full_18, 0);
    lv_label_set_text(c->detail_body_lbl, body_buf);
    lv_obj_set_style_text_color(c->detail_body_lbl, UI_COLOR(UI_COL_TEXT), 0);
    lv_obj_scroll_to_y(c->detail_scroll, 0, LV_ANIM_OFF);

    bool has_img = (n->image_path[0] != '\0' && access(n->image_path, R_OK) == 0);
    if (has_img) {
        lv_obj_remove_flag(c->btn_img, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(c->btn_img, LV_OBJ_FLAG_HIDDEN);
    }
}

static void refresh_flash_view(notes_ctx_t *c) {
    const a7_note_t *n = selected_note(c);
    if (!n) {
        lv_obj_set_style_bg_color(c->flash_tag_pill, UI_COLOR(UI_COL_SURFACE_HI), 0);
        lv_label_set_text(c->flash_tag_lbl, filter_to_tag(c->filter));
        lv_label_set_text(c->flash_side_lbl, "翻卡复习");
        lv_label_set_text(c->flash_prog_lbl, "0 / 0");
        lv_label_set_text(c->flash_body_lbl, "当前分类暂无卡片，请切换顶部分类或压笔扫录");
        lv_obj_set_style_text_color(c->flash_body_lbl, UI_COLOR(UI_COL_MUTED), 0);
        lv_obj_add_state(c->flash_btn_prev, LV_STATE_DISABLED);
        lv_obj_add_state(c->flash_btn_ok, LV_STATE_DISABLED);
        lv_obj_add_state(c->flash_btn_again, LV_STATE_DISABLED);
        lv_obj_add_state(c->flash_btn_next, LV_STATE_DISABLED);
        return;
    }

    lv_obj_remove_state(c->flash_btn_prev, LV_STATE_DISABLED);
    lv_obj_remove_state(c->flash_btn_ok, LV_STATE_DISABLED);
    lv_obj_remove_state(c->flash_btn_again, LV_STATE_DISABLED);
    lv_obj_remove_state(c->flash_btn_next, LV_STATE_DISABLED);

    lv_obj_set_style_bg_color(c->flash_tag_pill, UI_COLOR(tag_accent_color(n->tag)), 0);
    lv_label_set_text(c->flash_tag_lbl, n->tag[0] ? n->tag : "笔记");

    if (c->flash_flipped) {
        lv_label_set_text(c->flash_side_lbl, "背面 · 解析/答案 (轻点翻回)");
        lv_obj_set_style_text_color(c->flash_side_lbl, UI_COLOR(UI_COL_GREEN), 0);
        lv_obj_set_style_border_color(c->flash_body_box, UI_COLOR(UI_COL_GREEN), 0);
        lv_obj_set_style_border_width(c->flash_body_box, 1, 0);
        if (n->back[0] != '\0') {
            lv_label_set_text(c->flash_body_lbl, n->back);
            lv_obj_set_style_text_color(c->flash_body_lbl, UI_COLOR(UI_COL_TEXT), 0);
        } else {
            lv_label_set_text(c->flash_body_lbl, "（暂无背面解析 · 轻点卡片翻回正面）");
            lv_obj_set_style_text_color(c->flash_body_lbl, UI_COLOR(UI_COL_MUTED), 0);
        }
    } else {
        lv_label_set_text(c->flash_side_lbl, "正面 · 题目/词条 (轻点翻面)");
        lv_obj_set_style_text_color(c->flash_side_lbl, UI_COLOR(UI_COL_ORANGE), 0);
        lv_obj_set_style_border_color(c->flash_body_box, UI_COLOR(UI_COL_BORDER), 0);
        lv_obj_set_style_border_width(c->flash_body_box, 1, 0);
        lv_label_set_text(c->flash_body_lbl, n->front[0] ? n->front : n->title);
        lv_obj_set_style_text_color(c->flash_body_lbl, UI_COLOR(UI_COL_TEXT), 0);
    }

    char pbuf[48];
    snprintf(pbuf, sizeof(pbuf), "%u / %u · %s",
             (unsigned)(c->sel_idx + 1), (unsigned)c->note_count,
             n->mastered ? "已掌握" : "待复习");
    lv_label_set_text(c->flash_prog_lbl, pbuf);
    lv_obj_set_style_text_color(c->flash_prog_lbl,
                                UI_COLOR(n->mastered ? UI_COL_GREEN : UI_COL_MUTED), 0);
    lv_obj_scroll_to_y(c->flash_body_box, 0, LV_ANIM_OFF);
}

static void reload_notes(notes_ctx_t *c, const char *prefer_id) {
    char prev_id[48] = {0};
    if (prefer_id && prefer_id[0] != '\0') {
        snprintf(prev_id, sizeof(prev_id), "%s", prefer_id);
    } else {
        const a7_note_t *cur = selected_note(c);
        if (cur) snprintf(prev_id, sizeof(prev_id), "%s", cur->id);
    }

    c->note_count = a7_notes_list(NULL, filter_to_tag(c->filter), c->notes, NOTES_MAX_ITEMS);
    if (c->note_count == 0) {
        c->sel_idx = -1;
    } else {
        int found = -1;
        if (prev_id[0] != '\0') {
            for (size_t i = 0; i < c->note_count; i++) {
                if (strcmp(c->notes[i].id, prev_id) == 0) {
                    found = (int)i;
                    break;
                }
            }
        }
        if (found >= 0) {
            c->sel_idx = found;
        } else if (c->sel_idx < 0) {
            c->sel_idx = 0;
        } else if ((size_t)c->sel_idx >= c->note_count) {
            c->sel_idx = (int)c->note_count - 1;
        }
    }

    rebuild_list_ui(c);
    refresh_detail_view(c);
    refresh_flash_view(c);
    update_status_badge(c);
}

static void apply_view_mode(notes_ctx_t *c) {
    if (c->flash_mode) {
        lv_obj_add_flag(c->page_normal, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(c->page_flash, LV_OBJ_FLAG_HIDDEN);
        c->flash_flipped = false;
        refresh_flash_view(c);
    } else {
        lv_obj_add_flag(c->page_flash, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(c->page_normal, LV_OBJ_FLAG_HIDDEN);
        rebuild_list_ui(c);
        refresh_detail_view(c);
    }
    sync_topbar_pills(c);
    update_status_badge(c);
}

/* ---------------- Scanner + Lazy OCR ---------------- */

static void *scanner_capture_thread(void *arg) {
    notes_ctx_t *c = (notes_ctx_t *)arg;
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
        pthread_mutex_lock(&c->mu);
        bool busy = c->ocr_busy;
        pthread_mutex_unlock(&c->mu);
        is_rec = c->scan_recording && !busy;
        if (is_rec && c->scan_frames < NOTES_MAX_SCAN_FRM) {
            (void)a7_scan_session_push_y8(c->scan_sess, f.data, f.stride);
            c->scan_frames++;
        }
        pthread_mutex_unlock(&c->scan_mu);
        a7_scanner_release(c->scanner, &f);
        if (!is_rec) {
            usleep(40000);
        }
    }
    return NULL;
}

static bool ensure_ocr_and_scanner(notes_ctx_t *c) {
    if (!c->ocr_inited) {
        (void)a7_ocr_config_ensure_template(A7OS_OCR_CONF_PATH);
        (void)a7_ocr_config_load(A7OS_OCR_CONF_PATH, &c->ocr_cfg);
        c->ocr = a7_ocr_init(&c->ocr_cfg);
        c->ocr_inited = true;
        a7_scan_options_from_ocr_cfg(&c->ocr_cfg, &c->scan_opt);
        c->scan_opt.multi_line = false; /* Pen-lift immediately saves a note */
        c->scan_opt.save_images = true;
        c->scan_sess = a7_scan_session_create(c->ocr, &c->scan_opt);
    }
    if (!c->scanner) {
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
    return c->scanner != NULL && c->scan_sess != NULL;
}

static void stop_scanner(notes_ctx_t *c) {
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

static void *scan_finish_worker(void *arg) {
    notes_ctx_t *c = (notes_ctx_t *)arg;
    a7_scan_stroke_t sum;
    memset(&sum, 0, sizeof(sum));
    bool ok = a7_scan_session_end_stroke(c->scan_sess, a7_app_now_ms(), &sum);

    a7_study_payload_t *pl = (a7_study_payload_t *)calloc(1, sizeof(*pl));
    if (!pl) {
        pthread_mutex_lock(&c->mu);
        a7_study_payload_free(&c->pending_payload);
        memset(&c->pending_payload, 0, sizeof(c->pending_payload));
        snprintf(c->pending_payload.error, sizeof(c->pending_payload.error), "out of memory");
        c->ocr_busy = false;
        c->scan_done = true;
        pthread_mutex_unlock(&c->mu);
        return NULL;
    }
    if (ok) {
        (void)a7_scan_session_finalize(c->scan_sess, pl);
    } else {
        snprintf(pl->error, sizeof(pl->error), "本次扫描帧数不足");
    }

    pthread_mutex_lock(&c->mu);
    a7_study_payload_free(&c->pending_payload);
    c->pending_payload = *pl;
    c->ocr_busy = false;
    c->scan_done = true;
    pthread_mutex_unlock(&c->mu);
    free(pl);
    return NULL;
}

static void start_pen_scan(notes_ctx_t *c) {
    if (c->scan_recording || is_ocr_busy(c)) return;
    (void)a7_scanner_set_led(255);

    if (!ensure_ocr_and_scanner(c)) {
        (void)a7_scanner_set_led(0);
        a7_app_toast(c->app, "扫描头未就绪", 1500);
        return;
    }

    pthread_mutex_lock(&c->scan_mu);
    uint32_t w = c->last_w ? c->last_w : 288u;
    uint32_t h = c->last_h ? c->last_h : 360u;
    bool ok = a7_scan_session_begin_stroke(c->scan_sess, w, h);
    if (ok) {
        c->scan_frames = 0;
        c->scan_recording = true;
    }
    pthread_mutex_unlock(&c->scan_mu);

    if (!ok) {
        (void)a7_scanner_set_led(0);
        a7_app_toast(c->app, a7_ocr_last_error(c->ocr), 1800);
        return;
    }
    update_status_badge(c);
}

static void finish_pen_scan(notes_ctx_t *c) {
    pthread_mutex_lock(&c->scan_mu);
    if (!c->scan_recording) {
        pthread_mutex_unlock(&c->scan_mu);
        return;
    }
    c->scan_recording = false;
    pthread_mutex_lock(&c->mu);
    c->ocr_busy = true;
    pthread_mutex_unlock(&c->mu);
    pthread_mutex_unlock(&c->scan_mu);

    (void)a7_scanner_set_led(0);
    update_status_badge(c);

    pthread_t th;
    if (pthread_create(&th, NULL, scan_finish_worker, c) == 0) {
        pthread_detach(th);
    } else {
        pthread_mutex_lock(&c->mu);
        c->ocr_busy = false;
        pthread_mutex_unlock(&c->mu);
        update_status_badge(c);
    }
}

/* ---------------- Voice Dictation (Youdao WS ASR) ---------------- */

static void *asr_worker(void *arg) {
    notes_ctx_t *c = (notes_ctx_t *)arg;
    a7_asr_config_t cfg;
    (void)a7_asr_config_load(A7OS_ASR_CONF_PATH, &cfg);
    a7_asr_result_t *res = (a7_asr_result_t *)calloc(1, sizeof(*res));
    if (res) {
        (void)a7_asr_recognize_wav(&cfg, NOTES_WAV_PATH, res);
    }

    pthread_mutex_lock(&c->mu);
    c->asr_cfg = cfg;
    if (res) {
        c->asr_res = *res;
    } else {
        memset(&c->asr_res, 0, sizeof(c->asr_res));
        snprintf(c->asr_res.error, sizeof(c->asr_res.error), "out of memory");
    }
    c->asr_busy = false;
    c->asr_done = true;
    pthread_mutex_unlock(&c->mu);
    free(res);
    return NULL;
}

static void start_voice_dictation(notes_ctx_t *c) {
    if (c->voice_recording || is_asr_busy(c)) return;
    c->rec = a7_audio_rec_start(NOTES_WAV_PATH, 16000);
    if (!c->rec) {
        a7_app_toast(c->app, "麦克风打开失败", 1500);
        return;
    }
    c->voice_recording = true;
    c->rec_start_ms = a7_app_now_ms();
    sync_voice_btn(c);
    update_status_badge(c);
    a7_app_toast(c->app, "请说话，再次点击停止并保存笔记", 1400);
}

static void stop_voice_dictation(notes_ctx_t *c) {
    if (!c->voice_recording || !c->rec) return;
    uint32_t dur_ms = 0;
    bool ok = a7_audio_rec_stop(c->rec, &dur_ms);
    c->rec = NULL;
    c->voice_recording = false;

    if (!ok || dur_ms < 200u) {
        sync_voice_btn(c);
        update_status_badge(c);
        a7_app_toast(c->app, "录音过短，请重试", 1300);
        return;
    }

    pthread_mutex_lock(&c->mu);
    c->asr_busy = true;
    pthread_mutex_unlock(&c->mu);
    sync_voice_btn(c);
    update_status_badge(c);

    pthread_t th;
    if (pthread_create(&th, NULL, asr_worker, c) == 0) {
        pthread_detach(th);
    } else {
        pthread_mutex_lock(&c->mu);
        c->asr_busy = false;
        pthread_mutex_unlock(&c->mu);
        sync_voice_btn(c);
        update_status_badge(c);
    }
}

/* ---------------- Event Handlers ---------------- */

static void on_filter_pill_clicked(lv_event_t *e) {
    notes_ctx_t *c = &g_notes;
    notes_filter_t nf = (notes_filter_t)(intptr_t)lv_event_get_user_data(e);
    c->filter = nf;
    c->flash_mode = false;
    c->sel_idx = 0;
    reload_notes(c, NULL);
    apply_view_mode(c);
}

static void on_flash_pill_clicked(lv_event_t *e) {
    (void)e;
    notes_ctx_t *c = &g_notes;
    c->flash_mode = !c->flash_mode;
    apply_view_mode(c);
}

static void utf8_trim_tail(char *s) {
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

static void on_copy_note_clicked(lv_event_t *e) {
    (void)e;
    notes_ctx_t *c = &g_notes;
    const a7_note_t *n = selected_note(c);
    if (!n) return;

    char clip_buf[A7_CLIP_MAX_TEXT];
    if (n->front[0] != '\0' && n->back[0] != '\0') {
        snprintf(clip_buf, sizeof(clip_buf), "%s\n%s", n->front, n->back);
    } else if (n->front[0] != '\0') {
        snprintf(clip_buf, sizeof(clip_buf), "%s", n->front);
    } else if (n->back[0] != '\0') {
        snprintf(clip_buf, sizeof(clip_buf), "%s", n->back);
    } else if (n->title[0] != '\0') {
        snprintf(clip_buf, sizeof(clip_buf), "%s", n->title);
    } else {
        a7_app_toast(c->app, "暂无可复制内容", 1200);
        return;
    }
    utf8_trim_tail(clip_buf);
    (void)a7_clip_set(clip_buf, "notes");
    a7_app_toast(c->app, "已复制笔记", 1400);
}

static void on_master_clicked(lv_event_t *e) {
    (void)e;
    notes_ctx_t *c = &g_notes;
    const a7_note_t *n = selected_note(c);
    if (!n) return;
    bool next = !n->mastered;
    if (a7_notes_set_mastered(NULL, n->id, next)) {
        c->notes[c->sel_idx].mastered = next;
        rebuild_list_ui(c);
        refresh_detail_view(c);
        a7_app_toast(c->app, next ? "已标记为已掌握" : "已恢复为未掌握", 1100);
    }
}

static void on_img_btn_clicked(lv_event_t *e) {
    (void)e;
    notes_ctx_t *c = &g_notes;
    const a7_note_t *n = selected_note(c);
    if (!n || n->image_path[0] == '\0' || !c->modal_buf || !c->img_modal) {
        a7_app_toast(c->app, "该记录无关联图片", 1200);
        return;
    }
    uint32_t iw = 0, ih = 0;
    if (!load_image_file_to_rgb565(n->image_path, c->modal_buf,
                                   NOTES_MODAL_IMG_W, NOTES_MODAL_IMG_H, &iw, &ih)) {
        a7_app_toast(c->app, "图片解码失败", 1400);
        return;
    }
    lv_obj_invalidate(c->img_modal_pic);
    lv_label_set_text_fmt(c->img_modal_info, "%s · %ux%u（轻点关闭）",
                          n->title[0] ? n->title : "扫描原图", iw, ih);
    lv_obj_remove_flag(c->img_modal, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(c->img_modal);
}

static void on_img_modal_close(lv_event_t *e) {
    (void)e;
    notes_ctx_t *c = &g_notes;
    if (c->img_modal) lv_obj_add_flag(c->img_modal, LV_OBJ_FLAG_HIDDEN);
}

static void on_voice_btn_clicked(lv_event_t *e) {
    (void)e;
    notes_ctx_t *c = &g_notes;
    if (is_asr_busy(c)) return;
    if (c->voice_recording) {
        stop_voice_dictation(c);
    } else {
        start_voice_dictation(c);
    }
}

static void on_del_btn_clicked(lv_event_t *e) {
    (void)e;
    notes_ctx_t *c = &g_notes;
    const a7_note_t *n = selected_note(c);
    if (!n || !c->del_modal) return;
    lv_label_set_text_fmt(c->del_modal_title, "确定删除「%s」？",
                          n->title[0] ? n->title : n->id);
    lv_obj_remove_flag(c->del_modal, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(c->del_modal);
}

static void on_del_cancel_clicked(lv_event_t *e) {
    (void)e;
    if (g_notes.del_modal) lv_obj_add_flag(g_notes.del_modal, LV_OBJ_FLAG_HIDDEN);
}

static void on_del_confirm_clicked(lv_event_t *e) {
    (void)e;
    notes_ctx_t *c = &g_notes;
    if (c->del_modal) lv_obj_add_flag(c->del_modal, LV_OBJ_FLAG_HIDDEN);
    const a7_note_t *n = selected_note(c);
    if (!n) return;
    if (a7_notes_delete(NULL, n->id)) {
        a7_app_toast(c->app, "已删除", 1100);
        reload_notes(c, NULL);
    } else {
        a7_app_toast(c->app, "删除失败", 1300);
    }
}

/* Flashcard interactions */
static void on_flash_card_clicked(lv_event_t *e) {
    (void)e;
    notes_ctx_t *c = &g_notes;
    if (c->note_count == 0) return;
    c->flash_flipped = !c->flash_flipped;
    refresh_flash_view(c);
}

static void flash_step(notes_ctx_t *c, int delta) {
    if (c->note_count == 0) return;
    int cnt = (int)c->note_count;
    c->sel_idx = (c->sel_idx + delta + cnt) % cnt;
    c->flash_flipped = false;
    refresh_flash_view(c);
}

static void on_flash_prev_clicked(lv_event_t *e) {
    (void)e;
    flash_step(&g_notes, -1);
}

static void on_flash_next_clicked(lv_event_t *e) {
    (void)e;
    flash_step(&g_notes, 1);
}

static void on_flash_mark_clicked(lv_event_t *e) {
    notes_ctx_t *c = &g_notes;
    bool mastered = (lv_event_get_user_data(e) != NULL);
    const a7_note_t *n = selected_note(c);
    if (!n) return;
    if (a7_notes_set_mastered(NULL, n->id, mastered)) {
        c->notes[c->sel_idx].mastered = mastered;
        a7_app_toast(c->app, mastered ? "已掌握 ✓" : "已标记仍需复习", 900);
        if (c->note_count > 1u) {
            flash_step(c, 1);
        } else {
            refresh_flash_view(c);
        }
    }
}

/* ---------------- App Callbacks ---------------- */

static void on_app_key(a7_app_t *app, a7_key_event_t ev, void *ud) {
    notes_ctx_t *c = (notes_ctx_t *)ud;
    switch (ev) {
    case A7_KEY_SCAN_DOWN:
        start_pen_scan(c);
        break;
    case A7_KEY_SCAN_UP:
        finish_pen_scan(c);
        break;
    case A7_KEY_VOICE_DOWN:
        c->voice_key_down = true;
        c->voice_key_down_ms = a7_app_now_ms();
        c->voice_key_ptt_started = false;
        break;
    case A7_KEY_VOICE_UP:
        if (c->voice_key_ptt_started) {
            stop_voice_dictation(c);
        } else if (c->voice_key_down && !c->voice_recording && !c->scan_recording) {
            if (c->img_modal && !lv_obj_has_flag(c->img_modal, LV_OBJ_FLAG_HIDDEN)) {
                lv_obj_add_flag(c->img_modal, LV_OBJ_FLAG_HIDDEN);
            } else if (c->del_modal && !lv_obj_has_flag(c->del_modal, LV_OBJ_FLAG_HIDDEN)) {
                lv_obj_add_flag(c->del_modal, LV_OBJ_FLAG_HIDDEN);
            } else if (c->flash_mode) {
                c->flash_mode = false;
                apply_view_mode(c);
            } else {
                a7_app_quit(app);
            }
        }
        c->voice_key_down = false;
        c->voice_key_ptt_started = false;
        break;
    case A7_KEY_HOME_SHORT:
        a7_app_quit(app);
        break;
    default:
        break;
    }
}

static void save_new_captured_note(notes_ctx_t *c, const char *text, const char *img_path,
                                   const char *toast_ok) {
    a7_note_t n;
    memset(&n, 0, sizeof(n));
    snprintf(n.tag, sizeof(n.tag), "%s", "笔记");
    snprintf(n.front, sizeof(n.front), "%s", (text && text[0]) ? text : "[扫描记录]");
    if (img_path && img_path[0]) {
        snprintf(n.image_path, sizeof(n.image_path), "%s", img_path);
    }
    n.mastered = false;

    if (a7_notes_save(NULL, &n)) {
        if (c->filter != FILTER_ALL && c->filter != FILTER_NOTE) {
            c->filter = FILTER_ALL;
        }
        c->flash_mode = false;
        reload_notes(c, n.id);
        apply_view_mode(c);
        a7_app_toast(c->app, toast_ok, 1400);
    } else {
        a7_app_toast(c->app, "保存笔记失败", 1500);
    }
}

static void on_app_tick(a7_app_t *app, uint64_t now_ms, void *ud) {
    (void)app;
    notes_ctx_t *c = (notes_ctx_t *)ud;

    if (c->voice_key_down && !c->voice_key_ptt_started &&
        (now_ms - c->voice_key_down_ms) >= NOTES_PTT_HOLD_MS) {
        c->voice_key_ptt_started = true;
        start_voice_dictation(c);
    }

    if (c->voice_recording && c->rec) {
        int rms = 0;
        (void)a7_audio_rec_step(c->rec, 2, &rms);
        uint64_t el = (now_ms >= c->rec_start_ms) ? (now_ms - c->rec_start_ms) : 0u;
        if (el >= NOTES_MAX_REC_MS) {
            stop_voice_dictation(c);
        }
    }

    /* Poll pen-tip scan OCR completion */
    bool got_scan = false;
    a7_study_payload_t *pl = NULL;
    pthread_mutex_lock(&c->mu);
    if (c->scan_done) {
        pl = (a7_study_payload_t *)calloc(1, sizeof(*pl));
        if (pl) {
            *pl = c->pending_payload;
            memset(&c->pending_payload, 0, sizeof(c->pending_payload));
            c->scan_done = false;
            got_scan = true;
        }
    }
    pthread_mutex_unlock(&c->mu);

    if (got_scan && pl) {
        if (pl->ok && (pl->formatted_text[0] != '\0' || pl->image_png_path[0] != '\0')) {
            const char *txt = pl->formatted_text[0] ? pl->formatted_text : pl->plain_text;
            save_new_captured_note(c, txt, pl->image_png_path, "已扫录新笔记");
        } else {
            a7_app_toast(c->app, pl->error[0] ? pl->error : "未识别到文字，请重试", 1500);
            update_status_badge(c);
        }
        a7_study_payload_free(pl);
        free(pl);
    }

    /* Poll ASR voice dictation completion */
    bool got_asr = false;
    a7_asr_result_t ares;
    memset(&ares, 0, sizeof(ares));
    pthread_mutex_lock(&c->mu);
    if (c->asr_done) {
        ares = c->asr_res;
        c->asr_done = false;
        got_asr = true;
    }
    pthread_mutex_unlock(&c->mu);

    if (got_asr) {
        sync_voice_btn(c);
        if (ares.ok && ares.text[0] != '\0') {
            save_new_captured_note(c, ares.text, NULL, "语音笔记已保存");
        } else {
            a7_app_toast(c->app, ares.error[0] ? ares.error : "语音识别失败", 1600);
            update_status_badge(c);
        }
    }
}

/* ---------------- UI Builders ---------------- */

static lv_obj_t *make_topbar_pill(lv_obj_t *parent, const char *txt,
                                  lv_event_cb_t cb, void *ud) {
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_size(btn, 52, 22);
    ui_style_button(btn, UI_COL_SURFACE, UI_COL_TEXT, 11);
    ui_anim_bind_press_feedback(btn);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, ud);
    lv_obj_t *lbl = lv_label_create(btn);
    lv_label_set_text(lbl, txt);
    lv_obj_set_style_text_font(lbl, UI_FONT_14, 0);
    lv_obj_center(lbl);
    return btn;
}

static lv_obj_t *make_action_btn(lv_obj_t *parent, const char *txt, uint32_t bg,
                                 int32_t height, lv_event_cb_t cb, void *ud,
                                 lv_obj_t **out_lbl) {
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_height(btn, height);
    lv_obj_set_flex_grow(btn, 1);
    ui_style_button(btn, bg, UI_COL_TEXT, height / 2);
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

static void build_ui(notes_ctx_t *c) {
    /* Topbar center pills: 全部 | 错题 | 笔记 | 生词 | 翻卡 */
    lv_obj_t *tc = a7_app_topbar_center(c->app);
    lv_obj_set_width(tc, 286);
    lv_obj_align(tc, LV_ALIGN_CENTER, 16, 0);
    lv_obj_set_style_pad_column(tc, 4, 0);

    c->pill_all = make_topbar_pill(tc, "全部", on_filter_pill_clicked, (void *)(intptr_t)FILTER_ALL);
    c->pill_mistake = make_topbar_pill(tc, "错题", on_filter_pill_clicked, (void *)(intptr_t)FILTER_MISTAKE);
    c->pill_note = make_topbar_pill(tc, "笔记", on_filter_pill_clicked, (void *)(intptr_t)FILTER_NOTE);
    c->pill_word = make_topbar_pill(tc, "生词", on_filter_pill_clicked, (void *)(intptr_t)FILTER_WORD);
    c->pill_flash = make_topbar_pill(tc, "翻卡", on_flash_pill_clicked, NULL);

    lv_obj_t *body = a7_app_content(c->app);

    /* ===== Normal Mode (640x144 -> Left 210x134 + Right 408x134) ===== */
    c->page_normal = lv_obj_create(body);
    ui_style_clear_container(c->page_normal);
    lv_obj_set_pos(c->page_normal, 0, 0);
    lv_obj_set_size(c->page_normal, UI_W, UI_CONTENT_H);
    lv_obj_set_style_pad_hor(c->page_normal, 8, 0);
    lv_obj_set_style_pad_ver(c->page_normal, 5, 0);
    lv_obj_set_style_pad_column(c->page_normal, 6, 0);
    lv_obj_set_flex_flow(c->page_normal, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(c->page_normal, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    /* Left scrollable list (210x134) */
    c->list_box = lv_obj_create(c->page_normal);
    ui_style_card(c->list_box, 14);
    lv_obj_set_size(c->list_box, 210, 134);
    lv_obj_set_style_pad_all(c->list_box, 5, 0);
    lv_obj_set_style_pad_row(c->list_box, 4, 0);
    lv_obj_set_flex_flow(c->list_box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(c->list_box, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(c->list_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(c->list_box, LV_DIR_VER);

    /* Right detail card (408x134) */
    lv_obj_t *detail_card = lv_obj_create(c->page_normal);
    ui_style_card(detail_card, 14);
    lv_obj_remove_flag(detail_card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(detail_card, 408, 134);
    lv_obj_set_style_pad_hor(detail_card, 8, 0);
    lv_obj_set_style_pad_ver(detail_card, 6, 0);
    lv_obj_set_flex_flow(detail_card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(detail_card, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    /* Detail header */
    lv_obj_t *dhdr = lv_obj_create(detail_card);
    ui_style_clear_container(dhdr);
    lv_obj_set_size(dhdr, 392, 20);
    lv_obj_set_flex_flow(dhdr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(dhdr, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(dhdr, 6, 0);

    c->detail_tag_pill = lv_obj_create(dhdr);
    ui_style_clear_container(c->detail_tag_pill);
    lv_obj_set_size(c->detail_tag_pill, LV_SIZE_CONTENT, 18);
    lv_obj_set_style_bg_color(c->detail_tag_pill, UI_COLOR(UI_COL_ORANGE), 0);
    lv_obj_set_style_bg_opa(c->detail_tag_pill, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(c->detail_tag_pill, 9, 0);
    lv_obj_set_style_pad_hor(c->detail_tag_pill, 6, 0);
    c->detail_tag_lbl = lv_label_create(c->detail_tag_pill);
    lv_label_set_text(c->detail_tag_lbl, "笔记");
    lv_obj_set_style_text_font(c->detail_tag_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(c->detail_tag_lbl, UI_COLOR(UI_COL_TEXT), 0);
    lv_obj_center(c->detail_tag_lbl);

    c->detail_title_lbl = lv_label_create(dhdr);
    lv_obj_set_flex_grow(c->detail_title_lbl, 1);
    lv_label_set_long_mode(c->detail_title_lbl, LV_LABEL_LONG_DOT);
    lv_label_set_text(c->detail_title_lbl, "错题与笔记");
    lv_obj_set_style_text_font(c->detail_title_lbl, &a7_font_cn_full_18, 0);
    lv_obj_set_style_text_color(c->detail_title_lbl, UI_COLOR(UI_COL_TEXT), 0);

    c->detail_badge_lbl = lv_label_create(dhdr);
    lv_label_set_text(c->detail_badge_lbl, "");
    lv_obj_set_style_text_font(c->detail_badge_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(c->detail_badge_lbl, UI_COLOR(UI_COL_GREEN), 0);

    c->detail_copy_btn = lv_button_create(dhdr);
    lv_obj_set_size(c->detail_copy_btn, 44, 18);
    ui_style_button(c->detail_copy_btn, UI_COL_SURFACE_HI, UI_COL_TEXT, 9);
    ui_anim_bind_press_feedback(c->detail_copy_btn);
    lv_obj_add_event_cb(c->detail_copy_btn, on_copy_note_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *dc_lbl = lv_label_create(c->detail_copy_btn);
    lv_label_set_text(dc_lbl, "复制");
    lv_obj_set_style_text_font(dc_lbl, UI_FONT_14, 0);
    lv_obj_center(dc_lbl);

    /* Detail scrollable body (tap to copy front+back to clipboard) */
    c->detail_scroll = lv_obj_create(detail_card);
    ui_style_clear_container(c->detail_scroll);
    lv_obj_set_size(c->detail_scroll, 392, 68);
    lv_obj_set_style_bg_color(c->detail_scroll, UI_COLOR(UI_COL_BG), 0);
    lv_obj_set_style_bg_opa(c->detail_scroll, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(c->detail_scroll, 10, 0);
    lv_obj_set_style_pad_all(c->detail_scroll, 6, 0);
    lv_obj_add_flag(c->detail_scroll, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(c->detail_scroll, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scroll_dir(c->detail_scroll, LV_DIR_VER);
    lv_obj_add_event_cb(c->detail_scroll, on_copy_note_clicked, LV_EVENT_CLICKED, NULL);

    c->detail_body_lbl = lv_label_create(c->detail_scroll);
    lv_obj_set_width(c->detail_body_lbl, 376);
    lv_label_set_long_mode(c->detail_body_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(c->detail_body_lbl, &a7_font_cn_full_18, 0);
    lv_obj_set_style_text_color(c->detail_body_lbl, UI_COLOR(UI_COL_TEXT), 0);
    lv_obj_remove_flag(c->detail_body_lbl, LV_OBJ_FLAG_CLICKABLE);

    /* Detail bottom action bar */
    lv_obj_t *act_row = lv_obj_create(detail_card);
    ui_style_clear_container(act_row);
    lv_obj_set_size(act_row, 392, 26);
    lv_obj_set_flex_flow(act_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(act_row, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(act_row, 5, 0);

    c->btn_master = make_action_btn(act_row, "已掌握", UI_COL_SURFACE_HI, 26,
                                    on_master_clicked, NULL, &c->lbl_master);
    c->btn_img = make_action_btn(act_row, "看图", UI_COL_ORANGE, 26,
                                 on_img_btn_clicked, NULL, NULL);
    c->btn_voice = make_action_btn(act_row, "语音记", UI_COL_BLUE, 26,
                                   on_voice_btn_clicked, NULL, &c->lbl_voice);
    c->btn_del = make_action_btn(act_row, "删除", UI_COL_BTN_SEC, 26,
                                 on_del_btn_clicked, NULL, NULL);

    /* ===== Flashcard Review Mode (Full-width 620x134) ===== */
    c->page_flash = lv_obj_create(body);
    ui_style_clear_container(c->page_flash);
    lv_obj_set_pos(c->page_flash, 0, 0);
    lv_obj_set_size(c->page_flash, UI_W, UI_CONTENT_H);
    lv_obj_set_style_pad_hor(c->page_flash, 10, 0);
    lv_obj_set_style_pad_ver(c->page_flash, 5, 0);
    lv_obj_set_flex_flow(c->page_flash, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(c->page_flash, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(c->page_flash, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *flash_card = lv_obj_create(c->page_flash);
    ui_style_card(flash_card, 16);
    lv_obj_remove_flag(flash_card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(flash_card, 620, 134);
    lv_obj_set_style_pad_hor(flash_card, 12, 0);
    lv_obj_set_style_pad_ver(flash_card, 6, 0);
    lv_obj_set_flex_flow(flash_card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(flash_card, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    lv_obj_t *fhdr = lv_obj_create(flash_card);
    ui_style_clear_container(fhdr);
    lv_obj_set_size(fhdr, 596, 20);
    lv_obj_set_flex_flow(fhdr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(fhdr, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(fhdr, 8, 0);

    c->flash_tag_pill = lv_obj_create(fhdr);
    ui_style_clear_container(c->flash_tag_pill);
    lv_obj_set_size(c->flash_tag_pill, LV_SIZE_CONTENT, 18);
    lv_obj_set_style_bg_color(c->flash_tag_pill, UI_COLOR(UI_COL_ORANGE), 0);
    lv_obj_set_style_bg_opa(c->flash_tag_pill, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(c->flash_tag_pill, 9, 0);
    lv_obj_set_style_pad_hor(c->flash_tag_pill, 7, 0);
    c->flash_tag_lbl = lv_label_create(c->flash_tag_pill);
    lv_label_set_text(c->flash_tag_lbl, "错题");
    lv_obj_set_style_text_font(c->flash_tag_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(c->flash_tag_lbl, UI_COLOR(UI_COL_TEXT), 0);
    lv_obj_center(c->flash_tag_lbl);

    c->flash_side_lbl = lv_label_create(fhdr);
    lv_obj_set_flex_grow(c->flash_side_lbl, 1);
    lv_label_set_text(c->flash_side_lbl, "正面 · 题目 (轻点翻面)");
    lv_obj_set_style_text_font(c->flash_side_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(c->flash_side_lbl, UI_COLOR(UI_COL_ORANGE), 0);

    c->flash_prog_lbl = lv_label_create(fhdr);
    lv_label_set_text(c->flash_prog_lbl, "0 / 0");
    lv_obj_set_style_text_font(c->flash_prog_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(c->flash_prog_lbl, UI_COLOR(UI_COL_MUTED), 0);

    /* Tap-to-flip scrollable flashcard body */
    c->flash_body_box = lv_obj_create(flash_card);
    ui_style_clear_container(c->flash_body_box);
    lv_obj_set_size(c->flash_body_box, 596, 68);
    lv_obj_set_style_bg_color(c->flash_body_box, UI_COLOR(UI_COL_BG), 0);
    lv_obj_set_style_bg_opa(c->flash_body_box, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(c->flash_body_box, 12, 0);
    lv_obj_set_style_pad_all(c->flash_body_box, 8, 0);
    lv_obj_add_flag(c->flash_body_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(c->flash_body_box, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scroll_dir(c->flash_body_box, LV_DIR_VER);
    lv_obj_add_event_cb(c->flash_body_box, on_flash_card_clicked, LV_EVENT_CLICKED, NULL);

    c->flash_body_lbl = lv_label_create(c->flash_body_box);
    lv_obj_set_width(c->flash_body_lbl, 576);
    lv_label_set_long_mode(c->flash_body_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(c->flash_body_lbl, &a7_font_cn_full_18, 0);
    lv_obj_set_style_text_color(c->flash_body_lbl, UI_COLOR(UI_COL_TEXT), 0);
    lv_obj_remove_flag(c->flash_body_lbl, LV_OBJ_FLAG_CLICKABLE);

    /* Flashcard bottom action row */
    lv_obj_t *fbtns = lv_obj_create(flash_card);
    ui_style_clear_container(fbtns);
    lv_obj_set_size(fbtns, 596, 28);
    lv_obj_set_flex_flow(fbtns, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(fbtns, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(fbtns, 8, 0);

    c->flash_btn_prev = make_action_btn(fbtns, "上一张", UI_COL_SURFACE_HI, 28,
                                        on_flash_prev_clicked, NULL, NULL);
    c->flash_btn_ok = make_action_btn(fbtns, "已掌握", UI_COL_GREEN, 28,
                                      on_flash_mark_clicked, (void *)(intptr_t)1, NULL);
    c->flash_btn_again = make_action_btn(fbtns, "仍需复习", UI_COL_ORANGE, 28,
                                         on_flash_mark_clicked, NULL, NULL);
    c->flash_btn_next = make_action_btn(fbtns, "下一张", UI_COL_BLUE, 28,
                                        on_flash_next_clicked, NULL, NULL);

    /* ===== Fullscreen Image Modal (640x172) ===== */
    c->modal_buf = (uint16_t *)calloc((size_t)NOTES_MODAL_IMG_W * NOTES_MODAL_IMG_H, sizeof(uint16_t));
    memset(&c->modal_dsc, 0, sizeof(c->modal_dsc));
    c->modal_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    c->modal_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    c->modal_dsc.header.w = NOTES_MODAL_IMG_W;
    c->modal_dsc.header.h = NOTES_MODAL_IMG_H;
    c->modal_dsc.header.stride = NOTES_MODAL_IMG_W * 2;
    c->modal_dsc.data_size = (uint32_t)(NOTES_MODAL_IMG_W * NOTES_MODAL_IMG_H * 2);
    c->modal_dsc.data = (const uint8_t *)c->modal_buf;

    c->img_modal = lv_obj_create(lv_screen_active());
    ui_style_clear_container(c->img_modal);
    lv_obj_set_pos(c->img_modal, 0, 0);
    lv_obj_set_size(c->img_modal, UI_W, UI_H);
    lv_obj_set_style_bg_color(c->img_modal, UI_COLOR(0x0B0D12u), 0);
    lv_obj_set_style_bg_opa(c->img_modal, LV_OPA_COVER, 0);
    lv_obj_add_flag(c->img_modal, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(c->img_modal, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(c->img_modal, on_img_modal_close, LV_EVENT_CLICKED, NULL);

    c->img_modal_info = lv_label_create(c->img_modal);
    lv_obj_set_pos(c->img_modal_info, 12, 6);
    lv_obj_set_width(c->img_modal_info, UI_W - 24);
    lv_label_set_long_mode(c->img_modal_info, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(c->img_modal_info, UI_FONT_14, 0);
    lv_obj_set_style_text_color(c->img_modal_info, UI_COLOR(UI_COL_ORANGE), 0);

    c->img_modal_pic = lv_image_create(c->img_modal);
    lv_image_set_src(c->img_modal_pic, &c->modal_dsc);
    lv_obj_set_pos(c->img_modal_pic, (UI_W - NOTES_MODAL_IMG_W) / 2, 34);
    lv_obj_set_size(c->img_modal_pic, NOTES_MODAL_IMG_W, NOTES_MODAL_IMG_H);
    lv_obj_remove_flag(c->img_modal_pic, LV_OBJ_FLAG_CLICKABLE);

    /* ===== Delete Confirmation Modal ===== */
    c->del_modal = lv_obj_create(lv_screen_active());
    ui_style_clear_container(c->del_modal);
    lv_obj_set_pos(c->del_modal, 0, 0);
    lv_obj_set_size(c->del_modal, UI_W, UI_H);
    lv_obj_set_style_bg_color(c->del_modal, UI_COLOR(UI_COL_BG), 0);
    lv_obj_set_style_bg_opa(c->del_modal, LV_OPA_70, 0);
    lv_obj_add_flag(c->del_modal, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(c->del_modal, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(c->del_modal, on_del_cancel_clicked, LV_EVENT_CLICKED, NULL);

    lv_obj_t *dcard = lv_obj_create(c->del_modal);
    ui_style_card(dcard, 16);
    lv_obj_set_style_bg_color(dcard, UI_COLOR(UI_COL_MODAL), 0);
    lv_obj_set_size(dcard, 320, 102);
    lv_obj_center(dcard);
    lv_obj_set_style_pad_all(dcard, 12, 0);
    lv_obj_set_flex_flow(dcard, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(dcard, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    c->del_modal_title = lv_label_create(dcard);
    lv_obj_set_width(c->del_modal_title, 296);
    lv_label_set_long_mode(c->del_modal_title, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(c->del_modal_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(c->del_modal_title, &a7_font_cn_full_18, 0);
    lv_obj_set_style_text_color(c->del_modal_title, UI_COLOR(UI_COL_TEXT), 0);
    lv_label_set_text(c->del_modal_title, "确定删除该记录？");

    lv_obj_t *dbtns = lv_obj_create(dcard);
    ui_style_clear_container(dbtns);
    lv_obj_set_size(dbtns, 296, 32);
    lv_obj_set_flex_flow(dbtns, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(dbtns, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(dbtns, 12, 0);

    (void)make_action_btn(dbtns, "取消", UI_COL_BTN_SEC, 32, on_del_cancel_clicked, NULL, NULL);
    (void)make_action_btn(dbtns, "确认删除", UI_COL_RED, 32, on_del_confirm_clicked, NULL, NULL);
}

int main(int argc, char **argv) {
    memset(&g_notes, 0, sizeof(g_notes));
    g_notes.filter = FILTER_ALL;
    g_notes.sel_idx = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--flash") == 0) {
            g_notes.flash_mode = true;
        } else if (strcmp(argv[i], "--tag") == 0 && i + 1 < argc) {
            const char *t = argv[++i];
            if (strcmp(t, "错题") == 0 || strcmp(t, "mistake") == 0) g_notes.filter = FILTER_MISTAKE;
            else if (strcmp(t, "笔记") == 0 || strcmp(t, "note") == 0) g_notes.filter = FILTER_NOTE;
            else if (strcmp(t, "生词") == 0 || strcmp(t, "word") == 0) g_notes.filter = FILTER_WORD;
        }
    }

    pthread_mutex_init(&g_notes.mu, NULL);
    pthread_mutex_init(&g_notes.scan_mu, NULL);

    (void)a7_asr_config_ensure_template(A7OS_ASR_CONF_PATH);
    (void)a7_asr_config_load(A7OS_ASR_CONF_PATH, &g_notes.asr_cfg);

    a7_app_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.app_id = "a7-notes";
    cfg.title = "错题与笔记";
    cfg.voice_raw_mode = true;
    cfg.idle_timeout_sec = 180;
    cfg.on_key = on_app_key;
    cfg.on_tick = on_app_tick;
    cfg.user_data = &g_notes;

    g_notes.app = a7_app_init(&cfg);
    if (!g_notes.app) {
        fprintf(stderr, "a7-notes: a7_app_init failed\n");
        pthread_mutex_destroy(&g_notes.scan_mu);
        pthread_mutex_destroy(&g_notes.mu);
        return 1;
    }

    build_ui(&g_notes);
    reload_notes(&g_notes, NULL);
    apply_view_mode(&g_notes);

    int rc = a7_app_run(g_notes.app);

    if (g_notes.rec) {
        a7_audio_rec_abort(g_notes.rec);
        g_notes.rec = NULL;
    }
    stop_scanner(&g_notes);
    bool workers_busy = is_ocr_busy(&g_notes) || is_asr_busy(&g_notes);
    a7_app_deinit(g_notes.app);

    if (workers_busy) {
        /* Detached OCR/ASR worker still active; avoid UAF / destroying locked mutex */
        fflush(NULL);
        _exit(rc);
    }

    a7_study_payload_free(&g_notes.pending_payload);
    if (g_notes.scan_sess) {
        a7_scan_session_destroy(g_notes.scan_sess);
        g_notes.scan_sess = NULL;
    }
    if (g_notes.ocr) {
        a7_ocr_deinit(g_notes.ocr);
        g_notes.ocr = NULL;
    }
    free(g_notes.modal_buf);
    pthread_mutex_destroy(&g_notes.scan_mu);
    pthread_mutex_destroy(&g_notes.mu);

    if (g_notes.ocr_inited) {
        /* Bypass uClibc __cxa_atexit destructors of dlopen'd proprietary C++ NPU libs */
        fflush(NULL);
        _exit(rc);
    }
    return rc;
}
