#include "a7os/app.h"
#include "a7os/scanner.h"
#include "a7_app_shade.h"
#include "hal_display.h"
#include "hal_input.h"
#include "sys_hw_parse.h"
#include "ui/ui_anim.h"
#include "ui/ui_back_ind.h"
#include "ui/ui_control_center.h"
#include "ui/ui_perf_overlay.h"
#include "ui/ui_theme.h"
#include "ui/ui_toast.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define A7_BL_PATH "/sys/class/backlight/backlight/brightness"

struct a7_app {
    a7_app_config_t cfg;
    a7_display_t   *disp;
    a7_input_t     *input;
    lv_obj_t       *topbar;
    lv_obj_t       *topbar_center;
    lv_obj_t       *status_pill;
    lv_obj_t       *status_lbl;
    lv_obj_t       *content;
    bool            running;
    int             saved_brightness;
};

static volatile sig_atomic_t g_app_sig_exit = 0;
static volatile sig_atomic_t g_app_sig_cap = 0;

static void on_sig_exit(int sig) {
    (void)sig;
    g_app_sig_exit = 1;
}

static void on_sig_cap(int sig) {
    (void)sig;
    g_app_sig_cap = 1;
}

/* Async-signal-safe crash cleanup: ensure white LED never stays stuck ON */
static void on_sig_crash(int sig) {
    int fd = open("/sys/class/leds/white/brightness", O_WRONLY);
    if (fd >= 0) {
        (void)write(fd, "0\n", 2);
        close(fd);
    }
    _exit(128 + sig);
}

static void on_app_gesture(a7_gesture_event_t ev, int32_t offset, void *ud) {
    a7_app_t *app = (a7_app_t *)ud;
    switch (ev) {
    case A7_GESTURE_SHADE_DRAG:
        a7_app_shade_set_drag_y(offset);
        break;
    case A7_GESTURE_SHADE_OPEN:
        a7_app_shade_open(true);
        break;
    case A7_GESTURE_SHADE_CLOSE:
        a7_app_shade_close(true);
        break;
    case A7_GESTURE_BACK_DRAG: {
        bool from_right = false;
        int32_t by = UI_H / 2;
        if (app && app->input) {
            hal_input_get_gesture_back(app->input, &from_right, &by);
        }
        ui_back_ind_update(from_right, by, offset, offset >= A7_BACK_COMMIT_DX);
        break;
    }
    case A7_GESTURE_BACK_CANCEL:
        ui_back_ind_hide();
        break;
    case A7_GESTURE_BACK_COMMIT:
        ui_back_ind_hide();
        if (a7_app_shade_is_open()) {
            a7_app_shade_close(true);
        } else {
            a7_app_quit(app);
        }
        break;
    default:
        break;
    }
}

static void on_shade_exit_home(void *ud) {
    a7_app_quit((a7_app_t *)ud);
}

static void on_status_pill_clicked(lv_event_t *e) {
    (void)e;
    if (a7_app_shade_is_open()) {
        a7_app_shade_close(true);
    } else {
        a7_app_shade_open(true);
    }
}

uint64_t a7_app_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static uint32_t lv_tick_now_ms(void) {
    return (uint32_t)a7_app_now_ms();
}

