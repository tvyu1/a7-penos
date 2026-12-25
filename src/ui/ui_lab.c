#include "ui/ui_manager.h"
#include "ui/ui_anim.h"
#include "ui/ui_theme.h"
#include "ui/ui_toast.h"
#include "a7os/scanner.h"
#include "a7os/audio.h"
#include "a7os/system.h"
#include "sys_log.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#define LAB_THUMB_W 120
#define LAB_THUMB_H 120

static a7_ui_ctx_t *s_ctx = NULL;
static a7_scanner_t *s_scanner = NULL;
static lv_timer_t *s_preview_timer = NULL;

static uint16_t s_thumb_buf[LAB_THUMB_W * LAB_THUMB_H];
static lv_image_dsc_t s_thumb_dsc;

static lv_obj_t *s_preview_img = NULL;
static lv_obj_t *s_preview_hint = NULL;
static lv_obj_t *s_tip_pill = NULL;
static lv_obj_t *s_tip_lbl = NULL;
static lv_obj_t *s_info_lbl = NULL;
static lv_obj_t *s_caps_lbl = NULL;
static lv_obj_t *s_led_btn = NULL;
static lv_obj_t *s_led_dot = NULL;
static lv_obj_t *s_led_state_lbl = NULL;

static uint32_t s_frame_count = 0;
static bool s_capture_req = false;
static bool s_led_on = false;

static void sync_led_ui(bool on) {
    s_led_on = on;
    if (!s_led_btn || !s_led_state_lbl || !s_led_dot) {
        return;
    }
    if (on) {
        lv_obj_set_style_bg_color(s_led_btn, UI_COLOR(0xD48806u), 0);
        lv_label_set_text(s_led_state_lbl, "已开启");
        lv_obj_set_style_text_color(s_led_state_lbl, UI_COLOR(UI_COL_TEXT), 0);
        lv_obj_set_style_bg_color(s_led_dot, UI_COLOR(UI_COL_TEXT), 0);
    } else {
        lv_obj_set_style_bg_color(s_led_btn, UI_COLOR(UI_COL_SURFACE_HI), 0);
        lv_label_set_text(s_led_state_lbl, "已关闭");
        lv_obj_set_style_text_color(s_led_state_lbl, UI_COLOR(UI_COL_MUTED), 0);
        lv_obj_set_style_bg_color(s_led_dot, UI_COLOR(UI_COL_DIM), 0);
    }
}

static void update_tip_badge(bool pressed) {
    if (!s_tip_pill || !s_tip_lbl) {
        return;
    }
    if (pressed) {
        lv_obj_set_style_bg_color(s_tip_pill, UI_COLOR(UI_COL_GREEN), 0);
        lv_obj_set_style_text_color(s_tip_lbl, UI_COLOR(UI_COL_TEXT), 0);
        lv_label_set_text(s_tip_lbl, "笔头按下");
    } else {
        lv_obj_set_style_bg_color(s_tip_pill, UI_COLOR(UI_COL_SURFACE_HI), 0);
        lv_obj_set_style_text_color(s_tip_lbl, UI_COLOR(UI_COL_MUTED), 0);
        lv_label_set_text(s_tip_lbl, "等待压笔");
    }
}

static void refresh_caps_line(void) {
    if (!s_caps_lbl) {
        return;
    }
    a7_hw_caps_t caps;
    a7_sys_probe_caps(&caps);
    bool hp = (s_ctx && s_ctx->input) ? hal_input_is_headphone_inserted(s_ctx->input) : false;
    a7_mt_state_t mt;
    hal_input_get_mt_state(s_ctx ? s_ctx->input : NULL, &mt);
    lv_label_set_text_fmt(s_caps_lbl,
                          "V4L2:%s RGA:%s NPU:%s 音频:%s 耳机:%s MT:%d槽",
                          caps.has_scanner ? "OK" : "-",
                          caps.has_rga ? "OK" : "-",
                          caps.has_npu ? "OK" : "-",
                          (caps.has_audio_out && caps.has_audio_in) ? "OK" : "-",
                          hp ? "插" : "无",
                          mt.max_slots);
}

