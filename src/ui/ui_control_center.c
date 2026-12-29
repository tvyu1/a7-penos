#include "ui/ui_control_center.h"
#include "a7os/notify.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define CC_BL_PATH       "/sys/class/backlight/backlight/brightness"
#define CC_BAT_PATH      "/sys/class/power_supply/battery/capacity"
#define CC_LED_PATH      "/sys/class/leds/white/brightness"
#define CC_WLAN_STATE    "/sys/class/net/wlan0/operstate"
#define CC_DEBUG_LOG_F   "/userdata/a7os/debug_log"

typedef enum {
    CC_VIEW_MAIN   = 0,
    CC_VIEW_DEBUG  = 1,
    CC_VIEW_NOTIFY = 2,
} cc_view_t;

static a7_cc_config_t s_cfg;
static bool           s_inited = false;
static bool           s_open = false;
static bool           s_dragging = false;
static cc_view_t      s_view = CC_VIEW_MAIN;
static bool           s_syncing = false;
static int            s_saved_vol = 20;
static bool           s_led_on = false;
static uint64_t       s_last_refresh_ms = 0;

/* Preview bitmap buffer */
static uint16_t       s_prev_buf[A7_CC_PREV_W * A7_CC_PREV_H];
static lv_image_dsc_t s_prev_dsc;

/* Root & header widgets */
static lv_obj_t *s_panel = NULL;
static lv_obj_t *s_hdr_info = NULL;
static lv_obj_t *s_ntf_toggle_btn = NULL;
static lv_obj_t *s_ntf_toggle_lbl = NULL;
static lv_obj_t *s_dbg_toggle_btn = NULL;
static lv_obj_t *s_dbg_toggle_lbl = NULL;

/* Main view container (Media card + Essential controls) */
static lv_obj_t *s_main_view = NULL;
static lv_obj_t *s_prev_img = NULL;
static lv_obj_t *s_prev_badge = NULL;
static lv_obj_t *s_prev_badge_lbl = NULL;
static lv_obj_t *s_m_title = NULL;
static lv_obj_t *s_m_sub = NULL;
static lv_obj_t *s_m_time = NULL;
static lv_obj_t *s_m_bar = NULL;
static lv_obj_t *s_m_play_btn = NULL;
static lv_obj_t *s_m_play_lbl = NULL;

static lv_obj_t *s_br_sl = NULL;
static lv_obj_t *s_br_val = NULL;
static lv_obj_t *s_vol_sl = NULL;
static lv_obj_t *s_vol_val = NULL;
static lv_obj_t *s_mute_btn = NULL;
static lv_obj_t *s_mute_lbl = NULL;
static lv_obj_t *s_wifi_btn = NULL;
static lv_obj_t *s_wifi_lbl = NULL;

/* Collapsible System & Debug Drawer */
static lv_obj_t *s_debug_view = NULL;
static lv_obj_t *s_adb_btn = NULL;
static lv_obj_t *s_adb_lbl = NULL;
static lv_obj_t *s_ssh_btn = NULL;
static lv_obj_t *s_ssh_lbl = NULL;
static lv_obj_t *s_log_btn = NULL;
static lv_obj_t *s_log_lbl = NULL;
static lv_obj_t *s_led_btn = NULL;
static lv_obj_t *s_led_lbl = NULL;
static lv_obj_t *s_ov_btn = NULL;
static lv_obj_t *s_ov_lbl = NULL;

/* Notification Drawer */
static lv_obj_t *s_notify_view = NULL;
static lv_obj_t *s_ntf_hdr_lbl = NULL;
static lv_obj_t *s_ntf_list = NULL;

/* ---------------- Utility & Hardware Helpers ---------------- */

static int clamp_i(int v, int lo, int hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static uint64_t cc_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static int read_int_file(const char *path, int fallback) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return fallback;
    char buf[32];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return fallback;
    buf[n] = '\0';
    char *ep = NULL;
    long v = strtol(buf, &ep, 10);
    return (ep && ep != buf) ? (int)v : fallback;
}

static bool write_str_file(const char *path, const char *s) {
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return false;
    size_t len = strlen(s);
    ssize_t n = write(fd, s, len);
    close(fd);
    return n == (ssize_t)len;
}

static bool run_cmd_quiet(const char *exe, const char *arg1, const char *arg2) {
    if (!exe || access(exe, X_OK) != 0) return false;
    pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) {
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            (void)dup2(dn, STDIN_FILENO);
            (void)dup2(dn, STDOUT_FILENO);
            (void)dup2(dn, STDERR_FILENO);
            if (dn > STDERR_FILENO) close(dn);
        }
        char *argv[4] = { (char *)exe, (char *)arg1, (char *)arg2, NULL };
        execv(exe, argv);
        _exit(127);
    }
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

static bool is_service_running_pidfile(const char *pid_file) {
    int pid = read_int_file(pid_file, 0);
    return (pid > 1 && kill((pid_t)pid, 0) == 0);
}

static bool check_adb_running(void) {
    if (access("/tmp/adbd.stop", F_OK) == 0) return false;
    return is_service_running_pidfile("/var/run/adbd-respawn.pid");
}

static bool check_ssh_running(void) {
    if (access("/tmp/dropbear.stop", F_OK) == 0) return false;
    return is_service_running_pidfile("/var/run/dropbear.pid");
}

static bool default_get_debug_log(void) {
    return read_int_file(CC_DEBUG_LOG_F, 0) != 0;
}

static void default_set_debug_log(bool en) {
    int fd = open(CC_DEBUG_LOG_F, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd >= 0) {
        (void)write(fd, en ? "1\n" : "0\n", 2);
        close(fd);
    }
}

int a7_cc_read_brightness(void) {
    return clamp_i(read_int_file(CC_BL_PATH, 128), 10, 255);
}

void a7_cc_write_brightness(int val_10_255) {
    val_10_255 = clamp_i(val_10_255, 10, 255);
    char buf[16];
    snprintf(buf, sizeof(buf), "%d\n", val_10_255);
    (void)write_str_file(CC_BL_PATH, buf);
}

int a7_cc_read_volume(void) {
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
        char *endp = NULL;
        long v = strtol(buf, &endp, 10);
        if (endp && endp != buf && v >= 0 && v <= 30) {
            if (v > 0) s_saved_vol = (int)v;
            return (int)v;
        }
    }
    return s_saved_vol;
}

void a7_cc_write_volume(int val_0_30) {
    val_0_30 = clamp_i(val_0_30, 0, 30);
    if (val_0_30 > 0) s_saved_vol = val_0_30;
    char buf[16];
    snprintf(buf, sizeof(buf), "%d", val_0_30);
    if (access("/usr/bin/tinymix", X_OK) == 0) {
        pid_t pid = fork();
        if (pid == 0) {
            int dn = open("/dev/null", O_RDWR);
            if (dn >= 0) {
                (void)dup2(dn, STDIN_FILENO);
                (void)dup2(dn, STDOUT_FILENO);
                (void)dup2(dn, STDERR_FILENO);
                if (dn > STDERR_FILENO) close(dn);
            }
            char *argv[] = { (char *)"/usr/bin/tinymix", (char *)"set", (char *)"23", buf, NULL };
            execv(argv[0], argv);
            _exit(127);
        } else if (pid > 0) {
            int st = 0;
            while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
        }
    }
    if (s_cfg.on_volume_changed) {
        s_cfg.on_volume_changed(val_0_30, s_cfg.ud);
    }
}

