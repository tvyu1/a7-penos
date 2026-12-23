#include "ui/ui_manager.h"
#include "ui/ui_theme.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static lv_obj_t *s_cpu_pct = NULL;
static lv_obj_t *s_cpu_bar = NULL;
static lv_obj_t *s_cpu_freq = NULL;
static lv_obj_t *s_cpu_temp = NULL;
static lv_obj_t *s_cpu_proc = NULL;

static lv_obj_t *s_ram_used = NULL;
static lv_obj_t *s_ram_bar = NULL;
static lv_obj_t *s_ram_avail = NULL;
static lv_obj_t *s_swap_used = NULL;
static lv_obj_t *s_swap_bar = NULL;

static lv_obj_t *s_bat_info = NULL;
static lv_obj_t *s_net_ip = NULL;
static lv_obj_t *s_net_ssh = NULL;
static lv_obj_t *s_net_adb = NULL;

static const char *translate_bat_status(const a7_battery_info_t *bat) {
    if (!bat) {
        return "未知";
    }
    if (bat->charging || strcmp(bat->status, "Charging") == 0) {
        return "充电中";
    }
    if (strcmp(bat->status, "Full") == 0) {
        return "满电";
    }
    if (strcmp(bat->status, "Discharging") == 0) {
        return "放电";
    }
    if (strcmp(bat->status, "Not charging") == 0) {
        return "未充电";
    }
    return "正常";
}

static lv_obj_t *create_mon_card(lv_obj_t *parent, const char *title,
                                 uint32_t title_hex) {
    lv_obj_t *card = lv_obj_create(parent);
    ui_style_card(card, 10);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(card, 202, 130);
    lv_obj_set_style_pad_hor(card, 9, 0);
    lv_obj_set_style_pad_ver(card, 6, 0);
    lv_obj_set_style_pad_row(card, 3, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START);

    lv_obj_t *hdr = lv_label_create(card);
    lv_label_set_text(hdr, title);
    lv_obj_set_style_text_font(hdr, UI_FONT_14, 0);
    lv_obj_set_style_text_color(hdr, UI_COLOR(title_hex), 0);

    return card;
}

