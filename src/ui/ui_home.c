#include "ui/ui_manager.h"
#include "ui/ui_anim.h"
#include "ui/ui_theme.h"

#include <stdio.h>
#include <string.h>

static a7_ui_ctx_t *s_ctx = NULL;
static lv_obj_t *s_page = NULL;
static lv_obj_t *s_sub_sysmon = NULL;
static lv_obj_t *s_sub_wifi = NULL;
static lv_obj_t *s_sub_lab = NULL;
static lv_obj_t *s_sub_system = NULL;

static a7_app_manifest_t s_ext_apps[A7_MAX_EXTERNAL_APPS];
static lv_obj_t *s_ext_cards[A7_MAX_EXTERNAL_APPS];
static size_t s_ext_app_count = 0;

static const char *resolve_app_icon(const char *icon) {
    if (!icon || icon[0] == '\0') return LV_SYMBOL_PLAY;
    if (strcmp(icon, "scan") == 0) return LV_SYMBOL_IMAGE;
    if (strcmp(icon, "ai") == 0 || strcmp(icon, "study") == 0) return LV_SYMBOL_CHARGE;
    if (strcmp(icon, "vocab") == 0) return LV_SYMBOL_OK;
    if (strcmp(icon, "note") == 0 || strcmp(icon, "book") == 0) return LV_SYMBOL_EDIT;
    if (strcmp(icon, "calc") == 0) return LV_SYMBOL_LIST;
    if (strcmp(icon, "clock") == 0) return LV_SYMBOL_BELL;
    if (strcmp(icon, "music") == 0 || strcmp(icon, "mic") == 0 || strcmp(icon, "voice") == 0) return LV_SYMBOL_AUDIO;
    if (strcmp(icon, "video") == 0) return LV_SYMBOL_VIDEO;
    if (strcmp(icon, "file") == 0) return LV_SYMBOL_DIRECTORY;
    if (strcmp(icon, "term") == 0) return LV_SYMBOL_KEYBOARD;
    if (strcmp(icon, "lab") == 0 || strcmp(icon, "gear") == 0) return LV_SYMBOL_SETTINGS;
    if (strcmp(icon, "star") == 0) return LV_SYMBOL_OK;
    if (strcmp(icon, "wifi") == 0) return LV_SYMBOL_WIFI;
    return LV_SYMBOL_PLAY;
}

static void on_builtin_card_clicked(lv_event_t *e) {
    ui_page_id_t target = (ui_page_id_t)(uintptr_t)lv_event_get_user_data(e);
    ui_manager_show_page(target);
}

static void on_ext_app_clicked(lv_event_t *e) {
    size_t idx = (size_t)(uintptr_t)lv_event_get_user_data(e);
    if (s_ctx && s_ctx->on_launch_app && idx < s_ext_app_count) {
        s_ctx->on_launch_app(&s_ext_apps[idx], s_ctx->on_launch_app_ud);
    }
}

