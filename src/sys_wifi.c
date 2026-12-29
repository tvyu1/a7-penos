#include "sys_wifi.h"
#include "sys_log.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define A7_WIFI_IFACE           "wlan0"
#define A7_WIFI_POLL_INTERVAL_S 3
#define A7_WIFI_SCAN_WAIT_MS    1800
#define A7_WIFI_CONNECT_WAIT_MS 10000

struct a7_wifi {
    pthread_t thread;
    bool thread_started;
    pthread_mutex_t lock;
    pthread_cond_t cond;
    bool stop;

    bool req_scan;
    bool req_connect;
    char req_ssid[96];
    char req_psk[128];
    bool req_disconnect;
    bool req_toggle;
    bool req_toggle_enable;

    a7_wifi_snapshot_t snap;
};

static uint64_t wifi_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000L);
}

static void wifi_sleep_ms(int ms) {
    if (ms <= 0) {
        return;
    }
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

static void wifi_set_msg_locked(a7_wifi_t *w, const char *msg) {
    snprintf(w->snap.last_msg, sizeof(w->snap.last_msg), "%s", msg ? msg : "");
}

static const char *find_bin_path(const char *const *candidates) {
    for (size_t i = 0; candidates[i] != NULL; i++) {
        if (access(candidates[i], X_OK) == 0) {
            return candidates[i];
        }
    }
    return candidates[0];
}

static bool wifi_run_cmd(char *const argv[], char *out, size_t out_sz,
                         int timeout_ms, int *exit_code) {
    if (out && out_sz > 0) {
        out[0] = '\0';
    }
    if (exit_code) {
        *exit_code = -1;
    }
    if (!argv || !argv[0]) {
        return false;
    }

    int pipefd[2];
    if (pipe2(pipefd, O_CLOEXEC) != 0) {
        return false;
    }

    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return false;
    }

    if (pid == 0) {
        int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            (void)dup2(devnull, STDIN_FILENO);
            if (devnull > STDERR_FILENO) {
                close(devnull);
            }
        }
        (void)dup2(pipefd[1], STDOUT_FILENO);
        (void)dup2(pipefd[1], STDERR_FILENO);
        close(pipefd[0]);
        close(pipefd[1]);
        execv(argv[0], argv);
        _exit(127);
    }

    close(pipefd[1]);
    int fl = fcntl(pipefd[0], F_GETFL, 0);
    if (fl >= 0) {
        (void)fcntl(pipefd[0], F_SETFL, fl | O_NONBLOCK);
    }

    size_t captured = 0;
    int rfd = pipefd[0];
    bool reaped = false;
    bool timed_out = false;
    int wstatus = 0;
    uint64_t deadline = wifi_now_ms() + (uint64_t)(timeout_ms > 0 ? timeout_ms : 1000);

    for (;;) {
        if (rfd >= 0) {
            char tmp[256];
            for (;;) {
                ssize_t n = read(rfd, tmp, sizeof(tmp));
                if (n > 0) {
                    if (out && out_sz > 1 && captured + 1 < out_sz) {
                        size_t avail = out_sz - 1 - captured;
                        size_t take = ((size_t)n < avail) ? (size_t)n : avail;
                        memcpy(out + captured, tmp, take);
                        captured += take;
                    }
                    continue;
                }
                if (n == 0) {
                    close(rfd);
                    rfd = -1;
                    break;
                }
                if (errno == EINTR) {
                    continue;
                }
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    break;
                }
                close(rfd);
                rfd = -1;
                break;
            }
        }

        if (!reaped) {
            pid_t r = waitpid(pid, &wstatus, WNOHANG);
            if (r == pid) {
                reaped = true;
            } else if (r < 0 && errno != EINTR) {
                reaped = true;
                wstatus = 0;
            }
        }

        if (reaped && rfd < 0) {
            break;
        }

        uint64_t now = wifi_now_ms();
        if (now >= deadline) {
            timed_out = true;
            break;
        }

        uint64_t rem = deadline - now;
        int wait_ms = (rem > 50u) ? 50 : (int)rem;

        if (rfd >= 0) {
            struct pollfd pfd;
            pfd.fd = rfd;
            pfd.events = POLLIN;
            pfd.revents = 0;
            (void)poll(&pfd, 1, wait_ms);
        } else {
            wifi_sleep_ms(wait_ms);
        }
    }

    if (timed_out) {
        (void)kill(pid, SIGKILL);
        if (!reaped) {
            while (waitpid(pid, &wstatus, 0) < 0 && errno == EINTR) {
            }
        }
    }

    if (rfd >= 0) {
        close(rfd);
    }
    if (out && out_sz > 0) {
        out[captured] = '\0';
    }

    if (timed_out) {
        return false;
    }

    if (exit_code) {
        *exit_code = WIFEXITED(wstatus) ? WEXITSTATUS(wstatus) : -1;
    }
    return WIFEXITED(wstatus);
}

