#include "a7_app_shade.h"
#include "a7os/scanner.h"
#include "ui/ui_anim.h"
#include "ui/ui_theme.h"
#include "ui/ui_toast.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define APP_BL_PATH  "/sys/class/backlight/backlight/brightness"
#define APP_BAT_PATH "/sys/class/power_supply/battery/capacity"

static a7_display_t          *s_disp = NULL;
static a7_input_t            *s_input = NULL;
static a7_app_shade_exit_cb_t s_on_exit = NULL;
static void                  *s_on_exit_ud = NULL;

static bool      s_open = false;
static bool      s_dragging = false;
static bool      s_syncing = false;
static bool      s_led_on = false;
static int       s_saved_vol = 20;

static lv_obj_t *s_panel = NULL;
static lv_obj_t *s_hdr_info = NULL;
static lv_obj_t *s_bright_sl = NULL;
static lv_obj_t *s_bright_val = NULL;
static lv_obj_t *s_vol_sl = NULL;
static lv_obj_t *s_vol_val = NULL;
static lv_obj_t *s_led_btn = NULL;
static lv_obj_t *s_led_dot = NULL;
static lv_obj_t *s_led_state_lbl = NULL;

static int read_int_file(const char *path, int fallback) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return fallback;
    char buf[32];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return fallback;
    buf[n] = '\0';
    char *endp = NULL;
    long v = strtol(buf, &endp, 10);
    return (endp && endp != buf) ? (int)v : fallback;
}

static void write_brightness(int v) {
    if (v < 10) v = 10;
    if (v > 255) v = 255;
    int fd = open(APP_BL_PATH, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return;
    char buf[16];
    int n = snprintf(buf, sizeof(buf), "%d\n", v);
    if (n > 0) (void)write(fd, buf, (size_t)n);
    close(fd);
}

static int read_volume(void) {
    if (access("/usr/bin/tinymix", X_OK) != 0) return s_saved_vol;
    int pfd[2];
    if (pipe(pfd) != 0) return s_saved_vol;
    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return s_saved_vol;
    }
    if (pid == 0) {
        close(pfd[0]);
        (void)dup2(pfd[1], STDOUT_FILENO);
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            (void)dup2(dn, STDIN_FILENO);
            (void)dup2(dn, STDERR_FILENO);
            if (dn > STDERR_FILENO) close(dn);
        }
        if (pfd[1] > STDERR_FILENO) close(pfd[1]);
        char *argv[] = { (char *)"/usr/bin/tinymix", (char *)"get", (char *)"23", NULL };
        execv(argv[0], argv);
        _exit(127);
    }
    close(pfd[1]);
    char buf[64];
    ssize_t n = read(pfd[0], buf, sizeof(buf) - 1);
    close(pfd[0]);
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    if (n > 0) {
        buf[n] = '\0';
        int v = (int)strtol(buf, NULL, 10);
        if (v >= 0 && v <= 30) return v;
    }
    return s_saved_vol;
}

static void write_volume(int v) {
    if (v < 0) v = 0;
    if (v > 30) v = 30;
    if (v > 0) s_saved_vol = v;
    if (access("/usr/bin/tinymix", X_OK) != 0) return;
    pid_t pid = fork();
    if (pid < 0) return;
    if (pid == 0) {
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            (void)dup2(dn, STDIN_FILENO);
            (void)dup2(dn, STDOUT_FILENO);
            (void)dup2(dn, STDERR_FILENO);
            if (dn > STDERR_FILENO) close(dn);
        }
        char vbuf[16];
        snprintf(vbuf, sizeof(vbuf), "%d", v);
        char *argv[] = { (char *)"/usr/bin/tinymix", (char *)"set", (char *)"23", vbuf, NULL };
        execv(argv[0], argv);
        _exit(127);
    }
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
}

