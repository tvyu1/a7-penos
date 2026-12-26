#include "ui/ui_manager.h"
#include "ui/ui_anim.h"
#include "ui/ui_perf_overlay.h"
#include "ui/ui_theme.h"
#include "ui/ui_toast.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static lv_obj_t *s_cpu_pct = NULL;
static lv_obj_t *s_npu_pct = NULL;
static lv_obj_t *s_cpu_bar = NULL;
static lv_obj_t *s_npu_bar = NULL;
static lv_obj_t *s_cpu_freq_temp = NULL;
static lv_obj_t *s_npu_meta = NULL;

static lv_obj_t *s_ram_used = NULL;
static lv_obj_t *s_ram_bar = NULL;
static lv_obj_t *s_ram_avail = NULL;
static lv_obj_t *s_swap_used = NULL;
static lv_obj_t *s_swap_bar = NULL;

static lv_obj_t *s_overlay_btn = NULL;
static lv_obj_t *s_overlay_lbl = NULL;
static lv_obj_t *s_bat_main = NULL;
static lv_obj_t *s_bat_volt = NULL;
static lv_obj_t *s_net_ip = NULL;
static lv_obj_t *s_net_ssh = NULL;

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

static void sync_overlay_btn(void) {
    if (!s_overlay_btn || !s_overlay_lbl) return;
    bool on = ui_perf_overlay_is_enabled();
    lv_obj_set_style_bg_color(s_overlay_btn,
                              UI_COLOR(on ? UI_COL_BLUE : UI_COL_SURFACE_HI), 0);
    lv_obj_set_style_text_color(s_overlay_lbl,
                                UI_COLOR(on ? UI_COL_TEXT : UI_COL_MUTED), 0);
    lv_label_set_text(s_overlay_lbl, on ? "悬浮窗 开" : "悬浮窗 关");
}

static void on_overlay_toggle_clicked(lv_event_t *e) {
    (void)e;
    bool next = !ui_perf_overlay_is_enabled();
    ui_perf_overlay_set_enabled(next, true);
    sync_overlay_btn();
    ui_toast_show(next ? "性能悬浮窗已开启（可任意拖动）" : "性能悬浮窗已关闭", 1600);
}

