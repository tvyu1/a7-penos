/*
 * A7-PenOS Native App: 专注时钟 (a7-clock)
 *
 * MIUIX Dark ultra-wide (640x172, UI_CONTENT_H=144) Focus Clock suite:
 *  - Tab 1 (时钟): Oversized HH:MM:SS desk clock + Chinese date/weekday,
 *                  battery & charging status, Wi-Fi status, Keep-Awake toggle,
 *                  and background one-shot NTP sync (/usr/bin/a7-timesync.sh --once).
 *  - Tab 2 (番茄钟): Smooth 116x116 circular progress arc, 4 focus/break presets,
 *                    daily completed counter, non-blocking 2-tone chime via pthread,
 *                    toast alert & automatic phase switching.
 *  - Tab 3 (秒表): 10ms monotonic precision stopwatch with up to 20 scrollable laps.
 */

#include "a7os/app.h"
#include "a7os/audio.h"
#include "a7os/notify.h"
#include "ui/ui_anim.h"
#include "ui/ui_theme.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define A7_BL_PATH          "/sys/class/backlight/backlight/brightness"
#define A7_BAT_CAP_PATH     "/sys/class/power_supply/battery/capacity"
#define A7_BAT_STAT_PATH    "/sys/class/power_supply/battery/status"
#define A7_WLAN_STATE_PATH  "/sys/class/net/wlan0/operstate"
#define A7_WLAN_CARR_PATH   "/sys/class/net/wlan0/carrier"
#define A7_TIMESYNC_SCRIPT  "/usr/bin/a7-timesync.sh"

#define A7_IDLE_DIM_MS      120000u
#define A7_SYS_POLL_MS      3000u
#define A7_SW_MAX_LAPS      20u
#define A7_POMO_PRESET_CNT  4u

typedef enum {
    TAB_CLOCK = 0,
    TAB_POMO  = 1,
    TAB_SW    = 2,
} clock_tab_t;

typedef struct {
    const char *label;
    uint32_t    focus_min;
    uint32_t    break_min;
} pomo_preset_t;

static const pomo_preset_t k_pomo_presets[A7_POMO_PRESET_CNT] = {
    { "25/5 经典", 25u,  5u },
    { "45/10 深度", 45u, 10u },
    { "15/3 速练", 15u,  3u },
    { "1/1 演示",   1u,  1u },
};

static const char *const k_weekdays_cn[7] = {
    "星期日", "星期一", "星期二", "星期三", "星期四", "星期五", "星期六"
};

typedef struct {
    a7_app_t       *app;
    clock_tab_t     active_tab;

    /* Topbar tabs */
    lv_obj_t       *tab_btns[3];

    /* Content pages */
    lv_obj_t       *pages[3];

    /* Keep-awake / backlight dim management */
    bool            keep_awake;
    bool            dimmed_by_idle;
    int             saved_bl;

    /* Tab 1: Desk Clock widgets & state */
    lv_obj_t       *clock_time_lbl;
    lv_obj_t       *clock_date_lbl;
    lv_obj_t       *bat_dot;
    lv_obj_t       *bat_lbl;
    lv_obj_t       *wifi_dot;
    lv_obj_t       *wifi_lbl;
    lv_obj_t       *btn_awake;
    lv_obj_t       *lbl_awake;
    lv_obj_t       *btn_sync;
    lv_obj_t       *lbl_sync;

    time_t          last_wall_sec;
    uint64_t        last_sys_poll_ms;

    /* Background timesync & chime worker coordination */
    pthread_mutex_t mu;
    bool            sync_busy;
    bool            sync_done;
    bool            sync_ok;
    bool            chime_busy;

    /* Tab 2: Pomodoro widgets & state */
    lv_obj_t       *pomo_arc;
    lv_obj_t       *pomo_time_lbl;
    lv_obj_t       *pomo_phase_lbl;
    lv_obj_t       *pomo_mode_lbl;
    lv_obj_t       *pomo_count_lbl;
    lv_obj_t       *pomo_preset_btns[A7_POMO_PRESET_CNT];
    lv_obj_t       *pomo_start_btn;
    lv_obj_t       *pomo_start_lbl;
    lv_obj_t       *pomo_switch_btn;
    lv_obj_t       *pomo_switch_lbl;

    uint32_t        pomo_preset_idx;
    bool            pomo_is_break;
    bool            pomo_running;
    uint64_t        pomo_total_ms;
    uint64_t        pomo_rem_ms;
    uint64_t        pomo_last_tick_ms;
    uint32_t        pomo_completed;
    int32_t         pomo_last_arc_val;
    uint32_t        pomo_last_disp_sec;

    /* Tab 3: Stopwatch widgets & state */
    lv_obj_t       *sw_time_lbl;
    lv_obj_t       *sw_start_btn;
    lv_obj_t       *sw_start_lbl;
    lv_obj_t       *sw_lap_btn;
    lv_obj_t       *sw_lap_cnt_lbl;
    lv_obj_t       *sw_lap_list;
    lv_obj_t       *sw_lap_empty_lbl;

    bool            sw_running;
    uint64_t        sw_elapsed_ms;
    uint64_t        sw_last_tick_ms;
    uint64_t        sw_last_disp_cs;
    uint64_t        sw_last_lap_total_ms;
    uint32_t        sw_lap_count;
} clock_ctx_t;

static clock_ctx_t g_clk;

/* ---------------- Sysfs & Backlight Helpers (no <ctype.h>) ---------------- */

static void trim_right_ascii(char *s) {
    if (!s) return;
    size_t len = strlen(s);
    while (len > 0u) {
        char ch = s[len - 1u];
        if (ch == '\n' || ch == '\r' || ch == ' ' || ch == '\t') {
            s[len - 1u] = '\0';
            len--;
        } else {
            break;
        }
    }
}

static bool read_text_file(const char *path, char *buf, size_t buf_sz) {
    if (!path || !buf || buf_sz < 2u) return false;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    ssize_t n = read(fd, buf, buf_sz - 1u);
    close(fd);
    if (n <= 0) {
        buf[0] = '\0';
        return false;
    }
    buf[n] = '\0';
    trim_right_ascii(buf);
    return true;
}

static int read_int_file(const char *path, int fallback) {
    char buf[32];
    if (!read_text_file(path, buf, sizeof(buf))) return fallback;
    char *ep = NULL;
    long v = strtol(buf, &ep, 10);
    return (ep && ep != buf) ? (int)v : fallback;
}