static uint32_t calc_slide_ms(int32_t cur_y, int32_t target_y,
                              uint32_t min_ms, uint32_t max_ms) {
    int32_t dist = target_y - cur_y;
    if (dist < 0) dist = -dist;
    if (dist <= 0) return 0;
    uint32_t ms = min_ms + (uint32_t)((dist * (int32_t)(max_ms - min_ms)) / UI_H);
    return (ms > max_ms) ? max_ms : ms;
}

static void sync_led_ui(bool on) {
    s_led_on = on;
    if (!s_led_btn || !s_led_state_lbl || !s_led_dot) return;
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

static void on_close_done(lv_obj_t *obj, void *ud) {
    (void)obj;
    (void)ud;
    if (!s_open && !s_dragging && s_panel) {
        lv_obj_add_flag(s_panel, LV_OBJ_FLAG_HIDDEN);
    }
}

static void on_close_clicked(lv_event_t *e) {
    (void)e;
    a7_app_shade_close(true);
}

static void on_home_clicked(lv_event_t *e) {
    (void)e;
    a7_app_shade_close(false);
    if (s_on_exit) {
        s_on_exit(s_on_exit_ud);
    }
}

static void on_sleep_clicked(lv_event_t *e) {
    (void)e;
    a7_app_shade_close(false);
    if (s_disp) {
        (void)hal_display_set_power(s_disp, false);
    }
}

static void on_mute_clicked(lv_event_t *e) {
    (void)e;
    int cur = read_volume();
    int next = (cur > 0) ? 0 : (s_saved_vol > 0 ? s_saved_vol : 20);
    write_volume(next);
    a7_app_shade_refresh();
    ui_toast_show(next == 0 ? "已静音" : "已恢复音量", 1200);
}

static void on_shot_clicked(lv_event_t *e) {
    (void)e;
    if (!s_disp) return;
    a7_app_shade_close(false);
    lv_refr_now(NULL);
    (void)mkdir("/userdisk/a7os", 0755);
    (void)mkdir("/userdisk/a7os/captures", 0755);
    time_t now_t = time(NULL);
    struct tm tm_now;
    char path[128];
    if (localtime_r(&now_t, &tm_now) != NULL) {
        snprintf(path, sizeof(path),
                 "/userdisk/a7os/captures/app_%04d%02d%02d_%02d%02d%02d.ppm",
                 tm_now.tm_year + 1900, tm_now.tm_mon + 1, tm_now.tm_mday,
                 tm_now.tm_hour, tm_now.tm_min, tm_now.tm_sec);
    } else {
        snprintf(path, sizeof(path), "/userdisk/a7os/captures/app_shot.ppm");
    }
    bool ok = hal_display_capture_ppm(s_disp, path);
    ui_toast_show(ok ? "截图已保存到 captures/" : "截图失败", 1800);
}

static void on_bright_changed(lv_event_t *e) {
    if (s_syncing) return;
    int v = (int)lv_slider_get_value(lv_event_get_target_obj(e));
    lv_label_set_text_fmt(s_bright_val, "%d", v);
    write_brightness(v);
}

static void on_vol_changed(lv_event_t *e) {
    if (s_syncing) return;
    int v = (int)lv_slider_get_value(lv_event_get_target_obj(e));
    lv_label_set_text_fmt(s_vol_val, "%d/30", v);
}

static void on_vol_released(lv_event_t *e) {
    if (s_syncing) return;
    int v = (int)lv_slider_get_value(lv_event_get_target_obj(e));
    lv_label_set_text_fmt(s_vol_val, "%d/30", v);
    write_volume(v);
}

static void on_led_clicked(lv_event_t *e) {
    (void)e;
    (void)a7_scanner_set_led(s_led_on ? 0 : 255);
    sync_led_ui(a7_scanner_get_led() > 0);
}

static lv_obj_t *make_pill(lv_obj_t *parent, int32_t w, const char *txt,
                           uint32_t bg, lv_event_cb_t cb) {
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_size(btn, w, 22);
    ui_style_button(btn, bg, UI_COL_TEXT, 11);
    ui_anim_bind_press_feedback(btn);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lbl = lv_label_create(btn);
    lv_label_set_text(lbl, txt);
    lv_obj_set_style_text_font(lbl, UI_FONT_14, 0);
    lv_obj_center(lbl);
    return btn;
}

static lv_obj_t *make_slider(lv_obj_t *parent, const char *name,
                             const char *init_v, uint32_t fill_hex,
                             int32_t lo, int32_t hi, int32_t cur,
                             lv_obj_t **out_val) {
    lv_obj_t *sl = lv_slider_create(parent);
    lv_obj_set_size(sl, 296, 40);
    lv_slider_set_range(sl, lo, hi);
    lv_slider_set_value(sl, cur, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(sl, UI_COLOR(UI_COL_SURFACE), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(sl, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(sl, 18, LV_PART_MAIN);
    lv_obj_set_style_border_width(sl, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(sl, 0, LV_PART_MAIN);
    lv_obj_set_style_clip_corner(sl, true, LV_PART_MAIN);
    lv_obj_set_style_bg_color(sl, UI_COLOR(fill_hex), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(sl, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_radius(sl, 18, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(sl, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_set_style_border_width(sl, 0, LV_PART_KNOB);
    lv_obj_set_style_pad_all(sl, 0, LV_PART_KNOB);

    lv_obj_t *l = lv_label_create(sl);
    lv_label_set_text(l, name);
    lv_obj_set_style_text_font(l, UI_FONT_14, 0);
    lv_obj_set_style_text_color(l, UI_COLOR(UI_COL_TEXT), 0);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(l, LV_ALIGN_LEFT_MID, 12, 0);

    lv_obj_t *r = lv_label_create(sl);
    lv_label_set_text(r, init_v);
    lv_obj_set_style_text_font(r, UI_FONT_14, 0);
    lv_obj_set_style_text_color(r, UI_COLOR(UI_COL_TEXT), 0);
    lv_obj_remove_flag(r, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(r, LV_ALIGN_RIGHT_MID, -12, 0);
    if (out_val) *out_val = r;
    return sl;
}

static void make_tile(lv_obj_t *parent, const char *icon, const char *title,
                      const char *sub, uint32_t bg_hex, lv_event_cb_t cb) {
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_size(btn, 152, 59);
    ui_style_card(btn, 16);
    ui_anim_bind_press_feedback(btn);
    lv_obj_set_style_bg_color(btn, UI_COLOR(bg_hex), 0);
    lv_obj_set_style_pad_hor(btn, 12, 0);
    lv_obj_set_style_pad_ver(btn, 6, 0);
    lv_obj_set_flex_flow(btn, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(btn, 2, 0);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *top = lv_obj_create(btn);
    ui_style_clear_container(top);
    lv_obj_remove_flag(top, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(top, 128, 20);
    lv_obj_set_flex_flow(top, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(top, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(top, 6, 0);

    lv_obj_t *ico = lv_label_create(top);
    lv_label_set_text(ico, icon);
    lv_obj_set_style_text_font(ico, UI_FONT_14, 0);
    lv_obj_set_style_text_color(ico, UI_COLOR(UI_COL_TEXT), 0);

    lv_obj_t *tl = lv_label_create(top);
    lv_label_set_text(tl, title);
    lv_obj_set_style_text_font(tl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(tl, UI_COLOR(UI_COL_TEXT), 0);

    lv_obj_t *sl = lv_label_create(btn);
    lv_label_set_text(sl, sub);
    lv_obj_set_style_text_font(sl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(sl, UI_COLOR(UI_COL_TEXT), 0);
    lv_obj_set_style_text_opa(sl, LV_OPA_80, 0);
}

void a7_app_shade_init(lv_obj_t *parent,
                       a7_display_t *disp,
                       a7_input_t *input,
                       a7_app_shade_exit_cb_t on_exit_home,
                       void *ud) {
    a7_app_shade_deinit();
    s_disp = disp;
    s_input = input;
    s_on_exit = on_exit_home;
    s_on_exit_ud = ud;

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

    /* Header */
    lv_obj_t *hdr = lv_obj_create(s_panel);
    ui_style_clear_container(hdr);
    lv_obj_set_size(hdr, 620, 24);
    lv_obj_set_flex_flow(hdr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(hdr, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    s_hdr_info = lv_label_create(hdr);
    lv_label_set_text(s_hdr_info, "全局控制中心");
    lv_obj_set_style_text_font(s_hdr_info, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_hdr_info, UI_COLOR(UI_COL_MUTED), 0);

    lv_obj_t *hdr_r = lv_obj_create(hdr);
    ui_style_clear_container(hdr_r);
    lv_obj_set_size(hdr_r, 260, 24);
    lv_obj_set_flex_flow(hdr_r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(hdr_r, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(hdr_r, 8, 0);

    (void)make_pill(hdr_r, 82, "返回桌面", UI_COL_BLUE, on_home_clicked);
    (void)make_pill(hdr_r, 56, "锁屏", UI_COL_SURFACE_HI, on_sleep_clicked);
    (void)make_pill(hdr_r, 56, "收起", UI_COL_BTN_SEC, on_close_clicked);

    /* Body */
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

    s_bright_sl = make_slider(left, "亮度", "128", UI_COL_BLUE, 10, 255, 128, &s_bright_val);
    lv_obj_add_event_cb(s_bright_sl, on_bright_changed, LV_EVENT_VALUE_CHANGED, NULL);

    s_vol_sl = make_slider(left, "音量", "20/30", UI_COL_ORANGE, 0, 30, 20, &s_vol_val);
    lv_obj_add_event_cb(s_vol_sl, on_vol_changed, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(s_vol_sl, on_vol_released, LV_EVENT_RELEASED, NULL);

    s_led_btn = lv_button_create(left);
    lv_obj_set_size(s_led_btn, 296, 34);
    ui_style_card(s_led_btn, 17);
    ui_anim_bind_press_feedback(s_led_btn);
    lv_obj_set_style_pad_hor(s_led_btn, 12, 0);
    lv_obj_set_flex_flow(s_led_btn, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_led_btn, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_event_cb(s_led_btn, on_led_clicked, LV_EVENT_CLICKED, NULL);

    lv_obj_t *led_l = lv_obj_create(s_led_btn);
    ui_style_clear_container(led_l);
    lv_obj_remove_flag(led_l, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(led_l, LV_SIZE_CONTENT, 20);
    lv_obj_set_flex_flow(led_l, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(led_l, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(led_l, 8, 0);

    s_led_dot = lv_obj_create(led_l);
    ui_style_clear_container(s_led_dot);
    lv_obj_set_size(s_led_dot, 8, 8);
    lv_obj_set_style_radius(s_led_dot, 4, 0);
    lv_obj_set_style_bg_color(s_led_dot, UI_COLOR(UI_COL_DIM), 0);
    lv_obj_set_style_bg_opa(s_led_dot, LV_OPA_COVER, 0);

    lv_obj_t *ll = lv_label_create(led_l);
    lv_label_set_text(ll, "扫描补光灯开关");
    lv_obj_set_style_text_font(ll, UI_FONT_14, 0);
    lv_obj_set_style_text_color(ll, UI_COLOR(UI_COL_TEXT), 0);

    s_led_state_lbl = lv_label_create(s_led_btn);
    lv_label_set_text(s_led_state_lbl, "已关闭");
    lv_obj_set_style_text_font(s_led_state_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_led_state_lbl, UI_COLOR(UI_COL_MUTED), 0);

    /* Right 2x2 quick action tiles */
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

    make_tile(r1, LV_SYMBOL_HOME, "返回桌面", "退出当前应用", UI_COL_BLUE, on_home_clicked);
    make_tile(r1, LV_SYMBOL_VOLUME_MAX, "静音切换", "快速开关声音", UI_COL_SURFACE_HI, on_mute_clicked);

    lv_obj_t *r2 = lv_obj_create(right);
    ui_style_clear_container(r2);
    lv_obj_set_size(r2, 314, 59);
    lv_obj_set_flex_flow(r2, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r2, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    make_tile(r2, LV_SYMBOL_SAVE, "截屏保存", "存 captures/", UI_COL_PURPLE, on_shot_clicked);
    make_tile(r2, LV_SYMBOL_POWER, "立即息屏", "按电源键唤醒", UI_COL_SURFACE, on_sleep_clicked);

    /* Handle */
    lv_obj_t *hbar = lv_obj_create(s_panel);
    ui_style_clear_container(hbar);
    lv_obj_set_size(hbar, 48, 4);
    lv_obj_set_style_bg_color(hbar, UI_COLOR(UI_COL_DIM), 0);
    lv_obj_set_style_bg_opa(hbar, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(hbar, 2, 0);

    a7_app_shade_refresh();
}

void a7_app_shade_deinit(void) {
    s_disp = NULL;
    s_input = NULL;
    s_on_exit = NULL;
    s_on_exit_ud = NULL;
    s_open = false;
    s_dragging = false;
    s_panel = NULL;
    s_hdr_info = NULL;
    s_bright_sl = NULL;
    s_vol_sl = NULL;
    s_led_btn = NULL;
    s_led_dot = NULL;
    s_led_state_lbl = NULL;
}

void a7_app_shade_refresh(void) {
    if (!s_panel) return;
    s_syncing = true;

    time_t now_t = time(NULL);
    struct tm tm_now;
    char tbuf[16] = "00:00";
    if (localtime_r(&now_t, &tm_now) != NULL) {
        snprintf(tbuf, sizeof(tbuf), "%02d:%02d", tm_now.tm_hour, tm_now.tm_min);
    }
    int bat = read_int_file(APP_BAT_PATH, 0);
    lv_label_set_text_fmt(s_hdr_info, "%s · 控制中心 · %d%%", tbuf, bat);

    int br = read_int_file(APP_BL_PATH, 128);
    if (s_bright_sl && !lv_obj_has_state(s_bright_sl, LV_STATE_PRESSED)) {
        lv_slider_set_value(s_bright_sl, br, LV_ANIM_OFF);
        lv_label_set_text_fmt(s_bright_val, "%d", br);
    }
    int vol = read_volume();
    if (s_vol_sl && !lv_obj_has_state(s_vol_sl, LV_STATE_PRESSED)) {
        lv_slider_set_value(s_vol_sl, vol, LV_ANIM_OFF);
        lv_label_set_text_fmt(s_vol_val, "%d/30", vol);
    }
    sync_led_ui(a7_scanner_get_led() > 0);
    s_syncing = false;
}

void a7_app_shade_set_drag_y(int32_t offset_y) {
    if (!s_panel) return;
    if (offset_y < 0) offset_y = 0;
    if (offset_y > UI_H) offset_y = UI_H;

    if (!s_dragging) {
        s_dragging = true;
        lv_anim_delete(s_panel, NULL);
        if (lv_obj_has_flag(s_panel, LV_OBJ_FLAG_HIDDEN)) {
            a7_app_shade_refresh();
            lv_obj_remove_flag(s_panel, LV_OBJ_FLAG_HIDDEN);
            lv_obj_move_foreground(s_panel);
        }
    }

    int32_t target_y = offset_y - UI_H;
    if (lv_obj_get_y(s_panel) != target_y) {
        lv_obj_set_y(s_panel, target_y);
    }
}

void a7_app_shade_open(bool animate) {
    if (!s_panel) return;
    bool was_hidden = lv_obj_has_flag(s_panel, LV_OBJ_FLAG_HIDDEN);
    s_open = true;
    s_dragging = false;
    if (was_hidden) {
        lv_obj_remove_flag(s_panel, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_panel);
    }
    a7_app_shade_refresh();
    if (s_input) {
        hal_input_set_shade_state(s_input, true, false);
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

void a7_app_shade_close(bool animate) {
    if (!s_panel) return;
    s_open = false;
    s_dragging = false;
    if (s_input) {
        hal_input_set_shade_state(s_input, false, false);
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

bool a7_app_shade_is_open(void) {
    return s_open;
}
