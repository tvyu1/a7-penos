#include "ui/ui_shade.h"
#include "ui/ui_anim.h"
#include "ui/ui_theme.h"
#include "ui/ui_toast.h"
#include "a7os/scanner.h"
#include "a7os/system.h"
#include "sys_log.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

typedef struct {
    lv_obj_t *btn;
    lv_obj_t *ico;
    lv_obj_t *title;
    lv_obj_t *sub;
    uint32_t  active_hex;
} shade_tile_t;

static a7_ui_ctx_t *s_ctx = NULL;
static bool s_open = false;
static bool s_dragging = false;
static bool s_syncing = false;

static lv_obj_t *s_panel = NULL;
static lv_obj_t *s_hdr_info = NULL;
static lv_obj_t *s_idle_lbl = NULL;
static lv_obj_t *s_anim_btn = NULL;
static lv_obj_t *s_anim_lbl = NULL;

static lv_obj_t *s_bright_sl = NULL;
static lv_obj_t *s_bright_val = NULL;
static lv_obj_t *s_vol_sl = NULL;
static lv_obj_t *s_vol_val = NULL;

static lv_obj_t *s_led_btn = NULL;
static lv_obj_t *s_led_state_lbl = NULL;
static lv_obj_t *s_led_dot = NULL;

static shade_tile_t s_t_wifi;
static shade_tile_t s_t_adb;
static shade_tile_t s_t_ssh;
static shade_tile_t s_t_log;
static shade_tile_t s_t_scan;
static shade_tile_t s_t_shot;

static bool s_wifi_on = true;
static bool s_adb_on = false;
static bool s_ssh_on = false;
static bool s_led_on = false;

static uint32_t calc_slide_ms(int32_t cur_y, int32_t target_y,
                              uint32_t min_ms, uint32_t max_ms) {
    int32_t dist = target_y - cur_y;
    if (dist < 0) dist = -dist;
    if (dist <= 0) return 0;
    uint32_t ms = min_ms + (uint32_t)((dist * (int32_t)(max_ms - min_ms)) / UI_H);
    if (ms > max_ms) ms = max_ms;
    return ms;
}

static void save_current_prefs(void) {
    if (!s_ctx) {
        return;
    }
    a7_prefs_t p;
    a7_prefs_defaults(&p);
    p.idle_timeout_sec = s_ctx->idle_timeout_sec;
    p.anim_enabled = ui_anim_is_enabled();
    p.scan_led_default = s_ctx->scan_led_default;
    p.last_brightness = sys_hw_get_brightness();
    (void)a7_prefs_save(s_ctx->hw.is_stage2, &p);
}

static void sync_led_switch_ui(bool on) {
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
        lv_obj_set_style_bg_color(s_led_btn, UI_COLOR(UI_COL_SURFACE), 0);
        lv_label_set_text(s_led_state_lbl, "已关闭");
        lv_obj_set_style_text_color(s_led_state_lbl, UI_COLOR(UI_COL_MUTED), 0);
        lv_obj_set_style_bg_color(s_led_dot, UI_COLOR(UI_COL_DIM), 0);
    }
}

static void sync_idle_and_anim_pills(void) {
    if (s_idle_lbl && s_ctx) {
        if (s_ctx->idle_timeout_sec <= 0) {
            lv_label_set_text(s_idle_lbl, "息屏 永不");
        } else {
            lv_label_set_text_fmt(s_idle_lbl, "息屏 %ds", s_ctx->idle_timeout_sec);
        }
    }
    if (s_anim_lbl && s_anim_btn) {
        bool on = ui_anim_is_enabled();
        lv_label_set_text(s_anim_lbl, on ? "动画 开" : "动画 关");
        lv_obj_set_style_bg_color(s_anim_btn,
                                  UI_COLOR(on ? UI_COL_TINT_INDIGO : UI_COL_SURFACE_HI), 0);
        lv_obj_set_style_text_color(s_anim_lbl,
                                    UI_COLOR(on ? UI_COL_INDIGO : UI_COL_MUTED), 0);
    }
}

