#include "sys_hw.h"
#include "sys_log.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define A7_BACKLIGHT_PATH       "/sys/class/backlight/backlight/brightness"
#define A7_CPUFREQ_PATH         "/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq"
#define A7_SOC_TEMP_PATH        "/sys/class/thermal/thermal_zone0/temp"
#define A7_BAT_UEVENT_PATH      "/sys/class/power_supply/battery/uevent"
#define A7_USB_ONLINE_PATH      "/sys/class/power_supply/usb/online"
#define A7_WLAN_OPERSTATE_PATH  "/sys/class/net/wlan0/operstate"
#define A7_WLAN_FLAGS_PATH      "/sys/class/net/wlan0/flags"
#define A7_STAGE1_CTL_PATH      "/userdisk/a7os/bin/a7os-ctl"

#define A7_BRIGHTNESS_MIN       10
#define A7_BRIGHTNESS_MAX       255
#define A7_VOLUME_MIN           0
#define A7_VOLUME_MAX           30
#define A7_SLOT_CACHE_TTL_MS    10000u

static bool g_initialized = false;
static bool g_has_prev_cpu = false;
static a7_cpu_sample_t g_prev_cpu;
static char g_active_slot = '?';
static a7_slot_info_t g_cached_slot;
static uint64_t g_slot_last_ms = 0;
static int g_cached_volume = -1;

static uint64_t hw_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000L);
}

static void hw_sleep_ms(int ms) {
    if (ms <= 0) {
        return;
    }
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

static int clamp_int(int val, int lo, int hi) {
    if (val < lo) {
        return lo;
    }
    if (val > hi) {
        return hi;
    }
    return val;
}

static ssize_t read_file_text(const char *path, char *buf, size_t buf_sz) {
    if (!path || !buf || buf_sz == 0) {
        return -1;
    }
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        buf[0] = '\0';
        return -1;
    }

    size_t total = 0;
    while (total + 1 < buf_sz) {
        ssize_t n = read(fd, buf + total, buf_sz - 1 - total);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            close(fd);
            buf[total] = '\0';
            return -1;
        }
        if (n == 0) {
            break;
        }
        total += (size_t)n;
    }

    close(fd);
    buf[total] = '\0';
    return (ssize_t)total;
}

static bool write_file_text(const char *path, const char *text) {
    if (!path || !text) {
        return false;
    }
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }

    size_t len = strlen(text);
    size_t written = 0;
    while (written < len) {
        ssize_t n = write(fd, text + written, len - written);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            close(fd);
            return false;
        }
        written += (size_t)n;
    }

    close(fd);
    return true;
}

static bool read_file_int(const char *path, int *out_val) {
    char buf[64];
    if (read_file_text(path, buf, sizeof(buf)) <= 0) {
        return false;
    }
    char *endp = NULL;
    long v = strtol(buf, &endp, 0);
    if (!endp || endp == buf) {
        return false;
    }
    if (out_val) {
        *out_val = (int)v;
    }
    return true;
}

static const char *find_exec_path(const char *const *candidates) {
    if (!candidates) {
        return NULL;
    }
    for (size_t i = 0; candidates[i] != NULL; i++) {
        if (access(candidates[i], X_OK) == 0) {
            return candidates[i];
        }
    }
    return candidates[0];
}