static void on_preview_tick(lv_timer_t *t) {
    (void)t;
    if (!s_scanner || !s_preview_img) {
        return;
    }

    a7_scanner_frame_t frame;
    memset(&frame, 0, sizeof(frame));
    if (!a7_scanner_grab(s_scanner, &frame, 5)) {
        return;
    }

    a7_scanner_y8_to_rgb565_thumb(frame.data, frame.width, frame.height, frame.stride,
                                  s_thumb_buf, LAB_THUMB_W, LAB_THUMB_H);
    s_frame_count++;

    if (s_capture_req) {
        s_capture_req = false;
        (void)mkdir("/userdisk/a7os", 0755);
        (void)mkdir("/userdisk/a7os/captures", 0755);
        time_t now_t = time(NULL);
        struct tm tm_now;
        char path[128];
        if (localtime_r(&now_t, &tm_now) != NULL) {
            snprintf(path, sizeof(path),
                     "/userdisk/a7os/captures/scan_%04d%02d%02d_%02d%02d%02d.pgm",
                     tm_now.tm_year + 1900, tm_now.tm_mon + 1, tm_now.tm_mday,
                     tm_now.tm_hour, tm_now.tm_min, tm_now.tm_sec);
        } else {
            snprintf(path, sizeof(path), "/userdisk/a7os/captures/scan.pgm");
        }
        bool ok = a7_scanner_save_pgm(&frame, path);
        a7_logf("LAB", "scan save %s ok=%d (%ux%u)", path, ok ? 1 : 0, frame.width, frame.height);
        ui_toast_show(ok ? "扫描图已存 captures/*.pgm" : "抓拍保存失败", 2000);
    }

    a7_scanner_release(s_scanner, &frame);

    if (s_preview_hint) {
        lv_obj_add_flag(s_preview_hint, LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_remove_flag(s_preview_img, LV_OBJ_FLAG_HIDDEN);
    lv_obj_invalidate(s_preview_img);

    if (s_info_lbl && (s_frame_count == 1 || (s_frame_count % 5u) == 0)) {
        lv_label_set_text_fmt(s_info_lbl, "%s · %ux%u · #%u",
                              a7_scanner_active_dev(s_scanner),
                              frame.width, frame.height, s_frame_count);
    }
}

static void on_led_toggle_clicked(lv_event_t *e) {
    (void)e;
    bool next = !s_led_on;
    (void)a7_scanner_set_led(next ? 255 : 0);
    sync_led_ui(a7_scanner_get_led() > 0);
}

static void on_capture_clicked(lv_event_t *e) {
    (void)e;
    if (!s_scanner) {
        ui_toast_show("扫描头未就绪", 1500);
        return;
    }
    s_capture_req = true;
}

static void on_beep_clicked(lv_event_t *e) {
    (void)e;
    bool ok = a7_audio_play_beep(880, 120);
    ui_toast_show(ok ? "已播放 880Hz 提示音" : "音频输出失败", 1400);
}

static void on_refresh_clicked(lv_event_t *e) {
    (void)e;
    refresh_caps_line();
    sync_led_ui(a7_scanner_get_led() > 0);
    ui_toast_show("硬件状态已刷新", 1200);
}

static lv_obj_t *create_lab_btn(lv_obj_t *parent, const char *txt,
                                uint32_t bg, lv_event_cb_t cb) {
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_height(btn, 34);
    lv_obj_set_flex_grow(btn, 1);
    ui_style_button(btn, bg, UI_COL_TEXT, 17);
    ui_anim_bind_press_feedback(btn);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *lbl = lv_label_create(btn);
    lv_label_set_text(lbl, txt);
    lv_obj_set_style_text_font(lbl, UI_FONT_14, 0);
    lv_obj_center(lbl);
    return btn;
}

lv_obj_t *ui_lab_create(lv_obj_t *parent, a7_ui_ctx_t *ctx) {
    s_ctx = ctx;

    memset(&s_thumb_dsc, 0, sizeof(s_thumb_dsc));
    s_thumb_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    s_thumb_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    s_thumb_dsc.header.w = LAB_THUMB_W;
    s_thumb_dsc.header.h = LAB_THUMB_H;
    s_thumb_dsc.header.stride = LAB_THUMB_W * 2;
    s_thumb_dsc.data_size = sizeof(s_thumb_buf);
    s_thumb_dsc.data = (const uint8_t *)s_thumb_buf;

    lv_obj_t *page = lv_obj_create(parent);
    ui_style_clear_container(page);
    lv_obj_set_pos(page, 0, 0);
    lv_obj_set_size(page, UI_W, UI_CONTENT_H);
    lv_obj_set_style_pad_hor(page, 10, 0);
    lv_obj_set_style_pad_ver(page, 6, 0);
    lv_obj_set_style_pad_column(page, 10, 0);
    lv_obj_set_flex_flow(page, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(page, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);

    /* Left: 132x132 scanner viewfinder card */
    lv_obj_t *view_card = lv_obj_create(page);
    ui_style_card(view_card, 18);
    lv_obj_remove_flag(view_card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(view_card, 132, 132);
    lv_obj_set_style_pad_all(view_card, 6, 0);
    lv_obj_set_style_clip_corner(view_card, true, 0);

    s_preview_img = lv_image_create(view_card);
    lv_image_set_src(s_preview_img, &s_thumb_dsc);
    lv_obj_set_size(s_preview_img, LAB_THUMB_W, LAB_THUMB_H);
    lv_obj_center(s_preview_img);
    lv_obj_add_flag(s_preview_img, LV_OBJ_FLAG_HIDDEN);

    s_preview_hint = lv_label_create(view_card);
    lv_label_set_text(s_preview_hint, "扫描头\n初始化...");
    lv_obj_set_style_text_font(s_preview_hint, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_preview_hint, UI_COLOR(UI_COL_MUTED), 0);
    lv_obj_set_style_text_align(s_preview_hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(s_preview_hint);

    /* Right: 478x132 controls & hardware capability probe card */
    lv_obj_t *ctrl_card = lv_obj_create(page);
    ui_style_card(ctrl_card, 18);
    lv_obj_remove_flag(ctrl_card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(ctrl_card, 478, 132);
    lv_obj_set_style_pad_hor(ctrl_card, 12, 0);
    lv_obj_set_style_pad_ver(ctrl_card, 8, 0);
    lv_obj_set_flex_flow(ctrl_card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(ctrl_card, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    /* Row 0: Pen-tip badge + camera stream info */
    lv_obj_t *top_row = lv_obj_create(ctrl_card);
    ui_style_clear_container(top_row);
    lv_obj_set_size(top_row, 454, 22);
    lv_obj_set_flex_flow(top_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(top_row, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    s_tip_pill = lv_obj_create(top_row);
    ui_style_clear_container(s_tip_pill);
    lv_obj_set_size(s_tip_pill, LV_SIZE_CONTENT, 20);
    lv_obj_set_style_bg_color(s_tip_pill, UI_COLOR(UI_COL_SURFACE_HI), 0);
    lv_obj_set_style_bg_opa(s_tip_pill, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_tip_pill, 10, 0);
    lv_obj_set_style_pad_hor(s_tip_pill, 8, 0);
    s_tip_lbl = lv_label_create(s_tip_pill);
    lv_obj_set_style_text_font(s_tip_lbl, UI_FONT_14, 0);
    lv_obj_center(s_tip_lbl);
    update_tip_badge(false);

    s_info_lbl = lv_label_create(top_row);
    lv_label_set_text(s_info_lbl, "SC2356 未启动");
    lv_obj_set_style_text_font(s_info_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_info_lbl, UI_COLOR(UI_COL_MUTED), 0);

    /* Row 1: Hardware capability badges */
    s_caps_lbl = lv_label_create(ctrl_card);
    lv_obj_set_width(s_caps_lbl, 454);
    lv_label_set_long_mode(s_caps_lbl, LV_LABEL_LONG_DOT);
    lv_label_set_text(s_caps_lbl, "V4L2:- RGA:- NPU:- 音频:- 耳机:- MT:1槽");
    lv_obj_set_style_text_font(s_caps_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_caps_lbl, UI_COLOR(UI_COL_BLUE), 0);

    /* Row 2: Binary white LED switch bar (454x30) */
    s_led_btn = lv_button_create(ctrl_card);
    lv_obj_set_size(s_led_btn, 454, 30);
    ui_style_card(s_led_btn, 15);
    ui_anim_bind_press_feedback(s_led_btn);
    lv_obj_set_style_pad_hor(s_led_btn, 12, 0);
    lv_obj_set_flex_flow(s_led_btn, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_led_btn, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_event_cb(s_led_btn, on_led_toggle_clicked, LV_EVENT_CLICKED, NULL);

    lv_obj_t *led_left = lv_obj_create(s_led_btn);
    ui_style_clear_container(led_left);
    lv_obj_remove_flag(led_left, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(led_left, LV_SIZE_CONTENT, 20);
    lv_obj_set_flex_flow(led_left, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(led_left, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(led_left, 8, 0);

    s_led_dot = lv_obj_create(led_left);
    ui_style_clear_container(s_led_dot);
    lv_obj_set_size(s_led_dot, 8, 8);
    lv_obj_set_style_radius(s_led_dot, 4, 0);
    lv_obj_set_style_bg_color(s_led_dot, UI_COLOR(UI_COL_DIM), 0);
    lv_obj_set_style_bg_opa(s_led_dot, LV_OPA_COVER, 0);

    lv_obj_t *led_name = lv_label_create(led_left);
    lv_label_set_text(led_name, "扫描补光灯开关（GPIO）");
    lv_obj_set_style_text_font(led_name, UI_FONT_14, 0);
    lv_obj_set_style_text_color(led_name, UI_COLOR(UI_COL_TEXT), 0);

    s_led_state_lbl = lv_label_create(s_led_btn);
    lv_label_set_text(s_led_state_lbl, "已关闭");
    lv_obj_set_style_text_font(s_led_state_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_led_state_lbl, UI_COLOR(UI_COL_MUTED), 0);

    /* Row 3: Action buttons */
    lv_obj_t *btn_row = lv_obj_create(ctrl_card);
    ui_style_clear_container(btn_row);
    lv_obj_set_size(btn_row, 454, 34);
    lv_obj_set_flex_flow(btn_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(btn_row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(btn_row, 8, 0);

    (void)create_lab_btn(btn_row, "抓拍保存", UI_COL_BLUE, on_capture_clicked);
    (void)create_lab_btn(btn_row, "测试蜂鸣", UI_COL_ORANGE, on_beep_clicked);
    (void)create_lab_btn(btn_row, "刷新硬件", UI_COL_SURFACE_HI, on_refresh_clicked);

    return page;
}

void ui_lab_on_show(void) {
    s_frame_count = 0;
    s_capture_req = false;
    refresh_caps_line();
    update_tip_badge(s_ctx && s_ctx->input ? hal_input_is_scan_pressed(s_ctx->input) : false);

    (void)a7_scanner_set_led(255);
    sync_led_ui(a7_scanner_get_led() > 0);

    if (!s_scanner) {
        s_scanner = a7_scanner_open(NULL);
        if (s_scanner && !a7_scanner_start(s_scanner)) {
            a7_scanner_close(s_scanner);
            s_scanner = NULL;
        }
    }

    if (s_scanner) {
        a7_logf("LAB", "scanner started on %s", a7_scanner_active_dev(s_scanner));
        if (s_info_lbl) {
            lv_label_set_text_fmt(s_info_lbl, "%s · 等待出帧...",
                                  a7_scanner_active_dev(s_scanner));
        }
        if (!s_preview_timer) {
            s_preview_timer = lv_timer_create(on_preview_tick, 66, NULL);
        }
    } else {
        a7_logf("LAB", "scanner open/start failed");
        if (s_preview_hint) {
            lv_label_set_text(s_preview_hint, "扫描头\n打开失败");
            lv_obj_remove_flag(s_preview_hint, LV_OBJ_FLAG_HIDDEN);
        }
        if (s_info_lbl) {
            lv_label_set_text(s_info_lbl, "V4L2 不可用");
        }
    }
}

void ui_lab_on_hide(void) {
    if (s_preview_timer) {
        lv_timer_delete(s_preview_timer);
        s_preview_timer = NULL;
    }
    if (s_scanner) {
        a7_scanner_close(s_scanner);
        s_scanner = NULL;
        a7_logf("LAB", "scanner stopped");
    }
    (void)a7_scanner_set_led(0);
    sync_led_ui(false);
}

void ui_lab_on_scan_key(bool pressed) {
    update_tip_badge(pressed);
    if (pressed && s_scanner && a7_scanner_get_led() == 0) {
        (void)a7_scanner_set_led(255);
        sync_led_ui(a7_scanner_get_led() > 0);
    }
}

bool ui_lab_is_scanner_active(void) {
    return s_scanner != NULL;
}

void ui_lab_update(const a7_hw_state_t *hw, const a7_wifi_snapshot_t *wifi) {
    (void)hw;
    (void)wifi;
    refresh_caps_line();
    sync_led_ui(a7_scanner_get_led() > 0);
}