void a7_cc_write_led(bool on) {
    s_led_on = on;
    (void)write_str_file(CC_LED_PATH, on ? "255\n" : "0\n");
}

static void format_mmss(int64_t ms, char *out, size_t sz) {
    if (ms < 0) ms = 0;
    int64_t sec = ms / 1000;
    int m = (int)(sec / 60);
    int s = (int)(sec % 60);
    snprintf(out, sz, "%02d:%02d", m, s);
}

/* ---------------- Visual Sync ---------------- */

static void set_tile_state(lv_obj_t *btn, lv_obj_t *lbl, bool active,
                           uint32_t active_bg, const char *on_txt, const char *off_txt) {
    if (!btn || !lbl) return;
    lv_obj_set_style_bg_color(btn, lv_color_hex(active ? active_bg : 0x1B1E28u), 0);
    lv_label_set_text(lbl, active ? on_txt : off_txt);
    lv_obj_set_style_text_color(lbl, lv_color_hex(active ? 0xFFFFFFu : 0xC8CDD8u), 0);
}

static void sync_notify_toggle_badge(void) {
    if (!s_ntf_toggle_btn || !s_ntf_toggle_lbl) return;
    size_t unread = a7_notify_unread_count();
    if (unread > 0u) {
        lv_obj_set_style_bg_color(s_ntf_toggle_btn, lv_color_hex(0x2563EBu), 0);
        lv_label_set_text_fmt(s_ntf_toggle_lbl, "通知 %u", (unsigned)unread);
        lv_obj_set_style_text_color(s_ntf_toggle_lbl, lv_color_hex(0xFFFFFFu), 0);
    } else if (s_view == CC_VIEW_NOTIFY) {
        lv_obj_set_style_bg_color(s_ntf_toggle_btn, lv_color_hex(0x2563EBu), 0);
        lv_label_set_text(s_ntf_toggle_lbl, "通知");
        lv_obj_set_style_text_color(s_ntf_toggle_lbl, lv_color_hex(0xFFFFFFu), 0);
    } else {
        lv_obj_set_style_bg_color(s_ntf_toggle_btn, lv_color_hex(0x202432u), 0);
        lv_label_set_text(s_ntf_toggle_lbl, "通知");
        lv_obj_set_style_text_color(s_ntf_toggle_lbl, lv_color_hex(0xD1D5DBu), 0);
    }
}