static bool run_cmd_capture(char *const argv[], char *out, size_t out_sz,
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
    uint64_t deadline = hw_now_ms() + (uint64_t)(timeout_ms > 0 ? timeout_ms : 1000);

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

        uint64_t now = hw_now_ms();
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
            hw_sleep_ms(wait_ms);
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

static bool spawn_detached(char *const argv[]) {
    if (!argv || !argv[0]) {
        return false;
    }

    pid_t mid = fork();
    if (mid < 0) {
        return false;
    }

    if (mid == 0) {
        (void)setsid();
        pid_t gc = fork();
        if (gc == 0) {
            int devnull = open("/dev/null", O_RDWR);
            if (devnull >= 0) {
                (void)dup2(devnull, STDIN_FILENO);
                (void)dup2(devnull, STDOUT_FILENO);
                (void)dup2(devnull, STDERR_FILENO);
                if (devnull > STDERR_FILENO) {
                    close(devnull);
                }
            }
            execv(argv[0], argv);
            _exit(127);
        }
        _exit(gc < 0 ? 1 : 0);
    }

    int wstatus = 0;
    while (waitpid(mid, &wstatus, 0) < 0 && errno == EINTR) {
    }
    return WIFEXITED(wstatus) && WEXITSTATUS(wstatus) == 0;
}

static bool mkdir_p(const char *path, mode_t mode) {
    if (!path || path[0] == '\0') {
        return false;
    }
    char tmp[256];
    size_t len = strlen(path);
    if (len >= sizeof(tmp)) {
        return false;
    }
    memcpy(tmp, path, len + 1);

    while (len > 1 && tmp[len - 1] == '/') {
        tmp[--len] = '\0';
    }

    for (char *p = tmp + 1; *p != '\0'; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, mode) != 0 && errno != EEXIST) {
                return false;
            }
            *p = '/';
        }
    }

    if (mkdir(tmp, mode) != 0 && errno != EEXIST) {
        return false;
    }
    return true;
}

static bool ascii_isdigit(unsigned char c) {
    return c >= '0' && c <= '9';
}

static bool is_all_digits(const char *s) {
    if (!s || s[0] == '\0') {
        return false;
    }
    for (const char *p = s; *p != '\0'; p++) {
        if (!ascii_isdigit((unsigned char)*p)) {
            return false;
        }
    }
    return true;
}

static void scan_proc_comm(const char *target1, bool *found1,
                           const char *target2, bool *found2,
                           int *proc_count) {
    if (found1) {
        *found1 = false;
    }
    if (found2) {
        *found2 = false;
    }
    if (proc_count) {
        *proc_count = 0;
    }

    DIR *dir = opendir("/proc");
    if (!dir) {
        return;
    }

    int count = 0;
    struct dirent *ent = NULL;
    while ((ent = readdir(dir)) != NULL) {
        if (!is_all_digits(ent->d_name)) {
            continue;
        }
        count++;

        if (!target1 && !target2) {
            continue;
        }

        char comm_path[64];
        int n = snprintf(comm_path, sizeof(comm_path), "/proc/%s/comm", ent->d_name);
        if (n <= 0 || (size_t)n >= sizeof(comm_path)) {
            continue;
        }

        char comm[64];
        if (read_file_text(comm_path, comm, sizeof(comm)) <= 0) {
            continue;
        }
        size_t clen = strlen(comm);
        while (clen > 0 && (comm[clen - 1] == '\n' || comm[clen - 1] == '\r')) {
            comm[--clen] = '\0';
        }

        if (target1 && found1 && strcmp(comm, target1) == 0) {
            *found1 = true;
        }
        if (target2 && found2 && strcmp(comm, target2) == 0) {
            *found2 = true;
        }
    }

    closedir(dir);
    if (proc_count) {
        *proc_count = count;
    }
}

static int signal_procs_by_comm(const char *target_comm, int sig) {
    DIR *dir = opendir("/proc");
    if (!dir) {
        return 0;
    }

    pid_t self = getpid();
    int sent = 0;
    struct dirent *ent = NULL;
    while ((ent = readdir(dir)) != NULL) {
        if (!is_all_digits(ent->d_name)) {
            continue;
        }
        pid_t pid = (pid_t)strtol(ent->d_name, NULL, 10);
        if (pid <= 1 || pid == self) {
            continue;
        }

        char comm_path[64];
        int n = snprintf(comm_path, sizeof(comm_path), "/proc/%s/comm", ent->d_name);
        if (n <= 0 || (size_t)n >= sizeof(comm_path)) {
            continue;
        }

        char comm[64];
        if (read_file_text(comm_path, comm, sizeof(comm)) <= 0) {
            continue;
        }
        size_t clen = strlen(comm);
        while (clen > 0 && (comm[clen - 1] == '\n' || comm[clen - 1] == '\r')) {
            comm[--clen] = '\0';
        }

        if (strcmp(comm, target_comm) == 0) {
            if (kill(pid, sig) == 0) {
                sent++;
            }
        }
    }

    closedir(dir);
    return sent;
}