static int read_bl(void) {
    int fd = open(A7_BL_PATH, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 128;
    char buf[24];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return 128;
    buf[n] = '\0';
    int v = (int)strtol(buf, NULL, 10);
    return (v >= 0 && v <= 255) ? v : 128;
}

static void write_bl(int v) {
    if (v < 0) v = 0;
    if (v > 255) v = 255;
    int fd = open(A7_BL_PATH, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return;
    char buf[16];
    int n = snprintf(buf, sizeof(buf), "%d\n", v);
    if (n > 0) (void)write(fd, buf, (size_t)n);
    close(fd);
}

static bool detect_stage2_slot_b(void) {
    int fd = open("/proc/cmdline", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return true;
    char buf[1024];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return true;
    buf[n] = '\0';
    char slot = '?';
    if (a7_parse_cmdline_slot(buf, &slot)) {
        return slot == 'b';
    }
    return true;
}

static void on_back_clicked(lv_event_t *e) {
    a7_app_t *app = (a7_app_t *)lv_event_get_user_data(e);
    a7_app_quit(app);
}

a7_app_t *a7_app_init(const a7_app_config_t *cfg) {
    a7_app_t *app = (a7_app_t *)calloc(1, sizeof(*app));
    if (!app) return NULL;

    if (cfg) {
        app->cfg = *cfg;
    }
    if (app->cfg.idle_timeout_sec < 0) {
        app->cfg.idle_timeout_sec = 120;
    }

    g_app_sig_exit = 0;
    g_app_sig_cap = 0;
    struct sigaction sa_e;
    memset(&sa_e, 0, sizeof(sa_e));
    sa_e.sa_handler = on_sig_exit;
    (void)sigaction(SIGINT, &sa_e, NULL);
    (void)sigaction(SIGTERM, &sa_e, NULL);

    struct sigaction sa_c;
    memset(&sa_c, 0, sizeof(sa_c));
    sa_c.sa_handler = on_sig_cap;
    (void)sigaction(SIGUSR1, &sa_c, NULL);

    struct sigaction sa_cr;
    memset(&sa_cr, 0, sizeof(sa_cr));
    sa_cr.sa_handler = on_sig_crash;
    (void)sigaction(SIGSEGV, &sa_cr, NULL);
    (void)sigaction(SIGABRT, &sa_cr, NULL);
    (void)sigaction(SIGBUS, &sa_cr, NULL);
    (void)sigaction(SIGFPE, &sa_cr, NULL);
    (void)signal(SIGPIPE, SIG_IGN);

    ui_anim_set_enabled(true);
    lv_init();
    lv_tick_set_cb(lv_tick_now_ms);

    app->disp = hal_display_init(NULL);
    if (!app->disp) {
        free(app);
        return NULL;
    }
    lv_display_t *lv_disp = hal_display_create_lvgl(app->disp);
    if (!lv_disp) {
        hal_display_deinit(app->disp);
        free(app);
        return NULL;
    }

    app->input = hal_input_init();
    if (app->input) {
        (void)hal_input_create_lvgl_pointer(app->input, lv_disp);
        hal_input_set_gesture_cb(app->input, on_app_gesture, app);
        hal_input_set_voice_raw_mode(app->input, app->cfg.voice_raw_mode);
    }

    int cur_bl = read_bl();
    app->saved_brightness = (cur_bl >= 10) ? cur_bl : 128;

    lv_obj_t *scr = lv_screen_active();
    ui_style_clear_container(scr);
    lv_obj_set_style_bg_color(scr, UI_COLOR(UI_COL_BG), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(scr, UI_FONT_14, 0);
    lv_obj_set_style_text_color(scr, UI_COLOR(UI_COL_TEXT), 0);

    /* Unified 28px MIUIX Topbar */
    app->topbar = lv_obj_create(scr);
    ui_style_clear_container(app->topbar);
    lv_obj_set_pos(app->topbar, 0, 0);
    lv_obj_set_size(app->topbar, UI_W, UI_TOPBAR_H);
    lv_obj_set_style_bg_color(app->topbar, UI_COLOR(UI_COL_TOPBAR), 0);
    lv_obj_set_style_bg_opa(app->topbar, LV_OPA_COVER, 0);

    lv_obj_t *left = lv_obj_create(app->topbar);
    ui_style_clear_container(left);
    lv_obj_set_size(left, 200, UI_TOPBAR_H);
    lv_obj_align(left, LV_ALIGN_LEFT_MID, 8, 0);
    lv_obj_set_flex_flow(left, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(left, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(left, 8, 0);

    lv_obj_t *back_btn = lv_button_create(left);
    lv_obj_set_size(back_btn, 64, 22);
    ui_style_button(back_btn, UI_COL_MODAL, UI_COL_TEXT, 11);
    ui_anim_bind_press_feedback(back_btn);
    lv_obj_add_event_cb(back_btn, on_back_clicked, LV_EVENT_CLICKED, app);
    lv_obj_t *back_lbl = lv_label_create(back_btn);
    lv_label_set_text(back_lbl, "← 返回");
    lv_obj_set_style_text_font(back_lbl, UI_FONT_14, 0);
    lv_obj_center(back_lbl);

    lv_obj_t *title_lbl = lv_label_create(left);
    lv_label_set_text(title_lbl, (app->cfg.title && app->cfg.title[0]) ? app->cfg.title : "应用");
    lv_obj_set_style_text_font(title_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(title_lbl, UI_COLOR(UI_COL_TEXT), 0);

    app->topbar_center = lv_obj_create(app->topbar);
    ui_style_clear_container(app->topbar_center);
    lv_obj_set_size(app->topbar_center, 200, UI_TOPBAR_H);
    lv_obj_align(app->topbar_center, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_flex_flow(app->topbar_center, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(app->topbar_center, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(app->topbar_center, 6, 0);

    app->status_pill = lv_obj_create(app->topbar);
    ui_style_clear_container(app->status_pill);
    lv_obj_set_size(app->status_pill, LV_SIZE_CONTENT, 20);
    lv_obj_align(app->status_pill, LV_ALIGN_RIGHT_MID, -8, 0);
    lv_obj_set_style_bg_color(app->status_pill, UI_COLOR(UI_COL_SURFACE), 0);
    lv_obj_set_style_bg_opa(app->status_pill, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(app->status_pill, 10, 0);
    lv_obj_set_style_pad_hor(app->status_pill, 8, 0);
    lv_obj_set_flex_flow(app->status_pill, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(app->status_pill, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(app->status_pill, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(app->status_pill, on_status_pill_clicked, LV_EVENT_CLICKED, app);

    app->status_lbl = lv_label_create(app->status_pill);
    lv_label_set_text(app->status_lbl, "就绪");
    lv_obj_set_style_text_font(app->status_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(app->status_lbl, UI_COLOR(UI_COL_GREEN), 0);

    /* Subtle pull-down shade affordance indicator */
    lv_obj_t *pull_hint = lv_obj_create(app->topbar);
    ui_style_clear_container(pull_hint);
    lv_obj_set_size(pull_hint, 24, 2);
    lv_obj_set_style_bg_color(pull_hint, UI_COLOR(UI_COL_DIM), 0);
    lv_obj_set_style_bg_opa(pull_hint, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(pull_hint, 1, 0);
    lv_obj_align(pull_hint, LV_ALIGN_BOTTOM_MID, 0, -1);

    app->content = lv_obj_create(scr);
    ui_style_clear_container(app->content);
    lv_obj_set_pos(app->content, 0, UI_TOPBAR_H);
    lv_obj_set_size(app->content, UI_W, UI_CONTENT_H);
    lv_obj_set_style_bg_color(app->content, UI_COLOR(UI_COL_BG), 0);
    lv_obj_set_style_bg_opa(app->content, LV_OPA_COVER, 0);

    a7_app_shade_init(scr, app->disp, app->input, on_shade_exit_home, app);
    ui_perf_overlay_init(lv_layer_top(), app->input, detect_stage2_slot_b());
    ui_back_ind_init(lv_layer_top());
    ui_toast_init(lv_layer_top());
    if (app->input) {
        hal_input_set_back_enabled(app->input, true);
    }
    app->running = true;
    return app;
}

lv_obj_t *a7_app_content(a7_app_t *app) {
    return app ? app->content : NULL;
}

lv_obj_t *a7_app_topbar_center(a7_app_t *app) {
    return app ? app->topbar_center : NULL;
}

void a7_app_set_status(a7_app_t *app, const char *text, uint32_t color_hex) {
    if (!app || !app->status_lbl) return;
    lv_label_set_text(app->status_lbl, text ? text : "");
    lv_obj_set_style_text_color(app->status_lbl, UI_COLOR(color_hex), 0);
}

void a7_app_toast(a7_app_t *app, const char *text, uint32_t duration_ms) {
    (void)app;
    if (text && text[0]) {
        ui_toast_show(text, duration_ms ? duration_ms : 2000u);
    }
}

void a7_app_open_shade(a7_app_t *app, bool animate) {
    (void)app;
    a7_app_shade_open(animate);
}

void a7_app_close_shade(a7_app_t *app, bool animate) {
    (void)app;
    a7_app_shade_close(animate);
}

void a7_app_quit(a7_app_t *app) {
    if (app) {
        app->running = false;
    }
}

bool a7_app_is_scan_pressed(const a7_app_t *app) {
    return (app && app->input) ? hal_input_is_scan_pressed(app->input) : false;
}

bool a7_app_is_voice_pressed(const a7_app_t *app) {
    return (app && app->input) ? hal_input_is_voice_pressed(app->input) : false;
}

bool a7_app_capture_screenshot(a7_app_t *app, const char *ppm_path) {
    if (!app || !app->disp || !ppm_path) return false;
    return hal_display_capture_ppm(app->disp, ppm_path);
}

int a7_app_run(a7_app_t *app) {
    if (!app || !app->disp) return 1;

    uint32_t next_lv_ms = lv_timer_handler();
    uint64_t last_activity = a7_app_now_ms();

    while (app->running && !g_app_sig_exit) {
        bool screen_on = hal_display_is_on(app->disp);
        int poll_ms = 120;
        if (screen_on) {
            if (next_lv_ms == 0) poll_ms = 1;
            else if (next_lv_ms > 16u) poll_ms = 16;
            else poll_ms = (int)next_lv_ms;
        }

        bool had_activity = false;
        a7_key_event_t ev = A7_KEY_EVENT_NONE;
        if (app->input) {
            ev = hal_input_poll(app->input, poll_ms, screen_on, &had_activity);
        } else {
            struct timespec ts = { poll_ms / 1000, (long)(poll_ms % 1000) * 1000000L };
            nanosleep(&ts, NULL);
        }

        uint64_t now = a7_app_now_ms();
        if (had_activity) {
            last_activity = now;
        }

        if (ev == A7_KEY_POWER_SHORT) {
            if (screen_on) {
                int cur = read_bl();
                if (cur >= 10) app->saved_brightness = cur;
                (void)hal_display_set_power(app->disp, false);
                screen_on = false;
            } else {
                (void)hal_display_set_power(app->disp, true);
                if (read_bl() < 10) write_bl(app->saved_brightness);
                lv_obj_invalidate(lv_screen_active());
                screen_on = true;
                last_activity = now;
            }
        } else if (ev != A7_KEY_EVENT_NONE) {
            if (!screen_on && (ev == A7_KEY_HOME_SHORT || ev == A7_KEY_VOICE_DOWN || ev == A7_KEY_SCAN_DOWN)) {
                (void)hal_display_set_power(app->disp, true);
                if (read_bl() < 10) write_bl(app->saved_brightness);
                lv_obj_invalidate(lv_screen_active());
                screen_on = true;
                last_activity = now;
            }
            if (app->cfg.on_key) {
                app->cfg.on_key(app, ev, app->cfg.user_data);
            } else if (ev == A7_KEY_HOME_SHORT) {
                app->running = false;
            }
        }

        if (app->cfg.on_tick) {
            app->cfg.on_tick(app, now, app->cfg.user_data);
        }

        if (screen_on) {
            ui_perf_overlay_tick(now);
            a7_cc_tick(now);
        }

        if (screen_on && app->cfg.idle_timeout_sec > 0 &&
            now >= last_activity &&
            (now - last_activity) >= (uint64_t)app->cfg.idle_timeout_sec * 1000ULL) {
            int cur = read_bl();
            if (cur >= 10) app->saved_brightness = cur;
            (void)hal_display_set_power(app->disp, false);
            screen_on = false;
        }

        if (screen_on) {
            next_lv_ms = lv_timer_handler();
        } else {
            next_lv_ms = 120u;
        }

        if (g_app_sig_cap) {
            g_app_sig_cap = 0;
            (void)hal_display_capture_ppm(app->disp, "/tmp/a7_app_capture.ppm");
        }
    }

    return 0;
}

void a7_app_deinit(a7_app_t *app) {
    if (!app) return;
    ui_back_ind_deinit();
    ui_perf_overlay_deinit();
    a7_app_shade_deinit();
    ui_toast_deinit();
    if (app->input) {
        hal_input_deinit(app->input);
        app->input = NULL;
    }
    if (app->disp) {
        hal_display_deinit(app->disp);
        app->disp = NULL;
    }
    free(app);
}
