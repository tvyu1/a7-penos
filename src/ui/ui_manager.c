#include "ui/ui_manager.h"
#include "ui/ui_anim.h"
#include "ui/ui_back_ind.h"
#include "ui/ui_lockscreen.h"
#include "ui/ui_music_float.h"
#include "ui/ui_perf_overlay.h"
#include "ui/ui_shade.h"
#include "ui/ui_theme.h"
#include "ui/ui_toast.h"
#include "sys_log.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

static a7_ui_ctx_t *s_ctx = NULL;

static lv_obj_t *s_topbar = NULL;
static lv_obj_t *s_back_btn = NULL;
static lv_obj_t *s_badge_pill = NULL;
static lv_obj_t *s_badge_lbl = NULL;
static lv_obj_t *s_clock_lbl = NULL;
static lv_obj_t *s_wifi_lbl = NULL;
static lv_obj_t *s_log_pill = NULL;
static lv_obj_t *s_log_lbl = NULL;
static lv_obj_t *s_adb_pill = NULL;
static lv_obj_t *s_adb_lbl = NULL;
static lv_obj_t *s_ssh_pill = NULL;
static lv_obj_t *s_ssh_lbl = NULL;
static lv_obj_t *s_ram_lbl = NULL;
static lv_obj_t *s_bat_pill = NULL;
static lv_obj_t *s_bat_lbl = NULL;

static lv_obj_t *s_content = NULL;
static lv_obj_t *s_pages[UI_PAGE_COUNT];

static lv_obj_t *s_modal_backdrop = NULL;
static ui_confirm_cb_t s_confirm_cb = NULL;
static void *s_confirm_ud = NULL;

static void update_page_active(const a7_hw_state_t *hw,
                               const a7_wifi_snapshot_t *wifi) {
    if (!s_ctx) {
        return;
    }
    switch (s_ctx->active_page) {
    case UI_PAGE_HOME:
        ui_home_update(hw, wifi);
        break;
    case UI_PAGE_SETTINGS:
        ui_settings_update(hw, wifi);
        break;
    case UI_PAGE_SYSMON:
        ui_sysmon_update(hw, wifi);
        break;
    case UI_PAGE_WIFI:
        ui_wifi_update(hw, wifi);
        break;
    case UI_PAGE_FILES:
        ui_files_update(hw, wifi);
        break;
    case UI_PAGE_LAB:
        ui_lab_update(hw, wifi);
        break;
    case UI_PAGE_SYSTEM:
        ui_system_update(hw, wifi);
        break;
    default:
        break;
    }
    if (ui_shade_is_open()) {
        ui_shade_update(hw, wifi);
    }
    if (ui_lockscreen_is_visible()) {
        ui_lockscreen_update(hw, wifi);
    }
}