static bool stop_proc_by_comm(const char *target_comm) {
    bool running = false;
    scan_proc_comm(target_comm, &running, NULL, NULL, NULL);
    if (!running) {
        return true;
    }

    (void)signal_procs_by_comm(target_comm, SIGTERM);
    for (int i = 0; i < 10; i++) {
        hw_sleep_ms(50);
        scan_proc_comm(target_comm, &running, NULL, NULL, NULL);
        if (!running) {
            return true;
        }
    }

    (void)signal_procs_by_comm(target_comm, SIGKILL);
    for (int i = 0; i < 5; i++) {
        hw_sleep_ms(50);
        scan_proc_comm(target_comm, &running, NULL, NULL, NULL);
        if (!running) {
            return true;
        }
    }

    return !running;
}

static void refresh_active_slot(void) {
    char cmdline[1024];
    if (read_file_text("/proc/cmdline", cmdline, sizeof(cmdline)) > 0) {
        char slot_ch = '?';
        if (a7_parse_cmdline_slot(cmdline, &slot_ch)) {
            g_active_slot = slot_ch;
            return;
        }
    }
    g_active_slot = '?';
}

static void refresh_slot_info(void) {
    static const char *const ue_paths[] = {
        "/usr/bin/update_engine",
        "/sbin/update_engine",
        NULL
    };
    const char *ue = find_exec_path(ue_paths);
    char out[2048];
    int rc = -1;
    char *argv[] = { (char *)ue, (char *)"--misc=display", NULL };

    a7_slot_info_t parsed;
    memset(&parsed, 0, sizeof(parsed));
    parsed.active_slot = g_active_slot;
    parsed.valid = false;

    if (ue && access(ue, X_OK) == 0 &&
        run_cmd_capture(argv, out, sizeof(out), 3000, &rc)) {
        if (a7_parse_update_engine_display(out, &parsed)) {
            parsed.active_slot = g_active_slot;
            g_cached_slot = parsed;
            g_slot_last_ms = hw_now_ms();
            return;
        }
    }

    g_cached_slot.active_slot = g_active_slot;
    g_slot_last_ms = hw_now_ms();
}

static bool read_wifi_iface_up(void) {
    char buf[64];
    if (read_file_text(A7_WLAN_FLAGS_PATH, buf, sizeof(buf)) > 0) {
        char *endp = NULL;
        unsigned long flags = strtoul(buf, &endp, 0);
        if (endp && endp != buf) {
            return (flags & 0x1ul) != 0; /* IFF_UP */
        }
    }
    if (read_file_text(A7_WLAN_OPERSTATE_PATH, buf, sizeof(buf)) > 0) {
        return strncmp(buf, "up", 2) == 0;
    }
    return false;
}

void sys_hw_init(void) {
    refresh_active_slot();

    char stat_buf[2048];
    if (read_file_text("/proc/stat", stat_buf, sizeof(stat_buf)) > 0) {
        g_has_prev_cpu = a7_parse_proc_stat(stat_buf, &g_prev_cpu);
    }

    memset(&g_cached_slot, 0, sizeof(g_cached_slot));
    g_cached_slot.active_slot = g_active_slot;
    refresh_slot_info();

    g_cached_volume = sys_hw_get_volume();
    g_initialized = true;
}