static lv_obj_t *create_home_card(lv_obj_t *parent,
                                  uint32_t badge_hex,
                                  const char *icon,
                                  const char *title,
                                  const char *subtitle,
                                  lv_obj_t **out_sub_lbl) {
    lv_obj_t *card = lv_obj_create(parent);
    ui_style_card(card, 22);
    ui_anim_bind_press_feedback(card);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(card, 146, 126);
    lv_obj_set_style_pad_all(card, 12, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    lv_obj_t *badge = lv_obj_create(card);
    ui_style_clear_container(badge);
    lv_obj_remove_flag(badge, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(badge, 42, 42);
    lv_obj_set_style_bg_color(badge, UI_COLOR(badge_hex), 0);
    lv_obj_set_style_bg_opa(badge, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(badge, 14, 0);

    lv_obj_t *icon_lbl = lv_label_create(badge);
    lv_label_set_text(icon_lbl, icon);
    lv_obj_set_style_text_font(icon_lbl, UI_FONT_18, 0);
    lv_obj_set_style_text_color(icon_lbl, UI_COLOR(UI_COL_TEXT), 0);
    lv_obj_center(icon_lbl);

    lv_obj_t *txt_col = lv_obj_create(card);
    ui_style_clear_container(txt_col);
    lv_obj_remove_flag(txt_col, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(txt_col, 122, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(txt_col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(txt_col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(txt_col, 3, 0);

    lv_obj_t *title_lbl = lv_label_create(txt_col);
    lv_label_set_text(title_lbl, title);
    lv_label_set_long_mode(title_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_width(title_lbl, 122);
    lv_obj_set_style_text_font(title_lbl, UI_FONT_18, 0);
    lv_obj_set_style_text_color(title_lbl, UI_COLOR(UI_COL_TEXT), 0);

    lv_obj_t *sub_lbl = lv_label_create(txt_col);
    lv_label_set_text(sub_lbl, subtitle);
    lv_label_set_long_mode(sub_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_width(sub_lbl, 122);
    lv_obj_set_style_text_font(sub_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(sub_lbl, UI_COLOR(UI_COL_MUTED), 0);

    if (out_sub_lbl) {
        *out_sub_lbl = sub_lbl;
    }
    return card;
}

lv_obj_t *ui_home_create(lv_obj_t *parent, a7_ui_ctx_t *ctx) {
    s_ctx = ctx;
    s_page = NULL;
    s_sub_sysmon = NULL;
    s_sub_wifi = NULL;
    s_sub_lab = NULL;
    s_sub_system = NULL;
    memset(s_ext_cards, 0, sizeof(s_ext_cards));
    s_ext_app_count = 0;

    lv_obj_t *page = lv_obj_create(parent);
    s_page = page;
    ui_style_clear_container(page);
    lv_obj_set_pos(page, 0, 0);
    lv_obj_set_size(page, UI_W, UI_CONTENT_H);
    lv_obj_add_flag(page, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(page, LV_OBJ_FLAG_SCROLL_MOMENTUM);
    lv_obj_set_scroll_dir(page, LV_DIR_HOR);
    lv_obj_set_scrollbar_mode(page, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_style_pad_hor(page, 12, 0);
    lv_obj_set_style_pad_ver(page, 8, 0);
    lv_obj_set_style_pad_column(page, 10, 0);
    lv_obj_set_flex_flow(page, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(page, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);

    /* 0. System Settings Center */
    lv_obj_t *c_settings = create_home_card(page, UI_COL_BLUE, LV_SYMBOL_SETTINGS,
                                            "系统设置", "显示 · AI · 应用", NULL);
    lv_obj_add_event_cb(c_settings, on_builtin_card_clicked, LV_EVENT_CLICKED,
                        (void *)(uintptr_t)UI_PAGE_SETTINGS);

    /* 1. System Monitor */
    lv_obj_t *c_sysmon = create_home_card(page, UI_COL_BLUE, LV_SYMBOL_EYE_OPEN,
                                          "系统监控", "CPU --% · --M",
                                          &s_sub_sysmon);
    lv_obj_add_event_cb(c_sysmon, on_builtin_card_clicked, LV_EVENT_CLICKED,
                        (void *)(uintptr_t)UI_PAGE_SYSMON);

    /* 2. Wi-Fi */
    lv_obj_t *c_wifi = create_home_card(page, UI_COL_GREEN, LV_SYMBOL_WIFI,
                                        "Wi-Fi", "未连接", &s_sub_wifi);
    lv_obj_add_event_cb(c_wifi, on_builtin_card_clicked, LV_EVENT_CLICKED,
                        (void *)(uintptr_t)UI_PAGE_WIFI);

    /* 3. File Manager */
    lv_obj_t *c_files = create_home_card(page, UI_COL_INDIGO, LV_SYMBOL_DIRECTORY,
                                         "文件管理", "浏览 · 预览 · 清理", NULL);
    lv_obj_add_event_cb(c_files, on_builtin_card_clicked, LV_EVENT_CLICKED,
                        (void *)(uintptr_t)UI_PAGE_FILES);

    /* 4. Hardware & Scanner Lab */
    lv_obj_t *c_lab = create_home_card(page, UI_COL_ORANGE, LV_SYMBOL_IMAGE,
                                       "硬件实验", "扫描 · 音频 · 接口",
                                       &s_sub_lab);
    lv_obj_add_event_cb(c_lab, on_builtin_card_clicked, LV_EVENT_CLICKED,
                        (void *)(uintptr_t)UI_PAGE_LAB);

    /* 4. System / Dual-Boot Switch */
    lv_obj_t *c_sys = create_home_card(page, UI_COL_RED, LV_SYMBOL_POWER,
                                       "系统切换", "返回原厂", &s_sub_system);
    lv_obj_add_event_cb(c_sys, on_builtin_card_clicked, LV_EVENT_CLICKED,
                        (void *)(uintptr_t)UI_PAGE_SYSTEM);

    /* Dynamic apps from /usr/share/a7os/apps & /userdisk/a7os/apps */
    (void)ui_home_reload_apps();

    return page;
}

size_t ui_home_reload_apps(void) {
    for (size_t i = 0; i < A7_MAX_EXTERNAL_APPS; i++) {
        if (s_ext_cards[i]) {
            lv_obj_delete(s_ext_cards[i]);
            s_ext_cards[i] = NULL;
        }
    }
    s_ext_app_count = 0;
    if (!s_page) {
        return 0;
    }

    s_ext_app_count = app_runner_scan_all(s_ext_apps, A7_MAX_EXTERNAL_APPS);
    for (size_t i = 0; i < s_ext_app_count; i++) {
        const char *name = (s_ext_apps[i].name[0] != '\0')
                               ? s_ext_apps[i].name
                               : s_ext_apps[i].id;
        const char *sub = (s_ext_apps[i].description[0] != '\0')
                              ? s_ext_apps[i].description
                              : ((s_ext_apps[i].id[0] != '\0') ? s_ext_apps[i].id : "外部应用");
        uint32_t col = s_ext_apps[i].color_hex ? s_ext_apps[i].color_hex : UI_COL_PURPLE;
        lv_obj_t *c_app = create_home_card(s_page, col, resolve_app_icon(s_ext_apps[i].icon),
                                           name, sub, NULL);
        lv_obj_add_event_cb(c_app, on_ext_app_clicked, LV_EVENT_CLICKED,
                            (void *)(uintptr_t)i);
        s_ext_cards[i] = c_app;
    }
    return s_ext_app_count;
}

void ui_home_update(const a7_hw_state_t *hw, const a7_wifi_snapshot_t *wifi) {
    if (!hw || !wifi) {
        return;
    }

    if (s_sub_sysmon) {
        unsigned free_mb = (unsigned)((hw->mem.mem_avail_kb + 512u) / 1024u);
        lv_label_set_text_fmt(s_sub_sysmon, "CPU %d%% · %uM",
                              hw->cpu_pct, free_mb);
    }

    if (s_sub_wifi) {
        if (wifi->status.connected && wifi->status.ssid[0] != '\0') {
            lv_label_set_text(s_sub_wifi, wifi->status.ssid);
        } else if (wifi->connecting) {
            lv_label_set_text(s_sub_wifi, "连接中...");
        } else {
            lv_label_set_text(s_sub_wifi, "未连接");
        }
    }

    if (s_sub_lab) {
        lv_label_set_text(s_sub_lab, "扫描 · 音频 · 接口");
    }

    if (s_sub_system) {
        lv_label_set_text(s_sub_system,
                          hw->is_stage2 ? "双系统管理" : "返回原厂");
    }
}