static bool run_wpa_cli(const char *const *args, size_t nargs,
                        char *out, size_t out_sz, int timeout_ms) {
    static const char *const wpa_paths[] = {
        "/usr/sbin/wpa_cli",
        "/usr/bin/wpa_cli",
        "/sbin/wpa_cli",
        NULL
    };
    const char *wpa = find_bin_path(wpa_paths);
    if (!wpa || nargs > 8) {
        return false;
    }

    char *argv[12];
    size_t idx = 0;
    argv[idx++] = (char *)wpa;
    argv[idx++] = (char *)"-i";
    argv[idx++] = (char *)A7_WIFI_IFACE;
    for (size_t i = 0; i < nargs; i++) {
        argv[idx++] = (char *)args[i];
    }
    argv[idx] = NULL;

    int rc = -1;
    return wifi_run_cmd(argv, out, out_sz, timeout_ms, &rc) && rc == 0;
}

static void trigger_dhcpcd(void) {
    static const char *const dhcpcd_paths[] = {
        "/sbin/dhcpcd",
        "/usr/sbin/dhcpcd",
        NULL
    };
    const char *dhcpcd = find_bin_path(dhcpcd_paths);
    if (!dhcpcd || access(dhcpcd, X_OK) != 0) {
        return;
    }

    char out[128];
    int rc = -1;
    char *argv[] = { (char *)dhcpcd, (char *)"-n", (char *)A7_WIFI_IFACE, NULL };
    (void)wifi_run_cmd(argv, out, sizeof(out), 2000, &rc);
}

static bool wpa_reply_ok(const char *out) {
    if (!out) {
        return false;
    }
    return strstr(out, "OK") != NULL;
}

static bool parse_network_id(const char *out, int *out_id) {
    if (!out || !out_id) {
        return false;
    }

    const char *last_start = NULL;
    size_t last_len = 0;
    const char *p = out;
    while (*p != '\0') {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        while (len > 0 && (p[len - 1] == '\r' || p[len - 1] == ' ' || p[len - 1] == '\t')) {
            len--;
        }
        const char *s = p;
        while (len > 0 && (*s == ' ' || *s == '\t')) {
            s++;
            len--;
        }
        if (len > 0) {
            last_start = s;
            last_len = len;
        }
        if (!eol) {
            break;
        }
        p = eol + 1;
    }

    if (!last_start || last_len == 0 || last_len >= 16) {
        return false;
    }

    char buf[16];
    memcpy(buf, last_start, last_len);
    buf[last_len] = '\0';

    for (size_t i = 0; i < last_len; i++) {
        if (buf[i] < '0' || buf[i] > '9') {
            return false;
        }
    }

    char *endp = NULL;
    long v = strtol(buf, &endp, 10);
    if (!endp || endp == buf || *endp != '\0' || v < 0) {
        return false;
    }
    *out_id = (int)v;
    return true;
}

static bool format_wpa_quoted(const char *in, char *out, size_t out_sz) {
    if (!in || !out || out_sz < 3) {
        return false;
    }
    size_t pos = 0;
    out[pos++] = '"';
    for (const char *p = in; *p != '\0'; p++) {
        unsigned char c = (unsigned char)*p;
        if (c < 0x20u || c == 0x7Fu) {
            return false;
        }
        if (c == '\\' || c == '"') {
            if (pos + 3u >= out_sz) return false;
            out[pos++] = '\\';
            out[pos++] = (char)c;
        } else {
            if (pos + 2u >= out_sz) return false;
            out[pos++] = (char)c;
        }
    }
    out[pos++] = '"';
    out[pos] = '\0';
    return true;
}

