#include "ui/ui_manager.h"
#include "ui/ui_theme.h"

#include <stdio.h>

static a7_ui_ctx_t *s_ctx = NULL;
static bool s_syncing = false;

static lv_obj_t *s_bright_lbl = NULL;
static lv_obj_t *s_bright_slider = NULL;
static lv_obj_t *s_vol_lbl = NULL;
static lv_obj_t *s_vol_slider = NULL;
static lv_obj_t *s_idle_lbl = NULL;

static lv_obj_t *s_sw_wifi = NULL;
static lv_obj_t *s_sw_adb = NULL;
static lv_obj_t *s_sw_ssh = NULL;
static lv_obj_t *s_ssh_hint = NULL;

static void update_idle_label(int sec) {
    if (!s_idle_lbl) {
        return;
    }
    if (sec <= 0) {
        lv_label_set_text(s_idle_lbl, "自动息屏: 永不");
    } else {
        lv_label_set_text_fmt(s_idle_lbl, "自动息屏: %d秒", sec);
    }
}

static void on_bright_changed(lv_event_t *e) {
    if (s_syncing) {
        return;
    }
    lv_obj_t *sl = lv_event_get_target_obj(e);
    int val = (int)lv_slider_get_value(sl);
    lv_label_set_text_fmt(s_bright_lbl, "亮度: %d", val);
    (void)sys_hw_set_brightness(val);
}

static void on_vol_changed(lv_event_t *e) {
    if (s_syncing) {
        return;
    }
    lv_obj_t *sl = lv_event_get_target_obj(e);
    int val = (int)lv_slider_get_value(sl);
    lv_label_set_text_fmt(s_vol_lbl, "音量: %d/30", val);
}