static void apply_tile_style(shade_tile_t *t, bool active, const char *sub_txt) {
    if (!t || !t->btn) {
        return;
    }
    if (active) {
        lv_obj_set_style_bg_color(t->btn, UI_COLOR(t->active_hex), 0);
        lv_obj_set_style_bg_opa(t->btn, LV_OPA_COVER, 0);
        lv_obj_set_style_text_color(t->ico, UI_COLOR(UI_COL_TEXT), 0);
        lv_obj_set_style_text_color(t->title, UI_COLOR(UI_COL_TEXT), 0);
        lv_obj_set_style_text_color(t->sub, UI_COLOR(UI_COL_TEXT), 0);
        lv_obj_set_style_text_opa(t->sub, LV_OPA_90, 0);
    } else {
        lv_obj_set_style_bg_color(t->btn, UI_COLOR(UI_COL_SURFACE), 0);
        lv_obj_set_style_bg_opa(t->btn, LV_OPA_COVER, 0);
        lv_obj_set_style_text_color(t->ico, UI_COLOR(UI_COL_MUTED), 0);
        lv_obj_set_style_text_color(t->title, UI_COLOR(UI_COL_TEXT), 0);
        lv_obj_set_style_text_color(t->sub, UI_COLOR(UI_COL_DIM), 0);
        lv_obj_set_style_text_opa(t->sub, LV_OPA_COVER, 0);
    }
    if (sub_txt) {
        lv_label_set_text(t->sub, sub_txt);
    }
}

static void on_close_done(lv_obj_t *obj, void *ud) {
    (void)obj;
    (void)ud;
    if (!s_open && !s_dragging) {
        if (s_panel) lv_obj_add_flag(s_panel, LV_OBJ_FLAG_HIDDEN);
    }
}

static void on_close_clicked(lv_event_t *e) {
    (void)e;
    ui_shade_close(true);
}

static void on_sleep_now_clicked(lv_event_t *e) {
    (void)e;
    ui_shade_close(false);
    if (s_ctx && s_ctx->disp) {
        (void)hal_display_set_power(s_ctx->disp, false);
    }
}

static void on_power_menu_clicked(lv_event_t *e) {
    (void)e;
    ui_shade_close(false);
    ui_manager_show_power_menu();
}

static void on_idle_cycle_clicked(lv_event_t *e) {
    (void)e;
    if (!s_ctx) {
        return;
    }
    if (s_ctx->idle_timeout_sec == 30) {
        s_ctx->idle_timeout_sec = 60;
    } else if (s_ctx->idle_timeout_sec == 60) {
        s_ctx->idle_timeout_sec = 180;
    } else if (s_ctx->idle_timeout_sec == 180) {
        s_ctx->idle_timeout_sec = 0;
    } else {
        s_ctx->idle_timeout_sec = 30;
    }
    sync_idle_and_anim_pills();
    save_current_prefs();
}

static void on_anim_toggle_clicked(lv_event_t *e) {
    (void)e;
    bool next = !ui_anim_is_enabled();
    ui_anim_set_enabled(next);
    sync_idle_and_anim_pills();
    save_current_prefs();
    ui_toast_show(next ? "界面动画已开启" : "界面动画已关闭", 1500);
}

static void on_bright_changed(lv_event_t *e) {
    if (s_syncing) return;
    lv_obj_t *sl = lv_event_get_target_obj(e);
    int v = (int)lv_slider_get_value(sl);
    lv_label_set_text_fmt(s_bright_val, "%d", v);
    (void)sys_hw_set_brightness(v);
}

static void on_bright_released(lv_event_t *e) {
    (void)e;
    if (!s_syncing) {
        save_current_prefs();
    }
}

static void on_vol_changed(lv_event_t *e) {
    if (s_syncing) return;
    lv_obj_t *sl = lv_event_get_target_obj(e);
    int v = (int)lv_slider_get_value(sl);
    lv_label_set_text_fmt(s_vol_val, "%d/30", v);
}

static void on_vol_released(lv_event_t *e) {
    if (s_syncing) return;
    lv_obj_t *sl = lv_event_get_target_obj(e);
    int v = (int)lv_slider_get_value(sl);
    lv_label_set_text_fmt(s_vol_val, "%d/30", v);
    (void)sys_hw_set_volume(v);
}