static void add_ms_to_timespec(struct timespec *ts, int ms) {
    ts->tv_sec += ms / 1000;
    ts->tv_nsec += (long)(ms % 1000) * 1000000L;
    if (ts->tv_nsec >= 1000000000L) {
        ts->tv_sec += 1;
        ts->tv_nsec -= 1000000000L;
    }
}

static bool wait_interruptible_ms(a7_wifi_t *w, int ms) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        wifi_sleep_ms(ms);
        return false;
    }
    add_ms_to_timespec(&ts, ms);

    pthread_mutex_lock(&w->lock);
    while (!w->stop && !w->req_toggle && !w->req_disconnect) {
        int rc = pthread_cond_timedwait(&w->cond, &w->lock, &ts);
        if (rc == ETIMEDOUT) {
            break;
        }
    }
    bool interrupted = w->stop || w->req_toggle || w->req_disconnect;
    pthread_mutex_unlock(&w->lock);
    return interrupted;
}

static bool poll_status_once(a7_wifi_t *w, a7_wifi_status_t *out_status) {
    const char *args[] = { "status" };
    char out[2048];
    a7_wifi_status_t st;
    memset(&st, 0, sizeof(st));

    bool ok = run_wpa_cli(args, 1, out, sizeof(out), 2500) &&
              a7_parse_wpa_status(out, &st);

    pthread_mutex_lock(&w->lock);
    if (ok) {
        w->snap.status = st;
    } else {
        memset(&w->snap.status, 0, sizeof(w->snap.status));
    }
    pthread_mutex_unlock(&w->lock);

    if (out_status) {
        *out_status = st;
    }
    return ok;
}

static void handle_scan(a7_wifi_t *w) {
    a7_logf("WIFI", "scan start");
    pthread_mutex_lock(&w->lock);
    w->snap.scanning = true;
    wifi_set_msg_locked(w, "正在扫描...");
    pthread_mutex_unlock(&w->lock);

    const char *scan_args[] = { "scan" };
    char out[256];
    bool started = run_wpa_cli(scan_args, 1, out, sizeof(out), 3000);

    if (wait_interruptible_ms(w, A7_WIFI_SCAN_WAIT_MS)) {
        a7_logf("WIFI", "scan interrupted");
        pthread_mutex_lock(&w->lock);
        w->snap.scanning = false;
        pthread_mutex_unlock(&w->lock);
        return;
    }

    const char *res_args[] = { "scan_results" };
    char *res_buf = (char *)malloc(16384);
    a7_wifi_ap_t *aps = (a7_wifi_ap_t *)calloc(A7_WIFI_MAX_APS, sizeof(*aps));
    size_t ap_cnt = 0;
    bool got_results = false;

    if (res_buf && aps) {
        if (run_wpa_cli(res_args, 1, res_buf, 16384, 3000)) {
            ap_cnt = a7_parse_wpa_scan_results(res_buf, aps, A7_WIFI_MAX_APS);
            got_results = true;
        }
    }
    free(res_buf);

    pthread_mutex_lock(&w->lock);
    if (got_results) {
        memcpy(w->snap.aps, aps, ap_cnt * sizeof(aps[0]));
        w->snap.ap_count = ap_cnt;
        wifi_set_msg_locked(w, "扫描完成");
    } else {
        wifi_set_msg_locked(w, started ? "扫描超时" : "扫描失败");
    }
    w->snap.scanning = false;
    pthread_mutex_unlock(&w->lock);
    free(aps);
    a7_logf("WIFI", "scan done ok=%d ap_count=%zu", got_results ? 1 : 0, ap_cnt);
}

static void wifi_wipe_secret(char *buf, size_t sz) {
    volatile unsigned char *vp = (volatile unsigned char *)buf;
    for (size_t i = 0; i < sz; i++) {
        vp[i] = 0u;
    }
}