void sys_hw_snapshot(a7_hw_state_t *out) {
    if (!out) {
        return;
    }
    if (!g_initialized) {
        sys_hw_init();
    }

    memset(out, 0, sizeof(*out));

    /* Heap-allocate 4 KiB scratch buffer to keep stack frame small */
    const size_t scratch_sz = 4096u;
    char *scratch = (char *)malloc(scratch_sz);

    /* CPU usage percentage */
    if (scratch && read_file_text("/proc/stat", scratch, scratch_sz) > 0) {
        a7_cpu_sample_t cur;
        if (a7_parse_proc_stat(scratch, &cur)) {
            if (g_has_prev_cpu) {
                out->cpu_pct = a7_calc_cpu_percent(g_prev_cpu, cur);
            }
            g_prev_cpu = cur;
            g_has_prev_cpu = true;
        }
    }

    /* CPU frequency (kHz -> MHz) */
    int freq_khz = 0;
    if (read_file_int(A7_CPUFREQ_PATH, &freq_khz) && freq_khz > 0) {
        out->cpu_freq_mhz = freq_khz / 1000;
    }

    /* RKNPU utilization, frequency & power state (/proc/rknpu/load,freq,power) */
    out->npu_pct = -1;
    out->npu_freq_mhz = 0;
    out->npu_on = false;
    char npu_buf[128];
    if (read_file_text("/proc/rknpu/load", npu_buf, sizeof(npu_buf)) > 0) {
        int npu_pct = 0;
        if (a7_parse_rknpu_load(npu_buf, &npu_pct)) {
            out->npu_pct = npu_pct;
        }
    }
    int npu_hz = 0;
    if (read_file_int("/proc/rknpu/freq", &npu_hz) && npu_hz > 0) {
        out->npu_freq_mhz = npu_hz / 1000000;
    }
    if (read_file_text("/proc/rknpu/power", npu_buf, sizeof(npu_buf)) > 0) {
        out->npu_on = (strncmp(npu_buf, "on", 2) == 0);
    }

    /* SoC temperature (milli-C -> deci-C) */
    int temp_mc = 0;
    if (read_file_int(A7_SOC_TEMP_PATH, &temp_mc)) {
        out->soc_temp_deci_c = temp_mc / 100;
    }

    /* Memory */
    if (scratch && read_file_text("/proc/meminfo", scratch, scratch_sz) > 0) {
        (void)a7_parse_meminfo(scratch, &out->mem);
    }

    /* Battery & USB online */
    if (scratch && read_file_text(A7_BAT_UEVENT_PATH, scratch, scratch_sz) > 0) {
        (void)a7_parse_battery_uevent(scratch, &out->bat);
    }
    free(scratch);
    int usb_on = 0;
    if (read_file_int(A7_USB_ONLINE_PATH, &usb_on)) {
        out->bat.usb_online = (usb_on != 0);
    }

    /* Slot metadata (rate-limited to every 10s) */
    uint64_t now = hw_now_ms();
    if (g_slot_last_ms == 0 || (now >= g_slot_last_ms && (now - g_slot_last_ms) >= A7_SLOT_CACHE_TTL_MS)) {
        refresh_slot_info();
    }
    out->slot = g_cached_slot;
    out->slot.active_slot = g_active_slot;
    out->is_stage2 = (g_active_slot == 'b');

    /* Running daemons & process count */
    scan_proc_comm("adbd", &out->adb_running,
                   "dropbear", &out->ssh_running,
                   &out->proc_count);

    out->wifi_iface_up = read_wifi_iface_up();
    out->brightness = sys_hw_get_brightness();
    out->volume = (g_cached_volume >= 0) ? g_cached_volume : 0;
}

int sys_hw_get_brightness(void) {
    int val = 128;
    if (!read_file_int(A7_BACKLIGHT_PATH, &val)) {
        return 128;
    }
    return clamp_int(val, A7_BRIGHTNESS_MIN, A7_BRIGHTNESS_MAX);
}

bool sys_hw_set_brightness(int val) {
    int clamped = clamp_int(val, A7_BRIGHTNESS_MIN, A7_BRIGHTNESS_MAX);
    char buf[16];
    snprintf(buf, sizeof(buf), "%d\n", clamped);
    bool ok = write_file_text(A7_BACKLIGHT_PATH, buf);
    a7_logf("HW", "set_brightness val=%d ok=%d", clamped, ok ? 1 : 0);
    return ok;
}

int sys_hw_get_volume(void) {
    static const char *const tinymix_paths[] = {
        "/usr/bin/tinymix",
        "/bin/tinymix",
        "/usr/sbin/tinymix",
        NULL
    };
    const char *tm = find_exec_path(tinymix_paths);
    if (!tm || access(tm, X_OK) != 0) {
        return (g_cached_volume >= 0) ? g_cached_volume : 0;
    }

    char out[256];
    int rc = -1;
    char *argv[] = { (char *)tm, (char *)"get", (char *)"23", NULL };
    if (!run_cmd_capture(argv, out, sizeof(out), 2000, &rc) || rc != 0) {
        return (g_cached_volume >= 0) ? g_cached_volume : 0;
    }

    const char *p = strchr(out, ':');
    p = p ? (p + 1) : out;
    while (*p != '\0' && !ascii_isdigit((unsigned char)*p) && *p != '-') {
        p++;
    }
    if (*p == '\0') {
        return (g_cached_volume >= 0) ? g_cached_volume : 0;
    }

    char *endp = NULL;
    long v = strtol(p, &endp, 10);
    if (!endp || endp == p) {
        return (g_cached_volume >= 0) ? g_cached_volume : 0;
    }

    int clamped = clamp_int((int)v, A7_VOLUME_MIN, A7_VOLUME_MAX);
    g_cached_volume = clamped;
    return clamped;
}

