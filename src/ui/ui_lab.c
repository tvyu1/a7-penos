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
static lv_obj_t *s_led_sl = NULL;
static lv_obj_t *s_led_val = NULL;

static uint32_t s_frame_count = 0;
static bool s_capture_req = false;
static bool s_syncing = false;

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
    lv_label_set_text_fmt(s_caps_lbl,
                          "V4L2:%s  RGA:%s  NPU:%s  音频:%s  耳机:%s  IPC:%s",
                          caps.has_scanner ? "OK" : "-",
                          caps.has_rga ? "OK" : "-",
                          caps.has_npu ? "OK" : "-",
                          (caps.has_audio_out && caps.has_audio_in) ? "OK" : "-",
                          hp ? "插入" : "无",
                          caps.has_ipc ? "OK" : "-");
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

static void on_led_changed(lv_event_t *e) {
    if (s_syncing) return;
    lv_obj_t *sl = lv_event_get_target_obj(e);
    int v = (int)lv_slider_get_value(sl);
    lv_label_set_text_fmt(s_led_val, "%d", v);
    (void)a7_scanner_set_led(v);
    if (s_ctx && v > 0) {
        s_ctx->scan_led_default = v;
    }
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
    lv_label_set_text(s_caps_lbl, "V4L2:-  RGA:-  NPU:-  音频:-  耳机:-  IPC:-");
    lv_obj_set_style_text_font(s_caps_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_caps_lbl, UI_COLOR(UI_COL_BLUE), 0);

    /* Row 2: White LED capsule slider (454x30) */
    s_led_sl = lv_slider_create(ctrl_card);
    lv_obj_set_size(s_led_sl, 454, 30);
    lv_slider_set_range(s_led_sl, 0, 255);
    lv_slider_set_value(s_led_sl, 40, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(s_led_sl, UI_COLOR(UI_COL_TRACK), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_led_sl, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(s_led_sl, 15, LV_PART_MAIN);
    lv_obj_set_style_clip_corner(s_led_sl, true, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_led_sl, UI_COLOR(0xD48806u), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(s_led_sl, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_radius(s_led_sl, 15, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(s_led_sl, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_set_style_pad_all(s_led_sl, 0, LV_PART_KNOB);
    lv_obj_add_event_cb(s_led_sl, on_led_changed, LV_EVENT_VALUE_CHANGED, NULL);

    lv_obj_t *led_name = lv_label_create(s_led_sl);
    lv_label_set_text(led_name, "扫描补光灯");
    lv_obj_set_style_text_font(led_name, UI_FONT_14, 0);
    lv_obj_set_style_text_color(led_name, UI_COLOR(UI_COL_TEXT), 0);
    lv_obj_remove_flag(led_name, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(led_name, LV_ALIGN_LEFT_MID, 12, 0);

    s_led_val = lv_label_create(s_led_sl);
    lv_label_set_text(s_led_val, "40");
    lv_obj_set_style_text_font(s_led_val, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_led_val, UI_COLOR(UI_COL_TEXT), 0);
    lv_obj_remove_flag(s_led_val, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(s_led_val, LV_ALIGN_RIGHT_MID, -12, 0);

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

    int target_led = (s_ctx && s_ctx->scan_led_default > 0) ? s_ctx->scan_led_default : 40;
    (void)a7_scanner_set_led(target_led);
    s_syncing = true;
    if (s_led_sl) lv_slider_set_value(s_led_sl, target_led, LV_ANIM_OFF);
    if (s_led_val) lv_label_set_text_fmt(s_led_val, "%d", target_led);
    s_syncing = false;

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
}

void ui_lab_on_scan_key(bool pressed) {
    update_tip_badge(pressed);
    if (pressed && s_scanner) {
        /* Boost LED slightly if currently off when pen tip touches paper */
        if (a7_scanner_get_led() == 0) {
            int def_led = (s_ctx && s_ctx->scan_led_default > 0) ? s_ctx->scan_led_default : 40;
            (void)a7_scanner_set_led(def_led);
            s_syncing = true;
            if (s_led_sl) lv_slider_set_value(s_led_sl, def_led, LV_ANIM_OFF);
            if (s_led_val) lv_label_set_text_fmt(s_led_val, "%d", def_led);
            s_syncing = false;
        }
    }
}

bool ui_lab_is_scanner_active(void) {
    return s_scanner != NULL;
}

void ui_lab_update(const a7_hw_state_t *hw, const a7_wifi_snapshot_t *wifi) {
    (void)hw;
    (void)wifi;
    refresh_caps_line();
}