static void handle_connect(a7_wifi_t *w, const char *ssid, const char *psk) {
    bool has_psk = (psk != NULL && psk[0] != '\0');
    a7_logf("WIFI", "connect start ssid=%s secured=%d",
            ssid ? ssid : "", has_psk ? 1 : 0);

    pthread_mutex_lock(&w->lock);
    w->snap.connecting = true;
    w->snap.radio_enabled = true;
    wifi_set_msg_locked(w, "连接中...");
    pthread_mutex_unlock(&w->lock);

    char quoted_ssid[128];
    char quoted_psk[160];

    if (!ssid || ssid[0] == '\0' ||
        !format_wpa_quoted(ssid, quoted_ssid, sizeof(quoted_ssid)) ||
        (has_psk && !format_wpa_quoted(psk, quoted_psk, sizeof(quoted_psk)))) {
        wifi_wipe_secret(quoted_psk, sizeof(quoted_psk));
        a7_logf("WIFI", "connect failed: invalid args");
        pthread_mutex_lock(&w->lock);
        w->snap.connecting = false;
        wifi_set_msg_locked(w, "参数错误");
        pthread_mutex_unlock(&w->lock);
        return;
    }

    char out[256];
    const char *add_args[] = { "add_network" };
    int net_id = -1;
    if (!run_wpa_cli(add_args, 1, out, sizeof(out), 3000) ||
        !parse_network_id(out, &net_id)) {
        wifi_wipe_secret(quoted_psk, sizeof(quoted_psk));
        a7_logf("WIFI", "connect failed: add_network");
        pthread_mutex_lock(&w->lock);
        w->snap.connecting = false;
        wifi_set_msg_locked(w, "连接失败");
        pthread_mutex_unlock(&w->lock);
        return;
    }

    char id_str[16];
    snprintf(id_str, sizeof(id_str), "%d", net_id);

    const char *set_ssid_args[] = { "set_network", id_str, "ssid", quoted_ssid };
    bool cfg_ok = run_wpa_cli(set_ssid_args, 4, out, sizeof(out), 3000) && wpa_reply_ok(out);

    if (cfg_ok) {
        if (has_psk) {
            const char *set_psk_args[] = { "set_network", id_str, "psk", quoted_psk };
            cfg_ok = run_wpa_cli(set_psk_args, 4, out, sizeof(out), 3000) && wpa_reply_ok(out);
        } else {
            const char *set_open_args[] = { "set_network", id_str, "key_mgmt", "NONE" };
            cfg_ok = run_wpa_cli(set_open_args, 4, out, sizeof(out), 3000) && wpa_reply_ok(out);
        }
    }
    wifi_wipe_secret(quoted_psk, sizeof(quoted_psk));

    if (!cfg_ok) {
        a7_logf("WIFI", "connect failed: set_network id=%d", net_id);
        const char *rm_args[] = { "remove_network", id_str };
        (void)run_wpa_cli(rm_args, 2, out, sizeof(out), 2000);
        pthread_mutex_lock(&w->lock);
        w->snap.connecting = false;
        wifi_set_msg_locked(w, "连接失败");
        pthread_mutex_unlock(&w->lock);
        return;
    }

    const char *en_args[] = { "enable_network", id_str };
    const char *sel_args[] = { "select_network", id_str };
    const char *save_args[] = { "save_config" };
    (void)run_wpa_cli(en_args, 2, out, sizeof(out), 3000);
    (void)run_wpa_cli(sel_args, 2, out, sizeof(out), 3000);

    trigger_dhcpcd();

    uint64_t deadline = wifi_now_ms() + A7_WIFI_CONNECT_WAIT_MS;
    bool connected = false;
    bool renewed_after_assoc = false;
    char conn_ip[32];
    conn_ip[0] = '\0';

    while (wifi_now_ms() < deadline) {
        a7_wifi_status_t st;
        if (poll_status_once(w, &st) && st.connected) {
            connected = true;
            if (st.ip[0] != '\0') {
                snprintf(conn_ip, sizeof(conn_ip), "%s", st.ip);
                break;
            }
            if (!renewed_after_assoc) {
                renewed_after_assoc = true;
                trigger_dhcpcd();
            }
        }
        if (wait_interruptible_ms(w, 500)) {
            break;
        }
    }

    if (connected) {
        /* Persist only verified networks to avoid saving bad passwords & flash wear */
        (void)run_wpa_cli(save_args, 1, out, sizeof(out), 3000);
    } else {
        const char *rm_args[] = { "remove_network", id_str };
        (void)run_wpa_cli(rm_args, 2, out, sizeof(out), 2000);
    }

    pthread_mutex_lock(&w->lock);
    w->snap.connecting = false;
    wifi_set_msg_locked(w, connected ? "已连接" : "连接失败");
    pthread_mutex_unlock(&w->lock);
    a7_logf("WIFI", "connect done ssid=%s connected=%d ip=%s",
            ssid, connected ? 1 : 0, conn_ip[0] ? conn_ip : "-");
}

