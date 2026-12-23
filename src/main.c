#include "lvgl/lvgl.h"
#include "hal_display.h"
#include "hal_input.h"
#include "sys_hw.h"
#include "sys_log.h"
#include "sys_wifi.h"
#include "app_runner.h"
#include "ui/ui_manager.h"

#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct {
    bool active;
    a7_app_manifest_t app;
} pending_app_t;

static volatile sig_atomic_t g_running = 1;
static volatile sig_atomic_t g_capture_flag = 0;

static void on_signal_exit(int sig) {
    (void)sig;
    g_running = 0;
}

static void on_signal_capture(int sig) {
    (void)sig;
    g_capture_flag = 1;
}

static uint64_t monotonic_ms_u64(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000L);
}

static uint32_t monotonic_ms_u32(void) {
    return (uint32_t)monotonic_ms_u64();
}

static void sleep_ms(int ms) {
    if (ms <= 0) {
        return;
    }
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
        if (!g_running) {
            break;
        }
    }
}

static void on_request_launch_app(const a7_app_manifest_t *app, void *ud) {
    pending_app_t *pa = (pending_app_t *)ud;
    if (!pa || !app) {
        return;
    }
    pa->app = *app;
    pa->active = true;
}

static void wake_screen(a7_display_t *disp, int saved_brightness) {
    if (!disp) {
        return;
    }
    (void)hal_display_set_power(disp, true);
    if (sys_hw_get_brightness() < 10) {
        int target = (saved_brightness >= 10) ? saved_brightness : 128;
        (void)sys_hw_set_brightness(target);
        lv_obj_t *scr = lv_screen_active();
        if (scr) {
            lv_obj_invalidate(scr);
        }
    }
}

static void sleep_screen(a7_display_t *disp, int *saved_brightness) {
    if (!disp) {
        return;
    }
    if (saved_brightness) {
        int cur = sys_hw_get_brightness();
        if (cur >= 10) {
            *saved_brightness = cur;
        }
    }
    (void)hal_display_set_power(disp, false);
}

