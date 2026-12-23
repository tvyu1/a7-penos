#include "ui/ui_manager.h"
#include "ui/ui_theme.h"

#include <stdio.h>

static a7_ui_ctx_t *s_ctx = NULL;
static lv_obj_t *s_mode_lbl = NULL;
static lv_obj_t *s_slot_lbl = NULL;
static lv_obj_t *s_lock_b_btn = NULL;

static void do_switch_stock(void *ud) {
    (void)ud;
    bool ok = sys_hw_switch_to_stock();
    if (ok && s_ctx && !s_ctx->hw.is_stage2) {
        ui_manager_request_exit();
    }
}

static void do_reboot(void *ud) {
    (void)ud;
    sys_hw_reboot();
}

static void do_poweroff(void *ud) {
    (void)ud;
    sys_hw_poweroff();
}

static void do_confirm_slot_b(void *ud) {
    (void)ud;
    (void)sys_hw_confirm_slot_b();
    ui_manager_refresh_now();
}

static void on_switch_stock_clicked(lv_event_t *e) {
    (void)e;
    const char *body = (s_ctx && s_ctx->hw.is_stage2)
                           ? "准备切换启动槽位到 A 槽原厂系统并重启。"
                           : "准备退出 A7OS 试用桌面并恢复原厂词典笔桌面。";
    ui_manager_confirm("切回原厂系统", body, "确认切换", false,
                       do_switch_stock, NULL);
}

static void on_reboot_clicked(lv_event_t *e) {
    (void)e;
    ui_manager_confirm("重启设备", "确定重启当前设备？", "确认重启", false,
                       do_reboot, NULL);
}

static void on_poweroff_clicked(lv_event_t *e) {
    (void)e;
    ui_manager_confirm("关机", "确定关闭设备电源？", "确认关机", true,
                       do_poweroff, NULL);
}

static void on_lock_slot_b_clicked(lv_event_t *e) {
    (void)e;
    ui_manager_confirm("确认锁定 B 槽",
                       "确认锁定 B 槽 A7OS 为启动成功并设为默认系统？",
                       "确认锁定", false, do_confirm_slot_b, NULL);
}

static lv_obj_t *create_action_btn(lv_obj_t *parent,
                                   const char *icon,
                                   const char *title,
                                   uint32_t bg_hex,
                                   uint32_t txt_hex,
                                   lv_event_cb_t cb) {
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_height(btn, 82);
    lv_obj_set_flex_grow(btn, 1);
    ui_style_button(btn, bg_hex, txt_hex, 10);
    lv_obj_set_flex_flow(btn, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(btn, 4, 0);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *ico = lv_label_create(btn);
    lv_label_set_text(ico, icon);
    lv_obj_set_style_text_font(ico, UI_FONT_18, 0);
    lv_obj_set_style_text_color(ico, UI_COLOR(txt_hex), 0);

    lv_obj_t *lbl = lv_label_create(btn);
    lv_label_set_text(lbl, title);
    lv_obj_set_style_text_font(lbl, UI_FONT_18, 0);
    lv_obj_set_style_text_color(lbl, UI_COLOR(txt_hex), 0);

    return btn;
}

lv_obj_t *ui_system_create(lv_obj_t *parent, a7_ui_ctx_t *ctx) {
    s_ctx = ctx;

    lv_obj_t *page = lv_obj_create(parent);
    ui_style_clear_container(page);
    lv_obj_set_pos(page, 0, 0);
    lv_obj_set_size(page, UI_W, UI_CONTENT_H);
    lv_obj_set_style_pad_all(page, 8, 0);
    lv_obj_set_style_pad_row(page, 10, 0);
    lv_obj_set_flex_flow(page, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(page, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);

    /* Top info banner (624x34) */
    lv_obj_t *banner = lv_obj_create(page);
    ui_style_card(banner, 8);
    lv_obj_remove_flag(banner, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(banner, 624, 34);
    lv_obj_set_style_pad_hor(banner, 12, 0);
    lv_obj_set_flex_flow(banner, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(banner, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    s_mode_lbl = lv_label_create(banner);
    lv_label_set_text(s_mode_lbl, "当前: A槽 试用模式 (安全)");
    lv_obj_set_style_text_font(s_mode_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_mode_lbl, UI_COLOR(UI_COL_TEXT), 0);

    s_slot_lbl = lv_label_create(banner);
    lv_label_set_text(s_slot_lbl, "");
    lv_obj_set_style_text_font(s_slot_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_slot_lbl, UI_COLOR(UI_COL_TEXT_DIM), 0);

    /* Action buttons row (624x86) */
    lv_obj_t *row = lv_obj_create(page);
    ui_style_clear_container(row);
    lv_obj_set_size(row, 624, 86);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 10, 0);

    (void)create_action_btn(row, LV_SYMBOL_LOOP, "切回原厂系统",
                            UI_COL_BLUE, UI_COL_TEXT, on_switch_stock_clicked);
    (void)create_action_btn(row, LV_SYMBOL_REFRESH, "重启设备",
                            UI_COL_SLATE, UI_COL_TEXT, on_reboot_clicked);
    (void)create_action_btn(row, LV_SYMBOL_POWER, "关机",
                            UI_COL_ROSE, UI_COL_TEXT, on_poweroff_clicked);

    s_lock_b_btn = create_action_btn(row, LV_SYMBOL_OK, "锁定 B 槽",
                                     UI_COL_GREEN, UI_COL_BG,
                                     on_lock_slot_b_clicked);
    lv_obj_add_flag(s_lock_b_btn, LV_OBJ_FLAG_HIDDEN);

    return page;
}

void ui_system_update(const a7_hw_state_t *hw, const a7_wifi_snapshot_t *wifi) {
    (void)wifi;
    if (!hw || !s_mode_lbl) {
        return;
    }

    if (hw->is_stage2) {
        lv_label_set_text(s_mode_lbl, "当前: B槽 双系统模式");
        lv_obj_set_style_text_color(s_mode_lbl, UI_COLOR(UI_COL_GREEN), 0);
    } else {
        lv_label_set_text(s_mode_lbl, "当前: A槽 试用模式 (安全)");
        lv_obj_set_style_text_color(s_mode_lbl, UI_COLOR(UI_COL_CYAN), 0);
    }

    if (hw->slot.valid) {
        if (hw->is_stage2) {
            if (hw->slot.slot_b_successful) {
                lv_label_set_text(s_slot_lbl, "B槽状态: 已锁定正常");
                lv_obj_set_style_text_color(s_slot_lbl,
                                            UI_COLOR(UI_COL_GREEN), 0);
            } else {
                lv_label_set_text_fmt(s_slot_lbl, "B槽试用: 剩余 %d 次",
                                      hw->slot.slot_b_tries);
                lv_obj_set_style_text_color(s_slot_lbl,
                                            UI_COLOR(UI_COL_AMBER), 0);
            }
        } else {
            lv_label_set_text_fmt(s_slot_lbl, "A槽: 正常 · B槽重试 %d",
                                  hw->slot.slot_b_tries);
            lv_obj_set_style_text_color(s_slot_lbl,
                                        UI_COLOR(UI_COL_TEXT_DIM), 0);
        }
    } else {
        lv_label_set_text(s_slot_lbl, "");
    }

    bool show_lock_b = hw->is_stage2 && hw->slot.valid &&
                       (hw->slot.slot_b_successful == 0);
    if (show_lock_b) {
        lv_obj_remove_flag(s_lock_b_btn, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_lock_b_btn, LV_OBJ_FLAG_HIDDEN);
    }
}
