#include "ui/ui_manager.h"
#include "ui/ui_theme.h"
#include "sys_log.h"

#include <stdio.h>

typedef struct {
    lv_obj_t *btn;
    lv_obj_t *icon_lbl;
    lv_obj_t *title_lbl;
    lv_obj_t *sub_lbl;
    uint32_t active_hex;
} ctrl_tile_t;

static a7_ui_ctx_t *s_ctx = NULL;
static bool s_syncing = false;

static lv_obj_t *s_bright_slider = NULL;
static lv_obj_t *s_bright_val = NULL;
static lv_obj_t *s_vol_slider = NULL;
static lv_obj_t *s_vol_val = NULL;
static lv_obj_t *s_idle_lbl = NULL;

static ctrl_tile_t s_tile_wifi;
static ctrl_tile_t s_tile_adb;
static ctrl_tile_t s_tile_ssh;
static ctrl_tile_t s_tile_log;

static bool s_wifi_on = true;
static bool s_adb_on = false;
static bool s_ssh_on = false;

static void update_idle_label(int sec) {
    if (!s_idle_lbl) {
        return;
    }
    if (sec <= 0) {
        lv_label_set_text(s_idle_lbl, "自动息屏 · 永不");
    } else {
        lv_label_set_text_fmt(s_idle_lbl, "自动息屏 · %d秒", sec);
    }
}