static void handle_disconnect(a7_wifi_t *w) {
    a7_logf("WIFI", "disconnect requested");
    const char *args[] = { "disconnect" };
    char out[128];
    (void)run_wpa_cli(args, 1, out, sizeof(out), 2500);

    (void)poll_status_once(w, NULL);

    pthread_mutex_lock(&w->lock);
    wifi_set_msg_locked(w, "已断开");
    pthread_mutex_unlock(&w->lock);
}

static void handle_toggle(a7_wifi_t *w, bool enable) {
    a7_logf("WIFI", "toggle enable=%d", enable ? 1 : 0);
    char out[128];
    if (enable) {
        const char *en_args[] = { "enable_network", "all" };
        const char *re_args[] = { "reconnect" };
        (void)run_wpa_cli(en_args, 2, out, sizeof(out), 2500);
        (void)run_wpa_cli(re_args, 1, out, sizeof(out), 2500);
    } else {
        const char *dis_args[] = { "disable_network", "all" };
        const char *dc_args[] = { "disconnect" };
        (void)run_wpa_cli(dis_args, 2, out, sizeof(out), 2500);
        (void)run_wpa_cli(dc_args, 1, out, sizeof(out), 2500);
    }

    (void)poll_status_once(w, NULL);

    pthread_mutex_lock(&w->lock);
    w->snap.radio_enabled = enable;
    if (!enable) {
        w->snap.status.connected = false;
    }
    wifi_set_msg_locked(w, enable ? "Wi-Fi 已开启" : "Wi-Fi 已关闭");
    pthread_mutex_unlock(&w->lock);
}

static void *wifi_worker_main(void *arg) {
    a7_wifi_t *w = (a7_wifi_t *)arg;

    (void)poll_status_once(w, NULL);

    for (;;) {
        bool do_toggle = false;
        bool toggle_enable = false;
        bool do_disconnect = false;
        bool do_connect = false;
        bool do_scan = false;
        char ssid[96];
        char psk[128];
        ssid[0] = '\0';
        psk[0] = '\0';

        pthread_mutex_lock(&w->lock);
        while (!w->stop && !w->req_toggle && !w->req_disconnect &&
               !w->req_connect && !w->req_scan) {
            struct timespec ts;
            if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
                ts.tv_sec += A7_WIFI_POLL_INTERVAL_S;
                int rc = pthread_cond_timedwait(&w->cond, &w->lock, &ts);
                if (rc == ETIMEDOUT) {
                    break;
                }
            } else {
                pthread_mutex_unlock(&w->lock);
                wifi_sleep_ms(A7_WIFI_POLL_INTERVAL_S * 1000);
                pthread_mutex_lock(&w->lock);
                break;
            }
        }

        if (w->stop) {
            pthread_mutex_unlock(&w->lock);
            break;
        }

        if (w->req_toggle) {
            do_toggle = true;
            toggle_enable = w->req_toggle_enable;
            w->req_toggle = false;
        } else if (w->req_disconnect) {
            do_disconnect = true;
            w->req_disconnect = false;
        } else if (w->req_connect) {
            do_connect = true;
            snprintf(ssid, sizeof(ssid), "%s", w->req_ssid);
            snprintf(psk, sizeof(psk), "%s", w->req_psk);
            wifi_wipe_secret(w->req_psk, sizeof(w->req_psk));
            w->req_connect = false;
        } else if (w->req_scan) {
            do_scan = true;
            w->req_scan = false;
        }
        pthread_mutex_unlock(&w->lock);

        if (do_toggle) {
            handle_toggle(w, toggle_enable);
        } else if (do_disconnect) {
            handle_disconnect(w);
        } else if (do_connect) {
            handle_connect(w, ssid, psk);
            wifi_wipe_secret(psk, sizeof(psk));
        } else if (do_scan) {
            handle_scan(w);
        } else {
            (void)poll_status_once(w, NULL);
        }
    }

    return NULL;
}

