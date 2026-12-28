#include "ui/ui_perf_overlay.h"
#include "ui/ui_theme.h"
#include "a7os/system.h"
#include "sys_hw_parse.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define OVERLAY_W          206
#define OVERLAY_H          42
#define OVERLAY_REFRESH_MS 500u

static a7_input_t *s_input = NULL;
static bool        s_is_stage2 = true;
static bool        s_enabled = false;
static int32_t     s_pos_x = 227;
static int32_t     s_pos_y = 126;
static bool        s_dragging = false;
static bool        s_drag_moved = false;

static lv_obj_t   *s_pill = NULL;
static lv_obj_t   *s_row1_cpu = NULL;
static lv_obj_t   *s_row1_npu = NULL;
static lv_obj_t   *s_row2_ram = NULL;
static lv_obj_t   *s_row2_tmp = NULL;

static bool            s_has_prev_cpu = false;
static a7_cpu_sample_t s_prev_cpu;
static uint64_t        s_last_tick_ms = 0;

static int32_t clamp_i32(int32_t v, int32_t lo, int32_t hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static ssize_t read_small_file(const char *path, char *buf, size_t sz) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        if (buf && sz > 0) buf[0] = '\0';
        return -1;
    }
    ssize_t n = read(fd, buf, sz - 1);
    close(fd);
    if (n <= 0) {
        buf[0] = '\0';
        return -1;
    }
    buf[n] = '\0';
    return n;
}

static void sync_input_ignore_rect(void) {
    if (!s_input) return;
    hal_input_set_overlay_rect(s_input, s_enabled && s_pill != NULL,
                               s_pos_x, s_pos_y, OVERLAY_W, OVERLAY_H);
}

static void save_overlay_prefs(void) {
    a7_prefs_t p;
    (void)a7_prefs_load(s_is_stage2, &p);
    p.perf_overlay_enabled = s_enabled;
    p.perf_overlay_x = (int)s_pos_x;
    p.perf_overlay_y = (int)s_pos_y;
    (void)a7_prefs_save(s_is_stage2, &p);
}

static void apply_position(int32_t x, int32_t y) {
    s_pos_x = clamp_i32(x, 2, UI_W - OVERLAY_W - 2);
    s_pos_y = clamp_i32(y, 2, UI_H - OVERLAY_H - 2);
    if (s_pill) {
        lv_obj_set_pos(s_pill, s_pos_x, s_pos_y);
    }
    sync_input_ignore_rect();
}

static void refresh_metrics(void) {
    if (!s_pill || !s_enabled) return;

    int cpu_pct = 0;
    char buf[2048];
    if (read_small_file("/proc/stat", buf, sizeof(buf)) > 0) {
        a7_cpu_sample_t cur;
        if (a7_parse_proc_stat(buf, &cur)) {
            if (s_has_prev_cpu) {
                cpu_pct = a7_calc_cpu_percent(s_prev_cpu, cur);
            }
            s_prev_cpu = cur;
            s_has_prev_cpu = true;
        }
    }

    int npu_pct = -1;
    bool npu_on = false;
    if (read_small_file("/proc/rknpu/load", buf, sizeof(buf)) > 0) {
        int v = 0;
        if (a7_parse_rknpu_load(buf, &v)) {
            npu_pct = v;
        }
    }
    if (read_small_file("/proc/rknpu/power", buf, sizeof(buf)) > 0) {
        npu_on = (strncmp(buf, "on", 2) == 0);
    }

    a7_mem_info_t mem;
    memset(&mem, 0, sizeof(mem));
    if (read_small_file("/proc/meminfo", buf, sizeof(buf)) > 0) {
        (void)a7_parse_meminfo(buf, &mem);
    }
    unsigned free_mb = (unsigned)((mem.mem_avail_kb + 512u) / 1024u);

    int temp_deci = 0;
    if (read_small_file("/sys/class/thermal/thermal_zone0/temp", buf, sizeof(buf)) > 0) {
        temp_deci = (int)(strtol(buf, NULL, 10) / 100L);
    }

    uint32_t cpu_col = (cpu_pct >= 85) ? UI_COL_RED
                     : (cpu_pct >= 60) ? UI_COL_ORANGE
                                       : UI_COL_BLUE;
    lv_label_set_text_fmt(s_row1_cpu, "CPU %2d%%", cpu_pct);
    lv_obj_set_style_text_color(s_row1_cpu, UI_COLOR(cpu_col), 0);

    if (npu_pct >= 0) {
        uint32_t npu_col = (npu_pct >= 75) ? UI_COL_RED
                         : (npu_pct > 0 || npu_on) ? UI_COL_GREEN
                                                   : UI_COL_MUTED;
        lv_label_set_text_fmt(s_row1_npu, "NPU %2d%%", npu_pct);
        lv_obj_set_style_text_color(s_row1_npu, UI_COLOR(npu_col), 0);
    } else {
        lv_label_set_text(s_row1_npu, "NPU --");
        lv_obj_set_style_text_color(s_row1_npu, UI_COLOR(UI_COL_DIM), 0);
    }

    lv_label_set_text_fmt(s_row2_ram, "RAM %uM", free_mb);

    int tw = temp_deci / 10;
    int tf = abs(temp_deci % 10);
    uint32_t tmp_col = (tw >= 65) ? UI_COL_RED
                     : (tw >= 52) ? UI_COL_ORANGE
                                  : UI_COL_MUTED;
    lv_label_set_text_fmt(s_row2_tmp, "%d.%d°C", tw, tf);
    lv_obj_set_style_text_color(s_row2_tmp, UI_COLOR(tmp_col), 0);
}