int main(int argc, char **argv) {
    const char *capture_path = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--capture") == 0 && (i + 1) < argc) {
            capture_path = argv[++i];
        }
    }

    struct sigaction sa_exit;
    memset(&sa_exit, 0, sizeof(sa_exit));
    sa_exit.sa_handler = on_signal_exit;
    (void)sigaction(SIGINT, &sa_exit, NULL);
    (void)sigaction(SIGTERM, &sa_exit, NULL);

    struct sigaction sa_cap;
    memset(&sa_cap, 0, sizeof(sa_cap));
    sa_cap.sa_handler = on_signal_capture;
    (void)sigaction(SIGUSR1, &sa_cap, NULL);

    (void)signal(SIGPIPE, SIG_IGN);

    sys_hw_init();
    a7_log_init(sys_hw_is_stage2());
    a7_logf("MAIN", "startup mode=%s", sys_hw_is_stage2() ? "Stage2(B)" : "Stage1(trial)");

    lv_init();
    lv_tick_set_cb(monotonic_ms_u32);

    a7_display_t *disp = hal_display_init(NULL);
    if (!disp) {
        a7_logf("MAIN", "failed to initialize DRM display");
        fprintf(stderr, "a7-shell: failed to initialize DRM display\n");
        return 1;
    }

    lv_display_t *lv_disp = hal_display_create_lvgl(disp);
    if (!lv_disp) {
        a7_logf("MAIN", "failed to create LVGL display");
        fprintf(stderr, "a7-shell: failed to create LVGL display\n");
        hal_display_deinit(disp);
        return 1;
    }

    a7_input_t *input = hal_input_init();
    if (input) {
        (void)hal_input_create_lvgl_pointer(input, lv_disp);
    }

    a7_wifi_t *wifi = sys_wifi_init();

    pending_app_t pending_app;
    memset(&pending_app, 0, sizeof(pending_app));

    a7_ui_ctx_t ui_ctx;
    ui_manager_init(&ui_ctx, disp, input, wifi, on_request_launch_app,
                    &pending_app);

    a7_hw_state_t hw;
    a7_wifi_snapshot_t wifi_snap;
    memset(&hw, 0, sizeof(hw));
    memset(&wifi_snap, 0, sizeof(wifi_snap));

    sys_hw_snapshot(&hw);
    if (wifi) {
        sys_wifi_get_snapshot(wifi, &wifi_snap);
    }
    ui_manager_update(&hw, &wifi_snap);
    (void)lv_timer_handler();

    int saved_brightness = (hw.brightness >= 10) ? hw.brightness : 128;
    uint64_t start_ms = monotonic_ms_u64();
    uint64_t last_activity_ms = start_ms;
    uint64_t last_refresh_ms = start_ms;
    bool capture_done = false;

    while (g_running && !ui_ctx.request_exit) {
        /* Execute external apps safely from top of main loop */
        if (pending_app.active) {
            a7_app_manifest_t app_copy = pending_app.app;
            pending_app.active = false;

            a7_logf("APP", "launch id=%s exec=%s", app_copy.id, app_copy.exec_path);
            int app_rc = app_runner_launch(&app_copy, disp, input);
            a7_logf("APP", "exit id=%s rc=%d", app_copy.id, app_rc);

            if (!hal_display_is_on(disp)) {
                wake_screen(disp, saved_brightness);
            }
            lv_obj_t *scr = lv_screen_active();
            if (scr) {
                lv_obj_invalidate(scr);
            }
            last_activity_ms = monotonic_ms_u64();
            last_refresh_ms = 0;
            continue;
        }

        bool screen_on = hal_display_is_on(disp);
        bool had_activity = false;
        a7_key_event_t key_ev = A7_KEY_EVENT_NONE;

        if (input) {
            key_ev = hal_input_poll(input, screen_on ? 10 : 250,
                                    screen_on, &had_activity);
        } else {
            sleep_ms(screen_on ? 10 : 250);
        }

        uint64_t now = monotonic_ms_u64();
        if (had_activity) {
            last_activity_ms = now;
        }

        if (key_ev == A7_KEY_POWER_SHORT) {
            if (screen_on) {
                a7_logf("MAIN", "power key short -> sleep");
                sleep_screen(disp, &saved_brightness);
                screen_on = false;
            } else {
                a7_logf("MAIN", "power key short -> wake");
                wake_screen(disp, saved_brightness);
                screen_on = true;
                last_activity_ms = now;
            }
        } else if (key_ev == A7_KEY_POWER_LONG) {
            a7_logf("MAIN", "power key long -> power menu (was_on=%d)",
                    screen_on ? 1 : 0);
            if (!screen_on) {
                wake_screen(disp, saved_brightness);
                screen_on = true;
            }
            last_activity_ms = now;
            ui_manager_show_power_menu();
        } else if (key_ev == A7_KEY_HOME_SHORT) {
            if (!screen_on) {
                a7_logf("MAIN", "home key -> wake");
                wake_screen(disp, saved_brightness);
                screen_on = true;
            } else {
                a7_logf("MAIN", "home key -> home");
                ui_manager_close_modal();
                ui_manager_show_page(UI_PAGE_HOME);
            }
            last_activity_ms = now;
        }

        if (screen_on) {
            if (ui_ctx.idle_timeout_sec > 0 &&
                now >= last_activity_ms &&
                (now - last_activity_ms) >=
                    (uint64_t)ui_ctx.idle_timeout_sec * 1000u) {
                a7_logf("MAIN", "idle auto-sleep after %ds", ui_ctx.idle_timeout_sec);
                sleep_screen(disp, &saved_brightness);
                screen_on = false;
            }
        }

        if (screen_on) {
            if (last_refresh_ms == 0 ||
                (now >= last_refresh_ms && (now - last_refresh_ms) >= 1000u)) {
                sys_hw_snapshot(&hw);
                if (wifi) {
                    sys_wifi_get_snapshot(wifi, &wifi_snap);
                }
                ui_manager_update(&hw, &wifi_snap);
                last_refresh_ms = now;
            }
            (void)lv_timer_handler();
        }

        if (capture_path && !capture_done &&
            now >= start_ms && (now - start_ms) >= 300u) {
            (void)hal_display_capture_ppm(disp, capture_path);
            capture_done = true;
        }

        if (g_capture_flag) {
            g_capture_flag = 0;
            (void)hal_display_capture_ppm(disp, "/tmp/a7_capture.ppm");
        }
    }

    ui_manager_deinit();
    sys_wifi_deinit(wifi);
    hal_input_deinit(input);
    hal_display_deinit(disp);
    return 0;
}
