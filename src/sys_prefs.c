#include "a7os/system.h"
#include "a7os/scanner.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static bool read_line_trimmed(const char *path, char *buf, size_t sz) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        if (buf && sz > 0) buf[0] = '\0';
        return false;
    }
    ssize_t n = read(fd, buf, sz - 1);
    close(fd);
    if (n <= 0) {
        buf[0] = '\0';
        return false;
    }
    buf[n] = '\0';
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' ')) {
        buf[--n] = '\0';
    }
    return n > 0;
}

void a7_sys_probe_caps(a7_hw_caps_t *out) {
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));

    a7_scanner_calib_t calib;
    if (a7_scanner_probe_calib(&calib)) {
        out->has_scanner = true;
        snprintf(out->scanner_dev, sizeof(out->scanner_dev), "%s", calib.video_dev);
    }

    out->has_white_led = (access("/sys/class/leds/white/brightness", W_OK) == 0);
    out->has_rga       = (access("/dev/rga", R_OK | W_OK) == 0);
    out->has_npu       = (access("/dev/rknpu", R_OK | W_OK) == 0);
    out->has_audio_out = (access("/dev/snd/pcmC0D0p", R_OK | W_OK) == 0);
    out->has_audio_in  = (access("/dev/snd/pcmC0D0c", R_OK | W_OK) == 0);
    out->has_rtc       = (access("/dev/rtc0", R_OK) == 0);
    out->has_ipc       = (access(A7OS_IPC_SOCK_PATH, F_OK) == 0);

    if (!read_line_trimmed("/sys/kernel/config/usb_gadget/rockchip/strings/0x409/serialnumber",
                           out->device_sn, sizeof(out->device_sn))) {
        snprintf(out->device_sn, sizeof(out->device_sn), "unknown");
    }
}

void a7_prefs_defaults(a7_prefs_t *out) {
    if (!out) {
        return;
    }
    out->idle_timeout_sec = 60;
    out->anim_enabled = true;
    out->scan_led_default = 40;
    out->last_brightness = 128;
    out->perf_overlay_enabled = false;
    out->perf_overlay_x = 227;
    out->perf_overlay_y = 126;
    out->lockscreen_enabled = false;
    out->power_profile = 0;
}