static void on_overlay_pressed(lv_event_t *e) {
    (void)e;
    s_dragging = true;
    s_drag_moved = false;
    if (s_pill) {
        lv_obj_set_style_border_color(s_pill, UI_COLOR(UI_COL_BLUE), 0);
        lv_obj_set_style_bg_opa(s_pill, 248, 0);
        lv_obj_move_foreground(s_pill);
    }
}

static void on_overlay_pressing(lv_event_t *e) {
    (void)e;
    if (!s_dragging || !s_pill) return;
    lv_indev_t *indev = lv_indev_active();
    if (!indev) return;
    lv_point_t vect;
    lv_indev_get_vect(indev, &vect);
    if (vect.x != 0 || vect.y != 0) {
        s_drag_moved = true;
        apply_position(s_pos_x + vect.x, s_pos_y + vect.y);
    }
}

static void on_overlay_released(lv_event_t *e) {
    (void)e;
    if (!s_dragging) return;
    s_dragging = false;
    if (s_pill) {
        lv_obj_set_style_border_color(s_pill, UI_COLOR(0x3A3A44u), 0);
        lv_obj_set_style_bg_opa(s_pill, 236, 0);
    }
    if (s_drag_moved) {
        save_overlay_prefs();
    }
}

static void on_overlay_close_clicked(lv_event_t *e) {
    (void)e;
    ui_perf_overlay_set_enabled(false, true);
}