a7_wifi_t *sys_wifi_init(void) {
    a7_wifi_t *w = (a7_wifi_t *)calloc(1, sizeof(*w));
    if (!w) {
        return NULL;
    }

    if (pthread_mutex_init(&w->lock, NULL) != 0) {
        free(w);
        return NULL;
    }

    pthread_condattr_t attr;
    if (pthread_condattr_init(&attr) != 0) {
        pthread_mutex_destroy(&w->lock);
        free(w);
        return NULL;
    }
    (void)pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);

    if (pthread_cond_init(&w->cond, &attr) != 0) {
        pthread_condattr_destroy(&attr);
        pthread_mutex_destroy(&w->lock);
        free(w);
        return NULL;
    }
    pthread_condattr_destroy(&attr);

    w->snap.radio_enabled = true;

    if (pthread_create(&w->thread, NULL, wifi_worker_main, w) != 0) {
        pthread_cond_destroy(&w->cond);
        pthread_mutex_destroy(&w->lock);
        free(w);
        return NULL;
    }
    w->thread_started = true;
    return w;
}

void sys_wifi_deinit(a7_wifi_t *w) {
    if (!w) {
        return;
    }

    pthread_mutex_lock(&w->lock);
    w->stop = true;
    pthread_cond_broadcast(&w->cond);
    pthread_mutex_unlock(&w->lock);

    if (w->thread_started) {
        (void)pthread_join(w->thread, NULL);
        w->thread_started = false;
    }

    pthread_cond_destroy(&w->cond);
    pthread_mutex_destroy(&w->lock);
    free(w);
}

void sys_wifi_get_snapshot(a7_wifi_t *w, a7_wifi_snapshot_t *out) {
    if (!out) {
        return;
    }
    if (!w) {
        memset(out, 0, sizeof(*out));
        return;
    }

    pthread_mutex_lock(&w->lock);
    *out = w->snap;
    pthread_mutex_unlock(&w->lock);
}

void sys_wifi_request_scan(a7_wifi_t *w) {
    if (!w) {
        return;
    }
    pthread_mutex_lock(&w->lock);
    w->req_scan = true;
    w->snap.scanning = true;
    pthread_cond_signal(&w->cond);
    pthread_mutex_unlock(&w->lock);
}

void sys_wifi_request_connect(a7_wifi_t *w, const char *ssid, const char *psk) {
    if (!w || !ssid || ssid[0] == '\0') {
        return;
    }
    pthread_mutex_lock(&w->lock);
    snprintf(w->req_ssid, sizeof(w->req_ssid), "%s", ssid);
    snprintf(w->req_psk, sizeof(w->req_psk), "%s", psk ? psk : "");
    w->req_connect = true;
    w->snap.connecting = true;
    wifi_set_msg_locked(w, "连接中...");
    pthread_cond_signal(&w->cond);
    pthread_mutex_unlock(&w->lock);
}

void sys_wifi_request_disconnect(a7_wifi_t *w) {
    if (!w) {
        return;
    }
    pthread_mutex_lock(&w->lock);
    w->req_disconnect = true;
    pthread_cond_signal(&w->cond);
    pthread_mutex_unlock(&w->lock);
}

void sys_wifi_request_toggle(a7_wifi_t *w, bool enable) {
    if (!w) {
        return;
    }
    pthread_mutex_lock(&w->lock);
    w->req_toggle = true;
    w->req_toggle_enable = enable;
    pthread_cond_signal(&w->cond);
    pthread_mutex_unlock(&w->lock);
}