static void on_led_toggle_clicked(lv_event_t *e) {
    (void)e;
    bool next = !s_led_on;
    (void)a7_scanner_set_led(next ? 255 : 0);
    bool actual = a7_scanner_get_led() > 0;
    sync_led_switch_ui(actual);
}

static void on_tile_wifi_clicked(lv_event_t *e) {
    (void)e;
    if (!s_ctx || !s_ctx->wifi) return;
    s_wifi_on = !s_wifi_on;
    sys_wifi_request_toggle(s_ctx->wifi, s_wifi_on);
    apply_tile_style(&s_t_wifi, s_wifi_on, s_wifi_on ? "已开" : "已关");
}

static void on_tile_adb_clicked(lv_event_t *e) {
    (void)e;
    bool ok = sys_hw_set_adb(!s_adb_on);
    ui_manager_refresh_now();
    ui_toast_show(ok ? (s_adb_on ? "ADB 已开启" : "ADB 已关闭") : "ADB 切换失败", 1600);
}

static void on_tile_ssh_clicked(lv_event_t *e) {
    (void)e;
    bool ok = sys_hw_set_ssh(!s_ssh_on);
    ui_manager_refresh_now();
    ui_toast_show(ok ? (s_ssh_on ? "SSH 已开启" : "SSH 已关闭") : "SSH 切换失败", 1600);
}

static void on_tile_log_clicked(lv_event_t *e) {
    (void)e;
    bool next = !a7_log_is_enabled();
    (void)a7_log_set_enabled(next);
    ui_manager_refresh_now();
    ui_toast_show(next ? "调试日志已开启" : "调试日志已关闭", 1500);
}

static void on_tile_scan_clicked(lv_event_t *e) {
    (void)e;
    ui_shade_close(false);
    ui_manager_show_page(UI_PAGE_LAB);
}

static void on_tile_shot_clicked(lv_event_t *e) {
    (void)e;
    if (!s_ctx || !s_ctx->disp) return;
    ui_shade_close(false);
    lv_refr_now(NULL);

    (void)mkdir("/userdisk/a7os", 0755);
    (void)mkdir("/userdisk/a7os/captures", 0755);
    time_t now_t = time(NULL);
    struct tm tm_now;
    char path[128];
    if (localtime_r(&now_t, &tm_now) != NULL) {
        snprintf(path, sizeof(path),
                 "/userdisk/a7os/captures/shot_%04d%02d%02d_%02d%02d%02d.ppm",
                 tm_now.tm_year + 1900, tm_now.tm_mon + 1, tm_now.tm_mday,
                 tm_now.tm_hour, tm_now.tm_min, tm_now.tm_sec);
    } else {
        snprintf(path, sizeof(path), "/userdisk/a7os/captures/shot.ppm");
    }

    bool ok = hal_display_capture_ppm(s_ctx->disp, path);
    ui_toast_show(ok ? "截图已保存到 captures/" : "截图失败", 2000);
}

