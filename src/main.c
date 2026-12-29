#include "lvgl/lvgl.h"
#include "hal_display.h"
#include "hal_input.h"
#include "sys_hw.h"
#include "sys_ipc.h"
#include "sys_log.h"
#include "sys_wifi.h"
#include "app_runner.h"
#include "a7os/audio.h"
#include "a7os/clipboard.h"
#include "a7os/notify.h"
#include "a7os/scanner.h"
#include "a7os/system.h"
#include "ui/ui_anim.h"
#include "ui/ui_back_ind.h"
#include "ui/ui_manager.h"
#include "ui/ui_lockscreen.h"
#include "ui/ui_music_float.h"
#include "ui/ui_perf_overlay.h"
#include "ui/ui_control_center.h"
#include "ui/ui_shade.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    bool active;
    a7_app_manifest_t app;
} pending_app_t;

typedef struct {
    a7_display_t       *disp;
    a7_input_t         *input;
    a7_wifi_t          *wifi;
    a7_ui_ctx_t        *ui_ctx;
    a7_hw_state_t      *hw;
    a7_wifi_snapshot_t *wifi_snap;
    int                *saved_brightness;
    uint64_t           *last_activity_ms;
    uint64_t           *last_refresh_ms;
    pending_app_t      *pending_app;
    bool               *app_running;
    bool               *app_kill_req;
} ipc_ctx_t;

typedef struct {
    a7_ipc_t *ipc;
    bool     *app_kill_req;
} app_wait_ctx_t;

typedef struct {
    a7_prefs_t         prefs;
    pending_app_t      pending_app;
    a7_ui_ctx_t        ui_ctx;
    a7_hw_state_t      hw;
    a7_wifi_snapshot_t wifi_snap;
    a7_app_manifest_t  app_copy;
} shell_runtime_t;

static bool on_app_wait_tick(void *ud) {
    app_wait_ctx_t *w = (app_wait_ctx_t *)ud;
    if (!w) return false;
    if (w->ipc) {
        sys_ipc_poll(w->ipc);
    }
    if (w->app_kill_req && *w->app_kill_req) {
        *w->app_kill_req = false;
        return true;
    }
    return false;
}

static void protect_shell_oom(void) {
    int fd = open("/proc/self/oom_score_adj", O_WRONLY | O_CLOEXEC);
    if (fd >= 0) {
        (void)write(fd, "-500\n", 5);
        close(fd);
    }
}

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

static void on_gesture_event(a7_gesture_event_t ev, int32_t offset_y, void *ud) {
    (void)ud;
    ui_manager_on_gesture(ev, offset_y);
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
    ui_manager_on_sleep_prepare();
    if (saved_brightness) {
        int cur = sys_hw_get_brightness();
        if (cur >= 10) {
            *saved_brightness = cur;
        }
    }
    (void)hal_display_set_power(disp, false);
}