static void rebuild_notify_view(void) {
    if (!s_notify_view || !s_ntf_list || !s_ntf_hdr_lbl) return;

    (void)a7_notify_mark_all_read();

    a7_notify_item_t *items =
        (a7_notify_item_t *)calloc(A7_NOTIFY_MAX_ITEMS, sizeof(*items));
    size_t count = items ? a7_notify_list(items, A7_NOTIFY_MAX_ITEMS) : 0u;

    lv_label_set_text_fmt(s_ntf_hdr_lbl, "系统通知 (%u)", (unsigned)count);
    lv_obj_clean(s_ntf_list);

    const lv_font_t *f14 = s_cfg.font_14;
    const lv_font_t *f12 = s_cfg.font_12 ? s_cfg.font_12 : s_cfg.font_14;

    if (count == 0u) {
        lv_obj_t *empty_box = lv_obj_create(s_ntf_list);
        lv_obj_remove_style_all(empty_box);
        lv_obj_set_size(empty_box, 596, 78);
        lv_obj_remove_flag(empty_box, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t *elbl = lv_label_create(empty_box);
        lv_label_set_text(elbl, "暂无系统通知");
        if (f14) lv_obj_set_style_text_font(elbl, f14, 0);
        lv_obj_set_style_text_color(elbl, lv_color_hex(0x6B7280u), 0);
        lv_obj_center(elbl);
    } else {
        for (size_t i = 0u; i < count; i++) {
            uint32_t accent = 0x3B82F6u; /* INFO: blue */
            if (items[i].level == A7_NOTIFY_WARN) accent = 0xF59E0Bu; /* WARN: amber */
            else if (items[i].level == A7_NOTIFY_ERR) accent = 0xEF4444u; /* ERR: red */

            lv_obj_t *card = lv_obj_create(s_ntf_list);
            lv_obj_remove_style_all(card);
            lv_obj_set_size(card, 596, LV_SIZE_CONTENT);
            lv_obj_set_style_bg_color(card, lv_color_hex(0x1B1E28u), 0);
            lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
            lv_obj_set_style_radius(card, 9, 0);
            lv_obj_set_style_clip_corner(card, true, 0);
            lv_obj_set_style_pad_right(card, 8, 0);
            lv_obj_set_style_pad_column(card, 8, 0);
            lv_obj_set_flex_flow(card, LV_FLEX_FLOW_ROW);
            lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START,
                                  LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);

            lv_obj_t *stripe = lv_obj_create(card);
            lv_obj_remove_style_all(stripe);
            lv_obj_set_size(stripe, 4, 34);
            lv_obj_set_style_bg_color(stripe, lv_color_hex(accent), 0);
            lv_obj_set_style_bg_opa(stripe, LV_OPA_COVER, 0);
            lv_obj_remove_flag(stripe, LV_OBJ_FLAG_SCROLLABLE);

            lv_obj_t *col = lv_obj_create(card);
            lv_obj_remove_style_all(col);
            lv_obj_set_size(col, 574, LV_SIZE_CONTENT);
            lv_obj_set_style_pad_ver(col, 4, 0);
            lv_obj_set_style_pad_row(col, 2, 0);
            lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
            lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START,
                                  LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
            lv_obj_remove_flag(col, LV_OBJ_FLAG_SCROLLABLE);

            lv_obj_t *top = lv_obj_create(col);
            lv_obj_remove_style_all(top);
            lv_obj_set_size(top, 574, LV_SIZE_CONTENT);
            lv_obj_set_style_pad_column(top, 6, 0);
            lv_obj_set_flex_flow(top, LV_FLEX_FLOW_ROW);
            lv_obj_set_flex_align(top, LV_FLEX_ALIGN_START,
                                  LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            lv_obj_remove_flag(top, LV_OBJ_FLAG_SCROLLABLE);

            lv_obj_t *pill = lv_obj_create(top);
            lv_obj_remove_style_all(pill);
            lv_obj_set_size(pill, LV_SIZE_CONTENT, 16);
            lv_obj_set_style_bg_color(pill, lv_color_hex(0x252B3Bu), 0);
            lv_obj_set_style_bg_opa(pill, LV_OPA_COVER, 0);
            lv_obj_set_style_radius(pill, 6, 0);
            lv_obj_set_style_pad_hor(pill, 5, 0);
            lv_obj_remove_flag(pill, LV_OBJ_FLAG_SCROLLABLE);

            lv_obj_t *plbl = lv_label_create(pill);
            lv_label_set_text(plbl, items[i].app[0] ? items[i].app : "系统");
            if (f12) lv_obj_set_style_text_font(plbl, f12, 0);
            lv_obj_set_style_text_color(plbl, lv_color_hex(accent), 0);
            lv_obj_center(plbl);

            lv_obj_t *tlbl = lv_label_create(top);
            lv_obj_set_flex_grow(tlbl, 1);
            lv_label_set_long_mode(tlbl, LV_LABEL_LONG_DOT);
            lv_label_set_text(tlbl, items[i].title[0] ? items[i].title : "通知");
            if (f12) lv_obj_set_style_text_font(tlbl, f12, 0);
            lv_obj_set_style_text_color(tlbl, lv_color_hex(0xF3F4F6u), 0);

            if (items[i].body[0] != '\0') {
                lv_obj_t *blbl = lv_label_create(col);
                lv_obj_set_width(blbl, 574);
                lv_label_set_long_mode(blbl, LV_LABEL_LONG_DOT);
                lv_label_set_text(blbl, items[i].body);
                if (f12) lv_obj_set_style_text_font(blbl, f12, 0);
                lv_obj_set_style_text_color(blbl, lv_color_hex(0x9CA3AFu), 0);
            }
        }
    }

    free(items);
}

static void sync_drawer_visibility(void) {
    if (!s_main_view || !s_debug_view) return;
    if (s_view == CC_VIEW_DEBUG) {
        lv_obj_add_flag(s_main_view, LV_OBJ_FLAG_HIDDEN);
        if (s_notify_view) lv_obj_add_flag(s_notify_view, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_debug_view, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_bg_color(s_dbg_toggle_btn, lv_color_hex(0x2F7CF6u), 0);
        lv_label_set_text(s_dbg_toggle_lbl, "调试 ▲");
        lv_obj_set_style_text_color(s_dbg_toggle_lbl, lv_color_hex(0xFFFFFFu), 0);
    } else if (s_view == CC_VIEW_NOTIFY && s_notify_view) {
        lv_obj_add_flag(s_main_view, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_debug_view, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_notify_view, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_bg_color(s_dbg_toggle_btn, lv_color_hex(0x202432u), 0);
        lv_label_set_text(s_dbg_toggle_lbl, "调试 ▼");
        lv_obj_set_style_text_color(s_dbg_toggle_lbl, lv_color_hex(0xD1D5DBu), 0);
    } else {
        lv_obj_add_flag(s_debug_view, LV_OBJ_FLAG_HIDDEN);
        if (s_notify_view) lv_obj_add_flag(s_notify_view, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_main_view, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_bg_color(s_dbg_toggle_btn, lv_color_hex(0x202432u), 0);
        lv_label_set_text(s_dbg_toggle_lbl, "调试 ▼");
        lv_obj_set_style_text_color(s_dbg_toggle_lbl, lv_color_hex(0xD1D5DBu), 0);
    }
    sync_notify_toggle_badge();
}

static void sync_media_card(void) {
    a7_cc_media_state_t *ms = (a7_cc_media_state_t *)calloc(1, sizeof(*ms));
    if (!ms) return;
    bool has = (s_cfg.get_media_state && s_cfg.get_media_state(ms, s_cfg.ud) &&
                ms->kind != A7_CC_MEDIA_NONE);

    if (!has) {
        free(ms);
        lv_obj_add_flag(s_prev_img, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_prev_badge, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_bg_color(s_prev_badge, lv_color_hex(0x222634u), 0);
        lv_label_set_text(s_prev_badge_lbl, "媒体");
        lv_label_set_text(s_m_title, "暂无正在播放的音视频");
        lv_label_set_text(s_m_sub, "播放视频或音频后可在此预览与控制");
        lv_label_set_text(s_m_time, "--:-- / --:--");
        lv_bar_set_value(s_m_bar, 0, LV_ANIM_OFF);
        lv_obj_set_style_bg_color(s_m_play_btn, lv_color_hex(0x232736u), 0);
        lv_label_set_text(s_m_play_lbl, "播放");
        return;
    }

    if (ms->has_preview) {
        memcpy(s_prev_buf, ms->preview_rgb565, sizeof(s_prev_buf));
        lv_obj_add_flag(s_prev_badge, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_prev_img, LV_OBJ_FLAG_HIDDEN);
        lv_image_set_src(s_prev_img, &s_prev_dsc);
        lv_obj_invalidate(s_prev_img);
    } else {
        lv_obj_add_flag(s_prev_img, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_prev_badge, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_bg_color(s_prev_badge,
            lv_color_hex(ms->kind == A7_CC_MEDIA_VIDEO ? 0xFB7299u : 0x2F7CF6u), 0);
        lv_label_set_text(s_prev_badge_lbl, ms->kind == A7_CC_MEDIA_VIDEO ? "视频" : "音频");
    }

    lv_label_set_text(s_m_title, ms->title[0] ? ms->title : "正在播放");
    lv_label_set_text(s_m_sub, ms->subtitle[0] ? ms->subtitle :
                      (ms->playing ? "正在播放" : "已暂停"));

    char pbuf[16], dbuf[16];
    format_mmss(ms->pos_ms, pbuf, sizeof(pbuf));
    if (ms->dur_ms > 0) {
        format_mmss(ms->dur_ms, dbuf, sizeof(dbuf));
        lv_label_set_text_fmt(s_m_time, "%s / %s", pbuf, dbuf);
        int64_t clamped_pos = ms->pos_ms < 0 ? 0 : (ms->pos_ms > ms->dur_ms ? ms->dur_ms : ms->pos_ms);
        int pct = (int)((clamped_pos * 100LL) / ms->dur_ms);
        lv_bar_set_value(s_m_bar, clamp_i(pct, 0, 100), LV_ANIM_OFF);
    } else {
        lv_label_set_text_fmt(s_m_time, "%s", pbuf);
        lv_bar_set_value(s_m_bar, ms->playing ? 100 : 0, LV_ANIM_OFF);
    }

    lv_obj_set_style_bg_color(s_m_play_btn,
        lv_color_hex(ms->playing ? 0xFB7299u : 0x2F7CF6u), 0);
    lv_label_set_text(s_m_play_lbl, ms->playing ? "暂停" : "继续");
    free(ms);
}

void a7_cc_refresh(void) {
    if (!s_inited || !s_panel) return;
    s_syncing = true;

    int br = a7_cc_read_brightness();
    int vol = a7_cc_read_volume();
    int bat = read_int_file(CC_BAT_PATH, 0);
    s_led_on = (read_int_file(CC_LED_PATH, 0) > 0);

    time_t now = time(NULL);
    struct tm tmv;
    memset(&tmv, 0, sizeof(tmv));
    (void)localtime_r(&now, &tmv);
    const char *ctx = (s_cfg.context_name && s_cfg.context_name[0]) ? s_cfg.context_name : "系统";
    lv_label_set_text_fmt(s_hdr_info, "控制中心 · %s   %02d:%02d  %d%%",
                          ctx, tmv.tm_hour, tmv.tm_min, bat);

    lv_slider_set_value(s_br_sl, br, LV_ANIM_OFF);
    lv_label_set_text_fmt(s_br_val, "%d%%", (br * 100) / 255);
    lv_slider_set_value(s_vol_sl, vol, LV_ANIM_OFF);
    lv_label_set_text_fmt(s_vol_val, "%d", vol);

    set_tile_state(s_mute_btn, s_mute_lbl, vol == 0, 0xD97706u, "已静音", "静音");

    /* Wi-Fi quick indicator */
    bool wifi_on = false;
    char ssid[48] = {0};
    if (s_cfg.get_wifi_info) {
        (void)s_cfg.get_wifi_info(ssid, sizeof(ssid), &wifi_on, s_cfg.ud);
    } else {
        int fd = open(CC_WLAN_STATE, O_RDONLY | O_CLOEXEC);
        if (fd >= 0) {
            char st[16] = {0};
            ssize_t n = read(fd, st, sizeof(st) - 1);
            close(fd);
            wifi_on = (n > 0 && strncmp(st, "up", 2) == 0);
        }
    }
    set_tile_state(s_wifi_btn, s_wifi_lbl, wifi_on, 0x16A34Au,
                   "Wi-Fi 开", "未联网");

    /* Debug drawer states */
    set_tile_state(s_adb_btn, s_adb_lbl, check_adb_running(), 0x16A34Au, "ADB 开", "ADB 关");
    set_tile_state(s_ssh_btn, s_ssh_lbl, check_ssh_running(), 0x4F46E5u, "SSH 开", "SSH 关");

    bool dbg_log = s_cfg.get_debug_log ? s_cfg.get_debug_log(s_cfg.ud) : default_get_debug_log();
    set_tile_state(s_log_btn, s_log_lbl, dbg_log, 0xD97706u, "日志 开", "日志 关");

    set_tile_state(s_led_btn, s_led_lbl, s_led_on, 0xEA580Cu, "补光 开", "补光 关");

    bool ov_en = s_cfg.get_overlay_enabled ? s_cfg.get_overlay_enabled(s_cfg.ud) : false;
    set_tile_state(s_ov_btn, s_ov_lbl, ov_en, 0x2F7CF6u, "悬浮窗 开", "悬浮窗 关");

    sync_notify_toggle_badge();
    sync_media_card();
    s_syncing = false;
    s_last_refresh_ms = cc_now_ms();
}

/* ---------------- Event Handlers ---------------- */

static void on_dbg_toggle_clicked(lv_event_t *e) {
    (void)e;
    s_view = (s_view == CC_VIEW_DEBUG) ? CC_VIEW_MAIN : CC_VIEW_DEBUG;
    sync_drawer_visibility();
    a7_cc_refresh();
}

static void on_ntf_toggle_clicked(lv_event_t *e) {
    (void)e;
    if (s_view == CC_VIEW_NOTIFY) {
        s_view = CC_VIEW_MAIN;
    } else {
        s_view = CC_VIEW_NOTIFY;
        rebuild_notify_view();
    }
    sync_drawer_visibility();
    a7_cc_refresh();
}

static void on_ntf_clear_clicked(lv_event_t *e) {
    (void)e;
    (void)a7_notify_clear();
    rebuild_notify_view();
    sync_notify_toggle_badge();
}

static void on_ntf_back_clicked(lv_event_t *e) {
    (void)e;
    s_view = CC_VIEW_MAIN;
    sync_drawer_visibility();
    a7_cc_refresh();
}

static void on_close_clicked(lv_event_t *e) { (void)e; a7_cc_close(true); }

static void on_exit_desktop_clicked(lv_event_t *e) {
    (void)e;
    a7_cc_close(false);
    if (s_cfg.on_exit_desktop) s_cfg.on_exit_desktop(s_cfg.ud);
}

static void on_br_changed(lv_event_t *e) {
    (void)e;
    if (s_syncing) return;
    int v = (int)lv_slider_get_value(s_br_sl);
    a7_cc_write_brightness(v);
    lv_label_set_text_fmt(s_br_val, "%d%%", (v * 100) / 255);
}

static void on_vol_changed(lv_event_t *e) {
    (void)e;
    if (s_syncing) return;
    int v = (int)lv_slider_get_value(s_vol_sl);
    a7_cc_write_volume(v);
    lv_label_set_text_fmt(s_vol_val, "%d", v);
    set_tile_state(s_mute_btn, s_mute_lbl, v == 0, 0xD97706u, "已静音", "静音");
}

static void on_mute_clicked(lv_event_t *e) {
    (void)e;
    int cur = a7_cc_read_volume();
    int nv = (cur > 0) ? 0 : (s_saved_vol > 0 ? s_saved_vol : 18);
    a7_cc_write_volume(nv);
    a7_cc_refresh();
}

static void on_shot_clicked(lv_event_t *e) {
    (void)e;
    a7_cc_close(false);
    (void)mkdir("/userdisk/a7os/captures", 0755);
    time_t now = time(NULL);
    struct tm tmv;
    memset(&tmv, 0, sizeof(tmv));
    (void)localtime_r(&now, &tmv);
    char path[128];
    snprintf(path, sizeof(path), "/userdisk/a7os/captures/shot_%04d%02d%02d_%02d%02d%02d.ppm",
             tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
             tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
    if (s_cfg.on_screenshot) {
        (void)s_cfg.on_screenshot(path, s_cfg.ud);
    }
}

static void on_sleep_clicked(lv_event_t *e) {
    (void)e;
    a7_cc_close(false);
    if (s_cfg.on_sleep) s_cfg.on_sleep(s_cfg.ud);
}

static void on_wifi_clicked(lv_event_t *e) {
    (void)e;
    if (s_cfg.on_wifi_click) {
        a7_cc_close(false);
        s_cfg.on_wifi_click(s_cfg.ud);
    }
}

static void on_media_btn_clicked(lv_event_t *e) {
    a7_cc_media_cmd_t cmd = (a7_cc_media_cmd_t)(uintptr_t)lv_event_get_user_data(e);
    if (s_cfg.on_media_cmd) {
        s_cfg.on_media_cmd(cmd, s_cfg.ud);
        sync_media_card();
    }
}

static void on_adb_clicked(lv_event_t *e) {
    (void)e;
    if (check_adb_running()) {
        int fd = open("/tmp/adbd.stop", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (fd >= 0) close(fd);
        (void)run_cmd_quiet("/etc/init.d/S15usb-adb", "stop", NULL);
    } else {
        (void)unlink("/tmp/adbd.stop");
        (void)run_cmd_quiet("/etc/init.d/S15usb-adb", "start", NULL);
    }
    a7_cc_refresh();
}

static void on_ssh_clicked(lv_event_t *e) {
    (void)e;
    if (check_ssh_running()) {
        int fd = open("/tmp/dropbear.stop", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (fd >= 0) close(fd);
        (void)run_cmd_quiet("/etc/init.d/S30dropbear", "stop", NULL);
    } else {
        (void)unlink("/tmp/dropbear.stop");
        (void)run_cmd_quiet("/etc/init.d/S30dropbear", "start", NULL);
    }
    a7_cc_refresh();
}

static void on_log_clicked(lv_event_t *e) {
    (void)e;
    bool cur = s_cfg.get_debug_log ? s_cfg.get_debug_log(s_cfg.ud) : default_get_debug_log();
    if (s_cfg.set_debug_log) s_cfg.set_debug_log(!cur, s_cfg.ud);
    else default_set_debug_log(!cur);
    a7_cc_refresh();
}

static void on_led_clicked(lv_event_t *e) {
    (void)e;
    a7_cc_write_led(!s_led_on);
    a7_cc_refresh();
}

static void on_ov_clicked(lv_event_t *e) {
    (void)e;
    if (s_cfg.get_overlay_enabled && s_cfg.set_overlay_enabled) {
        bool cur = s_cfg.get_overlay_enabled(s_cfg.ud);
        s_cfg.set_overlay_enabled(!cur, s_cfg.ud);
    }
    a7_cc_refresh();
}

/* ---------------- Widget Builders ---------------- */

static lv_obj_t *make_btn(lv_obj_t *parent, int w, int h, const char *txt,
                          uint32_t bg, uint32_t fg, const lv_font_t *font,
                          int radius, lv_obj_t **out_lbl) {
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_bg_color(b, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(b, radius, 0);
    lv_obj_set_style_border_width(b, 0, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_pad_hor(b, 4, 0);
    lv_obj_set_style_pad_ver(b, 0, 0);

    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, txt);
    if (font) lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(fg), 0);
    lv_obj_center(l);
    if (out_lbl) *out_lbl = l;
    return b;
}

static void make_slider_card(lv_obj_t *parent, int x, int y, int w,
                             const char *title, int mn, int mx, uint32_t ind_col,
                             const lv_font_t *font, lv_obj_t **out_sl, lv_obj_t **out_val) {
    lv_obj_t *box = lv_obj_create(parent);
    lv_obj_remove_style_all(box);
    lv_obj_set_pos(box, x, y);
    lv_obj_set_size(box, w, 38);
    lv_obj_set_style_bg_color(box, lv_color_hex(0x161923u), 0);
    lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(box, 12, 0);
    lv_obj_set_style_pad_hor(box, 10, 0);
    lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *tl = lv_label_create(box);
    lv_label_set_text(tl, title);
    if (font) lv_obj_set_style_text_font(tl, font, 0);
    lv_obj_set_style_text_color(tl, lv_color_hex(0xD1D5DBu), 0);
    lv_obj_align(tl, LV_ALIGN_LEFT_MID, 0, 0);

    lv_obj_t *sl = lv_slider_create(box);
    lv_slider_set_range(sl, mn, mx);
    lv_obj_set_size(sl, w - 98, 12);
    lv_obj_align(sl, LV_ALIGN_LEFT_MID, 40, 0);
    lv_obj_set_style_bg_color(sl, lv_color_hex(0x282D3Du), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(sl, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(sl, lv_color_hex(ind_col), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(sl, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(sl, lv_color_hex(0xFFFFFFu), LV_PART_KNOB);
    lv_obj_set_style_pad_all(sl, 3, LV_PART_KNOB);

    lv_obj_t *vl = lv_label_create(box);
    lv_label_set_text(vl, "--");
    if (font) lv_obj_set_style_text_font(vl, font, 0);
    lv_obj_set_style_text_color(vl, lv_color_hex(0x9CA3AFu), 0);
    lv_obj_align(vl, LV_ALIGN_RIGHT_MID, 0, 0);

    *out_sl = sl;
    *out_val = vl;
}

static void anim_y_cb(void *obj, int32_t v) {
    lv_obj_set_y((lv_obj_t *)obj, v);
}

static void anim_close_ready_cb(lv_anim_t *a) {
    (void)a;
    if (s_panel && !s_open && !s_dragging) {
        lv_obj_add_flag(s_panel, LV_OBJ_FLAG_HIDDEN);
    }
}

/* ---------------- Lifecycle & Public API ---------------- */

void a7_cc_init(lv_obj_t *layer_top, const a7_cc_config_t *cfg) {
    a7_cc_deinit();
    if (!layer_top || !cfg) return;
    s_cfg = *cfg;
    s_inited = true;
    s_open = false;
    s_dragging = false;
    s_view = CC_VIEW_MAIN;

    memset(&s_prev_dsc, 0, sizeof(s_prev_dsc));
    s_prev_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    s_prev_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    s_prev_dsc.header.w = A7_CC_PREV_W;
    s_prev_dsc.header.h = A7_CC_PREV_H;
    s_prev_dsc.header.stride = A7_CC_PREV_W * 2;
    s_prev_dsc.data_size = sizeof(s_prev_buf);
    s_prev_dsc.data = (const uint8_t *)s_prev_buf;

    const lv_font_t *f14 = s_cfg.font_14;
    const lv_font_t *f12 = s_cfg.font_12 ? s_cfg.font_12 : s_cfg.font_14;

    /* Root dark-glass full-screen panel */
    s_panel = lv_obj_create(layer_top);
    lv_obj_remove_style_all(s_panel);
    lv_obj_set_pos(s_panel, 0, -A7_CC_H);
    lv_obj_set_size(s_panel, A7_CC_W, A7_CC_H);
    lv_obj_set_style_bg_color(s_panel, lv_color_hex(0x0B0D13u), 0);
    lv_obj_set_style_bg_opa(s_panel, LV_OPA_COVER, 0);
    lv_obj_add_flag(s_panel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(s_panel, LV_OBJ_FLAG_SCROLLABLE);

    /* Top header (y=3..27) */
    s_hdr_info = lv_label_create(s_panel);
    if (f12) lv_obj_set_style_text_font(s_hdr_info, f12, 0);
    lv_obj_set_style_text_color(s_hdr_info, lv_color_hex(0xE5E7EBu), 0);
    lv_obj_set_pos(s_hdr_info, 12, 7);
    lv_label_set_text(s_hdr_info, "控制中心");

    int rx = A7_CC_W - 10;
    lv_obj_t *b_close = make_btn(s_panel, 48, 22, "收起", 0x202432u, 0xD1D5DBu, f12, 11, NULL);
    rx -= 48;
    lv_obj_set_pos(b_close, rx, 4);
    lv_obj_add_event_cb(b_close, on_close_clicked, LV_EVENT_CLICKED, NULL);

    if (s_cfg.is_app) {
        rx -= 78;
        lv_obj_t *b_home = make_btn(s_panel, 72, 22, "返回桌面", 0xDC2626u, 0xFFFFFFu, f12, 11, NULL);
        lv_obj_set_pos(b_home, rx, 4);
        lv_obj_add_event_cb(b_home, on_exit_desktop_clicked, LV_EVENT_CLICKED, NULL);
    }

    rx -= 80;
    s_dbg_toggle_btn = make_btn(s_panel, 74, 22, "调试 ▼", 0x202432u, 0xD1D5DBu, f12, 11, &s_dbg_toggle_lbl);
    lv_obj_set_pos(s_dbg_toggle_btn, rx, 4);
    lv_obj_add_event_cb(s_dbg_toggle_btn, on_dbg_toggle_clicked, LV_EVENT_CLICKED, NULL);

    rx -= 74;
    s_ntf_toggle_btn = make_btn(s_panel, 68, 22, "通知", 0x202432u, 0xD1D5DBu, f12, 11, &s_ntf_toggle_lbl);
    lv_obj_set_pos(s_ntf_toggle_btn, rx, 4);
    lv_obj_add_event_cb(s_ntf_toggle_btn, on_ntf_toggle_clicked, LV_EVENT_CLICKED, NULL);

    /* ==================== MAIN VIEW (y=30..158) ==================== */
    s_main_view = lv_obj_create(s_panel);
    lv_obj_remove_style_all(s_main_view);
    lv_obj_set_pos(s_main_view, 0, 30);
    lv_obj_set_size(s_main_view, A7_CC_W, 128);
    lv_obj_remove_flag(s_main_view, LV_OBJ_FLAG_SCROLLABLE);

    /* Left Column: Phone-style Now Playing Media Card (x=10, w=312, h=126) */
    lv_obj_t *mcard = lv_obj_create(s_main_view);
    lv_obj_remove_style_all(mcard);
    lv_obj_set_pos(mcard, 10, 0);
    lv_obj_set_size(mcard, 312, 126);
    lv_obj_set_style_bg_color(mcard, lv_color_hex(0x161923u), 0);
    lv_obj_set_style_bg_opa(mcard, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(mcard, 15, 0);
    lv_obj_set_style_border_width(mcard, 1, 0);
    lv_obj_set_style_border_color(mcard, lv_color_hex(0x252A3Au), 0);
    lv_obj_remove_flag(mcard, LV_OBJ_FLAG_SCROLLABLE);

    /* Live thumbnail preview (64x40) OR media icon badge */
    s_prev_img = lv_image_create(mcard);
    lv_obj_set_pos(s_prev_img, 10, 10);
    lv_obj_set_size(s_prev_img, A7_CC_PREV_W, A7_CC_PREV_H);
    lv_obj_set_style_radius(s_prev_img, 7, 0);
    lv_obj_set_style_clip_corner(s_prev_img, true, 0);
    lv_obj_add_flag(s_prev_img, LV_OBJ_FLAG_HIDDEN);

    s_prev_badge = lv_obj_create(mcard);
    lv_obj_remove_style_all(s_prev_badge);
    lv_obj_set_pos(s_prev_badge, 10, 10);
    lv_obj_set_size(s_prev_badge, A7_CC_PREV_W, A7_CC_PREV_H);
    lv_obj_set_style_bg_color(s_prev_badge, lv_color_hex(0x222634u), 0);
    lv_obj_set_style_bg_opa(s_prev_badge, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_prev_badge, 8, 0);
    s_prev_badge_lbl = lv_label_create(s_prev_badge);
    if (f14) lv_obj_set_style_text_font(s_prev_badge_lbl, f14, 0);
    lv_obj_set_style_text_color(s_prev_badge_lbl, lv_color_hex(0xFFFFFFu), 0);
    lv_obj_center(s_prev_badge_lbl);

    s_m_title = lv_label_create(mcard);
    lv_obj_set_pos(s_m_title, 82, 9);
    lv_obj_set_width(s_m_title, 220);
    lv_label_set_long_mode(s_m_title, LV_LABEL_LONG_DOT);
    if (f14) lv_obj_set_style_text_font(s_m_title, f14, 0);
    lv_obj_set_style_text_color(s_m_title, lv_color_hex(0xF5F6FAu), 0);

    s_m_sub = lv_label_create(mcard);
    lv_obj_set_pos(s_m_sub, 82, 29);
    lv_obj_set_size(s_m_sub, 120, 18);
    lv_label_set_long_mode(s_m_sub, LV_LABEL_LONG_DOT);
    if (f12) lv_obj_set_style_text_font(s_m_sub, f12, 0);
    lv_obj_set_style_text_color(s_m_sub, lv_color_hex(0x9CA3AFu), 0);

    s_m_time = lv_label_create(mcard);
    lv_obj_set_pos(s_m_time, 204, 29);
    lv_obj_set_size(s_m_time, 98, 18);
    lv_label_set_long_mode(s_m_time, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_align(s_m_time, LV_TEXT_ALIGN_RIGHT, 0);
    if (f12) lv_obj_set_style_text_font(s_m_time, f12, 0);
    lv_obj_set_style_text_color(s_m_time, lv_color_hex(0x7C8496u), 0);

    /* Thin progress bar */
    s_m_bar = lv_bar_create(mcard);
    lv_obj_set_pos(s_m_bar, 10, 60);
    lv_obj_set_size(s_m_bar, 292, 5);
    lv_bar_set_range(s_m_bar, 0, 100);
    lv_obj_set_style_bg_color(s_m_bar, lv_color_hex(0x272C3Cu), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_m_bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(s_m_bar, 3, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_m_bar, lv_color_hex(0xFB7299u), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(s_m_bar, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_radius(s_m_bar, 3, LV_PART_INDICATOR);

    /* Transport buttons row (y=76, h=38) */
    lv_obj_t *trow = lv_obj_create(mcard);
    lv_obj_remove_style_all(trow);
    lv_obj_set_pos(trow, 10, 76);
    lv_obj_set_size(trow, 292, 38);
    lv_obj_set_flex_flow(trow, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(trow, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *mb_rew = make_btn(trow, 62, 34, "-10s", 0x222634u, 0xE5E7EBu, f12, 10, NULL);
    lv_obj_add_event_cb(mb_rew, on_media_btn_clicked, LV_EVENT_CLICKED, (void *)(uintptr_t)A7_CC_MCMD_PREV_OR_REW);

    s_m_play_btn = make_btn(trow, 96, 34, "播放", 0x2F7CF6u, 0xFFFFFFu, f14, 10, &s_m_play_lbl);
    lv_obj_add_event_cb(s_m_play_btn, on_media_btn_clicked, LV_EVENT_CLICKED, (void *)(uintptr_t)A7_CC_MCMD_TOGGLE_PLAY);

    lv_obj_t *mb_fwd = make_btn(trow, 62, 34, "+10s", 0x222634u, 0xE5E7EBu, f12, 10, NULL);
    lv_obj_add_event_cb(mb_fwd, on_media_btn_clicked, LV_EVENT_CLICKED, (void *)(uintptr_t)A7_CC_MCMD_NEXT_OR_FWD);

    lv_obj_t *mb_stp = make_btn(trow, 52, 34, "停止", 0x2D2026u, 0xFCA5A5u, f12, 10, NULL);
    lv_obj_add_event_cb(mb_stp, on_media_btn_clicked, LV_EVENT_CLICKED, (void *)(uintptr_t)A7_CC_MCMD_STOP);

    /* Right Column: Brightness + Volume + 4 Quick Pills (x=330, w=300, h=126) */
    make_slider_card(s_main_view, 330, 0, 300, "亮度", 10, 255, 0x3B82F6u, f12, &s_br_sl, &s_br_val);
    lv_obj_add_event_cb(s_br_sl, on_br_changed, LV_EVENT_VALUE_CHANGED, NULL);

    make_slider_card(s_main_view, 330, 44, 300, "音量", 0, 30, 0x22C55Eu, f12, &s_vol_sl, &s_vol_val);
    lv_obj_add_event_cb(s_vol_sl, on_vol_changed, LV_EVENT_VALUE_CHANGED, NULL);

    lv_obj_t *qrow = lv_obj_create(s_main_view);
    lv_obj_remove_style_all(qrow);
    lv_obj_set_pos(qrow, 330, 88);
    lv_obj_set_size(qrow, 300, 38);
    lv_obj_set_flex_flow(qrow, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(qrow, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    s_mute_btn = make_btn(qrow, 70, 36, "静音", 0x1B1E28u, 0xE5E7EBu, f12, 11, &s_mute_lbl);
    lv_obj_add_event_cb(s_mute_btn, on_mute_clicked, LV_EVENT_CLICKED, NULL);

    s_wifi_btn = make_btn(qrow, 78, 36, "Wi-Fi", 0x1B1E28u, 0xE5E7EBu, f12, 11, &s_wifi_lbl);
    lv_obj_add_event_cb(s_wifi_btn, on_wifi_clicked, LV_EVENT_CLICKED, NULL);

    lv_obj_t *b_shot = make_btn(qrow, 68, 36, "截屏", 0x1B1E28u, 0xE5E7EBu, f12, 11, NULL);
    lv_obj_add_event_cb(b_shot, on_shot_clicked, LV_EVENT_CLICKED, NULL);

    lv_obj_t *b_slp = make_btn(qrow, 68, 36, "息屏", 0x1B1E28u, 0xE5E7EBu, f12, 11, NULL);
    lv_obj_add_event_cb(b_slp, on_sleep_clicked, LV_EVENT_CLICKED, NULL);

    /* ==================== COLLAPSIBLE DEBUG DRAWER (y=30..158) ==================== */
    s_debug_view = lv_obj_create(s_panel);
    lv_obj_remove_style_all(s_debug_view);
    lv_obj_set_pos(s_debug_view, 10, 30);
    lv_obj_set_size(s_debug_view, A7_CC_W - 20, 126);
    lv_obj_set_style_bg_color(s_debug_view, lv_color_hex(0x13161Fu), 0);
    lv_obj_set_style_bg_opa(s_debug_view, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_debug_view, 15, 0);
    lv_obj_set_style_pad_all(s_debug_view, 10, 0);
    lv_obj_set_flex_flow(s_debug_view, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_debug_view, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *dr1 = lv_obj_create(s_debug_view);
    lv_obj_remove_style_all(dr1);
    lv_obj_set_size(dr1, 600, 48);
    lv_obj_set_flex_flow(dr1, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(dr1, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    s_adb_btn = make_btn(dr1, 192, 44, "ADB 调试", 0x1B1E28u, 0xE5E7EBu, f14, 12, &s_adb_lbl);
    lv_obj_add_event_cb(s_adb_btn, on_adb_clicked, LV_EVENT_CLICKED, NULL);

    s_ssh_btn = make_btn(dr1, 192, 44, "SSH 服务", 0x1B1E28u, 0xE5E7EBu, f14, 12, &s_ssh_lbl);
    lv_obj_add_event_cb(s_ssh_btn, on_ssh_clicked, LV_EVENT_CLICKED, NULL);

    s_log_btn = make_btn(dr1, 192, 44, "调试日志", 0x1B1E28u, 0xE5E7EBu, f14, 12, &s_log_lbl);
    lv_obj_add_event_cb(s_log_btn, on_log_clicked, LV_EVENT_CLICKED, NULL);

    lv_obj_t *dr2 = lv_obj_create(s_debug_view);
    lv_obj_remove_style_all(dr2);
    lv_obj_set_size(dr2, 600, 48);
    lv_obj_set_flex_flow(dr2, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(dr2, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    s_led_btn = make_btn(dr2, 192, 44, "补光 关", 0x1B1E28u, 0xE5E7EBu, f14, 12, &s_led_lbl);
    lv_obj_add_event_cb(s_led_btn, on_led_clicked, LV_EVENT_CLICKED, NULL);

    s_ov_btn = make_btn(dr2, 192, 44, "悬浮窗 关", 0x1B1E28u, 0xE5E7EBu, f14, 12, &s_ov_lbl);
    lv_obj_add_event_cb(s_ov_btn, on_ov_clicked, LV_EVENT_CLICKED, NULL);

    lv_obj_t *b_back_main = make_btn(dr2, 192, 44, "返回主面板", 0x232736u, 0xD1D5DBu, f14, 12, NULL);
    lv_obj_add_event_cb(b_back_main, on_dbg_toggle_clicked, LV_EVENT_CLICKED, NULL);

    lv_obj_add_flag(s_debug_view, LV_OBJ_FLAG_HIDDEN);

    /* ==================== NOTIFICATION DRAWER (y=30..156) ==================== */
    s_notify_view = lv_obj_create(s_panel);
    lv_obj_remove_style_all(s_notify_view);
    lv_obj_set_pos(s_notify_view, 10, 30);
    lv_obj_set_size(s_notify_view, A7_CC_W - 20, 126);
    lv_obj_set_style_bg_color(s_notify_view, lv_color_hex(0x13161Fu), 0);
    lv_obj_set_style_bg_opa(s_notify_view, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_notify_view, 15, 0);
    lv_obj_set_style_pad_hor(s_notify_view, 10, 0);
    lv_obj_set_style_pad_ver(s_notify_view, 6, 0);
    lv_obj_set_style_pad_row(s_notify_view, 5, 0);
    lv_obj_set_flex_flow(s_notify_view, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_notify_view, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_remove_flag(s_notify_view, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *nhdr = lv_obj_create(s_notify_view);
    lv_obj_remove_style_all(nhdr);
    lv_obj_set_size(nhdr, 600, 24);
    lv_obj_set_flex_flow(nhdr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(nhdr, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_remove_flag(nhdr, LV_OBJ_FLAG_SCROLLABLE);

    s_ntf_hdr_lbl = lv_label_create(nhdr);
    if (f12) lv_obj_set_style_text_font(s_ntf_hdr_lbl, f12, 0);
    lv_obj_set_style_text_color(s_ntf_hdr_lbl, lv_color_hex(0xE5E7EBu), 0);
    lv_label_set_text(s_ntf_hdr_lbl, "系统通知 (0)");

    lv_obj_t *nacts = lv_obj_create(nhdr);
    lv_obj_remove_style_all(nacts);
    lv_obj_set_size(nacts, LV_SIZE_CONTENT, 22);
    lv_obj_set_style_pad_column(nacts, 6, 0);
    lv_obj_set_flex_flow(nacts, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(nacts, LV_FLEX_ALIGN_END,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_remove_flag(nacts, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *b_ntf_clr = make_btn(nacts, 66, 22, "全部清空", 0x2D2026u, 0xFCA5A5u, f12, 9, NULL);
    lv_obj_add_event_cb(b_ntf_clr, on_ntf_clear_clicked, LV_EVENT_CLICKED, NULL);

    lv_obj_t *b_ntf_back = make_btn(nacts, 76, 22, "返回主面板", 0x232736u, 0xD1D5DBu, f12, 9, NULL);
    lv_obj_add_event_cb(b_ntf_back, on_ntf_back_clicked, LV_EVENT_CLICKED, NULL);

    s_ntf_list = lv_obj_create(s_notify_view);
    lv_obj_remove_style_all(s_ntf_list);
    lv_obj_set_size(s_ntf_list, 600, 85);
    lv_obj_set_style_pad_row(s_ntf_list, 5, 0);
    lv_obj_set_flex_flow(s_ntf_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_ntf_list, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(s_ntf_list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(s_ntf_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_ntf_list, LV_SCROLLBAR_MODE_OFF);

    lv_obj_add_flag(s_notify_view, LV_OBJ_FLAG_HIDDEN);

    /* Bottom pull handle pill */
    lv_obj_t *handle = lv_obj_create(s_panel);
    lv_obj_remove_style_all(handle);
    lv_obj_set_size(handle, 52, 4);
    lv_obj_set_style_bg_color(handle, lv_color_hex(0x4B5563u), 0);
    lv_obj_set_style_bg_opa(handle, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(handle, 2, 0);
    lv_obj_align(handle, LV_ALIGN_BOTTOM_MID, 0, -5);

    lv_obj_add_flag(s_panel, LV_OBJ_FLAG_HIDDEN);
}

void a7_cc_deinit(void) {
    if (s_panel) {
        lv_anim_delete(s_panel, anim_y_cb);
        lv_obj_delete(s_panel);
        s_panel = NULL;
    }
    s_hdr_info = NULL;
    s_ntf_toggle_btn = NULL;
    s_ntf_toggle_lbl = NULL;
    s_dbg_toggle_btn = NULL;
    s_dbg_toggle_lbl = NULL;
    s_main_view = NULL;
    s_prev_img = NULL;
    s_prev_badge = NULL;
    s_prev_badge_lbl = NULL;
    s_m_title = NULL;
    s_m_sub = NULL;
    s_m_time = NULL;
    s_m_bar = NULL;
    s_m_play_btn = NULL;
    s_m_play_lbl = NULL;
    s_br_sl = NULL;
    s_br_val = NULL;
    s_vol_sl = NULL;
    s_vol_val = NULL;
    s_mute_btn = NULL;
    s_mute_lbl = NULL;
    s_wifi_btn = NULL;
    s_wifi_lbl = NULL;
    s_debug_view = NULL;
    s_adb_btn = NULL;
    s_adb_lbl = NULL;
    s_ssh_btn = NULL;
    s_ssh_lbl = NULL;
    s_log_btn = NULL;
    s_log_lbl = NULL;
    s_led_btn = NULL;
    s_led_lbl = NULL;
    s_ov_btn = NULL;
    s_ov_lbl = NULL;
    s_notify_view = NULL;
    s_ntf_hdr_lbl = NULL;
    s_ntf_list = NULL;
    s_inited = false;
    s_open = false;
    s_dragging = false;
    s_view = CC_VIEW_MAIN;
}

void a7_cc_set_drag_y(int32_t offset_y) {
    if (!s_panel) return;
    if (!s_dragging && !s_open) {
        s_view = CC_VIEW_MAIN;
        sync_drawer_visibility();
        a7_cc_refresh();
        lv_obj_remove_flag(s_panel, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_panel);
    }
    s_dragging = true;
    lv_anim_delete(s_panel, anim_y_cb);
    int32_t py = clamp_i((int)offset_y - A7_CC_H, -A7_CC_H, 0);
    lv_obj_set_y(s_panel, py);
}

void a7_cc_open(bool animate) {
    if (!s_panel) return;
    if (!s_open && !s_dragging) {
        s_view = CC_VIEW_MAIN;
        sync_drawer_visibility();
    }
    a7_cc_refresh();
    s_open = true;
    s_dragging = false;
    lv_obj_remove_flag(s_panel, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_panel);
    lv_anim_delete(s_panel, anim_y_cb);
    if (animate) {
        int32_t cur_y = lv_obj_get_y(s_panel);
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, s_panel);
        lv_anim_set_exec_cb(&a, anim_y_cb);
        lv_anim_set_values(&a, cur_y, 0);
        lv_anim_set_duration(&a, 150);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
        lv_anim_start(&a);
    } else {
        lv_obj_set_y(s_panel, 0);
    }
    if (s_cfg.on_shade_state_changed) s_cfg.on_shade_state_changed(true, s_cfg.ud);
}

void a7_cc_close(bool animate) {
    if (!s_panel) return;
    bool was = s_open || s_dragging;
    s_open = false;
    s_dragging = false;
    s_view = CC_VIEW_MAIN;
    sync_drawer_visibility();
    lv_anim_delete(s_panel, anim_y_cb);
    if (animate) {
        int32_t cur_y = lv_obj_get_y(s_panel);
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, s_panel);
        lv_anim_set_exec_cb(&a, anim_y_cb);
        lv_anim_set_values(&a, cur_y, -A7_CC_H);
        lv_anim_set_duration(&a, 130);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_in);
        lv_anim_set_completed_cb(&a, anim_close_ready_cb);
        lv_anim_start(&a);
    } else {
        lv_obj_set_y(s_panel, -A7_CC_H);
        lv_obj_add_flag(s_panel, LV_OBJ_FLAG_HIDDEN);
    }
    if (was && s_cfg.on_shade_state_changed) {
        s_cfg.on_shade_state_changed(false, s_cfg.ud);
    }
}

bool a7_cc_is_open(void) {
    return s_open || s_dragging;
}

void a7_cc_tick(uint64_t now_ms) {
    if (!s_open || !s_panel) return;
    if (s_last_refresh_ms == 0 || now_ms >= s_last_refresh_ms + 500u) {
        s_syncing = true;
        sync_media_card();
        s_syncing = false;
        s_last_refresh_ms = now_ms;
    }
}