bool sys_hw_set_volume(int val) {
    static const char *const tinymix_paths[] = {
        "/usr/bin/tinymix",
        "/bin/tinymix",
        "/usr/sbin/tinymix",
        NULL
    };
    const char *tm = find_exec_path(tinymix_paths);
    if (!tm || access(tm, X_OK) != 0) {
        return false;
    }

    int clamped = clamp_int(val, A7_VOLUME_MIN, A7_VOLUME_MAX);
    char val_str[16];
    snprintf(val_str, sizeof(val_str), "%d", clamped);

    char out[128];
    int rc = -1;
    char *argv[] = { (char *)tm, (char *)"set", (char *)"23", val_str, NULL };
    if (!run_cmd_capture(argv, out, sizeof(out), 2000, &rc) || rc != 0) {
        a7_logf("HW", "set_volume val=%d failed rc=%d", clamped, rc);
        return false;
    }

    g_cached_volume = clamped;
    a7_logf("HW", "set_volume val=%d ok", clamped);
    return true;
}

bool sys_hw_is_adb_running(void) {
    bool running = false;
    scan_proc_comm("adbd", &running, NULL, NULL, NULL);
    return running;
}

bool sys_hw_set_adb(bool enable) {
    a7_logf("HW", "set_adb enable=%d", enable ? 1 : 0);
    if (access("/etc/init.d/S15usb-adb", X_OK) == 0) {
        char out[256];
        int rc = -1;
        char *argv[] = {
            (char *)"/etc/init.d/S15usb-adb",
            (char *)(enable ? "start" : "stop"),
            NULL
        };
        if (run_cmd_capture(argv, out, sizeof(out), 8000, &rc) && rc == 0) {
            bool ok = enable ? sys_hw_is_adb_running() : !sys_hw_is_adb_running();
            a7_logf("HW", "set_adb via S15usb-adb enable=%d ok=%d", enable ? 1 : 0, ok ? 1 : 0);
            return ok;
        }
    }

    if (!enable) {
        bool ok = stop_proc_by_comm("adbd");
        a7_logf("HW", "set_adb stop adbd ok=%d", ok ? 1 : 0);
        return ok;
    }

    if (sys_hw_is_adb_running()) {
        return true;
    }

    static const char *const adbd_paths[] = {
        "/usr/bin/adbd",
        "/sbin/adbd",
        NULL
    };
    const char *adbd = find_exec_path(adbd_paths);
    if (!adbd || access(adbd, X_OK) != 0) {
        a7_logf("HW", "set_adb failed: adbd not found");
        return false;
    }

    char *argv[] = { (char *)adbd, NULL };
    if (!spawn_detached(argv)) {
        a7_logf("HW", "set_adb failed: spawn adbd");
        return false;
    }

    for (int i = 0; i < 6; i++) {
        hw_sleep_ms(50);
        if (sys_hw_is_adb_running()) {
            a7_logf("HW", "set_adb started adbd ok");
            return true;
        }
    }
    bool running = sys_hw_is_adb_running();
    a7_logf("HW", "set_adb start done running=%d", running ? 1 : 0);
    return running;
}

bool sys_hw_is_ssh_running(void) {
    bool running = false;
    scan_proc_comm("dropbear", &running, NULL, NULL, NULL);
    return running;
}