static void write_bl_raw(int v) {
    if (v < 0) v = 0;
    if (v > 255) v = 255;
    int fd = open(A7_BL_PATH, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return;
    char buf[16];
    int n = snprintf(buf, sizeof(buf), "%d\n", v);
    if (n > 0) {
        ssize_t wr = write(fd, buf, (size_t)n);
        (void)wr;
    }
    close(fd);
}

static void wake_if_dimmed(clock_ctx_t *c) {
    if (!c->dimmed_by_idle) return;
    int target = (c->saved_bl >= 10) ? c->saved_bl : 128;
    write_bl_raw(target);
    c->dimmed_by_idle = false;
}

/* ---------------- Background Worker Threads ---------------- */

static void *chime_worker(void *arg) {
    clock_ctx_t *c = (clock_ctx_t *)arg;
    (void)a7_audio_play_beep(880, 140);
    usleep(60000);
    (void)a7_audio_play_beep(1175, 180);

    pthread_mutex_lock(&c->mu);
    c->chime_busy = false;
    pthread_mutex_unlock(&c->mu);
    return NULL;
}

static void trigger_pomo_chime(clock_ctx_t *c) {
    pthread_mutex_lock(&c->mu);
    if (c->chime_busy) {
        pthread_mutex_unlock(&c->mu);
        return;
    }
    c->chime_busy = true;
    pthread_mutex_unlock(&c->mu);

    pthread_t th;
    if (pthread_create(&th, NULL, chime_worker, c) == 0) {
        pthread_detach(th);
    } else {
        pthread_mutex_lock(&c->mu);
        c->chime_busy = false;
        pthread_mutex_unlock(&c->mu);
    }
}

static void *timesync_worker(void *arg) {
    clock_ctx_t *c = (clock_ctx_t *)arg;
    bool ok = false;

    if (access(A7_TIMESYNC_SCRIPT, R_OK) == 0) {
        bool is_exec = (access(A7_TIMESYNC_SCRIPT, X_OK) == 0);
        pid_t pid = fork();
        if (pid == 0) {
            int dn = open("/dev/null", O_RDWR);
            if (dn >= 0) {
                (void)dup2(dn, STDIN_FILENO);
                (void)dup2(dn, STDOUT_FILENO);
                (void)dup2(dn, STDERR_FILENO);
                if (dn > STDERR_FILENO) close(dn);
            }
            if (is_exec) {
                char *argv[] = {
                    (char *)A7_TIMESYNC_SCRIPT,
                    (char *)"--once",
                    NULL
                };
                execv(A7_TIMESYNC_SCRIPT, argv);
            } else {
                char *argv[] = {
                    (char *)"/bin/sh",
                    (char *)A7_TIMESYNC_SCRIPT,
                    (char *)"--once",
                    NULL
                };
                execv("/bin/sh", argv);
            }
            _exit(127);
        } else if (pid > 0) {
            int st = 0;
            while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
            ok = (WIFEXITED(st) && WEXITSTATUS(st) == 0);
        }
    }

    pthread_mutex_lock(&c->mu);
    c->sync_ok = ok;
    c->sync_busy = false;
    c->sync_done = true;
    pthread_mutex_unlock(&c->mu);
    return NULL;
}

/* ---------------- Status Badge & System Info Sync ---------------- */

static void update_status_badge(clock_ctx_t *c) {
    if (!c->app) return;
    if (c->pomo_running) {
        if (c->pomo_is_break) {
            a7_app_set_status(c->app, "休息中", UI_COL_GREEN);
        } else {
            a7_app_set_status(c->app, "专注中", UI_COL_ORANGE);
        }
    } else if (c->sw_running) {
        a7_app_set_status(c->app, "计时中", UI_COL_BLUE);
    } else if (c->keep_awake) {
        a7_app_set_status(c->app, "常亮", UI_COL_GREEN);
    } else {
        a7_app_set_status(c->app, "就绪", UI_COL_MUTED);
    }
}

static void refresh_clock_wall(clock_ctx_t *c, bool force) {
    time_t now_s = time(NULL);
    if (!force && now_s == c->last_wall_sec) return;
    c->last_wall_sec = now_s;

    struct tm tm_val;
    memset(&tm_val, 0, sizeof(tm_val));
    if (!localtime_r(&now_s, &tm_val)) return;

    if (c->clock_time_lbl) {
        char tbuf[16];
        snprintf(tbuf, sizeof(tbuf), "%02d:%02d:%02d",
                 tm_val.tm_hour, tm_val.tm_min, tm_val.tm_sec);
        lv_label_set_text(c->clock_time_lbl, tbuf);
    }

    if (c->clock_date_lbl) {
        int wday = (tm_val.tm_wday >= 0 && tm_val.tm_wday < 7) ? tm_val.tm_wday : 0;
        char dbuf[48];
        snprintf(dbuf, sizeof(dbuf), "%04d年%02d月%02d日 %s",
                 tm_val.tm_year + 1900,
                 tm_val.tm_mon + 1,
                 tm_val.tm_mday,
                 k_weekdays_cn[wday]);
        lv_label_set_text(c->clock_date_lbl, dbuf);
    }
}

static void refresh_sys_info(clock_ctx_t *c) {
    /* Battery capacity & charging status */
    int cap = read_int_file(A7_BAT_CAP_PATH, -1);
    char stat_buf[32];
    bool has_stat = read_text_file(A7_BAT_STAT_PATH, stat_buf, sizeof(stat_buf));
    if (!has_stat) stat_buf[0] = '\0';

    bool charging = (strcmp(stat_buf, "Charging") == 0);
    bool full     = (strcmp(stat_buf, "Full") == 0);

    uint32_t bat_col = UI_COL_GREEN;
    char bat_txt[48];
    if (cap >= 0 && cap <= 100) {
        if (charging) {
            bat_col = UI_COL_GREEN;
            snprintf(bat_txt, sizeof(bat_txt), "电量 %d%% · 充电中", cap);
        } else if (full) {
            bat_col = UI_COL_GREEN;
            snprintf(bat_txt, sizeof(bat_txt), "电量 %d%% · 已充满", cap);
        } else if (cap <= 20) {
            bat_col = UI_COL_RED;
            snprintf(bat_txt, sizeof(bat_txt), "电量 %d%% · 低电量", cap);
        } else {
            bat_col = (cap <= 40) ? UI_COL_ORANGE : UI_COL_GREEN;
            snprintf(bat_txt, sizeof(bat_txt), "电量 %d%% · 放电中", cap);
        }
    } else {
        bat_col = UI_COL_MUTED;
        snprintf(bat_txt, sizeof(bat_txt), "电量 --");
    }

    if (c->bat_dot) lv_obj_set_style_bg_color(c->bat_dot, UI_COLOR(bat_col), 0);
    if (c->bat_lbl) {
        lv_label_set_text(c->bat_lbl, bat_txt);
        lv_obj_set_style_text_color(c->bat_lbl,
                                    UI_COLOR((cap >= 0 && cap <= 20 && !charging)
                                                 ? UI_COL_RED
                                                 : UI_COL_TEXT),
                                    0);
    }

    /* Wi-Fi link status */
    char wlan_buf[24];
    bool wifi_up = false;
    if (read_text_file(A7_WLAN_STATE_PATH, wlan_buf, sizeof(wlan_buf))) {
        wifi_up = (strcmp(wlan_buf, "up") == 0);
    }
    if (!wifi_up && read_int_file(A7_WLAN_CARR_PATH, 0) == 1) {
        wifi_up = true;
    }

    if (c->wifi_dot) {
        lv_obj_set_style_bg_color(c->wifi_dot,
                                  UI_COLOR(wifi_up ? UI_COL_BLUE : UI_COL_DIM), 0);
    }
    if (c->wifi_lbl) {
        lv_label_set_text(c->wifi_lbl, wifi_up ? "Wi-Fi · 已连接" : "Wi-Fi · 未连接");
        lv_obj_set_style_text_color(c->wifi_lbl,
                                    UI_COLOR(wifi_up ? UI_COL_TEXT : UI_COL_MUTED), 0);
    }
}

static void sync_awake_btn(clock_ctx_t *c) {
    if (!c->btn_awake || !c->lbl_awake) return;
    lv_obj_set_style_bg_color(c->btn_awake,
                              UI_COLOR(c->keep_awake ? UI_COL_GREEN : UI_COL_SURFACE_HI), 0);
    lv_label_set_text(c->lbl_awake, c->keep_awake ? "专注常亮" : "自动息屏");
}

static void sync_timesync_btn(clock_ctx_t *c, bool busy) {
    if (!c->btn_sync || !c->lbl_sync) return;
    lv_obj_set_style_bg_color(c->btn_sync,
                              UI_COLOR(busy ? UI_COL_INDIGO : UI_COL_BLUE), 0);
    lv_label_set_text(c->lbl_sync, busy ? "校时中..." : "立即校时");
}

/* ---------------- Tab 2: Pomodoro Logic & UI Sync ---------------- */

static uint64_t pomo_phase_duration_ms(const clock_ctx_t *c) {
    const pomo_preset_t *p = &k_pomo_presets[c->pomo_preset_idx];
    uint32_t mins = c->pomo_is_break ? p->break_min : p->focus_min;
    return (uint64_t)mins * 60000ULL;
}

static void sync_pomo_ui(clock_ctx_t *c, bool force_text) {
    uint32_t disp_sec = (uint32_t)((c->pomo_rem_ms + 999ULL) / 1000ULL);
    if (c->pomo_rem_ms == 0u) disp_sec = 0u;

    int32_t arc_val = 0;
    if (c->pomo_total_ms > 0u) {
        arc_val = (int32_t)((c->pomo_rem_ms * 1000ULL) / c->pomo_total_ms);
        if (arc_val < 0) arc_val = 0;
        if (arc_val > 1000) arc_val = 1000;
    }

    if (c->pomo_arc && (force_text || arc_val != c->pomo_last_arc_val)) {
        c->pomo_last_arc_val = arc_val;
        lv_arc_set_value(c->pomo_arc, arc_val);
    }

    if (c->pomo_time_lbl && (force_text || disp_sec != c->pomo_last_disp_sec)) {
        c->pomo_last_disp_sec = disp_sec;
        char tbuf[16];
        snprintf(tbuf, sizeof(tbuf), "%02u:%02u",
                 (unsigned)(disp_sec / 60u), (unsigned)(disp_sec % 60u));
        lv_label_set_text(c->pomo_time_lbl, tbuf);
    }

    if (force_text) {
        uint32_t accent = c->pomo_is_break ? UI_COL_GREEN : UI_COL_ORANGE;
        if (c->pomo_arc) {
            lv_obj_set_style_arc_color(c->pomo_arc, UI_COLOR(accent), LV_PART_INDICATOR);
        }

        if (c->pomo_phase_lbl) {
            const char *ptxt = "已暂停";
            uint32_t pcol = UI_COL_MUTED;
            if (c->pomo_running) {
                ptxt = c->pomo_is_break ? "休息中" : "专注中";
                pcol = accent;
            } else if (c->pomo_rem_ms == c->pomo_total_ms) {
                ptxt = c->pomo_is_break ? "待休息" : "待专注";
                pcol = accent;
            }
            lv_label_set_text(c->pomo_phase_lbl, ptxt);
            lv_obj_set_style_text_color(c->pomo_phase_lbl, UI_COLOR(pcol), 0);
        }

        if (c->pomo_mode_lbl) {
            const pomo_preset_t *p = &k_pomo_presets[c->pomo_preset_idx];
            char mbuf[48];
            snprintf(mbuf, sizeof(mbuf), "%s · 专注%u分 / 休息%u分",
                     c->pomo_is_break ? "休息阶段" : "专注阶段",
                     (unsigned)p->focus_min, (unsigned)p->break_min);
            lv_label_set_text(c->pomo_mode_lbl, mbuf);
        }

        if (c->pomo_count_lbl) {
            char cbuf[32];
            snprintf(cbuf, sizeof(cbuf), "今日专注: %u 轮", (unsigned)c->pomo_completed);
            lv_label_set_text(c->pomo_count_lbl, cbuf);
        }

        for (uint32_t i = 0u; i < A7_POMO_PRESET_CNT; i++) {
            if (!c->pomo_preset_btns[i]) continue;
            uint32_t bg = (i == c->pomo_preset_idx) ? UI_COL_BLUE : UI_COL_SURFACE_HI;
            lv_obj_set_style_bg_color(c->pomo_preset_btns[i], UI_COLOR(bg), 0);
        }

        if (c->pomo_start_btn && c->pomo_start_lbl) {
            if (c->pomo_running) {
                lv_obj_set_style_bg_color(c->pomo_start_btn, UI_COLOR(UI_COL_ORANGE), 0);
                lv_label_set_text(c->pomo_start_lbl, "暂停");
            } else {
                lv_obj_set_style_bg_color(c->pomo_start_btn, UI_COLOR(UI_COL_GREEN), 0);
                lv_label_set_text(c->pomo_start_lbl,
                                  (c->pomo_rem_ms < c->pomo_total_ms) ? "继续" : "开始");
            }
        }

        if (c->pomo_switch_lbl) {
            lv_label_set_text(c->pomo_switch_lbl, c->pomo_is_break ? "切专注" : "切休息");
        }

        update_status_badge(c);
    }
}

static void pomo_load_phase(clock_ctx_t *c, bool is_break, bool keep_running) {
    c->pomo_is_break = is_break;
    c->pomo_total_ms = pomo_phase_duration_ms(c);
    c->pomo_rem_ms = c->pomo_total_ms;
    c->pomo_running = keep_running;
    c->pomo_last_tick_ms = a7_app_now_ms();
    c->pomo_last_arc_val = -1;
    c->pomo_last_disp_sec = UINT32_MAX;
    sync_pomo_ui(c, true);
}

/* ---------------- Tab 3: Stopwatch Logic & UI Sync ---------------- */

static void format_sw_ms(uint64_t ms, char *out, size_t out_sz) {
    uint64_t total_cs = ms / 10ULL;
    unsigned cs = (unsigned)(total_cs % 100ULL);
    uint64_t total_s = total_cs / 100ULL;
    unsigned sec = (unsigned)(total_s % 60ULL);
    unsigned min = (unsigned)(total_s / 60ULL);
    snprintf(out, out_sz, "%02u:%02u.%02u", min, sec, cs);
}

static void sync_sw_time(clock_ctx_t *c, bool force) {
    uint64_t cs = c->sw_elapsed_ms / 10ULL;
    if (!force && cs == c->sw_last_disp_cs) return;
    c->sw_last_disp_cs = cs;
    if (c->sw_time_lbl) {
        char buf[24];
        format_sw_ms(c->sw_elapsed_ms, buf, sizeof(buf));
        lv_label_set_text(c->sw_time_lbl, buf);
    }
}

static void sync_sw_controls(clock_ctx_t *c) {
    if (c->sw_start_btn && c->sw_start_lbl) {
        if (c->sw_running) {
            lv_obj_set_style_bg_color(c->sw_start_btn, UI_COLOR(UI_COL_ORANGE), 0);
            lv_label_set_text(c->sw_start_lbl, "暂停");
        } else {
            lv_obj_set_style_bg_color(c->sw_start_btn, UI_COLOR(UI_COL_GREEN), 0);
            lv_label_set_text(c->sw_start_lbl, (c->sw_elapsed_ms > 0u) ? "继续" : "开始");
        }
    }
    if (c->sw_lap_cnt_lbl) {
        char buf[24];
        snprintf(buf, sizeof(buf), "%u / %u", (unsigned)c->sw_lap_count, (unsigned)A7_SW_MAX_LAPS);
        lv_label_set_text(c->sw_lap_cnt_lbl, buf);
    }
    update_status_badge(c);
}

static void clear_sw_laps(clock_ctx_t *c) {
    if (c->sw_lap_list) {
        lv_obj_clean(c->sw_lap_list);
        c->sw_lap_empty_lbl = lv_label_create(c->sw_lap_list);
        lv_label_set_text(c->sw_lap_empty_lbl, "点击「计次」记录分段成绩");
        lv_obj_set_style_text_font(c->sw_lap_empty_lbl, UI_FONT_14, 0);
        lv_obj_set_style_text_color(c->sw_lap_empty_lbl, UI_COLOR(UI_COL_DIM), 0);
        lv_obj_set_style_pad_top(c->sw_lap_empty_lbl, 28, 0);
    }
    c->sw_lap_count = 0u;
    c->sw_last_lap_total_ms = 0u;
}

static void add_sw_lap_row(clock_ctx_t *c, uint32_t lap_idx, uint64_t total_ms, uint64_t delta_ms) {
    if (!c->sw_lap_list) return;
    if (c->sw_lap_empty_lbl) {
        lv_obj_add_flag(c->sw_lap_empty_lbl, LV_OBJ_FLAG_HIDDEN);
    }

    lv_obj_t *row = lv_obj_create(c->sw_lap_list);
    ui_style_clear_container(row);
    lv_obj_set_size(row, 284, 24);
    lv_obj_set_style_bg_color(row, UI_COLOR(UI_COL_SURFACE_ROW), 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(row, 8, 0);
    lv_obj_set_style_pad_hor(row, 10, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    char total_str[20];
    char delta_str[20];
    format_sw_ms(total_ms, total_str, sizeof(total_str));
    format_sw_ms(delta_ms, delta_str, sizeof(delta_str));

    char idx_str[12];
    snprintf(idx_str, sizeof(idx_str), "#%02u", (unsigned)lap_idx);
    lv_obj_t *lbl_idx = lv_label_create(row);
    lv_label_set_text(lbl_idx, idx_str);
    lv_obj_set_style_text_font(lbl_idx, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(lbl_idx, UI_COLOR(UI_COL_BLUE), 0);

    lv_obj_t *lbl_tot = lv_label_create(row);
    lv_label_set_text(lbl_tot, total_str);
    lv_obj_set_style_text_font(lbl_tot, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(lbl_tot, UI_COLOR(UI_COL_TEXT), 0);

    char d_fmt[28];
    snprintf(d_fmt, sizeof(d_fmt), "(+%s)", delta_str);
    lv_obj_t *lbl_del = lv_label_create(row);
    lv_label_set_text(lbl_del, d_fmt);
    lv_obj_set_style_text_font(lbl_del, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(lbl_del, UI_COLOR(UI_COL_GREEN), 0);

    /* Keep newest lap visible at the top of the scrollable card */
    lv_obj_move_to_index(row, 0);
    lv_obj_scroll_to_y(c->sw_lap_list, 0, LV_ANIM_OFF);
}

/* ---------------- Tab Switching ---------------- */

static void switch_tab(clock_ctx_t *c, clock_tab_t tab) {
    c->active_tab = tab;
    for (int i = 0; i < 3; i++) {
        bool active = ((int)tab == i);
        if (c->pages[i]) {
            if (active) lv_obj_remove_flag(c->pages[i], LV_OBJ_FLAG_HIDDEN);
            else        lv_obj_add_flag(c->pages[i], LV_OBJ_FLAG_HIDDEN);
        }
        if (c->tab_btns[i]) {
            lv_obj_set_style_bg_color(c->tab_btns[i],
                                      UI_COLOR(active ? UI_COL_GREEN : UI_COL_SURFACE), 0);
        }
    }
    if (tab == TAB_CLOCK) {
        refresh_clock_wall(c, true);
        refresh_sys_info(c);
    } else if (tab == TAB_POMO) {
        sync_pomo_ui(c, true);
    } else {
        sync_sw_time(c, true);
        sync_sw_controls(c);
    }
}

/* ---------------- Event Handlers ---------------- */

static void on_tab_clicked(lv_event_t *e) {
    clock_ctx_t *c = &g_clk;
    intptr_t idx = (intptr_t)lv_event_get_user_data(e);
    if (idx >= 0 && idx < 3) {
        switch_tab(c, (clock_tab_t)idx);
    }
}

static void on_awake_clicked(lv_event_t *e) {
    clock_ctx_t *c = (clock_ctx_t *)lv_event_get_user_data(e);
    c->keep_awake = !c->keep_awake;
    if (c->keep_awake) {
        wake_if_dimmed(c);
    }
    sync_awake_btn(c);
    update_status_badge(c);
    a7_app_toast(c->app,
                 c->keep_awake ? "专注常亮已开启" : "已关闭常亮（2分钟无操作息屏）",
                 1500);
}

static void on_sync_clicked(lv_event_t *e) {
    clock_ctx_t *c = (clock_ctx_t *)lv_event_get_user_data(e);
    pthread_mutex_lock(&c->mu);
    if (c->sync_busy) {
        pthread_mutex_unlock(&c->mu);
        return;
    }
    c->sync_busy = true;
    c->sync_done = false;
    pthread_mutex_unlock(&c->mu);

    sync_timesync_btn(c, true);
    a7_app_toast(c->app, "正在后台校时...", 1200);

    pthread_t th;
    if (pthread_create(&th, NULL, timesync_worker, c) == 0) {
        pthread_detach(th);
    } else {
        pthread_mutex_lock(&c->mu);
        c->sync_busy = false;
        pthread_mutex_unlock(&c->mu);
        sync_timesync_btn(c, false);
        a7_app_toast(c->app, "启动校时线程失败", 1500);
    }
}

static void on_pomo_preset_clicked(lv_event_t *e) {
    clock_ctx_t *c = &g_clk;
    uint32_t idx = (uint32_t)(uintptr_t)lv_event_get_user_data(e);
    if (idx >= A7_POMO_PRESET_CNT) return;
    c->pomo_preset_idx = idx;
    pomo_load_phase(c, false, false);
}

static void on_pomo_start_clicked(lv_event_t *e) {
    clock_ctx_t *c = (clock_ctx_t *)lv_event_get_user_data(e);
    if (c->pomo_running) {
        c->pomo_running = false;
    } else {
        if (c->pomo_rem_ms == 0u) {
            c->pomo_total_ms = pomo_phase_duration_ms(c);
            c->pomo_rem_ms = c->pomo_total_ms;
        }
        c->pomo_running = true;
        c->pomo_last_tick_ms = a7_app_now_ms();
    }
    sync_pomo_ui(c, true);
}

static void on_pomo_reset_clicked(lv_event_t *e) {
    clock_ctx_t *c = (clock_ctx_t *)lv_event_get_user_data(e);
    pomo_load_phase(c, c->pomo_is_break, false);
}

static void on_pomo_switch_clicked(lv_event_t *e) {
    clock_ctx_t *c = (clock_ctx_t *)lv_event_get_user_data(e);
    pomo_load_phase(c, !c->pomo_is_break, false);
    a7_app_toast(c->app, c->pomo_is_break ? "已切换至休息阶段" : "已切换至专注阶段", 1200);
}

static void on_sw_start_clicked(lv_event_t *e) {
    clock_ctx_t *c = (clock_ctx_t *)lv_event_get_user_data(e);
    if (c->sw_running) {
        uint64_t now = a7_app_now_ms();
        if (now >= c->sw_last_tick_ms) {
            c->sw_elapsed_ms += (now - c->sw_last_tick_ms);
        }
        c->sw_running = false;
    } else {
        c->sw_running = true;
        c->sw_last_tick_ms = a7_app_now_ms();
    }
    sync_sw_time(c, true);
    sync_sw_controls(c);
}

static void on_sw_lap_clicked(lv_event_t *e) {
    clock_ctx_t *c = (clock_ctx_t *)lv_event_get_user_data(e);
    if (!c->sw_running && c->sw_elapsed_ms == 0u) {
        a7_app_toast(c->app, "请先开始计时", 1200);
        return;
    }
    if (c->sw_lap_count >= A7_SW_MAX_LAPS) {
        a7_app_toast(c->app, "最多记录 20 次分段", 1400);
        return;
    }
    if (c->sw_running) {
        uint64_t now = a7_app_now_ms();
        if (now >= c->sw_last_tick_ms) {
            c->sw_elapsed_ms += (now - c->sw_last_tick_ms);
            c->sw_last_tick_ms = now;
        }
        sync_sw_time(c, true);
    }

    uint64_t total_ms = c->sw_elapsed_ms;
    uint64_t delta_ms = (total_ms >= c->sw_last_lap_total_ms)
                            ? (total_ms - c->sw_last_lap_total_ms)
                            : 0u;
    c->sw_last_lap_total_ms = total_ms;
    c->sw_lap_count++;

    add_sw_lap_row(c, c->sw_lap_count, total_ms, delta_ms);
    sync_sw_controls(c);
}

static void on_sw_reset_clicked(lv_event_t *e) {
    clock_ctx_t *c = (clock_ctx_t *)lv_event_get_user_data(e);
    c->sw_running = false;
    c->sw_elapsed_ms = 0u;
    c->sw_last_disp_cs = UINT64_MAX;
    clear_sw_laps(c);
    sync_sw_time(c, true);
    sync_sw_controls(c);
}

/* ---------------- App Runtime Callbacks ---------------- */

static void on_app_key(a7_app_t *app, a7_key_event_t ev, void *ud) {
    clock_ctx_t *c = (clock_ctx_t *)ud;
    wake_if_dimmed(c);
    if (ev == A7_KEY_HOME_SHORT) {
        a7_app_quit(app);
    }
}

static void on_app_tick(a7_app_t *app, uint64_t now_ms, void *ud) {
    (void)app;
    clock_ctx_t *c = (clock_ctx_t *)ud;

    /* 1. Manage optional idle backlight dim when keep_awake is OFF */
    if (!c->keep_awake) {
        uint32_t idle_ms = lv_display_get_inactive_time(NULL);
        if (!c->dimmed_by_idle && idle_ms >= A7_IDLE_DIM_MS) {
            int cur_bl = read_int_file(A7_BL_PATH, 128);
            if (cur_bl >= 10) c->saved_bl = cur_bl;
            write_bl_raw(0);
            c->dimmed_by_idle = true;
        } else if (c->dimmed_by_idle && idle_ms < 1000u) {
            wake_if_dimmed(c);
        }
    } else if (c->dimmed_by_idle) {
        wake_if_dimmed(c);
    }

    /* 2. Poll background timesync completion */
    bool sync_finished = false;
    bool sync_success = false;
    pthread_mutex_lock(&c->mu);
    if (c->sync_done) {
        sync_finished = true;
        sync_success = c->sync_ok;
        c->sync_done = false;
    }
    pthread_mutex_unlock(&c->mu);

    if (sync_finished) {
        sync_timesync_btn(c, false);
        refresh_clock_wall(c, true);
        a7_app_toast(c->app,
                     sync_success ? "校时完成" : "校时失败，请检查网络连接",
                     1800);
    }

    /* 3. Update desk clock & system status */
    refresh_clock_wall(c, false);
    if (now_ms >= c->last_sys_poll_ms + A7_SYS_POLL_MS) {
        c->last_sys_poll_ms = now_ms;
        if (c->active_tab == TAB_CLOCK) {
            refresh_sys_info(c);
        }
    }

    /* 4. Update Pomodoro countdown (runs across all tabs) */
    if (c->pomo_running) {
        uint64_t dt = (now_ms >= c->pomo_last_tick_ms) ? (now_ms - c->pomo_last_tick_ms) : 0u;
        c->pomo_last_tick_ms = now_ms;
        if (dt >= c->pomo_rem_ms) {
            c->pomo_rem_ms = 0u;
            sync_pomo_ui(c, false);

            /* Play pleasant 2-tone chime asynchronously, alert & auto-switch phase */
            trigger_pomo_chime(c);
            wake_if_dimmed(c);
            if (!c->pomo_is_break) {
                c->pomo_completed++;
                char nbody[96];
                snprintf(nbody, sizeof(nbody), "已完成第 %u 轮专注，自动进入休息",
                         (unsigned)c->pomo_completed);
                (void)a7_notify_push(A7_NOTIFY_INFO, "clock", "专注计时完成", nbody);
                a7_app_toast(c->app, "本轮专注完成！自动进入休息", 2400);
                pomo_load_phase(c, true, true);
            } else {
                (void)a7_notify_push(A7_NOTIFY_INFO, "clock", "专注计时完成",
                                     "休息结束，开始新一轮专注");
                a7_app_toast(c->app, "休息结束！开始新一轮专注", 2400);
                pomo_load_phase(c, false, true);
            }
        } else {
            c->pomo_rem_ms -= dt;
            if (c->active_tab == TAB_POMO) {
                sync_pomo_ui(c, false);
            }
        }
    }

    /* 5. Update monotonic stopwatch (runs across all tabs) */
    if (c->sw_running) {
        uint64_t dt = (now_ms >= c->sw_last_tick_ms) ? (now_ms - c->sw_last_tick_ms) : 0u;
        c->sw_last_tick_ms = now_ms;
        c->sw_elapsed_ms += dt;
        if (c->active_tab == TAB_SW) {
            sync_sw_time(c, false);
        }
    }
}

/* ---------------- UI Builders ---------------- */

static lv_obj_t *make_pill_btn(lv_obj_t *parent, const char *txt, uint32_t bg,
                               int32_t h, int32_t radius, lv_event_cb_t cb,
                               void *ud, lv_obj_t **out_lbl) {
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_height(btn, h);
    ui_style_button(btn, bg, UI_COL_TEXT, radius);
    lv_obj_set_style_pad_hor(btn, 6, 0);
    ui_anim_bind_press_feedback(btn);
    if (cb) lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, ud);

    lv_obj_t *lbl = lv_label_create(btn);
    lv_label_set_text(lbl, txt);
    lv_obj_set_style_text_font(lbl, UI_FONT_14, 0);
    lv_obj_center(lbl);
    if (out_lbl) *out_lbl = lbl;
    return btn;
}

static void build_topbar_tabs(clock_ctx_t *c) {
    lv_obj_t *tc = a7_app_topbar_center(c->app);
    lv_obj_set_width(tc, 220);

    static const char *const k_tab_names[3] = { "时钟", "番茄钟", "秒表" };
    static const int32_t     k_tab_w[3]     = { 64, 76, 64 };

    for (int i = 0; i < 3; i++) {
        lv_obj_t *btn = lv_button_create(tc);
        lv_obj_set_size(btn, k_tab_w[i], 22);
        ui_style_button(btn, (i == 0) ? UI_COL_GREEN : UI_COL_SURFACE, UI_COL_TEXT, 11);
        ui_anim_bind_press_feedback(btn);
        lv_obj_add_event_cb(btn, on_tab_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)i);

        lv_obj_t *lbl = lv_label_create(btn);
        lv_label_set_text(lbl, k_tab_names[i]);
        lv_obj_set_style_text_font(lbl, UI_FONT_14, 0);
        lv_obj_center(lbl);
        c->tab_btns[i] = btn;
    }
}

static void build_tab_clock(clock_ctx_t *c, lv_obj_t *body) {
    lv_obj_t *page = lv_obj_create(body);
    ui_style_clear_container(page);
    lv_obj_set_pos(page, 0, 0);
    lv_obj_set_size(page, UI_W, UI_CONTENT_H);
    lv_obj_set_style_pad_hor(page, 10, 0);
    lv_obj_set_style_pad_ver(page, 6, 0);
    lv_obj_set_style_pad_column(page, 10, 0);
    lv_obj_set_flex_flow(page, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(page, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    c->pages[TAB_CLOCK] = page;

    /* Left big time card: 380x132 */
    lv_obj_t *left_card = lv_obj_create(page);
    ui_style_card(left_card, 18);
    lv_obj_remove_flag(left_card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(left_card, 380, 132);
    lv_obj_set_style_pad_hor(left_card, 12, 0);
    lv_obj_set_style_pad_ver(left_card, 10, 0);
    lv_obj_set_flex_flow(left_card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(left_card, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(left_card, 6, 0);

    lv_obj_t *time_wrap = lv_obj_create(left_card);
    ui_style_clear_container(time_wrap);
    lv_obj_set_size(time_wrap, 356, 72);

    c->clock_time_lbl = lv_label_create(time_wrap);
    lv_label_set_text(c->clock_time_lbl, "00:00:00");
    lv_obj_set_style_text_font(c->clock_time_lbl, &lv_font_montserrat_22, 0);
    lv_obj_set_style_text_color(c->clock_time_lbl, UI_COLOR(UI_COL_TEXT), 0);
    lv_obj_set_style_text_letter_space(c->clock_time_lbl, 1, 0);
    lv_obj_set_style_transform_scale(c->clock_time_lbl, 640, 0); /* 2.5x crisp digits */
    lv_obj_set_style_transform_pivot_x(c->clock_time_lbl, LV_PCT(50), 0);
    lv_obj_set_style_transform_pivot_y(c->clock_time_lbl, LV_PCT(50), 0);
    lv_obj_center(c->clock_time_lbl);

    c->clock_date_lbl = lv_label_create(left_card);
    lv_label_set_text(c->clock_date_lbl, "2026年01月01日 星期四");
    lv_obj_set_style_text_font(c->clock_date_lbl, UI_FONT_18, 0);
    lv_obj_set_style_text_color(c->clock_date_lbl, UI_COLOR(0xC7C7CCu), 0);

    /* Right info card: 230x132 */
    lv_obj_t *right_card = lv_obj_create(page);
    ui_style_card(right_card, 18);
    lv_obj_remove_flag(right_card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(right_card, 230, 132);
    lv_obj_set_style_pad_hor(right_card, 12, 0);
    lv_obj_set_style_pad_ver(right_card, 10, 0);
    lv_obj_set_flex_flow(right_card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(right_card, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    /* Battery status row */
    lv_obj_t *bat_row = lv_obj_create(right_card);
    ui_style_clear_container(bat_row);
    lv_obj_set_size(bat_row, 206, 28);
    lv_obj_set_style_bg_color(bat_row, UI_COLOR(UI_COL_SURFACE_ROW), 0);
    lv_obj_set_style_bg_opa(bat_row, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(bat_row, 10, 0);
    lv_obj_set_style_pad_hor(bat_row, 10, 0);
    lv_obj_set_flex_flow(bat_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bat_row, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(bat_row, 8, 0);

    c->bat_dot = lv_obj_create(bat_row);
    ui_style_clear_container(c->bat_dot);
    lv_obj_set_size(c->bat_dot, 8, 8);
    lv_obj_set_style_radius(c->bat_dot, 4, 0);
    lv_obj_set_style_bg_color(c->bat_dot, UI_COLOR(UI_COL_GREEN), 0);
    lv_obj_set_style_bg_opa(c->bat_dot, LV_OPA_COVER, 0);

    c->bat_lbl = lv_label_create(bat_row);
    lv_label_set_text(c->bat_lbl, "电量 --");
    lv_obj_set_style_text_font(c->bat_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(c->bat_lbl, UI_COLOR(UI_COL_TEXT), 0);

    /* Wi-Fi status row */
    lv_obj_t *wifi_row = lv_obj_create(right_card);
    ui_style_clear_container(wifi_row);
    lv_obj_set_size(wifi_row, 206, 28);
    lv_obj_set_style_bg_color(wifi_row, UI_COLOR(UI_COL_SURFACE_ROW), 0);
    lv_obj_set_style_bg_opa(wifi_row, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(wifi_row, 10, 0);
    lv_obj_set_style_pad_hor(wifi_row, 10, 0);
    lv_obj_set_flex_flow(wifi_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(wifi_row, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(wifi_row, 8, 0);

    c->wifi_dot = lv_obj_create(wifi_row);
    ui_style_clear_container(c->wifi_dot);
    lv_obj_set_size(c->wifi_dot, 8, 8);
    lv_obj_set_style_radius(c->wifi_dot, 4, 0);
    lv_obj_set_style_bg_color(c->wifi_dot, UI_COLOR(UI_COL_DIM), 0);
    lv_obj_set_style_bg_opa(c->wifi_dot, LV_OPA_COVER, 0);

    c->wifi_lbl = lv_label_create(wifi_row);
    lv_label_set_text(c->wifi_lbl, "Wi-Fi · 检测中");
    lv_obj_set_style_text_font(c->wifi_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(c->wifi_lbl, UI_COLOR(UI_COL_MUTED), 0);

    /* Action button row: Keep-Awake + NTP Sync */
    lv_obj_t *btn_row = lv_obj_create(right_card);
    ui_style_clear_container(btn_row);
    lv_obj_set_size(btn_row, 206, 36);
    lv_obj_set_flex_flow(btn_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(btn_row, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(btn_row, 8, 0);

    c->btn_awake = make_pill_btn(btn_row, "专注常亮", UI_COL_GREEN, 34, 12,
                                 on_awake_clicked, c, &c->lbl_awake);
    lv_obj_set_flex_grow(c->btn_awake, 1);

    c->btn_sync = make_pill_btn(btn_row, "立即校时", UI_COL_BLUE, 34, 12,
                                on_sync_clicked, c, &c->lbl_sync);
    lv_obj_set_flex_grow(c->btn_sync, 1);

    sync_awake_btn(c);
}

static void build_tab_pomo(clock_ctx_t *c, lv_obj_t *body) {
    lv_obj_t *page = lv_obj_create(body);
    ui_style_clear_container(page);
    lv_obj_set_pos(page, 0, 0);
    lv_obj_set_size(page, UI_W, UI_CONTENT_H);
    lv_obj_set_style_pad_hor(page, 9, 0);
    lv_obj_set_style_pad_ver(page, 6, 0);
    lv_obj_set_style_pad_column(page, 10, 0);
    lv_obj_set_flex_flow(page, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(page, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    c->pages[TAB_POMO] = page;

    /* Left circular arc card: 132x132 hosting 116x116 arc */
    lv_obj_t *arc_card = lv_obj_create(page);
    ui_style_card(arc_card, 18);
    lv_obj_remove_flag(arc_card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(arc_card, 132, 132);
    lv_obj_set_style_pad_all(arc_card, 0, 0);

    c->pomo_arc = lv_arc_create(arc_card);
    lv_obj_set_size(c->pomo_arc, 116, 116);
    lv_obj_center(c->pomo_arc);
    lv_arc_set_rotation(c->pomo_arc, 270);
    lv_arc_set_bg_angles(c->pomo_arc, 0, 360);
    lv_arc_set_range(c->pomo_arc, 0, 1000);
    lv_arc_set_value(c->pomo_arc, 1000);
    lv_obj_remove_style(c->pomo_arc, NULL, LV_PART_KNOB);
    lv_obj_remove_flag(c->pomo_arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_width(c->pomo_arc, 9, LV_PART_MAIN);
    lv_obj_set_style_arc_color(c->pomo_arc, UI_COLOR(UI_COL_TRACK), LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(c->pomo_arc, true, LV_PART_MAIN);
    lv_obj_set_style_arc_width(c->pomo_arc, 9, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(c->pomo_arc, UI_COLOR(UI_COL_ORANGE), LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(c->pomo_arc, true, LV_PART_INDICATOR);

    c->pomo_time_lbl = lv_label_create(arc_card);
    lv_label_set_text(c->pomo_time_lbl, "25:00");
    lv_obj_set_style_text_font(c->pomo_time_lbl, &lv_font_montserrat_22, 0);
    lv_obj_set_style_text_color(c->pomo_time_lbl, UI_COLOR(UI_COL_TEXT), 0);
    lv_obj_align(c->pomo_time_lbl, LV_ALIGN_CENTER, 0, -9);

    c->pomo_phase_lbl = lv_label_create(arc_card);
    lv_label_set_text(c->pomo_phase_lbl, "待专注");
    lv_obj_set_style_text_font(c->pomo_phase_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(c->pomo_phase_lbl, UI_COLOR(UI_COL_ORANGE), 0);
    lv_obj_align(c->pomo_phase_lbl, LV_ALIGN_CENTER, 0, 16);

    /* Right control panel card: 480x132 */
    lv_obj_t *ctrl_card = lv_obj_create(page);
    ui_style_card(ctrl_card, 18);
    lv_obj_remove_flag(ctrl_card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(ctrl_card, 480, 132);
    lv_obj_set_style_pad_hor(ctrl_card, 12, 0);
    lv_obj_set_style_pad_ver(ctrl_card, 10, 0);
    lv_obj_set_flex_flow(ctrl_card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(ctrl_card, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    /* Top info row: active mode summary + completed counter */
    lv_obj_t *hdr_row = lv_obj_create(ctrl_card);
    ui_style_clear_container(hdr_row);
    lv_obj_set_size(hdr_row, 456, 24);
    lv_obj_set_flex_flow(hdr_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(hdr_row, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    c->pomo_mode_lbl = lv_label_create(hdr_row);
    lv_label_set_text(c->pomo_mode_lbl, "专注阶段 · 专注25分 / 休息5分");
    lv_obj_set_style_text_font(c->pomo_mode_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(c->pomo_mode_lbl, UI_COLOR(UI_COL_MUTED), 0);

    lv_obj_t *cnt_pill = lv_obj_create(hdr_row);
    ui_style_clear_container(cnt_pill);
    lv_obj_set_size(cnt_pill, LV_SIZE_CONTENT, 22);
    lv_obj_set_style_bg_color(cnt_pill, UI_COLOR(UI_COL_TINT_GREEN), 0);
    lv_obj_set_style_bg_opa(cnt_pill, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(cnt_pill, 11, 0);
    lv_obj_set_style_pad_hor(cnt_pill, 10, 0);
    lv_obj_set_flex_flow(cnt_pill, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(cnt_pill, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    c->pomo_count_lbl = lv_label_create(cnt_pill);
    lv_label_set_text(c->pomo_count_lbl, "今日专注: 0 轮");
    lv_obj_set_style_text_font(c->pomo_count_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(c->pomo_count_lbl, UI_COLOR(UI_COL_GREEN), 0);

    /* Preset pills row */
    lv_obj_t *preset_row = lv_obj_create(ctrl_card);
    ui_style_clear_container(preset_row);
    lv_obj_set_size(preset_row, 456, 32);
    lv_obj_set_flex_flow(preset_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(preset_row, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(preset_row, 8, 0);

    for (uint32_t i = 0u; i < A7_POMO_PRESET_CNT; i++) {
        lv_obj_t *pbtn = make_pill_btn(preset_row, k_pomo_presets[i].label,
                                       (i == 0u) ? UI_COL_BLUE : UI_COL_SURFACE_HI,
                                       32, 12, on_pomo_preset_clicked,
                                       (void *)(uintptr_t)i, NULL);
        lv_obj_set_flex_grow(pbtn, 1);
        c->pomo_preset_btns[i] = pbtn;
    }

    /* Action buttons row */
    lv_obj_t *act_row = lv_obj_create(ctrl_card);
    ui_style_clear_container(act_row);
    lv_obj_set_size(act_row, 456, 36);
    lv_obj_set_flex_flow(act_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(act_row, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(act_row, 10, 0);

    c->pomo_start_btn = make_pill_btn(act_row, "开始", UI_COL_GREEN, 36, 14,
                                      on_pomo_start_clicked, c, &c->pomo_start_lbl);
    lv_obj_set_flex_grow(c->pomo_start_btn, 2);

    lv_obj_t *reset_btn = make_pill_btn(act_row, "重置", UI_COL_BTN_SEC, 36, 14,
                                        on_pomo_reset_clicked, c, NULL);
    lv_obj_set_flex_grow(reset_btn, 1);

    c->pomo_switch_btn = make_pill_btn(act_row, "切休息", UI_COL_SURFACE_HI, 36, 14,
                                       on_pomo_switch_clicked, c, &c->pomo_switch_lbl);
    lv_obj_set_flex_grow(c->pomo_switch_btn, 1);
}

static void build_tab_sw(clock_ctx_t *c, lv_obj_t *body) {
    lv_obj_t *page = lv_obj_create(body);
    ui_style_clear_container(page);
    lv_obj_set_pos(page, 0, 0);
    lv_obj_set_size(page, UI_W, UI_CONTENT_H);
    lv_obj_set_style_pad_hor(page, 10, 0);
    lv_obj_set_style_pad_ver(page, 6, 0);
    lv_obj_set_style_pad_column(page, 10, 0);
    lv_obj_set_flex_flow(page, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(page, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    c->pages[TAB_SW] = page;

    /* Left stopwatch display & control card: 290x132 */
    lv_obj_t *left_card = lv_obj_create(page);
    ui_style_card(left_card, 18);
    lv_obj_remove_flag(left_card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(left_card, 290, 132);
    lv_obj_set_style_pad_hor(left_card, 12, 0);
    lv_obj_set_style_pad_ver(left_card, 10, 0);
    lv_obj_set_flex_flow(left_card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(left_card, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *sw_wrap = lv_obj_create(left_card);
    ui_style_clear_container(sw_wrap);
    lv_obj_set_size(sw_wrap, 266, 68);

    c->sw_time_lbl = lv_label_create(sw_wrap);
    lv_label_set_text(c->sw_time_lbl, "00:00.00");
    lv_obj_set_style_text_font(c->sw_time_lbl, &lv_font_montserrat_22, 0);
    lv_obj_set_style_text_color(c->sw_time_lbl, UI_COLOR(UI_COL_TEXT), 0);
    lv_obj_set_style_text_letter_space(c->sw_time_lbl, 1, 0);
    lv_obj_set_style_transform_scale(c->sw_time_lbl, 480, 0); /* ~1.88x crisp digits */
    lv_obj_set_style_transform_pivot_x(c->sw_time_lbl, LV_PCT(50), 0);
    lv_obj_set_style_transform_pivot_y(c->sw_time_lbl, LV_PCT(50), 0);
    lv_obj_center(c->sw_time_lbl);

    lv_obj_t *btn_row = lv_obj_create(left_card);
    ui_style_clear_container(btn_row);
    lv_obj_set_size(btn_row, 266, 36);
    lv_obj_set_flex_flow(btn_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(btn_row, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(btn_row, 8, 0);

    c->sw_start_btn = make_pill_btn(btn_row, "开始", UI_COL_GREEN, 36, 14,
                                    on_sw_start_clicked, c, &c->sw_start_lbl);
    lv_obj_set_flex_grow(c->sw_start_btn, 2);

    c->sw_lap_btn = make_pill_btn(btn_row, "计次", UI_COL_BLUE, 36, 14,
                                  on_sw_lap_clicked, c, NULL);
    lv_obj_set_flex_grow(c->sw_lap_btn, 1);

    lv_obj_t *rst_btn = make_pill_btn(btn_row, "复位", UI_COL_BTN_SEC, 36, 14,
                                      on_sw_reset_clicked, c, NULL);
    lv_obj_set_flex_grow(rst_btn, 1);

    /* Right scrollable lap card: 320x132 */
    lv_obj_t *lap_card = lv_obj_create(page);
    ui_style_card(lap_card, 18);
    lv_obj_remove_flag(lap_card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(lap_card, 320, 132);
    lv_obj_set_style_pad_hor(lap_card, 10, 0);
    lv_obj_set_style_pad_ver(lap_card, 8, 0);
    lv_obj_set_flex_flow(lap_card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(lap_card, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    lv_obj_t *lap_hdr = lv_obj_create(lap_card);
    ui_style_clear_container(lap_hdr);
    lv_obj_set_size(lap_hdr, 300, 18);
    lv_obj_set_flex_flow(lap_hdr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(lap_hdr, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *lh_t = lv_label_create(lap_hdr);
    lv_label_set_text(lh_t, "计次记录");
    lv_obj_set_style_text_font(lh_t, UI_FONT_14, 0);
    lv_obj_set_style_text_color(lh_t, UI_COLOR(UI_COL_MUTED), 0);

    c->sw_lap_cnt_lbl = lv_label_create(lap_hdr);
    lv_label_set_text(c->sw_lap_cnt_lbl, "0 / 20");
    lv_obj_set_style_text_font(c->sw_lap_cnt_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(c->sw_lap_cnt_lbl, UI_COLOR(UI_COL_DIM), 0);

    c->sw_lap_list = lv_obj_create(lap_card);
    ui_style_clear_container(c->sw_lap_list);
    lv_obj_set_size(c->sw_lap_list, 300, 94);
    lv_obj_set_style_bg_color(c->sw_lap_list, UI_COLOR(UI_COL_BG), 0);
    lv_obj_set_style_bg_opa(c->sw_lap_list, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(c->sw_lap_list, 10, 0);
    lv_obj_set_style_pad_hor(c->sw_lap_list, 8, 0);
    lv_obj_set_style_pad_ver(c->sw_lap_list, 5, 0);
    lv_obj_set_style_pad_row(c->sw_lap_list, 4, 0);
    lv_obj_set_flex_flow(c->sw_lap_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(c->sw_lap_list, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(c->sw_lap_list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(c->sw_lap_list, LV_DIR_VER);

    clear_sw_laps(c);
}

static void build_ui(clock_ctx_t *c) {
    build_topbar_tabs(c);
    lv_obj_t *body = a7_app_content(c->app);
    build_tab_clock(c, body);
    build_tab_pomo(c, body);
    build_tab_sw(c, body);
}

int main(int argc, char **argv) {
    clock_tab_t init_tab = TAB_CLOCK;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--tab") == 0 && i + 1 < argc) {
            if (strcmp(argv[i + 1], "pomo") == 0) init_tab = TAB_POMO;
            else if (strcmp(argv[i + 1], "stopwatch") == 0) init_tab = TAB_SW;
            i++;
        }
    }

    memset(&g_clk, 0, sizeof(g_clk));
    pthread_mutex_init(&g_clk.mu, NULL);
    g_clk.keep_awake = true;
    g_clk.saved_bl = read_int_file(A7_BL_PATH, 128);
    if (g_clk.saved_bl < 10) g_clk.saved_bl = 128;
    g_clk.last_wall_sec = (time_t)-1;
    g_clk.pomo_last_arc_val = -1;
    g_clk.pomo_last_disp_sec = UINT32_MAX;
    g_clk.sw_last_disp_cs = UINT64_MAX;

    a7_app_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.app_id = "a7-clock";
    cfg.title = "专注时钟";
    cfg.voice_raw_mode = false;
    cfg.idle_timeout_sec = 0; /* Managed dynamically via keep_awake toggle */
    cfg.on_key = on_app_key;
    cfg.on_tick = on_app_tick;
    cfg.user_data = &g_clk;

    g_clk.app = a7_app_init(&cfg);
    if (!g_clk.app) {
        fprintf(stderr, "a7-clock: a7_app_init failed\n");
        pthread_mutex_destroy(&g_clk.mu);
        return 1;
    }

    build_ui(&g_clk);
    pomo_load_phase(&g_clk, false, false);
    switch_tab(&g_clk, init_tab);
    update_status_badge(&g_clk);

    int rc = a7_app_run(g_clk.app);

    /* Ensure backlight is never left dimmed on exit */
    wake_if_dimmed(&g_clk);
    a7_app_deinit(g_clk.app);
    pthread_mutex_lock(&g_clk.mu);
    bool workers_busy = g_clk.sync_busy || g_clk.chime_busy;
    pthread_mutex_unlock(&g_clk.mu);
    if (workers_busy) {
        /* Detached timesync/chime worker still running; skip destroying active mutex */
        fflush(NULL);
        _exit(rc);
    }
    pthread_mutex_destroy(&g_clk.mu);
    return rc;
}