static int clamp_i(int v, int lo, int hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

bool a7_prefs_parse(const char *text, a7_prefs_t *out) {
    if (!out) {
        return false;
    }
    a7_prefs_defaults(out);
    if (!text) {
        return false;
    }

    bool parsed_any = false;
    const char *p = text;
    while (*p != '\0') {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        while (len > 0 && (p[len - 1] == '\r' || p[len - 1] == ' ' || p[len - 1] == '\t')) {
            len--;
        }
        if (len > 0 && p[0] != '#') {
            const char *eq = (const char *)memchr(p, '=', len);
            if (eq) {
                size_t klen = (size_t)(eq - p);
                const char *vstr = eq + 1;
                size_t vlen = len - klen - 1;
                char vbuf[32];
                if (vlen >= sizeof(vbuf)) vlen = sizeof(vbuf) - 1;
                memcpy(vbuf, vstr, vlen);
                vbuf[vlen] = '\0';

                char *endp = NULL;
                long val = strtol(vbuf, &endp, 10);
                if (endp && endp != vbuf) {
                    if (klen == 16 && memcmp(p, "idle_timeout_sec", 16) == 0) {
                        if (val == 0 || val == 30 || val == 60 || val == 180) {
                            out->idle_timeout_sec = (int)val;
                            parsed_any = true;
                        }
                    } else if (klen == 12 && memcmp(p, "anim_enabled", 12) == 0) {
                        out->anim_enabled = (val != 0);
                        parsed_any = true;
                    } else if (klen == 16 && memcmp(p, "scan_led_default", 16) == 0) {
                        out->scan_led_default = clamp_i((int)val, 0, 255);
                        parsed_any = true;
                    } else if (klen == 15 && memcmp(p, "last_brightness", 15) == 0) {
                        out->last_brightness = clamp_i((int)val, 10, 255);
                        parsed_any = true;
                    } else if (klen == 20 && memcmp(p, "perf_overlay_enabled", 20) == 0) {
                        out->perf_overlay_enabled = (val != 0);
                        parsed_any = true;
                    } else if (klen == 14 && memcmp(p, "perf_overlay_x", 14) == 0) {
                        out->perf_overlay_x = clamp_i((int)val, 0, 639);
                        parsed_any = true;
                    } else if (klen == 14 && memcmp(p, "perf_overlay_y", 14) == 0) {
                        out->perf_overlay_y = clamp_i((int)val, 0, 171);
                        parsed_any = true;
                    } else if (klen == 18 && memcmp(p, "lockscreen_enabled", 18) == 0) {
                        out->lockscreen_enabled = (val != 0);
                        parsed_any = true;
                    } else if (klen == 13 && memcmp(p, "power_profile", 13) == 0) {
                        out->power_profile = clamp_i((int)val, 0, 2);
                        parsed_any = true;
                    }
                }
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
    return parsed_any;
}

int a7_prefs_format(const a7_prefs_t *prefs, char *buf, size_t buf_sz) {
    if (!prefs || !buf || buf_sz == 0) {
        return -1;
    }
    int n = snprintf(buf, buf_sz,
                     "# A7-PenOS preferences\n"
                     "idle_timeout_sec=%d\n"
                     "anim_enabled=%d\n"
                     "scan_led_default=%d\n"
                     "last_brightness=%d\n"
                     "perf_overlay_enabled=%d\n"
                     "perf_overlay_x=%d\n"
                     "perf_overlay_y=%d\n"
                     "lockscreen_enabled=%d\n"
                     "power_profile=%d\n",
                     prefs->idle_timeout_sec,
                     prefs->anim_enabled ? 1 : 0,
                     clamp_i(prefs->scan_led_default, 0, 255),
                     clamp_i(prefs->last_brightness, 10, 255),
                     prefs->perf_overlay_enabled ? 1 : 0,
                     clamp_i(prefs->perf_overlay_x, 0, 639),
                     clamp_i(prefs->perf_overlay_y, 0, 171),
                     prefs->lockscreen_enabled ? 1 : 0,
                     clamp_i(prefs->power_profile, 0, 2));
    if (n < 0 || (size_t)n >= buf_sz) {
        return -1;
    }
    return n;
}

static void prefs_paths(bool is_stage2, char *dir, size_t dsz, char *file, size_t fsz) {
    const char *base = is_stage2 ? "/userdata/a7os" : "/userdisk/a7os/etc";
    snprintf(dir, dsz, "%s", base);
    snprintf(file, fsz, "%s/prefs.conf", base);
}

static void mkdir_p_simple(const char *path) {
    char tmp[160];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p != '\0'; p++) {
        if (*p == '/') {
            *p = '\0';
            (void)mkdir(tmp, 0755);
            *p = '/';
        }
    }
    (void)mkdir(tmp, 0755);
}

bool a7_prefs_load(bool is_stage2, a7_prefs_t *out) {
    if (!out) {
        return false;
    }
    a7_prefs_defaults(out);
    char dir[128], path[160];
    prefs_paths(is_stage2, dir, sizeof(dir), path, sizeof(path));

    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    char buf[512];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) {
        return false;
    }
    buf[n] = '\0';
    return a7_prefs_parse(buf, out);
}

bool a7_prefs_save(bool is_stage2, const a7_prefs_t *prefs) {
    if (!prefs) {
        return false;
    }
    char dir[128], path[160], tmp_path[176];
    prefs_paths(is_stage2, dir, sizeof(dir), path, sizeof(path));
    mkdir_p_simple(dir);
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);

    char buf[512];
    int len = a7_prefs_format(prefs, buf, sizeof(buf));
    if (len <= 0) {
        return false;
    }

    int fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) {
        return false;
    }
    size_t total = (size_t)len;
    size_t written = 0;
    bool write_ok = true;
    while (written < total) {
        ssize_t w = write(fd, buf + written, total - written);
        if (w < 0) {
            if (errno == EINTR) continue;
            write_ok = false;
            break;
        }
        if (w == 0) {
            write_ok = false;
            break;
        }
        written += (size_t)w;
    }
    if (write_ok) (void)fsync(fd);
    if (close(fd) != 0) write_ok = false;
    if (!write_ok || rename(tmp_path, path) != 0) {
        (void)unlink(tmp_path);
        return false;
    }
    return true;
}
