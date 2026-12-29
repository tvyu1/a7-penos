/*
 * A7-PenOS HyperOS-Style Wake Lock Screen Overlay (640x172 RGB565)
 *
 * Pure C11, zero <ctype.h>, lightweight static widgets on lv_layer_top().
 * Displays large HH:MM clock, Chinese date/weekday, battery/charging pill,
 * Wi-Fi status pill, and a one-tap / swipe-friendly unlock bar.
 */
#include "ui/ui_lockscreen.h"
#include "ui/ui_anim.h"
#include "ui/ui_theme.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

static lv_obj_t *s_root = NULL;
static lv_obj_t *s_time_lbl = NULL;
static lv_obj_t *s_date_lbl = NULL;
static lv_obj_t *s_bat_lbl = NULL;
static lv_obj_t *s_wifi_lbl = NULL;
static bool      s_visible = false;

static const char *k_weekdays[7] = {
    "星期日", "星期一", "星期二", "星期三", "星期四", "星期五", "星期六"
};

static void on_unlock_clicked(lv_event_t *e) {
    (void)e;
    ui_lockscreen_hide();
}

void ui_lockscreen_init(lv_obj_t *layer) {
    if (!layer || s_root) return;

    s_root = lv_obj_create(layer);
    ui_style_clear_container(s_root);
    lv_obj_set_pos(s_root, 0, 0);
    lv_obj_set_size(s_root, UI_W, UI_H);
    lv_obj_set_style_bg_color(s_root, UI_COLOR(0x06080Du), 0);
    lv_obj_set_style_bg_opa(s_root, LV_OPA_COVER, 0);
    lv_obj_add_flag(s_root, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_root, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(s_root, on_unlock_clicked, LV_EVENT_CLICKED, NULL);

    /* Subtle top accent bar */
    lv_obj_t *hdr = lv_obj_create(s_root);
    ui_style_clear_container(hdr);
    lv_obj_set_pos(hdr, 14, 8);
    lv_obj_set_size(hdr, UI_W - 28, 22);

    lv_obj_t *brand = lv_label_create(hdr);
    lv_label_set_text(brand, "A7-PenOS v2.1");
    lv_obj_set_style_text_font(brand, UI_FONT_14, 0);
    lv_obj_set_style_text_color(brand, UI_COLOR(UI_COL_BLUE), 0);
    lv_obj_align(brand, LV_ALIGN_LEFT_MID, 0, 0);

    s_wifi_lbl = lv_label_create(hdr);
    lv_label_set_text(s_wifi_lbl, "Wi-Fi 未连接");
    lv_obj_set_width(s_wifi_lbl, 260);
    lv_label_set_long_mode(s_wifi_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(s_wifi_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_wifi_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_wifi_lbl, UI_COLOR(UI_COL_MUTED), 0);
    lv_obj_align(s_wifi_lbl, LV_ALIGN_CENTER, 0, 0);

    s_bat_lbl = lv_label_create(hdr);
    lv_label_set_text(s_bat_lbl, "电量 --%");
    lv_obj_set_style_text_font(s_bat_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_bat_lbl, UI_COLOR(UI_COL_GREEN), 0);
    lv_obj_align(s_bat_lbl, LV_ALIGN_RIGHT_MID, 0, 0);

    /* Left-center hero clock card */
    lv_obj_t *left = lv_obj_create(s_root);
    ui_style_card(left, 18);
    lv_obj_remove_flag(left, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(left, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(left, 14, 36);
    lv_obj_set_size(left, 392, 124);
    lv_obj_set_style_pad_all(left, 0, 0);
    lv_obj_set_style_bg_color(left, UI_COLOR(0x141822u), 0);

    s_time_lbl = lv_label_create(left);
    lv_label_set_text(s_time_lbl, "12:00");
    lv_obj_set_style_text_font(s_time_lbl, &lv_font_montserrat_22, 0);
    lv_obj_set_style_text_color(s_time_lbl, UI_COLOR(UI_COL_TEXT), 0);
    lv_obj_set_style_transform_scale(s_time_lbl, 640, 0);
    lv_obj_set_style_transform_pivot_x(s_time_lbl, LV_PCT(50), 0);
    lv_obj_set_style_transform_pivot_y(s_time_lbl, LV_PCT(50), 0);
    lv_obj_align(s_time_lbl, LV_ALIGN_CENTER, 0, -16);

    s_date_lbl = lv_label_create(left);
    lv_label_set_text(s_date_lbl, "2026年12月29日 星期二");
    lv_obj_set_style_text_font(s_date_lbl, UI_FONT_18, 0);
    lv_obj_set_style_text_color(s_date_lbl, UI_COLOR(UI_COL_MUTED), 0);
    lv_obj_align(s_date_lbl, LV_ALIGN_BOTTOM_MID, 0, -14);

    /* Right unlock panel */
    lv_obj_t *right = lv_obj_create(s_root);
    ui_style_card(right, 18);
    lv_obj_remove_flag(right, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(right, 416, 36);
    lv_obj_set_size(right, 210, 124);
    lv_obj_set_style_pad_all(right, 0, 0);
    lv_obj_set_style_bg_color(right, UI_COLOR(0x141822u), 0);
    lv_obj_add_flag(right, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(right, on_unlock_clicked, LV_EVENT_CLICKED, NULL);

    lv_obj_t *hint = lv_label_create(right);
    lv_label_set_text(hint, "已锁定 · 轻触唤醒桌面");
    lv_obj_set_style_text_font(hint, UI_FONT_14, 0);
    lv_obj_set_style_text_color(hint, UI_COLOR(UI_COL_MUTED), 0);
    lv_obj_align(hint, LV_ALIGN_TOP_MID, 0, 22);

    lv_obj_t *ubtn = lv_button_create(right);
    lv_obj_set_size(ubtn, 174, 42);
    ui_style_button(ubtn, UI_COL_BLUE, UI_COL_TEXT, 21);
    ui_anim_bind_press_feedback(ubtn);
    lv_obj_align(ubtn, LV_ALIGN_BOTTOM_MID, 0, -20);
    lv_obj_add_event_cb(ubtn, on_unlock_clicked, LV_EVENT_CLICKED, NULL);

    lv_obj_t *ulbl = lv_label_create(ubtn);
    lv_label_set_text(ulbl, LV_SYMBOL_OK "  点击解锁");
    lv_obj_set_style_text_font(ulbl, UI_FONT_18, 0);
    lv_obj_set_style_text_color(ulbl, UI_COLOR(UI_COL_TEXT), 0);
    lv_obj_center(ulbl);
}

void ui_lockscreen_update(const a7_hw_state_t *hw, const a7_wifi_snapshot_t *wifi) {
    if (!s_root) return;

    time_t now_t = time(NULL);
    struct tm tm_now;
    if (localtime_r(&now_t, &tm_now) != NULL) {
        if (s_time_lbl) {
            lv_label_set_text_fmt(s_time_lbl, "%02d:%02d", tm_now.tm_hour, tm_now.tm_min);
        }
        if (s_date_lbl) {
            int wd = (tm_now.tm_wday >= 0 && tm_now.tm_wday < 7) ? tm_now.tm_wday : 0;
            lv_label_set_text_fmt(s_date_lbl, "%04d年%02d月%02d日 %s",
                                  tm_now.tm_year + 1900, tm_now.tm_mon + 1, tm_now.tm_mday,
                                  k_weekdays[wd]);
        }
    }

    if (hw && s_bat_lbl) {
        int pct = hw->bat.capacity_pct;
        uint32_t col = hw->bat.charging ? UI_COL_GREEN :
                       (pct <= 10 ? UI_COL_RED : (pct <= 25 ? UI_COL_ORANGE : UI_COL_GREEN));
        lv_obj_set_style_text_color(s_bat_lbl, UI_COLOR(col), 0);
        if (hw->bat.charging) {
            lv_label_set_text_fmt(s_bat_lbl, "充电中 %d%%", pct);
        } else {
            lv_label_set_text_fmt(s_bat_lbl, "电量 %d%%", pct);
        }
    }

    if (wifi && s_wifi_lbl) {
        if (wifi->status.connected && wifi->status.ssid[0]) {
            lv_obj_set_style_text_color(s_wifi_lbl, UI_COLOR(UI_COL_GREEN), 0);
            lv_label_set_text_fmt(s_wifi_lbl, LV_SYMBOL_WIFI " %s", wifi->status.ssid);
        } else {
            lv_obj_set_style_text_color(s_wifi_lbl, UI_COLOR(UI_COL_MUTED), 0);
            lv_label_set_text(s_wifi_lbl, "Wi-Fi 未连接");
        }
    }
}

void ui_lockscreen_show(const a7_hw_state_t *hw, const a7_wifi_snapshot_t *wifi) {
    if (!s_root) return;
    ui_lockscreen_update(hw, wifi);
    lv_obj_remove_flag(s_root, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_root);
    s_visible = true;
}

void ui_lockscreen_hide(void) {
    if (!s_root) return;
    lv_obj_add_flag(s_root, LV_OBJ_FLAG_HIDDEN);
    s_visible = false;
}

bool ui_lockscreen_is_visible(void) {
    return s_visible;
}