static lv_obj_t *create_hdr_pill(lv_obj_t *parent, int32_t w,
                                 const char *txt, uint32_t bg, uint32_t fg,
                                 lv_event_cb_t cb, lv_obj_t **out_lbl) {
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_size(btn, w, 22);
    ui_style_button(btn, bg, fg, 11);
    ui_anim_bind_press_feedback(btn);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *lbl = lv_label_create(btn);
    lv_label_set_text(lbl, txt);
    lv_obj_set_style_text_font(lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(lbl, UI_COLOR(fg), 0);
    lv_obj_center(lbl);
    if (out_lbl) *out_lbl = lbl;
    return btn;
}

static lv_obj_t *create_shade_slider(lv_obj_t *parent,
                                     const char *name,
                                     const char *init_val,
                                     uint32_t fill_hex,
                                     int32_t min_v, int32_t max_v, int32_t cur_v,
                                     lv_obj_t **out_val) {
    lv_obj_t *sl = lv_slider_create(parent);
    lv_obj_set_size(sl, 296, 40);
    lv_slider_set_range(sl, min_v, max_v);
    lv_slider_set_value(sl, cur_v, LV_ANIM_OFF);

    lv_obj_set_style_bg_color(sl, UI_COLOR(UI_COL_SURFACE), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(sl, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(sl, 18, LV_PART_MAIN);
    lv_obj_set_style_border_width(sl, 0, LV_PART_MAIN);
    lv_obj_set_style_outline_width(sl, 0, LV_PART_MAIN);
    lv_obj_set_style_shadow_width(sl, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(sl, 0, LV_PART_MAIN);
    lv_obj_set_style_clip_corner(sl, true, LV_PART_MAIN);

    lv_obj_set_style_bg_color(sl, UI_COLOR(fill_hex), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(sl, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_radius(sl, 18, LV_PART_INDICATOR);

    lv_obj_set_style_bg_opa(sl, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_set_style_border_width(sl, 0, LV_PART_KNOB);
    lv_obj_set_style_shadow_width(sl, 0, LV_PART_KNOB);
    lv_obj_set_style_pad_all(sl, 0, LV_PART_KNOB);

    lv_obj_t *l = lv_label_create(sl);
    lv_label_set_text(l, name);
    lv_obj_set_style_text_font(l, UI_FONT_14, 0);
    lv_obj_set_style_text_color(l, UI_COLOR(UI_COL_TEXT), 0);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(l, LV_ALIGN_LEFT_MID, 12, 0);

    lv_obj_t *r = lv_label_create(sl);
    lv_label_set_text(r, init_val);
    lv_obj_set_style_text_font(r, UI_FONT_14, 0);
    lv_obj_set_style_text_color(r, UI_COLOR(UI_COL_TEXT), 0);
    lv_obj_remove_flag(r, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(r, LV_ALIGN_RIGHT_MID, -12, 0);

    if (out_val) *out_val = r;
    return sl;
}

static void create_shade_tile(lv_obj_t *parent, shade_tile_t *out,
                              const char *icon, const char *title,
                              const char *init_sub, uint32_t active_hex,
                              lv_event_cb_t cb) {
    out->active_hex = active_hex;
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_size(btn, 100, 59);
    ui_style_card(btn, 16);
    ui_anim_bind_press_feedback(btn);
    lv_obj_set_style_pad_hor(btn, 8, 0);
    lv_obj_set_style_pad_ver(btn, 6, 0);
    lv_obj_set_flex_flow(btn, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(btn, 2, 0);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *top = lv_obj_create(btn);
    ui_style_clear_container(top);
    lv_obj_remove_flag(top, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(top, 84, 20);
    lv_obj_set_flex_flow(top, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(top, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(top, 5, 0);

    lv_obj_t *ico = lv_label_create(top);
    lv_label_set_text(ico, icon);
    lv_obj_set_style_text_font(ico, UI_FONT_14, 0);
    lv_obj_set_style_text_color(ico, UI_COLOR(UI_COL_MUTED), 0);

    lv_obj_t *tl = lv_label_create(top);
    lv_label_set_text(tl, title);
    lv_obj_set_style_text_font(tl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(tl, UI_COLOR(UI_COL_TEXT), 0);

    lv_obj_t *sl = lv_label_create(btn);
    lv_label_set_text(sl, init_sub);
    lv_label_set_long_mode(sl, LV_LABEL_LONG_DOT);
    lv_obj_set_width(sl, 84);
    lv_obj_set_style_text_font(sl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(sl, UI_COLOR(UI_COL_DIM), 0);

    out->btn = btn;
    out->ico = ico;
    out->title = tl;
    out->sub = sl;
}

void ui_shade_init(lv_obj_t *parent, a7_ui_ctx_t *ctx) {
    ui_shade_deinit();
    s_ctx = ctx;
    s_open = false;
    s_dragging = false;

    /* Solid opaque 640x172 panel: zero full-screen alpha-blend overhead during drag */
    s_panel = lv_obj_create(parent);
    ui_style_clear_container(s_panel);
    lv_obj_set_pos(s_panel, 0, -UI_H);
    lv_obj_set_size(s_panel, UI_W, UI_H);
    lv_obj_set_style_bg_color(s_panel, UI_COLOR(0x0E0E10u), 0);
    lv_obj_set_style_bg_opa(s_panel, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_panel, 1, 0);
    lv_obj_set_style_border_side(s_panel, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_color(s_panel, UI_COLOR(0x3A3A3Eu), 0);
    lv_obj_set_style_pad_hor(s_panel, 10, 0);
    lv_obj_set_style_pad_top(s_panel, 6, 0);
    lv_obj_set_style_pad_bottom(s_panel, 4, 0);
    lv_obj_set_flex_flow(s_panel, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_panel, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(s_panel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_panel, LV_OBJ_FLAG_HIDDEN);

    /* Row 0: Header strip (620x24) */
    lv_obj_t *hdr = lv_obj_create(s_panel);
    ui_style_clear_container(hdr);
    lv_obj_set_size(hdr, 620, 24);
    lv_obj_set_flex_flow(hdr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(hdr, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    s_hdr_info = lv_label_create(hdr);
    lv_obj_set_width(s_hdr_info, 250);
    lv_label_set_long_mode(s_hdr_info, LV_LABEL_LONG_DOT);
    lv_label_set_text(s_hdr_info, "控制中心");
    lv_obj_set_style_text_font(s_hdr_info, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_hdr_info, UI_COLOR(UI_COL_MUTED), 0);

    lv_obj_t *hdr_r = lv_obj_create(hdr);
    ui_style_clear_container(hdr_r);
    lv_obj_set_size(hdr_r, 360, 24);
    lv_obj_set_flex_flow(hdr_r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(hdr_r, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(hdr_r, 6, 0);

    (void)create_hdr_pill(hdr_r, 78, "息屏 60s", UI_COL_SURFACE_HI, UI_COL_TEXT,
                          on_idle_cycle_clicked, &s_idle_lbl);
    s_anim_btn = create_hdr_pill(hdr_r, 66, "动画 开", UI_COL_TINT_INDIGO, UI_COL_INDIGO,
                                 on_anim_toggle_clicked, &s_anim_lbl);
    (void)create_hdr_pill(hdr_r, 52, "锁屏", UI_COL_SURFACE_HI, UI_COL_TEXT,
                          on_sleep_now_clicked, NULL);
    (void)create_hdr_pill(hdr_r, 52, "电源", UI_COL_RED, UI_COL_TEXT,
                          on_power_menu_clicked, NULL);
    (void)create_hdr_pill(hdr_r, 52, "收起", UI_COL_BTN_SEC, UI_COL_TEXT,
                          on_close_clicked, NULL);

    /* Row 1: Sliders + LED switch (left) + 2x3 toggle tiles (right) */
    lv_obj_t *body = lv_obj_create(s_panel);
    ui_style_clear_container(body);
    lv_obj_set_size(body, 620, 124);
    lv_obj_set_flex_flow(body, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(body, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *left = lv_obj_create(body);
    ui_style_clear_container(left);
    lv_obj_set_size(left, 296, 124);
    lv_obj_set_flex_flow(left, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(left, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    s_bright_sl = create_shade_slider(left, "亮度", "128", UI_COL_BLUE,
                                      10, 255, 128, &s_bright_val);
    lv_obj_add_event_cb(s_bright_sl, on_bright_changed, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(s_bright_sl, on_bright_released, LV_EVENT_RELEASED, NULL);

    s_vol_sl = create_shade_slider(left, "音量", "0/30", UI_COL_ORANGE,
                                   0, 30, 0, &s_vol_val);
    lv_obj_add_event_cb(s_vol_sl, on_vol_changed, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(s_vol_sl, on_vol_released, LV_EVENT_RELEASED, NULL);

    /* Binary fill-light toggle bar (white LED is gpio-leds: ON/OFF only) */
    s_led_btn = lv_button_create(left);
    lv_obj_set_size(s_led_btn, 296, 34);
    ui_style_card(s_led_btn, 17);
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

    lv_obj_t *led_lbl = lv_label_create(led_left);
    lv_label_set_text(led_lbl, "扫描补光灯开关");
    lv_obj_set_style_text_font(led_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(led_lbl, UI_COLOR(UI_COL_TEXT), 0);

    s_led_state_lbl = lv_label_create(s_led_btn);
    lv_label_set_text(s_led_state_lbl, "已关闭");
    lv_obj_set_style_text_font(s_led_state_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_led_state_lbl, UI_COLOR(UI_COL_MUTED), 0);

    lv_obj_t *right = lv_obj_create(body);
    ui_style_clear_container(right);
    lv_obj_set_size(right, 314, 124);
    lv_obj_set_flex_flow(right, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(right, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    lv_obj_t *r1 = lv_obj_create(right);
    ui_style_clear_container(r1);
    lv_obj_set_size(r1, 314, 59);
    lv_obj_set_flex_flow(r1, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r1, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    create_shade_tile(r1, &s_t_wifi, LV_SYMBOL_WIFI, "Wi-Fi", "已关",
                      UI_COL_BLUE, on_tile_wifi_clicked);
    create_shade_tile(r1, &s_t_adb, LV_SYMBOL_USB, "ADB", "已关",
                      UI_COL_GREEN, on_tile_adb_clicked);
    create_shade_tile(r1, &s_t_ssh, LV_SYMBOL_KEYBOARD, "SSH", "已关",
                      UI_COL_INDIGO, on_tile_ssh_clicked);

    lv_obj_t *r2 = lv_obj_create(right);
    ui_style_clear_container(r2);
    lv_obj_set_size(r2, 314, 59);
    lv_obj_set_flex_flow(r2, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r2, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    create_shade_tile(r2, &s_t_log, LV_SYMBOL_FILE, "日志", "已关",
                      UI_COL_ORANGE, on_tile_log_clicked);
    create_shade_tile(r2, &s_t_scan, LV_SYMBOL_IMAGE, "扫描", "实验室",
                      0x0A84FFu, on_tile_scan_clicked);
    create_shade_tile(r2, &s_t_shot, LV_SYMBOL_SAVE, "截图", "存PPM",
                      UI_COL_PURPLE, on_tile_shot_clicked);

    /* Row 2: Bottom swipe-up handle bar */
    lv_obj_t *handle_bar = lv_obj_create(s_panel);
    ui_style_clear_container(handle_bar);
    lv_obj_set_size(handle_bar, 48, 4);
    lv_obj_set_style_bg_color(handle_bar, UI_COLOR(UI_COL_DIM), 0);
    lv_obj_set_style_bg_opa(handle_bar, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(handle_bar, 2, 0);

    sync_idle_and_anim_pills();
    sync_led_switch_ui(a7_scanner_get_led() > 0);
}

void ui_shade_deinit(void) {
    s_ctx = NULL;
    s_open = false;
    s_dragging = false;
    s_panel = NULL;
    s_hdr_info = NULL;
    s_idle_lbl = NULL;
    s_anim_btn = NULL;
    s_anim_lbl = NULL;
    s_bright_sl = NULL;
    s_vol_sl = NULL;
    s_led_btn = NULL;
    s_led_state_lbl = NULL;
    s_led_dot = NULL;
}

void ui_shade_set_drag_y(int32_t offset_y) {
    if (!s_panel) {
        return;
    }
    if (offset_y < 0) offset_y = 0;
    if (offset_y > UI_H) offset_y = UI_H;

    if (!s_dragging) {
        s_dragging = true;
        lv_anim_delete(s_panel, NULL);
        if (lv_obj_has_flag(s_panel, LV_OBJ_FLAG_HIDDEN)) {
            if (s_ctx) {
                ui_shade_update(&s_ctx->hw, &s_ctx->wifi_snap);
            }
            lv_obj_remove_flag(s_panel, LV_OBJ_FLAG_HIDDEN);
            lv_obj_move_foreground(s_panel);
        }
    }

    int32_t target_y = offset_y - UI_H;
    if (lv_obj_get_y(s_panel) != target_y) {
        lv_obj_set_y(s_panel, target_y);
    }
}

void ui_shade_open(bool animate) {
    if (!s_panel) {
        return;
    }
    bool was_hidden = lv_obj_has_flag(s_panel, LV_OBJ_FLAG_HIDDEN);
    s_open = true;
    s_dragging = false;

    if (was_hidden) {
        lv_obj_remove_flag(s_panel, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_panel);
    }

    if (s_ctx) {
        ui_shade_update(&s_ctx->hw, &s_ctx->wifi_snap);
        if (s_ctx->input) {
            hal_input_set_shade_state(s_ctx->input, true, ui_manager_has_modal());
        }
    }

    int32_t cur_y = lv_obj_get_y(s_panel);
    if (was_hidden || cur_y >= 0) {
        cur_y = -UI_H;
        lv_obj_set_y(s_panel, cur_y);
    }

    if (animate) {
        uint32_t ms = calc_slide_ms(cur_y, 0, 75, 175);
        ui_anim_slide_y(s_panel, cur_y, 0, ms, false, NULL, NULL);
    } else {
        lv_anim_delete(s_panel, NULL);
        lv_obj_set_y(s_panel, 0);
    }
}

void ui_shade_close(bool animate) {
    if (!s_panel) {
        return;
    }
    s_open = false;
    s_dragging = false;
    if (s_ctx && s_ctx->input) {
        hal_input_set_shade_state(s_ctx->input, false, ui_manager_has_modal());
    }

    if (animate) {
        int32_t cur_y = lv_obj_get_y(s_panel);
        uint32_t ms = calc_slide_ms(cur_y, -UI_H, 70, 155);
        ui_anim_slide_y(s_panel, cur_y, -UI_H, ms, false, on_close_done, NULL);
    } else {
        lv_anim_delete(s_panel, NULL);
        lv_obj_set_y(s_panel, -UI_H);
        lv_obj_add_flag(s_panel, LV_OBJ_FLAG_HIDDEN);
    }
}

bool ui_shade_is_open(void) {
    return s_open;
}

void ui_shade_update(const a7_hw_state_t *hw, const a7_wifi_snapshot_t *wifi) {
    if (!hw || !wifi || !s_panel) {
        return;
    }

    s_syncing = true;

    time_t now_t = time(NULL);
    struct tm tm_now;
    char tbuf[16] = "00:00";
    if (localtime_r(&now_t, &tm_now) != NULL) {
        snprintf(tbuf, sizeof(tbuf), "%02d:%02d", tm_now.tm_hour, tm_now.tm_min);
    }
    if (wifi->status.connected && wifi->status.ip[0] != '\0') {
        lv_label_set_text_fmt(s_hdr_info, "%s · %s · %d%%",
                              tbuf, wifi->status.ip, hw->bat.capacity_pct);
    } else {
        lv_label_set_text_fmt(s_hdr_info, "%s · 未联网 · %d%%",
                              tbuf, hw->bat.capacity_pct);
    }

    sync_idle_and_anim_pills();

    if (s_bright_sl && !lv_obj_has_state(s_bright_sl, LV_STATE_PRESSED)) {
        lv_slider_set_value(s_bright_sl, hw->brightness, LV_ANIM_OFF);
        lv_label_set_text_fmt(s_bright_val, "%d", hw->brightness);
    }
    if (s_vol_sl && !lv_obj_has_state(s_vol_sl, LV_STATE_PRESSED)) {
        lv_slider_set_value(s_vol_sl, hw->volume, LV_ANIM_OFF);
        lv_label_set_text_fmt(s_vol_val, "%d/30", hw->volume);
    }
    sync_led_switch_ui(a7_scanner_get_led() > 0);

    s_wifi_on = wifi->radio_enabled;
    s_adb_on = hw->adb_running;
    s_ssh_on = hw->ssh_running;
    bool log_on = a7_log_is_enabled();

    const char *wsub = s_wifi_on
                           ? ((wifi->status.connected && wifi->status.ssid[0]) ? "已连" : "已开")
                           : "已关";
    apply_tile_style(&s_t_wifi, s_wifi_on, wsub);
    apply_tile_style(&s_t_adb, s_adb_on, s_adb_on ? "在线" : "已关");
    apply_tile_style(&s_t_ssh, s_ssh_on, s_ssh_on ? "在线" : "已关");
    apply_tile_style(&s_t_log, log_on, log_on ? "已开" : "已关");
    apply_tile_style(&s_t_scan, false, "实时预览");
    apply_tile_style(&s_t_shot, false, "存PPM");

    s_syncing = false;
}