void ui_perf_overlay_init(lv_obj_t *layer_top, a7_input_t *input, bool is_stage2) {
    ui_perf_overlay_deinit();
    s_input = input;
    s_is_stage2 = is_stage2;
    s_has_prev_cpu = false;
    s_last_tick_ms = 0;

    if (!layer_top) return;

    s_pill = lv_obj_create(layer_top);
    ui_style_clear_container(s_pill);
    lv_obj_set_size(s_pill, OVERLAY_W, OVERLAY_H);
    lv_obj_set_style_bg_color(s_pill, UI_COLOR(0x121216u), 0);
    lv_obj_set_style_bg_opa(s_pill, 236, 0);
    lv_obj_set_style_radius(s_pill, 12, 0);
    lv_obj_set_style_border_width(s_pill, 1, 0);
    lv_obj_set_style_border_color(s_pill, UI_COLOR(0x3A3A44u), 0);
    lv_obj_set_style_pad_hor(s_pill, 8, 0);
    lv_obj_set_style_pad_ver(s_pill, 4, 0);
    lv_obj_set_flex_flow(s_pill, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_pill, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_add_flag(s_pill, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_pill, on_overlay_pressed, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_pill, on_overlay_pressing, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(s_pill, on_overlay_released, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(s_pill, on_overlay_released, LV_EVENT_PRESS_LOST, NULL);

    lv_obj_t *r1 = lv_obj_create(s_pill);
    ui_style_clear_container(r1);
    lv_obj_remove_flag(r1, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(r1, OVERLAY_W - 44, 16);
    lv_obj_set_flex_flow(r1, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r1, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    s_row1_cpu = lv_label_create(r1);
    lv_label_set_text(s_row1_cpu, "CPU --%");
    lv_obj_set_style_text_font(s_row1_cpu, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_row1_cpu, UI_COLOR(UI_COL_BLUE), 0);

    s_row1_npu = lv_label_create(r1);
    lv_label_set_text(s_row1_npu, "NPU --%");
    lv_obj_set_style_text_font(s_row1_npu, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_row1_npu, UI_COLOR(UI_COL_GREEN), 0);

    lv_obj_t *r2 = lv_obj_create(s_pill);
    ui_style_clear_container(r2);
    lv_obj_remove_flag(r2, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(r2, OVERLAY_W - 44, 16);
    lv_obj_set_flex_flow(r2, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r2, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    s_row2_ram = lv_label_create(r2);
    lv_label_set_text(s_row2_ram, "RAM --M");
    lv_obj_set_style_text_font(s_row2_ram, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_row2_ram, UI_COLOR(UI_COL_PURPLE), 0);

    s_row2_tmp = lv_label_create(r2);
    lv_label_set_text(s_row2_tmp, "--.-°C");
    lv_obj_set_style_text_font(s_row2_tmp, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_row2_tmp, UI_COLOR(UI_COL_MUTED), 0);

    lv_obj_t *cls = lv_button_create(s_pill);
    lv_obj_add_flag(cls, LV_OBJ_FLAG_FLOATING);
    lv_obj_set_size(cls, 26, 26);
    lv_obj_align(cls, LV_ALIGN_RIGHT_MID, 4, 0);
    lv_obj_set_ext_click_area(cls, 6);
    ui_style_button(cls, 0x334155u, UI_COL_TEXT, 13);
    lv_obj_add_event_cb(cls, on_overlay_close_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *cls_lbl = lv_label_create(cls);
    lv_obj_set_style_text_font(cls_lbl, UI_FONT_14, 0);
    lv_label_set_text(cls_lbl, "×");
    lv_obj_center(cls_lbl);

    ui_perf_overlay_reload_prefs();
}

void ui_perf_overlay_deinit(void) {
    if (s_input) {
        hal_input_set_overlay_rect(s_input, false, 0, 0, 0, 0);
    }
    if (s_pill) {
        lv_obj_delete(s_pill);
        s_pill = NULL;
    }
    s_row1_cpu = NULL;
    s_row1_npu = NULL;
    s_row2_ram = NULL;
    s_row2_tmp = NULL;
    s_dragging = false;
}

void ui_perf_overlay_reload_prefs(void) {
    a7_prefs_t p;
    (void)a7_prefs_load(s_is_stage2, &p);
    s_enabled = p.perf_overlay_enabled;
    apply_position((int32_t)p.perf_overlay_x, (int32_t)p.perf_overlay_y);
    if (s_pill) {
        if (s_enabled) {
            lv_obj_remove_flag(s_pill, LV_OBJ_FLAG_HIDDEN);
            lv_obj_move_foreground(s_pill);
            refresh_metrics();
        } else {
            lv_obj_add_flag(s_pill, LV_OBJ_FLAG_HIDDEN);
        }
    }
    sync_input_ignore_rect();
}

void ui_perf_overlay_set_enabled(bool enabled, bool save_prefs) {
    s_enabled = enabled;
    if (s_pill) {
        if (s_enabled) {
            lv_obj_remove_flag(s_pill, LV_OBJ_FLAG_HIDDEN);
            lv_obj_move_foreground(s_pill);
            refresh_metrics();
        } else {
            lv_obj_add_flag(s_pill, LV_OBJ_FLAG_HIDDEN);
        }
    }
    sync_input_ignore_rect();
    if (save_prefs) {
        save_overlay_prefs();
    }
}

bool ui_perf_overlay_is_enabled(void) {
    return s_enabled;
}

void ui_perf_overlay_tick(uint64_t now_ms) {
    if (!s_enabled || !s_pill) return;
    if (s_last_tick_ms == 0 || (now_ms >= s_last_tick_ms &&
                                (now_ms - s_last_tick_ms) >= OVERLAY_REFRESH_MS)) {
        refresh_metrics();
        s_last_tick_ms = now_ms;
    }
}