static void apply_tile_state(ctrl_tile_t *t, bool active, const char *sub_txt) {
    if (!t || !t->btn) {
        return;
    }
    if (active) {
        lv_obj_set_style_bg_color(t->btn, UI_COLOR(t->active_hex), 0);
        lv_obj_set_style_bg_opa(t->btn, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_opa(t->btn, LV_OPA_80, LV_STATE_PRESSED);
        lv_obj_set_style_text_color(t->icon_lbl, UI_COLOR(UI_COL_TEXT), 0);
        lv_obj_set_style_text_color(t->title_lbl, UI_COLOR(UI_COL_TEXT), 0);
        lv_obj_set_style_text_color(t->sub_lbl, UI_COLOR(UI_COL_TEXT), 0);
        lv_obj_set_style_text_opa(t->sub_lbl, LV_OPA_90, 0);
    } else {
        lv_obj_set_style_bg_color(t->btn, UI_COLOR(UI_COL_SURFACE), 0);
        lv_obj_set_style_bg_opa(t->btn, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(t->btn, UI_COLOR(UI_COL_SURFACE_HI),
                                  LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(t->btn, LV_OPA_COVER, LV_STATE_PRESSED);
        lv_obj_set_style_text_color(t->icon_lbl, UI_COLOR(UI_COL_MUTED), 0);
        lv_obj_set_style_text_color(t->title_lbl, UI_COLOR(UI_COL_TEXT), 0);
        lv_obj_set_style_text_color(t->sub_lbl, UI_COLOR(UI_COL_DIM), 0);
        lv_obj_set_style_text_opa(t->sub_lbl, LV_OPA_COVER, 0);
    }
    lv_label_set_text(t->sub_lbl, sub_txt ? sub_txt : (active ? "已开" : "已关"));
}

static void on_bright_changed(lv_event_t *e) {
    if (s_syncing) {
        return;
    }
    lv_obj_t *sl = lv_event_get_target_obj(e);
    int val = (int)lv_slider_get_value(sl);
    lv_label_set_text_fmt(s_bright_val, "%d", val);
    (void)sys_hw_set_brightness(val);
}

static void on_vol_changed(lv_event_t *e) {
    if (s_syncing) {
        return;
    }
    lv_obj_t *sl = lv_event_get_target_obj(e);
    int val = (int)lv_slider_get_value(sl);
    lv_label_set_text_fmt(s_vol_val, "%d/30", val);
}

static void on_vol_released(lv_event_t *e) {
    if (s_syncing) {
        return;
    }
    lv_obj_t *sl = lv_event_get_target_obj(e);
    int val = (int)lv_slider_get_value(sl);
    lv_label_set_text_fmt(s_vol_val, "%d/30", val);
    (void)sys_hw_set_volume(val);
}

static void on_idle_clicked(lv_event_t *e) {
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
    update_idle_label(s_ctx->idle_timeout_sec);
}

static void on_tile_wifi_clicked(lv_event_t *e) {
    (void)e;
    if (!s_ctx || !s_ctx->wifi) {
        return;
    }
    s_wifi_on = !s_wifi_on;
    sys_wifi_request_toggle(s_ctx->wifi, s_wifi_on);
    apply_tile_state(&s_tile_wifi, s_wifi_on, s_wifi_on ? "已开" : "已关");
}

static void on_tile_adb_clicked(lv_event_t *e) {
    (void)e;
    (void)sys_hw_set_adb(!s_adb_on);
    ui_manager_refresh_now();
}

static void on_tile_ssh_clicked(lv_event_t *e) {
    (void)e;
    (void)sys_hw_set_ssh(!s_ssh_on);
    ui_manager_refresh_now();
}

static void on_tile_log_clicked(lv_event_t *e) {
    (void)e;
    bool next = !a7_log_is_enabled();
    (void)a7_log_set_enabled(next);
    ui_manager_refresh_now();
}

/* Signature HyperOS full-height capsule slider (294x40, radius=20) */
static lv_obj_t *create_capsule_slider(lv_obj_t *parent,
                                       const char *name,
                                       const char *init_val,
                                       uint32_t fill_hex,
                                       int32_t min_v,
                                       int32_t max_v,
                                       int32_t cur_v,
                                       lv_obj_t **out_val_lbl) {
    lv_obj_t *sl = lv_slider_create(parent);
    lv_obj_set_size(sl, 294, 40);
    lv_slider_set_range(sl, min_v, max_v);
    lv_slider_set_value(sl, cur_v, LV_ANIM_OFF);

    lv_obj_set_style_bg_color(sl, UI_COLOR(UI_COL_SURFACE), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(sl, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(sl, 20, LV_PART_MAIN);
    lv_obj_set_style_border_width(sl, 0, LV_PART_MAIN);
    lv_obj_set_style_outline_width(sl, 0, LV_PART_MAIN);
    lv_obj_set_style_shadow_width(sl, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(sl, 0, LV_PART_MAIN);
    lv_obj_set_style_clip_corner(sl, true, LV_PART_MAIN);

    lv_obj_set_style_bg_color(sl, UI_COLOR(fill_hex), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(sl, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_radius(sl, 20, LV_PART_INDICATOR);

    /* Invisible zero-size knob so dragging anywhere fills the capsule */
    lv_obj_set_style_bg_opa(sl, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_set_style_border_width(sl, 0, LV_PART_KNOB);
    lv_obj_set_style_shadow_width(sl, 0, LV_PART_KNOB);
    lv_obj_set_style_pad_all(sl, 0, LV_PART_KNOB);

    lv_obj_t *left_lbl = lv_label_create(sl);
    lv_label_set_text(left_lbl, name);
    lv_obj_set_style_text_font(left_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(left_lbl, UI_COLOR(UI_COL_TEXT), 0);
    lv_obj_remove_flag(left_lbl, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(left_lbl, LV_ALIGN_LEFT_MID, 14, 0);

    lv_obj_t *right_lbl = lv_label_create(sl);
    lv_label_set_text(right_lbl, init_val);
    lv_obj_set_style_text_font(right_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(right_lbl, UI_COLOR(UI_COL_TEXT), 0);
    lv_obj_remove_flag(right_lbl, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(right_lbl, LV_ALIGN_RIGHT_MID, -14, 0);

    if (out_val_lbl) {
        *out_val_lbl = right_lbl;
    }
    return sl;
}

static void create_toggle_tile(lv_obj_t *parent,
                               ctrl_tile_t *out,
                               const char *icon,
                               const char *title,
                               uint32_t active_hex,
                               lv_event_cb_t cb) {
    out->active_hex = active_hex;

    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_size(btn, 155, 62);
    ui_style_card(btn, 18);
    lv_obj_set_style_pad_hor(btn, 12, 0);
    lv_obj_set_style_pad_ver(btn, 8, 0);
    lv_obj_set_flex_flow(btn, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(btn, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(btn, 10, 0);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *ico = lv_label_create(btn);
    lv_label_set_text(ico, icon);
    lv_obj_set_style_text_font(ico, UI_FONT_18, 0);
    lv_obj_set_style_text_color(ico, UI_COLOR(UI_COL_MUTED), 0);
    lv_obj_remove_flag(ico, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *col = lv_obj_create(btn);
    ui_style_clear_container(col);
    lv_obj_remove_flag(col, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(col, 100, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(col, 2, 0);

    lv_obj_t *t_lbl = lv_label_create(col);
    lv_label_set_text(t_lbl, title);
    lv_label_set_long_mode(t_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_width(t_lbl, 100);
    lv_obj_set_style_text_font(t_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(t_lbl, UI_COLOR(UI_COL_TEXT), 0);

    lv_obj_t *s_lbl = lv_label_create(col);
    lv_label_set_text(s_lbl, "已关");
    lv_label_set_long_mode(s_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_width(s_lbl, 100);
    lv_obj_set_style_text_font(s_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_lbl, UI_COLOR(UI_COL_DIM), 0);

    out->btn = btn;
    out->icon_lbl = ico;
    out->title_lbl = t_lbl;
    out->sub_lbl = s_lbl;
}

lv_obj_t *ui_controls_create(lv_obj_t *parent, a7_ui_ctx_t *ctx) {
    s_ctx = ctx;

    lv_obj_t *page = lv_obj_create(parent);
    ui_style_clear_container(page);
    lv_obj_set_pos(page, 0, 0);
    lv_obj_set_size(page, UI_W, UI_CONTENT_H);
    lv_obj_set_style_pad_hor(page, 10, 0);
    lv_obj_set_style_pad_ver(page, 6, 0);
    lv_obj_set_style_pad_column(page, 8, 0);
    lv_obj_set_flex_flow(page, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(page, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);

    /* Left container (294x132): Brightness capsule, Volume capsule, Idle pill */
    lv_obj_t *left = lv_obj_create(page);
    ui_style_clear_container(left);
    lv_obj_set_size(left, 294, 132);
    lv_obj_set_flex_flow(left, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(left, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(left, 8, 0);

    s_bright_slider = create_capsule_slider(left, "亮度", "128",
                                            UI_COL_BLUE, 10, 255, 128,
                                            &s_bright_val);
    lv_obj_add_event_cb(s_bright_slider, on_bright_changed,
                        LV_EVENT_VALUE_CHANGED, NULL);

    s_vol_slider = create_capsule_slider(left, "音量", "0/30",
                                         UI_COL_ORANGE, 0, 30, 0,
                                         &s_vol_val);
    lv_obj_add_event_cb(s_vol_slider, on_vol_changed,
                        LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(s_vol_slider, on_vol_released,
                        LV_EVENT_RELEASED, NULL);

    lv_obj_t *idle_btn = lv_button_create(left);
    lv_obj_set_size(idle_btn, 294, 34);
    ui_style_card(idle_btn, 17);
    lv_obj_add_event_cb(idle_btn, on_idle_clicked, LV_EVENT_CLICKED, NULL);
    s_idle_lbl = lv_label_create(idle_btn);
    lv_obj_set_style_text_font(s_idle_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_idle_lbl, UI_COLOR(UI_COL_TEXT), 0);
    lv_obj_center(s_idle_lbl);
    update_idle_label(ctx ? ctx->idle_timeout_sec : 60);

    /* Right container (318x132): 2x2 HyperOS toggle tiles */
    lv_obj_t *right = lv_obj_create(page);
    ui_style_clear_container(right);
    lv_obj_set_size(right, 318, 132);
    lv_obj_set_flex_flow(right, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(right, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(right, 8, 0);

    lv_obj_t *row1 = lv_obj_create(right);
    ui_style_clear_container(row1);
    lv_obj_set_size(row1, 318, 62);
    lv_obj_set_flex_flow(row1, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row1, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row1, 8, 0);

    create_toggle_tile(row1, &s_tile_wifi, LV_SYMBOL_WIFI, "Wi-Fi",
                       UI_COL_BLUE, on_tile_wifi_clicked);
    create_toggle_tile(row1, &s_tile_adb, LV_SYMBOL_USB, "USB ADB",
                       UI_COL_GREEN, on_tile_adb_clicked);

    lv_obj_t *row2 = lv_obj_create(right);
    ui_style_clear_container(row2);
    lv_obj_set_size(row2, 318, 62);
    lv_obj_set_flex_flow(row2, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row2, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row2, 8, 0);

    create_toggle_tile(row2, &s_tile_ssh, LV_SYMBOL_KEYBOARD, "SSH 调试",
                       UI_COL_INDIGO, on_tile_ssh_clicked);
    create_toggle_tile(row2, &s_tile_log, LV_SYMBOL_FILE, "调试日志",
                       UI_COL_ORANGE, on_tile_log_clicked);

    return page;
}

void ui_controls_update(const a7_hw_state_t *hw, const a7_wifi_snapshot_t *wifi) {
    if (!hw || !wifi || !s_bright_slider) {
        return;
    }

    s_syncing = true;

    if (!lv_obj_has_state(s_bright_slider, LV_STATE_PRESSED)) {
        lv_slider_set_value(s_bright_slider, hw->brightness, LV_ANIM_OFF);
        lv_label_set_text_fmt(s_bright_val, "%d", hw->brightness);
    }

    if (!lv_obj_has_state(s_vol_slider, LV_STATE_PRESSED)) {
        lv_slider_set_value(s_vol_slider, hw->volume, LV_ANIM_OFF);
        lv_label_set_text_fmt(s_vol_val, "%d/30", hw->volume);
    }

    if (s_ctx) {
        update_idle_label(s_ctx->idle_timeout_sec);
    }

    s_wifi_on = wifi->radio_enabled;
    s_adb_on = hw->adb_running;
    s_ssh_on = hw->ssh_running;
    bool log_on = a7_log_is_enabled();

    const char *wifi_sub = "已关";
    if (s_wifi_on) {
        if (wifi->status.connected && wifi->status.ssid[0] != '\0') {
            wifi_sub = "已连";
        } else {
            wifi_sub = "已开";
        }
    }

    apply_tile_state(&s_tile_wifi, s_wifi_on, wifi_sub);
    apply_tile_state(&s_tile_adb, s_adb_on, s_adb_on ? "在线" : "已关");
    apply_tile_state(&s_tile_ssh, s_ssh_on, s_ssh_on ? "在线" : "已关");
    apply_tile_state(&s_tile_log, log_on, log_on ? "已开" : "已关");

    s_syncing = false;
}