static void update_topbar(const a7_hw_state_t *hw,
                          const a7_wifi_snapshot_t *wifi) {
    if (!s_topbar || !hw || !wifi) {
        return;
    }

    if (hw->is_stage2) {
        lv_label_set_text(s_badge_lbl, "A7OS · B槽");
        lv_obj_set_style_text_color(s_badge_lbl, UI_COLOR(UI_COL_GREEN), 0);
    } else {
        lv_label_set_text(s_badge_lbl, "A7OS · 试用");
        lv_obj_set_style_text_color(s_badge_lbl, UI_COLOR(UI_COL_BLUE), 0);
    }

    time_t now_t = time(NULL);
    struct tm tm_now;
    if (localtime_r(&now_t, &tm_now) != NULL) {
        char tbuf[16];
        snprintf(tbuf, sizeof(tbuf), "%02d:%02d", tm_now.tm_hour, tm_now.tm_min);
        lv_label_set_text(s_clock_lbl, tbuf);
    }

    lv_obj_set_style_text_color(
        s_wifi_lbl,
        UI_COLOR(wifi->status.connected ? UI_COL_BLUE : UI_COL_DIM),
        0);

    if (a7_log_is_enabled()) {
        lv_obj_remove_flag(s_log_pill, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_bg_color(s_log_pill, UI_COLOR(UI_COL_TINT_ORANGE), 0);
        lv_obj_set_style_text_color(s_log_lbl, UI_COLOR(UI_COL_ORANGE), 0);
    } else {
        lv_obj_add_flag(s_log_pill, LV_OBJ_FLAG_HIDDEN);
    }

    if (hw->adb_running) {
        lv_obj_set_style_bg_color(s_adb_pill, UI_COLOR(UI_COL_TINT_GREEN), 0);
        lv_obj_set_style_text_color(s_adb_lbl, UI_COLOR(UI_COL_GREEN), 0);
    } else {
        lv_obj_set_style_bg_color(s_adb_pill, UI_COLOR(UI_COL_SURFACE), 0);
        lv_obj_set_style_text_color(s_adb_lbl, UI_COLOR(UI_COL_DIM), 0);
    }

    if (hw->ssh_running) {
        lv_obj_set_style_bg_color(s_ssh_pill, UI_COLOR(UI_COL_TINT_INDIGO), 0);
        lv_obj_set_style_text_color(s_ssh_lbl, UI_COLOR(UI_COL_INDIGO), 0);
    } else {
        lv_obj_set_style_bg_color(s_ssh_pill, UI_COLOR(UI_COL_SURFACE), 0);
        lv_obj_set_style_text_color(s_ssh_lbl, UI_COLOR(UI_COL_DIM), 0);
    }

    unsigned free_mb = (unsigned)((hw->mem.mem_avail_kb + 512u) / 1024u);
    lv_label_set_text_fmt(s_ram_lbl, "%uM", free_mb);

    int pct = hw->bat.capacity_pct;
    if (pct < 0) pct = 0;
    else if (pct > 100) pct = 100;

    if (hw->bat.charging) {
        lv_label_set_text_fmt(s_bat_lbl, LV_SYMBOL_CHARGE " %d%%", pct);
        lv_obj_set_style_bg_color(s_bat_pill, UI_COLOR(UI_COL_TINT_GREEN), 0);
        lv_obj_set_style_text_color(s_bat_lbl, UI_COLOR(UI_COL_GREEN), 0);
    } else {
        lv_label_set_text_fmt(s_bat_lbl, "%d%%", pct);
        lv_obj_set_style_bg_color(s_bat_pill, UI_COLOR(UI_COL_SURFACE), 0);
        if (pct <= 15) {
            lv_obj_set_style_text_color(s_bat_lbl, UI_COLOR(UI_COL_RED), 0);
        } else if (pct <= 35) {
            lv_obj_set_style_text_color(s_bat_lbl, UI_COLOR(UI_COL_ORANGE), 0);
        } else {
            lv_obj_set_style_text_color(s_bat_lbl, UI_COLOR(UI_COL_TEXT), 0);
        }
    }
}

static void on_back_clicked(lv_event_t *e) {
    (void)e;
    ui_manager_show_page(UI_PAGE_HOME);
}

static void on_clock_clicked(lv_event_t *e) {
    (void)e;
    if (ui_shade_is_open()) {
        ui_shade_close(true);
    } else {
        ui_shade_open(true);
    }
}

static void on_modal_cancel_clicked(lv_event_t *e) {
    (void)e;
    ui_manager_close_modal();
}

static void on_modal_confirm_clicked(lv_event_t *e) {
    (void)e;
    ui_confirm_cb_t cb = s_confirm_cb;
    void *ud = s_confirm_ud;
    ui_manager_close_modal();
    if (cb) {
        cb(ud);
    }
}

static void on_power_switch_stock_confirmed(void *ud) {
    (void)ud;
    bool ok = sys_hw_switch_to_stock();
    if (ok && s_ctx && !s_ctx->hw.is_stage2) {
        ui_manager_request_exit();
    }
}

static void on_power_reboot_confirmed(void *ud) {
    (void)ud;
    sys_hw_reboot();
}

static void on_power_off_confirmed(void *ud) {
    (void)ud;
    sys_hw_poweroff();
}

static void on_power_btn_stock(lv_event_t *e) {
    (void)e;
    const char *body = (s_ctx && s_ctx->hw.is_stage2)
                           ? "准备切回 A 槽原厂系统并重启。"
                           : "准备退出 A7OS 试用桌面并恢复原厂词典笔桌面。";
    ui_manager_confirm("切回原厂系统", body, "确认切换", false,
                       on_power_switch_stock_confirmed, NULL);
}

static void on_power_btn_reboot(lv_event_t *e) {
    (void)e;
    const char *body = (s_ctx && s_ctx->hw.is_stage2)
                           ? "重启后将继续进入 B 槽系统。"
                           : "确定重启当前设备？";
    ui_manager_confirm("重启设备", body, "确认重启", false,
                       on_power_reboot_confirmed, NULL);
}

static void on_power_btn_poweroff(lv_event_t *e) {
    (void)e;
    const char *body = (s_ctx && s_ctx->hw.is_stage2)
                           ? "关机后正常开机进原厂，按住语音键进 B 槽。"
                           : "确定关闭设备电源？";
    ui_manager_confirm("关闭电源", body, "确认关机", true,
                       on_power_off_confirmed, NULL);
}

static lv_obj_t *create_status_pill(lv_obj_t *parent, const char *text,
                                    lv_obj_t **out_lbl) {
    lv_obj_t *pill = lv_obj_create(parent);
    ui_style_clear_container(pill);
    lv_obj_set_size(pill, LV_SIZE_CONTENT, 18);
    lv_obj_set_style_bg_color(pill, UI_COLOR(UI_COL_SURFACE), 0);
    lv_obj_set_style_bg_opa(pill, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(pill, 9, 0);
    lv_obj_set_style_pad_hor(pill, 6, 0);
    lv_obj_set_style_pad_ver(pill, 0, 0);
    lv_obj_set_flex_flow(pill, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(pill, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);

    lv_obj_t *lbl = lv_label_create(pill);
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_font(lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(lbl, UI_COLOR(UI_COL_DIM), 0);
    if (out_lbl) {
        *out_lbl = lbl;
    }
    return pill;
}

static void create_topbar(lv_obj_t *scr) {
    s_topbar = lv_obj_create(scr);
    ui_style_clear_container(s_topbar);
    lv_obj_set_pos(s_topbar, 0, 0);
    lv_obj_set_size(s_topbar, UI_W, UI_TOPBAR_H);
    lv_obj_set_style_bg_color(s_topbar, UI_COLOR(UI_COL_TOPBAR), 0);
    lv_obj_set_style_bg_opa(s_topbar, LV_OPA_COVER, 0);

    /* Left cluster (explicit width = 210): pill back button + MIUIX badge */
    lv_obj_t *left_grp = lv_obj_create(s_topbar);
    ui_style_clear_container(left_grp);
    lv_obj_set_size(left_grp, 210, UI_TOPBAR_H);
    lv_obj_align(left_grp, LV_ALIGN_LEFT_MID, 8, 0);
    lv_obj_set_flex_flow(left_grp, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(left_grp, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(left_grp, 6, 0);

    s_back_btn = lv_button_create(left_grp);
    lv_obj_set_size(s_back_btn, 64, 22);
    ui_style_button(s_back_btn, UI_COL_MODAL, UI_COL_TEXT, 11);
    ui_anim_bind_press_feedback(s_back_btn);
    lv_obj_add_event_cb(s_back_btn, on_back_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_add_flag(s_back_btn, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *back_lbl = lv_label_create(s_back_btn);
    lv_label_set_text(back_lbl, "← 返回");
    lv_obj_set_style_text_font(back_lbl, UI_FONT_14, 0);
    lv_obj_center(back_lbl);

    s_badge_pill = lv_obj_create(left_grp);
    ui_style_clear_container(s_badge_pill);
    lv_obj_set_size(s_badge_pill, LV_SIZE_CONTENT, 22);
    lv_obj_set_style_bg_color(s_badge_pill, UI_COLOR(UI_COL_SURFACE), 0);
    lv_obj_set_style_bg_opa(s_badge_pill, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_badge_pill, 11, 0);
    lv_obj_set_style_pad_hor(s_badge_pill, 9, 0);
    lv_obj_set_flex_flow(s_badge_pill, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_badge_pill, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    s_badge_lbl = lv_label_create(s_badge_pill);
    lv_label_set_text(s_badge_lbl, "A7OS · 试用");
    lv_obj_set_style_text_font(s_badge_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_badge_lbl, UI_COLOR(UI_COL_BLUE), 0);

    /* Center clickable clock + subtle pull-down indicator (tap or swipe down) */
    lv_obj_t *clock_btn = lv_obj_create(s_topbar);
    ui_style_clear_container(clock_btn);
    lv_obj_set_size(clock_btn, 92, UI_TOPBAR_H);
    lv_obj_align(clock_btn, LV_ALIGN_CENTER, 0, 0);
    lv_obj_add_flag(clock_btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(clock_btn, on_clock_clicked, LV_EVENT_CLICKED, NULL);

    s_clock_lbl = lv_label_create(clock_btn);
    lv_obj_set_width(s_clock_lbl, 72);
    lv_label_set_text(s_clock_lbl, "00:00");
    lv_obj_set_style_text_font(s_clock_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_clock_lbl, UI_COLOR(UI_COL_TEXT), 0);
    lv_obj_set_style_text_align(s_clock_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_clock_lbl, LV_ALIGN_TOP_MID, 0, 4);

    lv_obj_t *pull_hint = lv_obj_create(clock_btn);
    ui_style_clear_container(pull_hint);
    lv_obj_set_size(pull_hint, 24, 2);
    lv_obj_set_style_bg_color(pull_hint, UI_COLOR(UI_COL_DIM), 0);
    lv_obj_set_style_bg_opa(pull_hint, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(pull_hint, 1, 0);
    lv_obj_align(pull_hint, LV_ALIGN_BOTTOM_MID, 0, -2);

    /* Right cluster (explicit fixed width = 290) */
    lv_obj_t *right_grp = lv_obj_create(s_topbar);
    ui_style_clear_container(right_grp);
    lv_obj_set_size(right_grp, 290, UI_TOPBAR_H);
    lv_obj_align(right_grp, LV_ALIGN_RIGHT_MID, -8, 0);
    lv_obj_set_flex_flow(right_grp, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(right_grp, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(right_grp, 5, 0);

    s_wifi_lbl = lv_label_create(right_grp);
    lv_label_set_text(s_wifi_lbl, LV_SYMBOL_WIFI);
    lv_obj_set_style_text_font(s_wifi_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_wifi_lbl, UI_COLOR(UI_COL_DIM), 0);

    s_log_pill = create_status_pill(right_grp, "LOG", &s_log_lbl);
    lv_obj_add_flag(s_log_pill, LV_OBJ_FLAG_HIDDEN);

    s_adb_pill = create_status_pill(right_grp, "ADB", &s_adb_lbl);
    s_ssh_pill = create_status_pill(right_grp, "SSH", &s_ssh_lbl);

    s_ram_lbl = lv_label_create(right_grp);
    lv_label_set_text(s_ram_lbl, "--M");
    lv_obj_set_style_text_font(s_ram_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_ram_lbl, UI_COLOR(UI_COL_MUTED), 0);

    s_bat_pill = lv_obj_create(right_grp);
    ui_style_clear_container(s_bat_pill);
    lv_obj_set_size(s_bat_pill, LV_SIZE_CONTENT, 20);
    lv_obj_set_style_bg_color(s_bat_pill, UI_COLOR(UI_COL_SURFACE), 0);
    lv_obj_set_style_bg_opa(s_bat_pill, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_bat_pill, 10, 0);
    lv_obj_set_style_pad_hor(s_bat_pill, 7, 0);
    lv_obj_set_flex_flow(s_bat_pill, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_bat_pill, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    s_bat_lbl = lv_label_create(s_bat_pill);
    lv_label_set_text(s_bat_lbl, "--%");
    lv_obj_set_style_text_font(s_bat_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_bat_lbl, UI_COLOR(UI_COL_TEXT), 0);
}

void ui_manager_init(a7_ui_ctx_t *ctx,
                     a7_display_t *disp,
                     a7_input_t *input,
                     a7_wifi_t *wifi,
                     ui_launch_app_cb_t on_launch_app,
                     void *ud) {
    if (!ctx) {
        return;
    }

    int prev_idle = (ctx->idle_timeout_sec > 0 || ctx->idle_timeout_sec == 0)
                        ? ctx->idle_timeout_sec
                        : 60;
    int prev_led = (ctx->scan_led_default >= 0 && ctx->scan_led_default <= 255)
                       ? ctx->scan_led_default
                       : 40;
    bool prev_lock = ctx->lockscreen_enabled;
    int prev_prof = ctx->power_profile;

    memset(ctx, 0, sizeof(*ctx));
    ctx->disp = disp;
    ctx->input = input;
    ctx->wifi = wifi;
    ctx->idle_timeout_sec = prev_idle;
    ctx->scan_led_default = prev_led;
    ctx->lockscreen_enabled = prev_lock;
    ctx->power_profile = prev_prof;
    ctx->request_exit = false;
    ctx->on_launch_app = on_launch_app;
    ctx->on_launch_app_ud = ud;
    ctx->active_page = UI_PAGE_HOME;
    s_ctx = ctx;

    memset(s_pages, 0, sizeof(s_pages));
    s_modal_backdrop = NULL;
    s_confirm_cb = NULL;
    s_confirm_ud = NULL;

    lv_obj_t *scr = lv_screen_active();
    ui_style_clear_container(scr);
    lv_obj_set_style_bg_color(scr, UI_COLOR(UI_COL_BG), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(scr, UI_FONT_14, 0);
    lv_obj_set_style_text_color(scr, UI_COLOR(UI_COL_TEXT), 0);

    create_topbar(scr);

    s_content = lv_obj_create(scr);
    ui_style_clear_container(s_content);
    lv_obj_set_pos(s_content, 0, UI_TOPBAR_H);
    lv_obj_set_size(s_content, UI_W, UI_CONTENT_H);
    lv_obj_set_style_bg_color(s_content, UI_COLOR(UI_COL_BG), 0);
    lv_obj_set_style_bg_opa(s_content, LV_OPA_COVER, 0);

    s_pages[UI_PAGE_HOME] = ui_home_create(s_content, ctx);
    s_pages[UI_PAGE_SETTINGS] = ui_settings_create(s_content, ctx);
    s_pages[UI_PAGE_SYSMON] = ui_sysmon_create(s_content, ctx);
    s_pages[UI_PAGE_WIFI] = ui_wifi_create(s_content, ctx);
    s_pages[UI_PAGE_FILES] = ui_files_create(s_content, ctx);
    s_pages[UI_PAGE_LAB] = ui_lab_create(s_content, ctx);
    s_pages[UI_PAGE_SYSTEM] = ui_system_create(s_content, ctx);

    for (int i = 0; i < UI_PAGE_COUNT; i++) {
        if (s_pages[i]) {
            if (i == UI_PAGE_HOME) {
                lv_obj_remove_flag(s_pages[i], LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_add_flag(s_pages[i], LV_OBJ_FLAG_HIDDEN);
            }
        }
    }

    ui_music_float_init(lv_layer_top(), ctx);
    ui_shade_init(scr, ctx);
    ui_perf_overlay_init(lv_layer_top(), ctx ? ctx->input : NULL, sys_hw_is_stage2());
    ui_back_ind_init(lv_layer_top());
    ui_lockscreen_init(lv_layer_top());
    ui_toast_init(lv_layer_top());
    if (ctx && ctx->input) {
        hal_input_set_back_enabled(ctx->input, false); /* Home: allow free horizontal scroll */
    }
}

void ui_manager_deinit(void) {
    ui_files_on_hide();
    ui_lab_on_hide();
    ui_manager_close_modal();
    ui_back_ind_deinit();
    ui_perf_overlay_deinit();
    ui_shade_deinit();
    ui_music_float_deinit();
    ui_toast_deinit();
    lv_obj_t *scr = lv_screen_active();
    if (scr) {
        lv_obj_clean(scr);
    }
    lv_obj_t *top = lv_layer_top();
    if (top) {
        lv_obj_clean(top);
    }
    s_topbar = NULL;
    s_back_btn = NULL;
    s_badge_pill = NULL;
    s_badge_lbl = NULL;
    s_clock_lbl = NULL;
    s_wifi_lbl = NULL;
    s_log_pill = NULL;
    s_log_lbl = NULL;
    s_adb_pill = NULL;
    s_adb_lbl = NULL;
    s_ssh_pill = NULL;
    s_ssh_lbl = NULL;
    s_ram_lbl = NULL;
    s_bat_pill = NULL;
    s_bat_lbl = NULL;
    s_content = NULL;
    memset(s_pages, 0, sizeof(s_pages));
    s_ctx = NULL;
}

a7_ui_ctx_t *ui_manager_ctx(void) {
    return s_ctx;
}

const char *ui_manager_page_name(ui_page_id_t page) {
    switch (page) {
    case UI_PAGE_HOME:     return "home";
    case UI_PAGE_SETTINGS: return "settings";
    case UI_PAGE_SYSMON:   return "sysmon";
    case UI_PAGE_WIFI:     return "wifi";
    case UI_PAGE_FILES:    return "files";
    case UI_PAGE_LAB:      return "lab";
    case UI_PAGE_SYSTEM:   return "system";
    default:               return "unknown";
    }
}

bool ui_manager_show_page_by_name(const char *name) {
    if (!name) return false;
    if (strcmp(name, "home") == 0)     { ui_manager_show_page(UI_PAGE_HOME);     return true; }
    if (strcmp(name, "settings") == 0) { ui_manager_show_page(UI_PAGE_SETTINGS); return true; }
    if (strcmp(name, "sysmon") == 0)   { ui_manager_show_page(UI_PAGE_SYSMON);   return true; }
    if (strcmp(name, "wifi") == 0)   { ui_manager_show_page(UI_PAGE_WIFI);   return true; }
    if (strcmp(name, "files") == 0)  { ui_manager_show_page(UI_PAGE_FILES);  return true; }
    if (strcmp(name, "lab") == 0 || strcmp(name, "scanner") == 0) {
        ui_manager_show_page(UI_PAGE_LAB);
        return true;
    }
    if (strcmp(name, "system") == 0) { ui_manager_show_page(UI_PAGE_SYSTEM); return true; }
    return false;
}

void ui_manager_show_page(ui_page_id_t page) {
    if (!s_ctx || page >= UI_PAGE_COUNT) {
        return;
    }

    ui_page_id_t prev = s_ctx->active_page;
    if (prev == UI_PAGE_WIFI && page != UI_PAGE_WIFI) {
        ui_wifi_on_hide();
    }
    if (prev == UI_PAGE_FILES && page != UI_PAGE_FILES) {
        ui_files_on_hide();
    }
    if (prev == UI_PAGE_LAB && page != UI_PAGE_LAB) {
        ui_lab_on_hide();
    }

    for (int i = 0; i < UI_PAGE_COUNT; i++) {
        if (!s_pages[i]) {
            continue;
        }
        if (i == (int)page) {
            lv_obj_remove_flag(s_pages[i], LV_OBJ_FLAG_HIDDEN);
            if (prev != page) {
                int32_t start_x = (page == UI_PAGE_HOME) ? -32 : 32;
                ui_anim_slide_x(s_pages[i], start_x, 0, 155, NULL, NULL);
            } else {
                lv_obj_set_x(s_pages[i], 0);
            }
        } else {
            lv_obj_add_flag(s_pages[i], LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_x(s_pages[i], 0);
        }
    }

    s_ctx->active_page = page;

    if (s_back_btn) {
        if (page == UI_PAGE_HOME) {
            lv_obj_add_flag(s_back_btn, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_remove_flag(s_back_btn, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (s_ctx && s_ctx->input) {
        hal_input_set_back_enabled(s_ctx->input, page != UI_PAGE_HOME);
    }

    if (page == UI_PAGE_SETTINGS) {
        ui_settings_on_show();
    } else if (page == UI_PAGE_WIFI) {
        ui_wifi_on_show();
    } else if (page == UI_PAGE_FILES) {
        ui_files_on_show();
    } else if (page == UI_PAGE_LAB) {
        ui_lab_on_show();
    }

    update_page_active(&s_ctx->hw, &s_ctx->wifi_snap);
}

ui_page_id_t ui_manager_current_page(void) {
    return s_ctx ? s_ctx->active_page : UI_PAGE_HOME;
}

void ui_manager_update(const a7_hw_state_t *hw, const a7_wifi_snapshot_t *wifi) {
    if (!s_ctx || !hw || !wifi) {
        return;
    }

    s_ctx->hw = *hw;
    s_ctx->wifi_snap = *wifi;

    update_topbar(hw, wifi);
    update_page_active(hw, wifi);
}

bool ui_manager_has_modal(void) {
    return s_modal_backdrop != NULL;
}

void ui_manager_close_modal(void) {
    if (s_modal_backdrop) {
        lv_obj_delete(s_modal_backdrop);
        s_modal_backdrop = NULL;
    }
    s_confirm_cb = NULL;
    s_confirm_ud = NULL;
    if (s_ctx && s_ctx->input) {
        hal_input_set_shade_state(s_ctx->input, ui_shade_is_open(), false);
    }
}

void ui_manager_confirm(const char *title,
                        const char *body,
                        const char *confirm_label,
                        bool is_danger,
                        ui_confirm_cb_t on_confirm,
                        void *ud) {
    ui_manager_close_modal();

    lv_obj_t *scr = lv_screen_active();
    if (!scr) {
        return;
    }

    s_confirm_cb = on_confirm;
    s_confirm_ud = ud;

    s_modal_backdrop = lv_obj_create(scr);
    ui_style_clear_container(s_modal_backdrop);
    lv_obj_set_pos(s_modal_backdrop, 0, 0);
    lv_obj_set_size(s_modal_backdrop, UI_W, UI_H);
    lv_obj_set_style_bg_color(s_modal_backdrop, UI_COLOR(UI_COL_BG), 0);
    lv_obj_set_style_bg_opa(s_modal_backdrop, 166, 0);
    lv_obj_add_flag(s_modal_backdrop, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_move_foreground(s_modal_backdrop);

    lv_obj_t *card = lv_obj_create(s_modal_backdrop);
    ui_style_clear_container(card);
    lv_obj_set_style_bg_color(card, UI_COLOR(UI_COL_MODAL), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, 24, 0);
    lv_obj_set_size(card, 420, 128);
    lv_obj_center(card);
    lv_obj_set_style_pad_hor(card, 18, 0);
    lv_obj_set_style_pad_ver(card, 12, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *title_lbl = lv_label_create(card);
    lv_label_set_text(title_lbl, title ? title : "确认操作");
    lv_obj_set_style_text_font(title_lbl, UI_FONT_18, 0);
    lv_obj_set_style_text_color(
        title_lbl, UI_COLOR(is_danger ? UI_COL_RED : UI_COL_TEXT), 0);

    lv_obj_t *body_lbl = lv_label_create(card);
    lv_label_set_text(body_lbl, body ? body : "");
    lv_label_set_long_mode(body_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(body_lbl, 384);
    lv_obj_set_style_text_font(body_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(body_lbl, UI_COLOR(UI_COL_MUTED), 0);
    lv_obj_set_style_text_align(body_lbl, LV_TEXT_ALIGN_CENTER, 0);

    lv_obj_t *btn_row = lv_obj_create(card);
    ui_style_clear_container(btn_row);
    lv_obj_set_size(btn_row, 384, 36);
    lv_obj_set_flex_flow(btn_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(btn_row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(btn_row, 12, 0);

    lv_obj_t *cancel_btn = lv_button_create(btn_row);
    lv_obj_set_size(cancel_btn, 186, 36);
    ui_style_button(cancel_btn, UI_COL_BTN_SEC, UI_COL_TEXT, 18);
    ui_anim_bind_press_feedback(cancel_btn);
    lv_obj_add_event_cb(cancel_btn, on_modal_cancel_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *cancel_lbl = lv_label_create(cancel_btn);
    lv_label_set_text(cancel_lbl, "取消");
    lv_obj_center(cancel_lbl);

    lv_obj_t *ok_btn = lv_button_create(btn_row);
    lv_obj_set_size(ok_btn, 186, 36);
    ui_style_button(ok_btn, is_danger ? UI_COL_RED : UI_COL_BLUE, UI_COL_TEXT, 18);
    ui_anim_bind_press_feedback(ok_btn);
    lv_obj_add_event_cb(ok_btn, on_modal_confirm_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *ok_lbl = lv_label_create(ok_btn);
    lv_label_set_text(ok_lbl, confirm_label ? confirm_label : "确定");
    lv_obj_center(ok_lbl);

    if (s_ctx && s_ctx->input) {
        hal_input_set_shade_state(s_ctx->input, ui_shade_is_open(), true);
    }
    ui_anim_modal_in(s_modal_backdrop, card);
}

void ui_manager_show_power_menu(void) {
    ui_manager_close_modal();

    lv_obj_t *scr = lv_screen_active();
    if (!scr) {
        return;
    }

    s_modal_backdrop = lv_obj_create(scr);
    ui_style_clear_container(s_modal_backdrop);
    lv_obj_set_pos(s_modal_backdrop, 0, 0);
    lv_obj_set_size(s_modal_backdrop, UI_W, UI_H);
    lv_obj_set_style_bg_color(s_modal_backdrop, UI_COLOR(UI_COL_BG), 0);
    lv_obj_set_style_bg_opa(s_modal_backdrop, 166, 0);
    lv_obj_add_flag(s_modal_backdrop, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_move_foreground(s_modal_backdrop);

    lv_obj_t *card = lv_obj_create(s_modal_backdrop);
    ui_style_clear_container(card);
    lv_obj_set_style_bg_color(card, UI_COLOR(UI_COL_MODAL), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, 24, 0);
    lv_obj_set_size(card, 504, 118);
    lv_obj_center(card);
    lv_obj_set_style_pad_hor(card, 16, 0);
    lv_obj_set_style_pad_ver(card, 12, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *hdr = lv_label_create(card);
    lv_label_set_text(hdr, LV_SYMBOL_POWER " 电源与系统操作");
    lv_obj_set_style_text_font(hdr, UI_FONT_14, 0);
    lv_obj_set_style_text_color(hdr, UI_COLOR(UI_COL_MUTED), 0);

    lv_obj_t *row = lv_obj_create(card);
    ui_style_clear_container(row);
    lv_obj_set_size(row, 472, 62);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 10, 0);

    struct {
        const char *label;
        uint32_t bg;
        uint32_t txt;
        lv_event_cb_t cb;
    } items[4] = {
        { "切回原厂", UI_COL_BLUE,       UI_COL_TEXT,  on_power_btn_stock },
        { "重启",     UI_COL_BTN_SEC,    UI_COL_TEXT,  on_power_btn_reboot },
        { "关机",     UI_COL_RED,        UI_COL_TEXT,  on_power_btn_poweroff },
        { "取消",     UI_COL_SURFACE_HI, UI_COL_MUTED, on_modal_cancel_clicked },
    };

    for (int i = 0; i < 4; i++) {
        lv_obj_t *btn = lv_button_create(row);
        lv_obj_set_size(btn, 110, 60);
        ui_style_button(btn, items[i].bg, items[i].txt, 18);
        ui_anim_bind_press_feedback(btn);
        lv_obj_add_event_cb(btn, items[i].cb, LV_EVENT_CLICKED, NULL);

        lv_obj_t *lbl = lv_label_create(btn);
        lv_label_set_text(lbl, items[i].label);
        lv_obj_set_style_text_font(lbl, UI_FONT_18, 0);
        lv_obj_center(lbl);
    }

    if (s_ctx && s_ctx->input) {
        hal_input_set_shade_state(s_ctx->input, ui_shade_is_open(), true);
    }
    ui_anim_modal_in(s_modal_backdrop, card);
}

void ui_manager_on_back(void) {
    if (!s_ctx) {
        return;
    }
    if (ui_lockscreen_is_visible()) {
        return;
    }
    if (ui_manager_has_modal()) {
        ui_manager_close_modal();
        return;
    }
    if (ui_shade_is_open()) {
        ui_shade_close(true);
        return;
    }
    if (s_ctx->active_page == UI_PAGE_FILES) {
        if (ui_files_on_back()) {
            return;
        }
    }
    if (s_ctx->active_page != UI_PAGE_HOME) {
        ui_manager_show_page(UI_PAGE_HOME);
    }
}

void ui_manager_on_gesture(a7_gesture_event_t ev, int32_t offset) {
    switch (ev) {
    case A7_GESTURE_SHADE_DRAG:
        ui_shade_set_drag_y(offset);
        break;
    case A7_GESTURE_SHADE_OPEN:
        ui_shade_open(true);
        break;
    case A7_GESTURE_SHADE_CLOSE:
        ui_shade_close(true);
        break;
    case A7_GESTURE_BACK_DRAG: {
        bool from_right = false;
        int32_t by = UI_H / 2;
        if (s_ctx && s_ctx->input) {
            hal_input_get_gesture_back(s_ctx->input, &from_right, &by);
        }
        ui_back_ind_update(from_right, by, offset, offset >= A7_BACK_COMMIT_DX);
        break;
    }
    case A7_GESTURE_BACK_CANCEL:
        ui_back_ind_hide();
        break;
    case A7_GESTURE_BACK_COMMIT:
        ui_back_ind_hide();
        ui_manager_on_back();
        break;
    default:
        break;
    }
}

void ui_manager_on_scan_key(bool pressed) {
    if (s_ctx && s_ctx->active_page == UI_PAGE_LAB) {
        ui_lab_on_scan_key(pressed);
    }
}

void ui_manager_on_sleep_prepare(void) {
    if (s_ctx && s_ctx->active_page == UI_PAGE_LAB) {
        ui_lab_on_hide();
    }
    if (ui_shade_is_open()) {
        ui_shade_close(false);
    }
}

void ui_manager_toast(const char *text, uint32_t duration_ms) {
    ui_toast_show(text, duration_ms);
}

void ui_manager_request_exit(void) {
    if (s_ctx) {
        s_ctx->request_exit = true;
    }
}

void ui_manager_refresh_now(void) {
    if (!s_ctx) {
        return;
    }
    sys_hw_snapshot(&s_ctx->hw);
    if (s_ctx->wifi) {
        sys_wifi_get_snapshot(s_ctx->wifi, &s_ctx->wifi_snap);
    }
    update_topbar(&s_ctx->hw, &s_ctx->wifi_snap);
    update_page_active(&s_ctx->hw, &s_ctx->wifi_snap);
}