static lv_obj_t *create_info_line(lv_obj_t *parent, const char *initial,
                                  uint32_t col_hex) {
    lv_obj_t *lbl = lv_label_create(parent);
    lv_label_set_text(lbl, initial);
    lv_label_set_long_mode(lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_width(lbl, 182);
    lv_obj_set_style_text_font(lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(lbl, UI_COLOR(col_hex), 0);
    return lbl;
}

lv_obj_t *ui_sysmon_create(lv_obj_t *parent, a7_ui_ctx_t *ctx) {
    (void)ctx;

    lv_obj_t *page = lv_obj_create(parent);
    ui_style_clear_container(page);
    lv_obj_set_pos(page, 0, 0);
    lv_obj_set_size(page, UI_W, UI_CONTENT_H);
    lv_obj_set_style_pad_all(page, 8, 0);
    lv_obj_set_style_pad_column(page, 9, 0);
    lv_obj_set_flex_flow(page, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(page, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);

    /* Card 1: Processor */
    lv_obj_t *c_cpu = create_mon_card(page, "处理器", UI_COL_CYAN);

    s_cpu_pct = lv_label_create(c_cpu);
    lv_label_set_text(s_cpu_pct, "0%");
    lv_obj_set_style_text_font(s_cpu_pct, UI_FONT_18, 0);
    lv_obj_set_style_text_color(s_cpu_pct, UI_COLOR(UI_COL_TEXT), 0);

    s_cpu_bar = lv_bar_create(c_cpu);
    lv_obj_set_size(s_cpu_bar, 182, 8);
    lv_bar_set_range(s_cpu_bar, 0, 100);
    lv_bar_set_value(s_cpu_bar, 0, LV_ANIM_OFF);
    ui_style_bar(s_cpu_bar, UI_COL_CYAN);

    s_cpu_freq = create_info_line(c_cpu, "频率: -- MHz", UI_COL_TEXT_DIM);
    s_cpu_temp = create_info_line(c_cpu, "温度: --.-°C", UI_COL_TEXT_DIM);
    s_cpu_proc = create_info_line(c_cpu, "进程: --", UI_COL_TEXT_DIM);

    /* Card 2: Memory & Swap */
    lv_obj_t *c_mem = create_mon_card(page, "内存与交换", UI_COL_PURPLE);

    s_ram_used = create_info_line(c_mem, "内存: -- / -- MB", UI_COL_TEXT);

    s_ram_bar = lv_bar_create(c_mem);
    lv_obj_set_size(s_ram_bar, 182, 8);
    lv_bar_set_range(s_ram_bar, 0, 100);
    lv_bar_set_value(s_ram_bar, 0, LV_ANIM_OFF);
    ui_style_bar(s_ram_bar, UI_COL_PURPLE);

    s_ram_avail = create_info_line(c_mem, "可用: --.- MB", UI_COL_TEXT_DIM);
    s_swap_used = create_info_line(c_mem, "交换: -- / -- MB", UI_COL_TEXT);

    s_swap_bar = lv_bar_create(c_mem);
    lv_obj_set_size(s_swap_bar, 182, 8);
    lv_bar_set_range(s_swap_bar, 0, 100);
    lv_bar_set_value(s_swap_bar, 0, LV_ANIM_OFF);
    ui_style_bar(s_swap_bar, UI_COL_AMBER);

    /* Card 3: Power & Network */
    lv_obj_t *c_pwr = create_mon_card(page, "电源与网络", UI_COL_GREEN);
    lv_obj_set_style_pad_row(c_pwr, 5, 0);

    s_bat_info = create_info_line(c_pwr, "--% · 正常 · -- mV", UI_COL_TEXT);
    s_net_ip = create_info_line(c_pwr, "Wi-Fi: 未连网", UI_COL_TEXT_DIM);
    s_net_ssh = create_info_line(c_pwr, "SSH: 关闭", UI_COL_TEXT_DIM);
    s_net_adb = create_info_line(c_pwr, "ADB: 关闭", UI_COL_TEXT_DIM);

    return page;
}

void ui_sysmon_update(const a7_hw_state_t *hw, const a7_wifi_snapshot_t *wifi) {
    if (!hw || !wifi || !s_cpu_pct) {
        return;
    }

    /* Card 1: CPU */
    int cpu = hw->cpu_pct;
    if (cpu < 0) {
        cpu = 0;
    } else if (cpu > 100) {
        cpu = 100;
    }
    lv_label_set_text_fmt(s_cpu_pct, "%d%%", cpu);
    lv_bar_set_value(s_cpu_bar, cpu, LV_ANIM_OFF);
    lv_label_set_text_fmt(s_cpu_freq, "频率: %d MHz", hw->cpu_freq_mhz);

    int t_whole = hw->soc_temp_deci_c / 10;
    int t_frac = abs(hw->soc_temp_deci_c % 10);
    lv_label_set_text_fmt(s_cpu_temp, "温度: %d.%d°C", t_whole, t_frac);
    lv_label_set_text_fmt(s_cpu_proc, "进程: %d", hw->proc_count);

    /* Card 2: RAM & Swap */
    uint32_t mem_tot = hw->mem.mem_total_kb;
    uint32_t mem_av = hw->mem.mem_avail_kb;
    uint32_t mem_used = (mem_tot >= mem_av) ? (mem_tot - mem_av) : 0u;
    int ram_pct = (mem_tot > 0u) ? (int)((mem_used * 100u) / mem_tot) : 0;

    lv_label_set_text_fmt(s_ram_used, "已用 %u / %u MB",
                          (unsigned)((mem_used + 512u) / 1024u),
                          (unsigned)((mem_tot + 512u) / 1024u));
    lv_bar_set_value(s_ram_bar, ram_pct, LV_ANIM_OFF);

    unsigned av_tenths = (unsigned)((mem_av * 10u + 512u) / 1024u);
    lv_label_set_text_fmt(s_ram_avail, "可用: %u.%u MB",
                          av_tenths / 10u, av_tenths % 10u);

    uint32_t sw_tot = hw->mem.swap_total_kb;
    uint32_t sw_free = hw->mem.swap_free_kb;
    uint32_t sw_used = (sw_tot >= sw_free) ? (sw_tot - sw_free) : 0u;
    int sw_pct = (sw_tot > 0u) ? (int)((sw_used * 100u) / sw_tot) : 0;

    lv_label_set_text_fmt(s_swap_used, "交换 %u / %u MB",
                          (unsigned)((sw_used + 512u) / 1024u),
                          (unsigned)((sw_tot + 512u) / 1024u));
    lv_bar_set_value(s_swap_bar, sw_pct, LV_ANIM_OFF);

    /* Card 3: Power & Network */
    lv_label_set_text_fmt(s_bat_info, "%d%% · %s · %d mV",
                          hw->bat.capacity_pct,
                          translate_bat_status(&hw->bat),
                          hw->bat.voltage_mv);

    if (wifi->status.connected && wifi->status.ip[0] != '\0') {
        lv_label_set_text_fmt(s_net_ip, "IP: %s", wifi->status.ip);
        lv_obj_set_style_text_color(s_net_ip, UI_COLOR(UI_COL_CYAN), 0);
    } else if (wifi->status.connected) {
        lv_label_set_text(s_net_ip, "IP: 获取中...");
        lv_obj_set_style_text_color(s_net_ip, UI_COLOR(UI_COL_AMBER), 0);
    } else {
        lv_label_set_text(s_net_ip, "IP: 未连网");
        lv_obj_set_style_text_color(s_net_ip, UI_COLOR(UI_COL_TEXT_DIM), 0);
    }

    if (hw->ssh_running) {
        if (wifi->status.connected && wifi->status.ip[0] != '\0') {
            lv_label_set_text_fmt(s_net_ssh, "SSH: root@%s", wifi->status.ip);
        } else {
            lv_label_set_text(s_net_ssh, "SSH: 在线");
        }
        lv_obj_set_style_text_color(s_net_ssh, UI_COLOR(UI_COL_GREEN), 0);
    } else {
        lv_label_set_text(s_net_ssh, "SSH: 关闭");
        lv_obj_set_style_text_color(s_net_ssh, UI_COLOR(UI_COL_TEXT_DIM), 0);
    }

    if (hw->adb_running) {
        lv_label_set_text(s_net_adb, "ADB: 在线");
        lv_obj_set_style_text_color(s_net_adb, UI_COLOR(UI_COL_GREEN), 0);
    } else {
        lv_label_set_text(s_net_adb, "ADB: 关闭");
        lv_obj_set_style_text_color(s_net_adb, UI_COLOR(UI_COL_TEXT_DIM), 0);
    }
}