bool sys_hw_set_ssh(bool enable) {
    a7_logf("HW", "set_ssh enable=%d", enable ? 1 : 0);
    if (!enable) {
        bool ok = stop_proc_by_comm("dropbear");
        a7_logf("HW", "set_ssh stop dropbear ok=%d", ok ? 1 : 0);
        return ok;
    }

    if (sys_hw_is_ssh_running()) {
        return true;
    }

    static const char *const dropbear_paths[] = {
        "/usr/sbin/dropbear",
        "/usr/bin/dropbear",
        NULL
    };
    static const char *const keygen_paths[] = {
        "/usr/bin/dropbearkey",
        "/usr/sbin/dropbearkey",
        NULL
    };

    const char *dropbear = find_exec_path(dropbear_paths);
    if (!dropbear || access(dropbear, X_OK) != 0) {
        return false;
    }

    const char *key_dir = sys_hw_is_stage2() ? "/userdata/a7os/dropbear"
                                             : "/userdisk/a7os/etc/dropbear";
    if (!mkdir_p(key_dir, 0700)) {
        return false;
    }

    char key_path[256];
    int n = snprintf(key_path, sizeof(key_path), "%s/dropbear_ed25519_host_key", key_dir);
    if (n <= 0 || (size_t)n >= sizeof(key_path)) {
        return false;
    }

    if (access(key_path, R_OK) != 0) {
        const char *keygen = find_exec_path(keygen_paths);
        if (!keygen || access(keygen, X_OK) != 0) {
            return false;
        }
        char out[256];
        int rc = -1;
        char *kg_argv[] = {
            (char *)keygen, (char *)"-t", (char *)"ed25519", (char *)"-f", key_path, NULL
        };
        if (!run_cmd_capture(kg_argv, out, sizeof(out), 10000, &rc) || rc != 0) {
            return false;
        }
    }

    char *db_argv[] = {
        (char *)dropbear, (char *)"-r", key_path, (char *)"-B", (char *)"-p", (char *)"22", NULL
    };
    if (!spawn_detached(db_argv)) {
        return false;
    }

    for (int i = 0; i < 6; i++) {
        hw_sleep_ms(50);
        if (sys_hw_is_ssh_running()) {
            a7_logf("HW", "set_ssh started dropbear ok");
            return true;
        }
    }
    bool running = sys_hw_is_ssh_running();
    a7_logf("HW", "set_ssh start done running=%d", running ? 1 : 0);
    return running;
}

bool sys_hw_is_stage2(void) {
    if (!g_initialized && g_active_slot == '?') {
        refresh_active_slot();
    }
    return g_active_slot == 'b';
}

bool sys_hw_confirm_slot_b(void) {
    a7_logf("HW", "confirm_slot_b start");
    static const char *const ue_paths[] = {
        "/usr/bin/update_engine",
        "/sbin/update_engine",
        NULL
    };
    const char *ue = find_exec_path(ue_paths);
    if (!ue || access(ue, X_OK) != 0) {
        a7_logf("HW", "confirm_slot_b failed: update_engine not found");
        return false;
    }

    char out[512];
    int rc = -1;
    char *argv[] = { (char *)ue, (char *)"--misc=now", NULL };
    if (!run_cmd_capture(argv, out, sizeof(out), 10000, &rc) || rc != 0) {
        a7_logf("HW", "confirm_slot_b failed rc=%d", rc);
        return false;
    }

    refresh_slot_info();
    a7_logf("HW", "confirm_slot_b ok");
    return true;
}