static lv_obj_t *create_mon_card(lv_obj_t *parent, const char *title) {
    lv_obj_t *card = lv_obj_create(parent);
    ui_style_card(card, 20);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(card, 200, 130);
    lv_obj_set_style_pad_hor(card, 12, 0);
    lv_obj_set_style_pad_ver(card, 9, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    if (title && title[0] != '\0') {
        lv_obj_t *hdr = lv_label_create(card);
        lv_label_set_text(hdr, title);
        lv_obj_set_style_text_font(hdr, UI_FONT_14, 0);
        lv_obj_set_style_text_color(hdr, UI_COLOR(UI_COL_MUTED), 0);
    }

    return card;
}

static lv_obj_t *create_info_line(lv_obj_t *parent, const char *initial,
                                  const lv_font_t *font, uint32_t col_hex) {
    lv_obj_t *lbl = lv_label_create(parent);
    lv_label_set_text(lbl, initial);
    lv_label_set_long_mode(lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_width(lbl, 176);
    lv_obj_set_style_text_font(lbl, font, 0);
    lv_obj_set_style_text_color(lbl, UI_COLOR(col_hex), 0);
    return lbl;
}

lv_obj_t *ui_sysmon_create(lv_obj_t *parent, a7_ui_ctx_t *ctx) {
    (void)ctx;

    lv_obj_t *page = lv_obj_create(parent);
    ui_style_clear_container(page);
    lv_obj_set_pos(page, 0, 0);
    lv_obj_set_size(page, UI_W, UI_CONTENT_H);
    lv_obj_set_style_pad_hor(page, 10, 0);
    lv_obj_set_style_pad_ver(page, 7, 0);
    lv_obj_set_style_pad_column(page, 10, 0);
    lv_obj_set_flex_flow(page, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(page, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);

    /* Card 1: Processor & NPU (200x130) */
    lv_obj_t *c_cpu = create_mon_card(page, NULL);

    lv_obj_t *cpu_row = lv_obj_create(c_cpu);
    ui_style_clear_container(cpu_row);
    lv_obj_set_size(cpu_row, 176, 18);
    lv_obj_set_flex_flow(cpu_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(cpu_row, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    s_cpu_pct = lv_label_create(cpu_row);
    lv_label_set_text(s_cpu_pct, "CPU 0%");
    lv_obj_set_style_text_font(s_cpu_pct, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_cpu_pct, UI_COLOR(UI_COL_BLUE), 0);

    s_npu_pct = lv_label_create(cpu_row);
    lv_label_set_text(s_npu_pct, "NPU 0%");
    lv_obj_set_style_text_font(s_npu_pct, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_npu_pct, UI_COLOR(UI_COL_GREEN), 0);

    s_cpu_bar = lv_bar_create(c_cpu);
    lv_obj_set_size(s_cpu_bar, 176, 8);
    lv_bar_set_range(s_cpu_bar, 0, 100);
    lv_bar_set_value(s_cpu_bar, 0, LV_ANIM_OFF);
    ui_style_bar(s_cpu_bar, UI_COL_BLUE, 4);

    s_npu_bar = lv_bar_create(c_cpu);
    lv_obj_set_size(s_npu_bar, 176, 8);
    lv_bar_set_range(s_npu_bar, 0, 100);
    lv_bar_set_value(s_npu_bar, 0, LV_ANIM_OFF);
    ui_style_bar(s_npu_bar, UI_COL_GREEN, 4);

    s_cpu_freq_temp = create_info_line(c_cpu, "--M · --.-°C · 进程--",
                                       UI_FONT_14, UI_COL_MUTED);
    s_npu_meta = create_info_line(c_cpu, "NPU --MHz · 待机",
                                  UI_FONT_14, UI_COL_DIM);

    /* Card 2: Memory & Swap (200x130) */
    lv_obj_t *c_mem = create_mon_card(page, "内存与交换");

    s_ram_used = create_info_line(c_mem, "已用 -- / -- MB",
                                  UI_FONT_14, UI_COL_TEXT);

    s_ram_bar = lv_bar_create(c_mem);
    lv_obj_set_size(s_ram_bar, 176, 9);
    lv_bar_set_range(s_ram_bar, 0, 100);
    lv_bar_set_value(s_ram_bar, 0, LV_ANIM_OFF);
    ui_style_bar(s_ram_bar, UI_COL_PURPLE, 4);

    s_ram_avail = create_info_line(c_mem, "可用 --.- MB",
                                   UI_FONT_14, UI_COL_MUTED);
    s_swap_used = create_info_line(c_mem, "交换 -- MB",
                                   UI_FONT_14, UI_COL_MUTED);

    s_swap_bar = lv_bar_create(c_mem);
    lv_obj_set_size(s_swap_bar, 176, 6);
    lv_bar_set_range(s_swap_bar, 0, 100);
    lv_bar_set_value(s_swap_bar, 0, LV_ANIM_OFF);
    ui_style_bar(s_swap_bar, UI_COL_ORANGE, 3);

    /* Card 3: Power, Network & Floating Overlay Toggle (200x130) */
    lv_obj_t *c_pwr = create_mon_card(page, NULL);

    lv_obj_t *pwr_hdr = lv_obj_create(c_pwr);
    ui_style_clear_container(pwr_hdr);
    lv_obj_set_size(pwr_hdr, 176, 24);
    lv_obj_set_flex_flow(pwr_hdr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(pwr_hdr, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *pwr_ttl = lv_label_create(pwr_hdr);
    lv_label_set_text(pwr_ttl, "电源网络");
    lv_obj_set_style_text_font(pwr_ttl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(pwr_ttl, UI_COLOR(UI_COL_MUTED), 0);

    s_overlay_btn = lv_button_create(pwr_hdr);
    lv_obj_set_size(s_overlay_btn, 84, 22);
    ui_style_button(s_overlay_btn, UI_COL_SURFACE_HI, UI_COL_MUTED, 11);
    ui_anim_bind_press_feedback(s_overlay_btn);
    lv_obj_add_event_cb(s_overlay_btn, on_overlay_toggle_clicked, LV_EVENT_CLICKED, NULL);
    s_overlay_lbl = lv_label_create(s_overlay_btn);
    lv_label_set_text(s_overlay_lbl, "悬浮窗 关");
    lv_obj_set_style_text_font(s_overlay_lbl, UI_FONT_14, 0);
    lv_obj_center(s_overlay_lbl);

    s_bat_main = create_info_line(c_pwr, "--% · 正常",
                                  UI_FONT_14, UI_COL_TEXT);
    s_bat_volt = create_info_line(c_pwr, "-- mV",
                                  UI_FONT_14, UI_COL_MUTED);
    s_net_ip = create_info_line(c_pwr, "IP: 未连网",
                                UI_FONT_14, UI_COL_MUTED);
    s_net_ssh = create_info_line(c_pwr, "SSH 已关",
                                 UI_FONT_14, UI_COL_DIM);

    sync_overlay_btn();
    return page;
}

void ui_sysmon_update(const a7_hw_state_t *hw, const a7_wifi_snapshot_t *wifi) {
    if (!hw || !wifi || !s_cpu_pct) {
        return;
    }

    sync_overlay_btn();

    /* Card 1: CPU & NPU */
    int cpu = hw->cpu_pct;
    if (cpu < 0) cpu = 0;
    else if (cpu > 100) cpu = 100;
    lv_label_set_text_fmt(s_cpu_pct, "CPU %d%%", cpu);
    lv_bar_set_value(s_cpu_bar, cpu, LV_ANIM_OFF);

    if (hw->npu_pct >= 0) {
        int npu = hw->npu_pct;
        if (npu > 100) npu = 100;
        lv_label_set_text_fmt(s_npu_pct, "NPU %d%%", npu);
        lv_bar_set_value(s_npu_bar, npu, LV_ANIM_OFF);
        lv_obj_set_style_text_color(
            s_npu_pct,
            UI_COLOR((npu > 0 || hw->npu_on) ? UI_COL_GREEN : UI_COL_MUTED), 0);
        lv_label_set_text_fmt(s_npu_meta, "NPU %dMHz · %s",
                              hw->npu_freq_mhz,
                              hw->npu_on ? "运行中" : "休眠");
        lv_obj_set_style_text_color(
            s_npu_meta,
            UI_COLOR(hw->npu_on ? UI_COL_GREEN : UI_COL_DIM), 0);
    } else {
        lv_label_set_text(s_npu_pct, "NPU --");
        lv_bar_set_value(s_npu_bar, 0, LV_ANIM_OFF);
        lv_label_set_text(s_npu_meta, "NPU 不可用");
        lv_obj_set_style_text_color(s_npu_meta, UI_COLOR(UI_COL_DIM), 0);
    }

    int t_whole = hw->soc_temp_deci_c / 10;
    int t_frac = abs(hw->soc_temp_deci_c % 10);
    lv_label_set_text_fmt(s_cpu_freq_temp, "%dM · %d.%d°C · %d进程",
                          hw->cpu_freq_mhz, t_whole, t_frac, hw->proc_count);

    /* Card 2: Memory & Swap */
    uint32_t mem_tot = hw->mem.mem_total_kb;
    uint32_t mem_av = hw->mem.mem_avail_kb;
    uint32_t mem_used = (mem_tot >= mem_av) ? (mem_tot - mem_av) : 0u;
    int ram_pct = (mem_tot > 0u) ? (int)((mem_used * 100u) / mem_tot) : 0;

    lv_label_set_text_fmt(s_ram_used, "已用 %u / %u MB",
                          (unsigned)((mem_used + 512u) / 1024u),
                          (unsigned)((mem_tot + 512u) / 1024u));
    lv_bar_set_value(s_ram_bar, ram_pct, LV_ANIM_OFF);

    unsigned av_tenths = (unsigned)((mem_av * 10u + 512u) / 1024u);
    lv_label_set_text_fmt(s_ram_avail, "可用 %u.%u MB",
                          av_tenths / 10u, av_tenths % 10u);

    uint32_t sw_tot = hw->mem.swap_total_kb;
    uint32_t sw_free = hw->mem.swap_free_kb;
    uint32_t sw_used = (sw_tot >= sw_free) ? (sw_tot - sw_free) : 0u;
    int sw_pct = (sw_tot > 0u) ? (int)((sw_used * 100u) / sw_tot) : 0;

    lv_label_set_text_fmt(s_swap_used, "交换 %u MB",
                          (unsigned)((sw_used + 512u) / 1024u));
    lv_bar_set_value(s_swap_bar, sw_pct, LV_ANIM_OFF);

    /* Card 3: Power & Network */
    lv_label_set_text_fmt(s_bat_main, "%d%% · %s",
                          hw->bat.capacity_pct,
                          translate_bat_status(&hw->bat));
    lv_label_set_text_fmt(s_bat_volt, "%d mV", hw->bat.voltage_mv);

    if (wifi->status.connected && wifi->status.ip[0] != '\0') {
        lv_label_set_text_fmt(s_net_ip, "IP: %s", wifi->status.ip);
        lv_obj_set_style_text_color(s_net_ip, UI_COLOR(UI_COL_BLUE), 0);
    } else if (wifi->status.connected) {
        lv_label_set_text(s_net_ip, "IP: 获取中...");
        lv_obj_set_style_text_color(s_net_ip, UI_COLOR(UI_COL_ORANGE), 0);
    } else {
        lv_label_set_text(s_net_ip, "IP: 未连网");
        lv_obj_set_style_text_color(s_net_ip, UI_COLOR(UI_COL_MUTED), 0);
    }

    if (hw->ssh_running) {
        if (wifi->status.connected && wifi->status.ip[0] != '\0') {
            lv_label_set_text_fmt(s_net_ssh, "root@%s", wifi->status.ip);
        } else {
            lv_label_set_text(s_net_ssh, "SSH 在线");
        }
        lv_obj_set_style_text_color(s_net_ssh, UI_COLOR(UI_COL_GREEN), 0);
    } else {
        lv_label_set_text(s_net_ssh, "SSH 已关");
        lv_obj_set_style_text_color(s_net_ssh, UI_COLOR(UI_COL_DIM), 0);
    }
}