static void on_vol_released(lv_event_t *e) {
    if (s_syncing) {
        return;
    }
    lv_obj_t *sl = lv_event_get_target_obj(e);
    int val = (int)lv_slider_get_value(sl);
    lv_label_set_text_fmt(s_vol_lbl, "音量: %d/30", val);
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

static void on_wifi_toggled(lv_event_t *e) {
    if (s_syncing || !s_ctx || !s_ctx->wifi) {
        return;
    }
    lv_obj_t *sw = lv_event_get_target_obj(e);
    bool checked = lv_obj_has_state(sw, LV_STATE_CHECKED);
    sys_wifi_request_toggle(s_ctx->wifi, checked);
}

static void on_adb_toggled(lv_event_t *e) {
    if (s_syncing) {
        return;
    }
    lv_obj_t *sw = lv_event_get_target_obj(e);
    bool checked = lv_obj_has_state(sw, LV_STATE_CHECKED);
    (void)sys_hw_set_adb(checked);
    ui_manager_refresh_now();
}

static void on_ssh_toggled(lv_event_t *e) {
    if (s_syncing) {
        return;
    }
    lv_obj_t *sw = lv_event_get_target_obj(e);
    bool checked = lv_obj_has_state(sw, LV_STATE_CHECKED);
    (void)sys_hw_set_ssh(checked);
    ui_manager_refresh_now();
}

static void style_slider(lv_obj_t *sl, uint32_t ind_hex) {
    lv_obj_set_size(sl, 280, 14);
    lv_obj_set_style_bg_color(sl, UI_COLOR(UI_COL_TRACK), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(sl, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(sl, 7, LV_PART_MAIN);

    lv_obj_set_style_bg_color(sl, UI_COLOR(ind_hex), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(sl, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_radius(sl, 7, LV_PART_INDICATOR);

    lv_obj_set_style_bg_color(sl, UI_COLOR(UI_COL_TEXT), LV_PART_KNOB);
    lv_obj_set_style_bg_opa(sl, LV_OPA_COVER, LV_PART_KNOB);
    lv_obj_set_style_pad_all(sl, 5, LV_PART_KNOB);
    lv_obj_set_style_radius(sl, LV_RADIUS_CIRCLE, LV_PART_KNOB);
    lv_obj_set_style_shadow_width(sl, 0, LV_PART_KNOB);
}

static lv_obj_t *create_switch_row(lv_obj_t *parent, const char *label_txt,
                                   lv_event_cb_t cb) {
    lv_obj_t *row = lv_obj_create(parent);
    ui_style_clear_container(row);
    lv_obj_set_size(row, 282, 26);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *lbl = lv_label_create(row);
    lv_label_set_text(lbl, label_txt);
    lv_obj_set_style_text_font(lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(lbl, UI_COLOR(UI_COL_TEXT), 0);

    lv_obj_t *sw = lv_switch_create(row);
    lv_obj_set_size(sw, 48, 24);
    lv_obj_set_style_bg_color(sw, UI_COLOR(UI_COL_SLATE), LV_PART_MAIN);
    lv_obj_set_style_bg_color(sw, UI_COLOR(UI_COL_GREEN),
                              LV_PART_INDICATOR | LV_STATE_CHECKED);
    lv_obj_set_style_bg_color(sw, UI_COLOR(UI_COL_TEXT), LV_PART_KNOB);
    lv_obj_add_event_cb(sw, cb, LV_EVENT_VALUE_CHANGED, NULL);

    return sw;
}

static void sync_switch(lv_obj_t *sw, bool on) {
    if (!sw) {
        return;
    }
    if (on) {
        lv_obj_add_state(sw, LV_STATE_CHECKED);
    } else {
        lv_obj_remove_state(sw, LV_STATE_CHECKED);
    }
}

lv_obj_t *ui_controls_create(lv_obj_t *parent, a7_ui_ctx_t *ctx) {
    s_ctx = ctx;

    lv_obj_t *page = lv_obj_create(parent);
    ui_style_clear_container(page);
    lv_obj_set_pos(page, 0, 0);
    lv_obj_set_size(page, UI_W, UI_CONTENT_H);
    lv_obj_set_style_pad_hor(page, 7, 0);
    lv_obj_set_style_pad_ver(page, 7, 0);
    lv_obj_set_style_pad_column(page, 10, 0);
    lv_obj_set_flex_flow(page, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(page, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);

    /* Left card: Brightness, Volume, Idle Timeout (308x132) */
    lv_obj_t *left = lv_obj_create(page);
    ui_style_card(left, 10);
    lv_obj_remove_flag(left, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(left, 308, 132);
    lv_obj_set_style_pad_hor(left, 12, 0);
    lv_obj_set_style_pad_ver(left, 7, 0);
    lv_obj_set_flex_flow(left, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(left, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    s_bright_lbl = lv_label_create(left);
    lv_label_set_text(s_bright_lbl, "亮度: 128");
    lv_obj_set_style_text_font(s_bright_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_bright_lbl, UI_COLOR(UI_COL_TEXT), 0);

    s_bright_slider = lv_slider_create(left);
    lv_slider_set_range(s_bright_slider, 10, 255);
    lv_slider_set_value(s_bright_slider, 128, LV_ANIM_OFF);
    style_slider(s_bright_slider, UI_COL_CYAN);
    lv_obj_add_event_cb(s_bright_slider, on_bright_changed,
                        LV_EVENT_VALUE_CHANGED, NULL);

    s_vol_lbl = lv_label_create(left);
    lv_label_set_text(s_vol_lbl, "音量: 0/30");
    lv_obj_set_style_text_font(s_vol_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_vol_lbl, UI_COLOR(UI_COL_TEXT), 0);

    s_vol_slider = lv_slider_create(left);
    lv_slider_set_range(s_vol_slider, 0, 30);
    lv_slider_set_value(s_vol_slider, 0, LV_ANIM_OFF);
    style_slider(s_vol_slider, UI_COL_AMBER);
    lv_obj_add_event_cb(s_vol_slider, on_vol_changed,
                        LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(s_vol_slider, on_vol_released,
                        LV_EVENT_RELEASED, NULL);

    lv_obj_t *idle_btn = lv_button_create(left);
    lv_obj_set_size(idle_btn, 282, 26);
    ui_style_button(idle_btn, UI_COL_SLATE_DARK, UI_COL_TEXT, 6);
    lv_obj_set_style_border_color(idle_btn, UI_COLOR(UI_COL_CARD_BORDER), 0);
    lv_obj_set_style_border_width(idle_btn, 1, 0);
    lv_obj_add_event_cb(idle_btn, on_idle_clicked, LV_EVENT_CLICKED, NULL);
    s_idle_lbl = lv_label_create(idle_btn);
    lv_obj_center(s_idle_lbl);
    update_idle_label(ctx ? ctx->idle_timeout_sec : 60);

    /* Right card: Switches & SSH hint (308x132) */
    lv_obj_t *right = lv_obj_create(page);
    ui_style_card(right, 10);
    lv_obj_remove_flag(right, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(right, 308, 132);
    lv_obj_set_style_pad_hor(right, 12, 0);
    lv_obj_set_style_pad_ver(right, 8, 0);
    lv_obj_set_flex_flow(right, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(right, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    s_sw_wifi = create_switch_row(right, "Wi-Fi 无线", on_wifi_toggled);
    s_sw_adb = create_switch_row(right, "USB ADB", on_adb_toggled);
    s_sw_ssh = create_switch_row(right, "Dropbear SSH", on_ssh_toggled);

    s_ssh_hint = lv_label_create(right);
    lv_label_set_text(s_ssh_hint, "SSH 服务已关闭");
    lv_label_set_long_mode(s_ssh_hint, LV_LABEL_LONG_DOT);
    lv_obj_set_width(s_ssh_hint, 282);
    lv_obj_set_style_text_font(s_ssh_hint, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_ssh_hint, UI_COLOR(UI_COL_TEXT_DIM), 0);

    return page;
}

void ui_controls_update(const a7_hw_state_t *hw, const a7_wifi_snapshot_t *wifi) {
    if (!hw || !wifi || !s_bright_slider) {
        return;
    }

    s_syncing = true;

    if (!lv_obj_has_state(s_bright_slider, LV_STATE_PRESSED)) {
        lv_slider_set_value(s_bright_slider, hw->brightness, LV_ANIM_OFF);
        lv_label_set_text_fmt(s_bright_lbl, "亮度: %d", hw->brightness);
    }

    if (!lv_obj_has_state(s_vol_slider, LV_STATE_PRESSED)) {
        lv_slider_set_value(s_vol_slider, hw->volume, LV_ANIM_OFF);
        lv_label_set_text_fmt(s_vol_lbl, "音量: %d/30", hw->volume);
    }

    if (s_ctx) {
        update_idle_label(s_ctx->idle_timeout_sec);
    }

    sync_switch(s_sw_wifi, wifi->radio_enabled);
    sync_switch(s_sw_adb, hw->adb_running);
    sync_switch(s_sw_ssh, hw->ssh_running);

    s_syncing = false;

    if (hw->ssh_running && wifi->status.connected && wifi->status.ip[0] != '\0') {
        lv_label_set_text_fmt(s_ssh_hint, "ssh root@%s", wifi->status.ip);
        lv_obj_set_style_text_color(s_ssh_hint, UI_COLOR(UI_COL_CYAN), 0);
    } else if (hw->ssh_running) {
        lv_label_set_text(s_ssh_hint, "SSH 已开启 (等待连接网络)");
        lv_obj_set_style_text_color(s_ssh_hint, UI_COLOR(UI_COL_AMBER), 0);
    } else {
        lv_label_set_text(s_ssh_hint, "SSH 服务已关闭");
        lv_obj_set_style_text_color(s_ssh_hint, UI_COLOR(UI_COL_TEXT_DIM), 0);
    }
}