static void on_ipc_request(const a7_ipc_req_t *req,
                           char *resp, size_t resp_sz,
                           bool *out_subscribe, void *ud) {
    ipc_ctx_t *ic = (ipc_ctx_t *)ud;
    if (!req || !ic) {
        snprintf(resp, resp_sz, "{\"ok\":false,\"error\":\"internal\"}");
        return;
    }

    if (strcmp(req->cmd, "ping") == 0) {
        snprintf(resp, resp_sz, "{\"ok\":true,\"pong\":true}");
        return;
    }

    if (strcmp(req->cmd, "events.subscribe") == 0) {
        if (out_subscribe) {
            *out_subscribe = true;
        }
        snprintf(resp, resp_sz, "{\"ok\":true,\"subscribed\":true}");
        return;
    }

    if (strcmp(req->cmd, "sys.info") == 0) {
        sys_hw_snapshot(ic->hw);
        if (ic->wifi) {
            sys_wifi_get_snapshot(ic->wifi, ic->wifi_snap);
        }
        char esc_ssid[128], esc_ip[64];
        a7_json_escape(ic->wifi_snap->status.ssid, esc_ssid, sizeof(esc_ssid));
        a7_json_escape(ic->wifi_snap->status.ip, esc_ip, sizeof(esc_ip));
        snprintf(resp, resp_sz,
                 "{\"ok\":true,\"slot\":\"%c\",\"stage2\":%s,"
                 "\"cpu_pct\":%d,\"npu_pct\":%d,\"npu_freq_mhz\":%d,"
                 "\"ram_avail_kb\":%u,\"ram_total_kb\":%u,"
                 "\"bat_pct\":%d,\"charging\":%s,\"temp_deci_c\":%d,"
                 "\"brightness\":%d,\"volume\":%d,\"led\":%d,"
                 "\"adb\":%s,\"ssh\":%s,\"log\":%s,\"overlay\":%s,"
                 "\"wifi_connected\":%s,\"wifi_ssid\":\"%s\",\"wifi_ip\":\"%s\","
                 "\"page\":\"%s\",\"shade_open\":%s,\"anim\":%s,\"screen_on\":%s}",
                 ic->hw->slot.active_slot,
                 ic->hw->is_stage2 ? "true" : "false",
                 ic->hw->cpu_pct,
                 ic->hw->npu_pct,
                 ic->hw->npu_freq_mhz,
                 ic->hw->mem.mem_avail_kb,
                 ic->hw->mem.mem_total_kb,
                 ic->hw->bat.capacity_pct,
                 ic->hw->bat.charging ? "true" : "false",
                 ic->hw->soc_temp_deci_c,
                 ic->hw->brightness,
                 ic->hw->volume,
                 a7_scanner_get_led(),
                 ic->hw->adb_running ? "true" : "false",
                 ic->hw->ssh_running ? "true" : "false",
                 a7_log_is_enabled() ? "true" : "false",
                 ui_perf_overlay_is_enabled() ? "true" : "false",
                 ic->wifi_snap->status.connected ? "true" : "false",
                 esc_ssid, esc_ip,
                 ui_manager_page_name(ui_manager_current_page()),
                 ui_shade_is_open() ? "true" : "false",
                 ui_anim_is_enabled() ? "true" : "false",
                 hal_display_is_on(ic->disp) ? "true" : "false");
        return;
    }

    if (strcmp(req->cmd, "sys.caps") == 0) {
        a7_hw_caps_t caps;
        a7_sys_probe_caps(&caps);
        a7_mt_state_t mt;
        hal_input_get_mt_state(ic->input, &mt);
        char esc_dev[64], esc_sn[96];
        a7_json_escape(caps.scanner_dev, esc_dev, sizeof(esc_dev));
        a7_json_escape(caps.device_sn, esc_sn, sizeof(esc_sn));
        snprintf(resp, resp_sz,
                 "{\"ok\":true,\"scanner\":%s,\"scanner_dev\":\"%s\","
                 "\"white_led\":%s,\"rga\":%s,\"npu\":%s,"
                 "\"audio_out\":%s,\"audio_in\":%s,\"rtc\":%s,"
                 "\"headphone\":%s,\"scan_tip_pressed\":%s,"
                 "\"mt_max_slots\":%d,\"mt_active\":%d,\"sn\":\"%s\"}",
                 caps.has_scanner ? "true" : "false", esc_dev,
                 caps.has_white_led ? "true" : "false",
                 caps.has_rga ? "true" : "false",
                 caps.has_npu ? "true" : "false",
                 caps.has_audio_out ? "true" : "false",
                 caps.has_audio_in ? "true" : "false",
                 caps.has_rtc ? "true" : "false",
                 (ic->input && hal_input_is_headphone_inserted(ic->input)) ? "true" : "false",
                 (ic->input && hal_input_is_scan_pressed(ic->input)) ? "true" : "false",
                 mt.max_slots, mt.active_count,
                 esc_sn);
        return;
    }

    if (strcmp(req->cmd, "led.get") == 0) {
        snprintf(resp, resp_sz, "{\"ok\":true,\"val\":%d}", a7_scanner_get_led());
        return;
    }

    if (strcmp(req->cmd, "led.set") == 0) {
        if (!req->has_val) {
            snprintf(resp, resp_sz, "{\"ok\":false,\"error\":\"missing_val\"}");
            return;
        }
        bool ok = a7_scanner_set_led(req->val);
        snprintf(resp, resp_sz, "{\"ok\":%s,\"val\":%d}",
                 ok ? "true" : "false", a7_scanner_get_led());
        return;
    }

    if (strcmp(req->cmd, "display.brightness") == 0) {
        if (!req->has_val) {
            snprintf(resp, resp_sz, "{\"ok\":false,\"error\":\"missing_val\"}");
            return;
        }
        bool ok = sys_hw_set_brightness(req->val);
        if (ok && ic->last_refresh_ms) *ic->last_refresh_ms = 0;
        snprintf(resp, resp_sz, "{\"ok\":%s,\"val\":%d}",
                 ok ? "true" : "false", sys_hw_get_brightness());
        return;
    }

    if (strcmp(req->cmd, "display.power") == 0) {
        if (!req->has_val) {
            snprintf(resp, resp_sz, "{\"ok\":false,\"error\":\"missing_val\"}");
            return;
        }
        if (req->val != 0) {
            wake_screen(ic->disp, *ic->saved_brightness);
            *ic->last_activity_ms = monotonic_ms_u64();
        } else {
            sleep_screen(ic->disp, ic->saved_brightness);
        }
        snprintf(resp, resp_sz, "{\"ok\":true,\"screen_on\":%s}",
                 hal_display_is_on(ic->disp) ? "true" : "false");
        return;
    }

    if (strcmp(req->cmd, "display.screenshot") == 0) {
        const char *p = (req->path[0] != '\0') ? req->path : "/tmp/a7_capture.ppm";
        if (!a7_ipc_is_safe_output_path(p)) {
            snprintf(resp, resp_sz, "{\"ok\":false,\"error\":\"unsafe_path\"}");
            return;
        }
        bool ok = hal_display_capture_ppm(ic->disp, p);
        char esc_p[256];
        a7_json_escape(p, esc_p, sizeof(esc_p));
        snprintf(resp, resp_sz, "{\"ok\":%s,\"path\":\"%s\"}",
                 ok ? "true" : "false", esc_p);
        return;
    }

    if (strcmp(req->cmd, "audio.volume") == 0) {
        if (!req->has_val) {
            snprintf(resp, resp_sz, "{\"ok\":false,\"error\":\"missing_val\"}");
            return;
        }
        bool ok = sys_hw_set_volume(req->val);
        if (ok && ic->last_refresh_ms) *ic->last_refresh_ms = 0;
        snprintf(resp, resp_sz, "{\"ok\":%s,\"val\":%d}",
                 ok ? "true" : "false", sys_hw_get_volume());
        return;
    }

    if (strcmp(req->cmd, "audio.beep") == 0) {
        int freq = req->has_freq ? req->freq : 880;
        int ms   = req->has_ms   ? req->ms   : 120;
        bool ok = a7_audio_play_beep(freq, ms);
        snprintf(resp, resp_sz, "{\"ok\":%s,\"freq\":%d,\"ms\":%d}",
                 ok ? "true" : "false", freq, ms);
        return;
    }

    if (strcmp(req->cmd, "scanner.status") == 0) {
        a7_scanner_calib_t c;
        bool avail = a7_scanner_probe_calib(&c);
        char esc_dev[64], esc_sub[64];
        a7_json_escape(c.video_dev, esc_dev, sizeof(esc_dev));
        a7_json_escape(c.subdev, esc_sub, sizeof(esc_sub));
        snprintf(resp, resp_sz,
                 "{\"ok\":true,\"available\":%s,\"streaming\":%s,"
                 "\"dev\":\"%s\",\"subdev\":\"%s\","
                 "\"width\":%u,\"height\":%u,\"fps\":%u,\"led\":%d,\"tip_pressed\":%s}",
                 avail ? "true" : "false",
                 ui_lab_is_scanner_active() ? "true" : "false",
                 esc_dev, esc_sub,
                 c.width, c.height, c.fps, a7_scanner_get_led(),
                 (ic->input && hal_input_is_scan_pressed(ic->input)) ? "true" : "false");
        return;
    }

    if (strcmp(req->cmd, "scanner.capture") == 0) {
        const char *p = (req->path[0] != '\0') ? req->path : "/tmp/a7_scan.pgm";
        if (!a7_ipc_is_safe_output_path(p)) {
            snprintf(resp, resp_sz, "{\"ok\":false,\"error\":\"unsafe_path\"}");
            return;
        }
        bool was_lab = ui_lab_is_scanner_active();
        if (was_lab) {
            ui_lab_on_hide();
        }
        int led = req->has_led ? req->led : -1;
        int to  = req->has_ms  ? req->ms  : 1500;
        uint32_t w = 0, h = 0;
        uint64_t t0 = monotonic_ms_u64();
        bool ok = a7_scanner_capture_once(p, led, to, &w, &h);
        uint64_t dt = monotonic_ms_u64() - t0;
        if (was_lab) {
            ui_lab_on_show();
        }
        char esc_p[256];
        a7_json_escape(p, esc_p, sizeof(esc_p));
        snprintf(resp, resp_sz,
                 "{\"ok\":%s,\"path\":\"%s\",\"width\":%u,\"height\":%u,\"elapsed_ms\":%llu}",
                 ok ? "true" : "false", esc_p, w, h, (unsigned long long)dt);
        return;
    }

    if (strcmp(req->cmd, "ui.toast") == 0) {
        if (req->text[0] == '\0') {
            snprintf(resp, resp_sz, "{\"ok\":false,\"error\":\"missing_text\"}");
            return;
        }
        uint32_t ms = (req->has_ms && req->ms > 0) ? (uint32_t)req->ms : 2200u;
        ui_manager_toast(req->text, ms);
        snprintf(resp, resp_sz, "{\"ok\":true}");
        return;
    }

    if (strcmp(req->cmd, "ui.page") == 0) {
        if (!hal_display_is_on(ic->disp)) {
            wake_screen(ic->disp, *ic->saved_brightness);
        }
        bool ok = ui_manager_show_page_by_name(req->page);
        if (ok) {
            *ic->last_activity_ms = monotonic_ms_u64();
        }
        snprintf(resp, resp_sz, "{\"ok\":%s,\"page\":\"%s\"}",
                 ok ? "true" : "false",
                 ui_manager_page_name(ui_manager_current_page()));
        return;
    }

    if (strcmp(req->cmd, "ui.shade") == 0) {
        if (!req->has_open) {
            snprintf(resp, resp_sz, "{\"ok\":false,\"error\":\"missing_open\"}");
            return;
        }
        if (req->open_flag && !hal_display_is_on(ic->disp)) {
            wake_screen(ic->disp, *ic->saved_brightness);
        }
        if (req->open_flag) {
            ui_shade_open(true);
        } else {
            ui_shade_close(true);
        }
        *ic->last_activity_ms = monotonic_ms_u64();
        snprintf(resp, resp_sz, "{\"ok\":true,\"shade_open\":%s}",
                 ui_shade_is_open() ? "true" : "false");
        return;
    }

    if (strcmp(req->cmd, "ui.overlay") == 0) {
        bool next = req->has_val ? (req->val != 0) : !ui_perf_overlay_is_enabled();
        ui_perf_overlay_set_enabled(next, true);
        if (ic->last_refresh_ms) *ic->last_refresh_ms = 0;
        snprintf(resp, resp_sz, "{\"ok\":true,\"overlay\":%s}",
                 ui_perf_overlay_is_enabled() ? "true" : "false");
        return;
    }

    if (strcmp(req->cmd, "app.list") == 0) {
        a7_app_manifest_t *apps = (a7_app_manifest_t *)calloc(A7_MAX_EXTERNAL_APPS, sizeof(*apps));
        if (!apps) {
            snprintf(resp, resp_sz, "{\"ok\":false,\"error\":\"oom\"}");
            return;
        }
        size_t n = app_runner_scan_all(apps, A7_MAX_EXTERNAL_APPS);
        size_t pos = 0;
        pos += (size_t)snprintf(resp + pos, resp_sz - pos,
                                "{\"ok\":true,\"count\":%u,\"apps\":[", (unsigned)n);
        for (size_t i = 0; i < n && pos + 64 < resp_sz; i++) {
            char eid[96], ename[128], ever[48];
            a7_json_escape(apps[i].id, eid, sizeof(eid));
            a7_json_escape(apps[i].name, ename, sizeof(ename));
            a7_json_escape(apps[i].version[0] ? apps[i].version : "1.0", ever, sizeof(ever));
            int w = snprintf(resp + pos, resp_sz - pos,
                             "%s{\"id\":\"%s\",\"name\":\"%s\",\"version\":\"%s\"}",
                             (i > 0) ? "," : "", eid, ename, ever);
            if (w <= 0 || pos + (size_t)w + 4 >= resp_sz) break;
            pos += (size_t)w;
        }
        free(apps);
        snprintf(resp + pos, resp_sz - pos, "]}");
        return;
    }

    if (strcmp(req->cmd, "app.reload") == 0) {
        size_t n = ui_home_reload_apps();
        snprintf(resp, resp_sz, "{\"ok\":true,\"count\":%u}", (unsigned)n);
        return;
    }

    if (strcmp(req->cmd, "app.launch") == 0) {
        if (req->id[0] == '\0') {
            snprintf(resp, resp_sz, "{\"ok\":false,\"error\":\"missing_id\"}");
            return;
        }
        a7_app_manifest_t m;
        if (!app_runner_find_by_id(req->id, &m)) {
            snprintf(resp, resp_sz, "{\"ok\":false,\"error\":\"app_not_found\"}");
            return;
        }
        if (!hal_display_is_on(ic->disp)) {
            wake_screen(ic->disp, *ic->saved_brightness);
        }
        if (ic->pending_app) {
            ic->pending_app->app = m;
            ic->pending_app->active = true;
        }
        *ic->last_activity_ms = monotonic_ms_u64();
        char eid[96];
        a7_json_escape(m.id, eid, sizeof(eid));
        snprintf(resp, resp_sz, "{\"ok\":true,\"id\":\"%s\"}", eid);
        return;
    }

    if (strcmp(req->cmd, "sys.version") == 0) {
        snprintf(resp, resp_sz,
                 "{\"ok\":true,\"name\":\"A7-PenOS\",\"version\":\"2.3.0\","
                 "\"build_date\":\"%s\",\"arch\":\"armv7-a-neon\"}",
                 __DATE__);
        return;
    }

    if (strcmp(req->cmd, "sys.storage") == 0) {
        struct statvfs st_ud, st_disk;
        unsigned long ud_tot = 0, ud_free = 0, dk_tot = 0, dk_free = 0;
        if (statvfs("/userdata", &st_ud) == 0) {
            ud_tot  = (unsigned long)(((uint64_t)st_ud.f_blocks * st_ud.f_frsize) / (1024ULL * 1024ULL));
            ud_free = (unsigned long)(((uint64_t)st_ud.f_bavail * st_ud.f_frsize) / (1024ULL * 1024ULL));
        }
        if (statvfs("/userdisk", &st_disk) == 0) {
            dk_tot  = (unsigned long)(((uint64_t)st_disk.f_blocks * st_disk.f_frsize) / (1024ULL * 1024ULL));
            dk_free = (unsigned long)(((uint64_t)st_disk.f_bavail * st_disk.f_frsize) / (1024ULL * 1024ULL));
        }
        snprintf(resp, resp_sz,
                 "{\"ok\":true,\"version\":\"A7-PenOS v2.3.0\","
                 "\"userdata_total_mb\":%lu,\"userdata_free_mb\":%lu,"
                 "\"userdisk_total_mb\":%lu,\"userdisk_free_mb\":%lu}",
                 ud_tot, ud_free, dk_tot, dk_free);
        return;
    }

    if (strcmp(req->cmd, "clip.get") == 0) {
        char text[A7_CLIP_MAX_TEXT];
        text[0] = '\0';
        (void)a7_clip_get(text, sizeof(text));
        size_t esc_cap = (resp_sz > 32u) ? (resp_sz - 32u) : 1u;
        char *esc = (char *)malloc(esc_cap);
        if (!esc) {
            snprintf(resp, resp_sz, "{\"ok\":false,\"error\":\"oom\"}");
            return;
        }
        a7_json_escape(text, esc, esc_cap);
        snprintf(resp, resp_sz, "{\"ok\":true,\"text\":\"%s\"}", esc);
        free(esc);
        return;
    }

    if (strcmp(req->cmd, "clip.set") == 0) {
        if (req->text[0] == '\0') {
            snprintf(resp, resp_sz, "{\"ok\":false,\"error\":\"missing_text\"}");
            return;
        }
        const char *src = (req->source[0] != '\0') ? req->source : "ipc";
        bool ok = a7_clip_set(req->text, src);
        snprintf(resp, resp_sz, "{\"ok\":%s}", ok ? "true" : "false");
        return;
    }

    if (strcmp(req->cmd, "clip.clear") == 0) {
        bool ok = a7_clip_clear();
        snprintf(resp, resp_sz, "{\"ok\":%s}", ok ? "true" : "false");
        return;
    }

    if (strcmp(req->cmd, "notify.push") == 0) {
        if (req->title[0] == '\0' && req->body[0] == '\0') {
            snprintf(resp, resp_sz, "{\"ok\":false,\"error\":\"missing_title\"}");
            return;
        }
        a7_notify_level_t lv = A7_NOTIFY_INFO;
        if (req->has_level) {
            if (req->level == 1) lv = A7_NOTIFY_WARN;
            else if (req->level >= 2) lv = A7_NOTIFY_ERR;
        }
        const char *app = (req->source[0] != '\0') ? req->source : "ipc";
        uint32_t id = a7_notify_push(lv, app, req->title, req->body);
        if (id == 0u) {
            snprintf(resp, resp_sz, "{\"ok\":false,\"error\":\"push_failed\"}");
            return;
        }
        snprintf(resp, resp_sz, "{\"ok\":true,\"id\":%u}", (unsigned)id);
        return;
    }

    if (strcmp(req->cmd, "notify.list") == 0) {
        a7_notify_item_t *items = (a7_notify_item_t *)calloc(A7_NOTIFY_MAX_ITEMS, sizeof(*items));
        if (!items) {
            snprintf(resp, resp_sz, "{\"ok\":false,\"error\":\"oom\"}");
            return;
        }
        size_t n = a7_notify_list(items, A7_NOTIFY_MAX_ITEMS);
        size_t unread = a7_notify_unread_count();
        size_t pos = 0;
        int h = snprintf(resp, resp_sz,
                         "{\"ok\":true,\"unread\":%u,\"count\":%u,\"items\":[",
                         (unsigned)unread, (unsigned)n);
        if (h > 0 && (size_t)h < resp_sz) {
            pos = (size_t)h;
        }
        for (size_t i = 0; i < n && pos + 64u < resp_sz; i++) {
            char eapp[64], etitle[128], ebody[256];
            a7_json_escape(items[i].app, eapp, sizeof(eapp));
            a7_json_escape(items[i].title, etitle, sizeof(etitle));
            a7_json_escape(items[i].body, ebody, sizeof(ebody));
            int w = snprintf(resp + pos, resp_sz - pos,
                             "%s{\"id\":%u,\"level\":%d,\"read\":%s,\"app\":\"%s\",\"title\":\"%s\",\"body\":\"%s\",\"ts\":%lld}",
                             (i > 0u) ? "," : "",
                             (unsigned)items[i].id,
                             (int)items[i].level,
                             items[i].read ? "true" : "false",
                             eapp, etitle, ebody,
                             (long long)items[i].timestamp);
            if (w <= 0 || pos + (size_t)w + 4u >= resp_sz) {
                resp[pos] = '\0';
                break;
            }
            pos += (size_t)w;
        }
        free(items);
        snprintf(resp + pos, resp_sz - pos, "]}");
        return;
    }

    if (strcmp(req->cmd, "notify.clear") == 0) {
        bool ok = a7_notify_clear();
        snprintf(resp, resp_sz, "{\"ok\":%s}", ok ? "true" : "false");
        return;
    }

    if (strcmp(req->cmd, "sys.timesync") == 0) {
        bool launched = false;
        if (access("/usr/bin/a7-timesync.sh", X_OK) == 0) {
            pid_t pid = fork();
            if (pid == 0) {
                pid_t pid2 = fork();
                if (pid2 == 0) {
                    int dn = open("/dev/null", O_RDWR);
                    if (dn >= 0) { (void)dup2(dn, 0); (void)dup2(dn, 1); (void)dup2(dn, 2); if (dn > 2) close(dn); }
                    char *argv[] = { (char *)"/usr/bin/a7-timesync.sh", (char *)"--once", NULL };
                    execv(argv[0], argv);
                    _exit(127);
                }
                _exit(0);
            } else if (pid > 0) {
                while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
                launched = true;
            }
        }
        snprintf(resp, resp_sz, "{\"ok\":%s,\"triggered\":%s}",
                 launched ? "true" : "false", launched ? "true" : "false");
        return;
    }

    if (strcmp(req->cmd, "app.kill") == 0) {
        if (!ic->app_running || !*ic->app_running) {
            snprintf(resp, resp_sz, "{\"ok\":true,\"killed\":false}");
            return;
        }
        if (ic->app_kill_req) {
            *ic->app_kill_req = true;
        }
        snprintf(resp, resp_sz, "{\"ok\":true,\"killed\":true}");
        return;
    }

    snprintf(resp, resp_sz, "{\"ok\":false,\"error\":\"unknown_cmd\"}");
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
    protect_shell_oom();

    sys_hw_init();
    a7_log_init(sys_hw_is_stage2());
    a7_logf("MAIN", "startup mode=%s", sys_hw_is_stage2() ? "Stage2(B)" : "Stage1(trial)");

    shell_runtime_t *rt = (shell_runtime_t *)calloc(1, sizeof(*rt));
    if (!rt) {
        a7_logf("MAIN", "failed to allocate shell runtime state");
        fprintf(stderr, "a7-shell: out of memory\n");
        return 1;
    }

    (void)a7_prefs_load(sys_hw_is_stage2(), &rt->prefs);
    ui_anim_set_enabled(rt->prefs.anim_enabled);
    (void)sys_hw_set_brightness(rt->prefs.last_brightness);

    lv_init();
    lv_tick_set_cb(monotonic_ms_u32);

    a7_display_t *disp = hal_display_init(NULL);
    if (!disp) {
        a7_logf("MAIN", "failed to initialize DRM display");
        fprintf(stderr, "a7-shell: failed to initialize DRM display\n");
        free(rt);
        return 1;
    }

    lv_display_t *lv_disp = hal_display_create_lvgl(disp);
    if (!lv_disp) {
        a7_logf("MAIN", "failed to create LVGL display");
        fprintf(stderr, "a7-shell: failed to create LVGL display\n");
        hal_display_deinit(disp);
        free(rt);
        return 1;
    }

    a7_input_t *input = hal_input_init();
    if (input) {
        (void)hal_input_create_lvgl_pointer(input, lv_disp);
        hal_input_set_gesture_cb(input, on_gesture_event, NULL);
    }

    a7_wifi_t *wifi = sys_wifi_init();

    rt->ui_ctx.idle_timeout_sec = rt->prefs.idle_timeout_sec;
    rt->ui_ctx.scan_led_default = rt->prefs.scan_led_default;
    rt->ui_ctx.lockscreen_enabled = rt->prefs.lockscreen_enabled;
    rt->ui_ctx.power_profile = rt->prefs.power_profile;
    ui_manager_init(&rt->ui_ctx, disp, input, wifi, on_request_launch_app,
                    &rt->pending_app);

    sys_hw_snapshot(&rt->hw);
    if (wifi) {
        sys_wifi_get_snapshot(wifi, &rt->wifi_snap);
    }
    ui_manager_update(&rt->hw, &rt->wifi_snap);
    uint32_t next_lv_ms = lv_timer_handler();

    int saved_brightness = (rt->hw.brightness >= 10) ? rt->hw.brightness : 128;
    uint64_t start_ms = monotonic_ms_u64();
    uint64_t last_activity_ms = start_ms;
    uint64_t last_refresh_ms = start_ms;
    bool capture_done = false;

    bool app_running = false;
    bool app_kill_req = false;
    bool low_bat_warned_10 = false;
    bool low_bat_warned_5 = false;

    ipc_ctx_t ipc_ctx = {
        .disp = disp,
        .input = input,
        .wifi = wifi,
        .ui_ctx = &rt->ui_ctx,
        .hw = &rt->hw,
        .wifi_snap = &rt->wifi_snap,
        .saved_brightness = &saved_brightness,
        .last_activity_ms = &last_activity_ms,
        .last_refresh_ms = &last_refresh_ms,
        .pending_app = &rt->pending_app,
        .app_running = &app_running,
        .app_kill_req = &app_kill_req,
    };
    a7_ipc_t *ipc = sys_ipc_init(A7OS_IPC_SOCK_PATH, on_ipc_request, &ipc_ctx);

    while (g_running && !rt->ui_ctx.request_exit) {
        /* Execute external apps safely from top of main loop */
        if (rt->pending_app.active) {
            rt->app_copy = rt->pending_app.app;
            rt->pending_app.active = false;

            ui_manager_on_sleep_prepare();
            a7_logf("APP", "launch id=%s exec=%s", rt->app_copy.id, rt->app_copy.exec_path);
            app_running = true;
            app_kill_req = false;
            app_wait_ctx_t wctx = { .ipc = ipc, .app_kill_req = &app_kill_req };
            int term_sig = 0;
            int app_rc = app_runner_launch_ex(&rt->app_copy, disp, input,
                                              on_app_wait_tick, &wctx, &term_sig);
            app_running = false;
            app_kill_req = false;
            a7_logf("APP", "exit id=%s rc=%d sig=%d", rt->app_copy.id, app_rc, term_sig);

            if (!hal_display_is_on(disp)) {
                wake_screen(disp, saved_brightness);
            } else if (sys_hw_get_brightness() < 10) {
                (void)sys_hw_set_brightness(saved_brightness >= 10 ? saved_brightness : 128);
            }
            lv_obj_t *scr = lv_screen_active();
            if (scr) {
                lv_obj_invalidate(scr);
            }
            ui_perf_overlay_reload_prefs();
            if (term_sig != 0) {
                char msg[96];
                snprintf(msg, sizeof(msg), "应用已安全回收 (信号 %d)", term_sig);
                ui_manager_toast(msg, 2200);
            } else if (app_rc != 0) {
                char msg[96];
                snprintf(msg, sizeof(msg), "应用异常退出 (码 %d)，系统已恢复", app_rc);
                ui_manager_toast(msg, 2200);
            }
            last_activity_ms = monotonic_ms_u64();
            last_refresh_ms = 0;
            continue;
        }

        if (ipc) {
            sys_ipc_poll(ipc);
        }

        bool screen_on = hal_display_is_on(disp);
        bool had_activity = false;
        a7_key_event_t key_ev = A7_KEY_EVENT_NONE;

        int poll_ms = 120;
        if (screen_on) {
            if (next_lv_ms == 0) {
                poll_ms = 1;
            } else if (next_lv_ms > 16u) {
                poll_ms = 16;
            } else {
                poll_ms = (int)next_lv_ms;
            }
        }

        if (input) {
            key_ev = hal_input_poll(input, poll_ms, screen_on, &had_activity);
        } else {
            sleep_ms(poll_ms);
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
                if (rt->ui_ctx.lockscreen_enabled) {
                    ui_lockscreen_show(&rt->hw, &rt->wifi_snap);
                }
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
            ui_shade_close(false);
            ui_manager_show_power_menu();
        } else if (key_ev == A7_KEY_HOME_SHORT) {
            if (ipc) {
                sys_ipc_broadcast_event(ipc, "home");
            }
            if (!screen_on) {
                a7_logf("MAIN", "home key -> wake");
                wake_screen(disp, saved_brightness);
                if (rt->ui_ctx.lockscreen_enabled) {
                    ui_lockscreen_show(&rt->hw, &rt->wifi_snap);
                }
                screen_on = true;
            } else if (ui_lockscreen_is_visible()) {
                ui_lockscreen_hide();
            } else if (ui_manager_has_modal()) {
                ui_manager_close_modal();
            } else if (ui_shade_is_open()) {
                ui_shade_close(true);
            } else {
                a7_logf("MAIN", "home key -> home");
                ui_manager_show_page(UI_PAGE_HOME);
            }
            last_activity_ms = now;
        } else if (key_ev == A7_KEY_SCAN_DOWN) {
            if (ipc) {
                sys_ipc_broadcast_event(ipc, "scan_down");
            }
            if (screen_on) {
                ui_manager_on_scan_key(true);
            }
        } else if (key_ev == A7_KEY_SCAN_UP) {
            if (ipc) {
                sys_ipc_broadcast_event(ipc, "scan_up");
            }
            if (screen_on) {
                ui_manager_on_scan_key(false);
            }
        } else if (key_ev == A7_KEY_HEADPHONE_IN) {
            if (ipc) {
                sys_ipc_broadcast_event(ipc, "headphone_in");
            }
            if (screen_on) {
                ui_manager_toast("Type-C 耳机已插入", 1800);
            }
        } else if (key_ev == A7_KEY_HEADPHONE_OUT) {
            if (ipc) {
                sys_ipc_broadcast_event(ipc, "headphone_out");
            }
            if (screen_on) {
                ui_manager_toast("Type-C 耳机已拔出", 1800);
            }
        }

        if (screen_on) {
            if (rt->ui_ctx.idle_timeout_sec > 0 &&
                now >= last_activity_ms &&
                (now - last_activity_ms) >=
                    (uint64_t)rt->ui_ctx.idle_timeout_sec * 1000u) {
                a7_logf("MAIN", "idle auto-sleep after %ds", rt->ui_ctx.idle_timeout_sec);
                sleep_screen(disp, &saved_brightness);
                screen_on = false;
            }
        }

        if (screen_on) {
            ui_perf_overlay_tick(now);
            ui_music_float_tick(now);
            a7_cc_tick(now);
            if (last_refresh_ms == 0 ||
                (now >= last_refresh_ms && (now - last_refresh_ms) >= 1000u)) {
                sys_hw_snapshot(&rt->hw);
                if (wifi) {
                    sys_wifi_get_snapshot(wifi, &rt->wifi_snap);
                }
                ui_manager_update(&rt->hw, &rt->wifi_snap);
                /* Low-battery non-intrusive warning & gentle auto-dim power save */
                if (rt->hw.bat.charging || rt->hw.bat.capacity_pct >= 15) {
                    low_bat_warned_10 = false;
                    low_bat_warned_5 = false;
                } else if (rt->hw.bat.capacity_pct > 0) {
                    if (rt->hw.bat.capacity_pct <= 5 && !low_bat_warned_5) {
                        low_bat_warned_5 = true;
                        low_bat_warned_10 = true;
                        if (rt->hw.brightness > 45) (void)sys_hw_set_brightness(45);
                        ui_manager_toast("电量严重不足 (<=5%)，已自动降低亮度", 3500);
                        (void)a7_notify_push(A7_NOTIFY_WARN, "system", "电量偏低",
                                             "电量严重不足 (<=5%)，已自动降低亮度");
                        if (ipc) sys_ipc_broadcast_event(ipc, "low_battery_critical");
                    } else if (rt->hw.bat.capacity_pct <= 10 && !low_bat_warned_10) {
                        low_bat_warned_10 = true;
                        if (rt->hw.brightness > 90) (void)sys_hw_set_brightness(90);
                        ui_manager_toast("电量低于 10%，请及时充电", 3000);
                        (void)a7_notify_push(A7_NOTIFY_WARN, "system", "电量偏低",
                                             "电量低于 10%，请及时充电");
                        if (ipc) sys_ipc_broadcast_event(ipc, "low_battery");
                    }
                }
                last_refresh_ms = now;
            }
            next_lv_ms = lv_timer_handler();
        } else {
            next_lv_ms = 120u;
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

    sys_ipc_deinit(ipc);
    ui_manager_deinit();
    sys_wifi_deinit(wifi);
    hal_input_deinit(input);
    hal_display_deinit(disp);
    free(rt);
    fflush(NULL);
    _exit(0);
}