bool sys_hw_set_next_slot(char slot) {
    if (slot != 'a' && slot != 'b') {
        return false;
    }

    static const char *const misc_paths[] = {
        "/dev/block/by-name/misc",
        "/dev/mmcblk0p4",
        NULL
    };
    int fd = -1;
    const char *used_path = NULL;
    for (size_t i = 0; misc_paths[i] != NULL; i++) {
        fd = open(misc_paths[i], O_RDWR | O_CLOEXEC);
        if (fd >= 0) {
            used_path = misc_paths[i];
            break;
        }
    }
    if (fd < 0) {
        a7_logf("HW", "set_next_slot(%c) failed: open misc errno=%d", slot, errno);
        return false;
    }

    uint8_t buf[A7_AVB_AB_DATA_SIZE];
    ssize_t n = pread(fd, buf, sizeof(buf), (off_t)A7_AVB_AB_MISC_OFFSET);
    if (n != (ssize_t)sizeof(buf)) {
        a7_logf("HW", "set_next_slot(%c) failed: pread n=%zd errno=%d", slot, n, errno);
        close(fd);
        return false;
    }

    if (!a7_avb_ab_verify(buf)) {
        a7_logf("HW", "set_next_slot(%c) refused: invalid AvbABData header/CRC", slot);
        close(fd);
        return false;
    }

    if (!a7_avb_ab_set_active(buf, slot)) {
        close(fd);
        return false;
    }

    n = pwrite(fd, buf, sizeof(buf), (off_t)A7_AVB_AB_MISC_OFFSET);
    if (n != (ssize_t)sizeof(buf)) {
        a7_logf("HW", "set_next_slot(%c) failed: pwrite n=%zd errno=%d", slot, n, errno);
        close(fd);
        return false;
    }
    (void)fsync(fd);
    close(fd);

    a7_logf("HW", "set_next_slot(%c) ok on %s a=(%u,%u) b=(%u,%u)",
            slot, used_path ? used_path : "misc",
            (unsigned)buf[8], (unsigned)buf[9],
            (unsigned)buf[12], (unsigned)buf[13]);
    refresh_slot_info();
    return true;
}

static void do_raw_reboot(void) {
    static const char *const reboot_paths[] = {
        "/sbin/reboot",
        "/usr/sbin/reboot",
        NULL
    };
    sync();
    const char *rb = find_exec_path(reboot_paths);
    if (rb && access(rb, X_OK) == 0) {
        char out[128];
        int rc = -1;
        char *argv[] = { (char *)rb, NULL };
        if (run_cmd_capture(argv, out, sizeof(out), 3000, &rc) && rc == 0) {
            return;
        }
    }
    (void)reboot(RB_AUTOBOOT);
}

bool sys_hw_switch_to_stock(void) {
    a7_logf("HW", "switch_to_stock stage2=%d", sys_hw_is_stage2() ? 1 : 0);
    if (sys_hw_is_stage2()) {
        static const char *const ue_paths[] = {
            "/usr/bin/update_engine",
            "/sbin/update_engine",
            NULL
        };
        const char *ue = find_exec_path(ue_paths);
        bool switched = false;
        sync();
        if (ue && access(ue, X_OK) == 0) {
            char out[512];
            int rc = -1;
            char *argv[] = { (char *)ue, (char *)"--misc=other", NULL };
            if (run_cmd_capture(argv, out, sizeof(out), 10000, &rc) && rc == 0) {
                switched = true;
            }
        }
        if (!switched) {
            switched = sys_hw_set_next_slot('a');
        }
        if (!switched) {
            a7_logf("HW", "switch_to_stock failed: could not select slot a");
            return false;
        }

        a7_logf("HW", "switch_to_stock slot switched to A, rebooting");
        do_raw_reboot();
        return true;
    }

    if (access(A7_STAGE1_CTL_PATH, X_OK) != 0) {
        a7_logf("HW", "switch_to_stock failed: a7os-ctl not found");
        return false;
    }
    char *ctl_argv[] = { (char *)A7_STAGE1_CTL_PATH, (char *)"restore", NULL };
    bool ok = spawn_detached(ctl_argv);
    a7_logf("HW", "switch_to_stock stage1 restore ok=%d", ok ? 1 : 0);
    return ok;
}

void sys_hw_reboot(void) {
    a7_logf("HW", "reboot requested stage2=%d", sys_hw_is_stage2() ? 1 : 0);
    if (sys_hw_is_stage2()) {
        /* Keep Slot B active for explicit reboot while normal power-on stays Stock A */
        (void)sys_hw_set_next_slot('b');
    }
    do_raw_reboot();
}

void sys_hw_poweroff(void) {
    a7_logf("HW", "poweroff requested");
    static const char *const poweroff_paths[] = {
        "/sbin/poweroff",
        "/usr/sbin/poweroff",
        NULL
    };
    sync();
    const char *po = find_exec_path(poweroff_paths);
    if (po && access(po, X_OK) == 0) {
        char out[128];
        int rc = -1;
        char *argv[] = { (char *)po, NULL };
        if (run_cmd_capture(argv, out, sizeof(out), 3000, &rc) && rc == 0) {
            return;
        }
    }
    (void)reboot(RB_POWER_OFF);
}
