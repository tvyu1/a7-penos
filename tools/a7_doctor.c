/*
 * a7-doctor: Standalone System Health Doctor CLI for A7-PenOS v2.1 (/usr/bin/a7-doctor)
 *
 * Pure C11, zero external library dependencies beyond libc, zero <ctype.h> usage
 * (uses inline ASCII range checks to remain uClibc-ng ABI-safe without __ctype_b_loc).
 *
 * Usage:
 *   a7-doctor [--json] [--quiet] [--help|-h]
 */
#if !defined(_POSIX_C_SOURCE) && !defined(_GNU_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

#define A7_DOCTOR_VERSION        "2.3.0"
#define A7_MAX_CHECKS            24
#define A7_DETAIL_MAX            320
#define A7_MANIFEST_MAX_BYTES    8192u

/* Standard A7-PenOS paths (aligned with include/a7os headers and src/) */
#define A7_PATH_USERDATA         "/userdata"
#define A7_PATH_USERDISK         "/userdisk"
#define A7_PATH_DRM_CARD0        "/dev/dri/card0"
#define A7_PATH_BACKLIGHT_DIR    "/sys/class/backlight"
#define A7_PATH_BACKLIGHT_BRI    "/sys/class/backlight/backlight/brightness"
#define A7_PATH_INPUT_DIR        "/dev/input"
#define A7_PATH_LED_WHITE        "/sys/class/leds/white/brightness"
#define A7_PATH_LEDS_DIR         "/sys/class/leds"
#define A7_PATH_ALSA_PLAYBACK    "/dev/snd/pcmC0D0p"
#define A7_PATH_ALSA_CAPTURE     "/dev/snd/pcmC0D0c"
#define A7_PATH_OCR_LIB_USER     "/userdisk/a7os/lib/libYoudaoStitch.so"
#define A7_PATH_OCR_LIB_OEM      "/oem/usr/lib/libYoudaoStitch.so"
#define A7_PATH_OCR_MODELS_1     "/userdisk/a7os/ocr_models"
#define A7_PATH_OCR_MODELS_2     "/userdisk/a7os/models/ocr"
#define A7_PATH_FONTS_USER       "/userdisk/a7os/fonts"
#define A7_PATH_FONTS_SYS        "/usr/share/fonts"
#define A7_PATH_TLS_BUNDLE_1     "/etc/ssl/certs/ca-certificates.crt"
#define A7_PATH_TLS_BUNDLE_2     "/etc/ssl/cert.pem"
#define A7_PATH_OCR_CONF         "/userdata/a7os/ocr.conf"
#define A7_PATH_ASR_CONF         "/userdata/a7os/asr.conf"
#define A7_PATH_AI_CONF          "/userdata/a7os/ai.conf"
#define A7_PATH_APPS_SYS         "/usr/share/a7os/apps"
#define A7_PATH_APPS_USER        "/userdisk/a7os/apps"
#define A7_PATH_WLAN_OPERSTATE   "/sys/class/net/wlan0/operstate"
#define A7_PATH_RESOLV_CONF      "/etc/resolv.conf"

typedef enum {
    CHK_OK   = 0,
    CHK_WARN = 1,
    CHK_FAIL = 2,
} check_status_t;

typedef struct {
    const char    *id;
    const char    *name;
    check_status_t status;
    char           detail[A7_DETAIL_MAX];
} doctor_check_t;

typedef struct {
    doctor_check_t items[A7_MAX_CHECKS];
    size_t         count;
    size_t         ok_cnt;
    size_t         warn_cnt;
    size_t         fail_cnt;
} doctor_report_t;

/* ---------------- Pure ASCII Helpers (Zero <ctype.h>) ---------------- */

static bool ascii_isspace(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

static bool ascii_isdigit(unsigned char c) {
    return c >= '0' && c <= '9';
}

static unsigned char ascii_tolower(unsigned char c) {
    if (c >= 'A' && c <= 'Z') {
        return (unsigned char)(c - 'A' + 'a');
    }
    return c;
}

static bool ascii_ends_with_ci(const char *str, const char *suffix) {
    size_t slen = strlen(str);
    size_t suflen = strlen(suffix);
    if (slen < suflen) {
        return false;
    }
    const char *tail = str + (slen - suflen);
    for (size_t i = 0; i < suflen; i++) {
        if (ascii_tolower((unsigned char)tail[i]) != ascii_tolower((unsigned char)suffix[i])) {
            return false;
        }
    }
    return true;
}

static void trim_ws(char *s) {
    if (!s) {
        return;
    }
    char *p = s;
    while (*p != '\0' && ascii_isspace((unsigned char)*p)) {
        p++;
    }
    if (p != s) {
        memmove(s, p, strlen(p) + 1u);
    }
    size_t n = strlen(s);
    while (n > 0 && ascii_isspace((unsigned char)s[n - 1])) {
        s[--n] = '\0';
    }
}

/* ---------------- File & Directory Helpers ---------------- */

static ssize_t read_text_file(const char *path, char *buf, size_t buf_sz) {
    if (!path || !buf || buf_sz == 0) {
        return -1;
    }
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        buf[0] = '\0';
        return -1;
    }
    size_t total = 0;
    while (total + 1u < buf_sz) {
        ssize_t n = read(fd, buf + total, buf_sz - 1u - total);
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

static bool is_reg_readable(const char *path, struct stat *out_st) {
    struct stat st;
    if (stat(path, &st) != 0) {
        return false;
    }
    if (!S_ISREG(st.st_mode)) {
        return false;
    }
    if (access(path, R_OK) != 0) {
        return false;
    }
    if (out_st) {
        *out_st = st;
    }
    return true;
}

static bool is_dir_nonempty(const char *path, size_t *out_entries) {
    DIR *d = opendir(path);
    if (!d) {
        if (out_entries) {
            *out_entries = 0;
        }
        return false;
    }
    size_t cnt = 0;
    struct dirent *ent = NULL;
    while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
            continue;
        }
        cnt++;
    }
    closedir(d);
    if (out_entries) {
        *out_entries = cnt;
    }
    return cnt > 0;
}

/* ---------------- Report Management ---------------- */

static void report_add(doctor_report_t *rep,
                       const char *id,
                       const char *name,
                       check_status_t st,
                       const char *detail) {
    if (!rep || rep->count >= A7_MAX_CHECKS) {
        return;
    }
    doctor_check_t *c = &rep->items[rep->count++];
    c->id = id;
    c->name = name;
    c->status = st;
    if (detail) {
        int n = snprintf(c->detail, sizeof(c->detail), "%s", detail);
        (void)n;
    } else {
        c->detail[0] = '\0';
    }
    if (st == CHK_OK) {
        rep->ok_cnt++;
    } else if (st == CHK_WARN) {
        rep->warn_cnt++;
    } else {
        rep->fail_cnt++;
    }
}

static const char *status_str(check_status_t st) {
    switch (st) {
    case CHK_OK:   return "OK";
    case CHK_WARN: return "WARN";
    case CHK_FAIL: return "FAIL";
    default:       return "FAIL";
    }
}

/* ---------------- Check 1: OS & Kernel Version ---------------- */

static void parse_cmdline_boot_info(const char *cmdline,
                                    char *slot_out, size_t slot_sz,
                                    char *root_out, size_t root_sz) {
    snprintf(slot_out, slot_sz, "%s", "unknown");
    root_out[0] = '\0';
    if (!cmdline || cmdline[0] == '\0') {
        return;
    }

    bool has_explicit_slot = false;
    const char *p = cmdline;
    while (*p != '\0') {
        while (*p != '\0' && ascii_isspace((unsigned char)*p)) {
            p++;
        }
        if (*p == '\0') {
            break;
        }
        const char *tok = p;
        while (*p != '\0' && !ascii_isspace((unsigned char)*p)) {
            p++;
        }
        size_t len = (size_t)(p - tok);

        if (len > 24u && memcmp(tok, "androidboot.slot_suffix=", 24u) == 0) {
            const char *val = tok + 24u;
            size_t vlen = len - 24u;
            if (vlen == 2u && memcmp(val, "_a", 2u) == 0) {
                snprintf(slot_out, slot_sz, "%s", "A");
                has_explicit_slot = true;
            } else if (vlen == 2u && memcmp(val, "_b", 2u) == 0) {
                snprintf(slot_out, slot_sz, "%s", "B");
                has_explicit_slot = true;
            } else if (vlen > 0) {
                if (vlen >= slot_sz) {
                    vlen = slot_sz - 1u;
                }
                memcpy(slot_out, val, vlen);
                slot_out[vlen] = '\0';
                has_explicit_slot = true;
            }
        } else if (len > 5u && memcmp(tok, "root=", 5u) == 0) {
            const char *val = tok + 5u;
            size_t vlen = len - 5u;
            size_t cpy = (vlen >= root_sz) ? (root_sz - 1u) : vlen;
            memcpy(root_out, val, cpy);
            root_out[cpy] = '\0';

            if (!has_explicit_slot) {
                if (strcmp(root_out, "/dev/mmcblk0p9") == 0 ||
                    strstr(root_out, "rootfs_a") != NULL ||
                    strstr(root_out, "system_a") != NULL) {
                    snprintf(slot_out, slot_sz, "%s", "A");
                } else if (strcmp(root_out, "/dev/mmcblk0p10") == 0 ||
                           strstr(root_out, "rootfs_b") != NULL ||
                           strstr(root_out, "system_b") != NULL) {
                    snprintf(slot_out, slot_sz, "%s", "B");
                }
            }
        }
    }
}

static void check_os_version(doctor_report_t *rep) {
    struct utsname uts;
    char detail[A7_DETAIL_MAX];

    if (uname(&uts) != 0) {
        snprintf(detail, sizeof(detail), "uname() failed: %s", strerror(errno));
        report_add(rep, "os_version", "OS & Kernel Version", CHK_FAIL, detail);
        return;
    }

    char cmdline[2048];
    char slot[24];
    char root_dev[96];
    if (read_text_file("/proc/cmdline", cmdline, sizeof(cmdline)) > 0) {
        parse_cmdline_boot_info(cmdline, slot, sizeof(slot), root_dev, sizeof(root_dev));
    } else {
        snprintf(slot, sizeof(slot), "%s", "unknown");
        root_dev[0] = '\0';
    }

    if (root_dev[0] != '\0') {
        snprintf(detail, sizeof(detail),
                 "A7-PenOS %s, Linux %.64s (%.32s), slot=%s, root=%.64s",
                 A7_DOCTOR_VERSION, uts.release, uts.machine, slot, root_dev);
    } else {
        snprintf(detail, sizeof(detail),
                 "A7-PenOS %s, Linux %.64s (%.32s), slot=%s",
                 A7_DOCTOR_VERSION, uts.release, uts.machine, slot);
    }
    report_add(rep, "os_version", "OS & Kernel Version", CHK_OK, detail);
}

/* ---------------- Check 2: Memory (/proc/meminfo) ---------------- */

static bool parse_meminfo_kb(const char *text, const char *key, uint64_t *out_kb) {
    size_t klen = strlen(key);
    const char *p = text;
    while (*p != '\0') {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        if (len >= klen && memcmp(p, key, klen) == 0) {
            const char *cur = p + klen;
            const char *end = p + len;
            while (cur < end && (*cur == ' ' || *cur == '\t')) {
                cur++;
            }
            if (cur < end && ascii_isdigit((unsigned char)*cur)) {
                char *next = NULL;
                unsigned long long val = strtoull(cur, &next, 10);
                if (next && next != cur) {
                    *out_kb = (uint64_t)val;
                    return true;
                }
            }
        }
        if (!nl) {
            break;
        }
        p = nl + 1;
    }
    return false;
}

static void check_memory(doctor_report_t *rep) {
    char detail[A7_DETAIL_MAX];
    const size_t buf_sz = 4096u;
    char *buf = (char *)malloc(buf_sz);
    if (!buf) {
        snprintf(detail, sizeof(detail), "out of memory reading /proc/meminfo");
        report_add(rep, "memory", "System Memory", CHK_FAIL, detail);
        return;
    }

    if (read_text_file("/proc/meminfo", buf, buf_sz) <= 0) {
        int err = errno;
        free(buf);
        snprintf(detail, sizeof(detail), "failed to read /proc/meminfo (%s)", strerror(err));
        report_add(rep, "memory", "System Memory", CHK_FAIL, detail);
        return;
    }

    uint64_t mem_total = 0;
    uint64_t mem_avail = 0;
    uint64_t swap_total = 0;
    bool has_total = parse_meminfo_kb(buf, "MemTotal:", &mem_total);
    bool has_avail = parse_meminfo_kb(buf, "MemAvailable:", &mem_avail);
    if (!has_avail) {
        has_avail = parse_meminfo_kb(buf, "MemFree:", &mem_avail);
    }
    (void)parse_meminfo_kb(buf, "SwapTotal:", &swap_total);
    free(buf);

    if (!has_total || !has_avail || mem_total == 0) {
        snprintf(detail, sizeof(detail), "incomplete /proc/meminfo metrics");
        report_add(rep, "memory", "System Memory", CHK_FAIL, detail);
        return;
    }

    double total_mib = (double)mem_total / 1024.0;
    double avail_mib = (double)mem_avail / 1024.0;
    double swap_mib  = (double)swap_total / 1024.0;

    check_status_t st = CHK_OK;
    if (mem_avail < 8u * 1024u) {
        st = CHK_FAIL;
    } else if (mem_avail < 16u * 1024u) {
        st = CHK_WARN;
    }

    snprintf(detail, sizeof(detail),
             "MemAvailable=%.1f MiB / MemTotal=%.1f MiB, SwapTotal=%.1f MiB%s",
             avail_mib, total_mib, swap_mib,
             (st == CHK_FAIL) ? " (< 8 MiB critical)" :
             (st == CHK_WARN) ? " (< 16 MiB low)" : "");
    report_add(rep, "memory", "System Memory", st, detail);
}

/* ---------------- Checks 3 & 4: Storage Partitions ---------------- */

static void check_storage_mount(doctor_report_t *rep,
                                const char *id,
                                const char *name,
                                const char *mount_path,
                                double warn_pct,
                                double fail_pct,
                                check_status_t missing_status) {
    struct statvfs sv;
    char detail[A7_DETAIL_MAX];

    if (statvfs(mount_path, &sv) != 0) {
        snprintf(detail, sizeof(detail), "%s inaccessible (%s)", mount_path, strerror(errno));
        report_add(rep, id, name, missing_status, detail);
        return;
    }

    uint64_t bsize = (sv.f_frsize > 0) ? (uint64_t)sv.f_frsize : (uint64_t)sv.f_bsize;
    uint64_t total_bytes = (uint64_t)sv.f_blocks * bsize;
    uint64_t avail_bytes = (uint64_t)sv.f_bavail * bsize;
    uint64_t free_bytes  = (uint64_t)sv.f_bfree  * bsize;

    if (total_bytes == 0) {
        snprintf(detail, sizeof(detail), "%s reports 0 total bytes", mount_path);
        report_add(rep, id, name, CHK_WARN, detail);
        return;
    }

    uint64_t used_bytes = (total_bytes > free_bytes) ? (total_bytes - free_bytes) : 0u;
    double free_mib  = (double)avail_bytes / (1024.0 * 1024.0);
    double total_mib = (double)total_bytes / (1024.0 * 1024.0);
    double used_pct  = ((double)used_bytes * 100.0) / (double)total_bytes;

    check_status_t st = CHK_OK;
    if (fail_pct > 0.0 && used_pct > fail_pct) {
        st = CHK_FAIL;
    } else if (warn_pct > 0.0 && used_pct > warn_pct) {
        st = CHK_WARN;
    }

    snprintf(detail, sizeof(detail),
             "%s: %.1f MiB free / %.1f MiB total (%.1f%% used)",
             mount_path, free_mib, total_mib, used_pct);
    report_add(rep, id, name, st, detail);
}

/* ---------------- Check 5: Display DRM & Backlight ---------------- */

static void check_display_drm(doctor_report_t *rep) {
    bool has_drm = (access(A7_PATH_DRM_CARD0, F_OK) == 0);
    size_t bl_count = 0;
    bool has_bl = is_dir_nonempty(A7_PATH_BACKLIGHT_DIR, &bl_count);

    char bri_buf[32];
    bool has_bri = false;
    if (read_text_file(A7_PATH_BACKLIGHT_BRI, bri_buf, sizeof(bri_buf)) > 0) {
        trim_ws(bri_buf);
        has_bri = (bri_buf[0] != '\0');
    }

    check_status_t st = CHK_OK;
    if (!has_drm) {
        st = CHK_FAIL;
    } else if (!has_bl) {
        st = CHK_WARN;
    }

    char detail[A7_DETAIL_MAX];
    if (has_bri) {
        snprintf(detail, sizeof(detail),
                 "%s=%s, %s=%zu device(s) (brightness=%s)",
                 A7_PATH_DRM_CARD0, has_drm ? "present" : "missing",
                 A7_PATH_BACKLIGHT_DIR, bl_count, bri_buf);
    } else {
        snprintf(detail, sizeof(detail),
                 "%s=%s, %s=%zu device(s)",
                 A7_PATH_DRM_CARD0, has_drm ? "present" : "missing",
                 A7_PATH_BACKLIGHT_DIR, bl_count);
    }
    report_add(rep, "display_drm", "Display DRM & Backlight", st, detail);
}

/* ---------------- Check 6: Input Touch / Key Events ---------------- */

static void check_input_touch(doctor_report_t *rep) {
    DIR *d = opendir(A7_PATH_INPUT_DIR);
    char detail[A7_DETAIL_MAX];

    if (!d) {
        snprintf(detail, sizeof(detail), "%s inaccessible (%s)", A7_PATH_INPUT_DIR, strerror(errno));
        report_add(rep, "input_touch", "Touch & Key Input", CHK_FAIL, detail);
        return;
    }

    size_t total_ev = 0;
    size_t readable_ev = 0;
    struct dirent *ent = NULL;
    while ((ent = readdir(d)) != NULL) {
        if (strncmp(ent->d_name, "event", 5u) == 0 &&
            ascii_isdigit((unsigned char)ent->d_name[5])) {
            total_ev++;
            char ev_path[280];
            int n = snprintf(ev_path, sizeof(ev_path), "%s/%s", A7_PATH_INPUT_DIR, ent->d_name);
            if (n > 0 && (size_t)n < sizeof(ev_path) && access(ev_path, R_OK) == 0) {
                readable_ev++;
            }
        }
    }
    closedir(d);

    check_status_t st = CHK_OK;
    if (total_ev == 0) {
        st = CHK_FAIL;
        snprintf(detail, sizeof(detail), "no /dev/input/event* devices found");
    } else if (readable_ev == 0) {
        st = CHK_WARN;
        snprintf(detail, sizeof(detail),
                 "%zu /dev/input/event* device(s) found, 0 readable (check permissions)",
                 total_ev);
    } else {
        snprintf(detail, sizeof(detail),
                 "%zu /dev/input/event* device(s) found (%zu readable)",
                 total_ev, readable_ev);
    }
    report_add(rep, "input_touch", "Touch & Key Input", st, detail);
}

/* ---------------- Check 7: Scanner V4L2 & LED ---------------- */

static void check_scanner_hw(doctor_report_t *rep) {
    char videos[64];
    videos[0] = '\0';
    size_t video_cnt = 0;

    for (int i = 0; i <= 2; i++) {
        char vpath[32];
        snprintf(vpath, sizeof(vpath), "/dev/video%d", i);
        if (access(vpath, F_OK) == 0) {
            size_t cur = strlen(videos);
            snprintf(videos + cur, sizeof(videos) - cur, "%s%s",
                     (video_cnt > 0) ? "," : "", vpath);
            video_cnt++;
        }
    }

    bool has_white_led = (access(A7_PATH_LED_WHITE, F_OK) == 0);
    size_t leds_cnt = 0;
    bool has_any_led = has_white_led || is_dir_nonempty(A7_PATH_LEDS_DIR, &leds_cnt);

    check_status_t st = (video_cnt > 0 && has_any_led) ? CHK_OK : CHK_WARN;
    char detail[A7_DETAIL_MAX];
    snprintf(detail, sizeof(detail),
             "v4l2=%s, led=%s",
             (video_cnt > 0) ? videos : "none (/dev/video0..2 missing)",
             has_white_led ? A7_PATH_LED_WHITE :
             has_any_led   ? "/sys/class/leds (present, no white)" : "missing");
    report_add(rep, "scanner_hw", "Scanner V4L2 & LED", st, detail);
}

/* ---------------- Check 8: Audio ALSA PCM ---------------- */

static void check_audio_alsa(doctor_report_t *rep) {
    bool has_play = (access(A7_PATH_ALSA_PLAYBACK, F_OK) == 0);
    bool has_cap  = (access(A7_PATH_ALSA_CAPTURE, F_OK) == 0);

    check_status_t st = (has_play && has_cap) ? CHK_OK : CHK_WARN;
    char detail[A7_DETAIL_MAX];
    snprintf(detail, sizeof(detail),
             "playback(%s)=%s, capture(%s)=%s",
             A7_PATH_ALSA_PLAYBACK, has_play ? "present" : "missing",
             A7_PATH_ALSA_CAPTURE,  has_cap  ? "present" : "missing");
    report_add(rep, "audio_alsa", "Audio ALSA PCM", st, detail);
}

/* ---------------- Check 9: NPU & OCR Engine ---------------- */

static void check_npu_ocr(doctor_report_t *rep) {
    const char *lib_found = NULL;
    if (is_reg_readable(A7_PATH_OCR_LIB_USER, NULL)) {
        lib_found = A7_PATH_OCR_LIB_USER;
    } else if (is_reg_readable(A7_PATH_OCR_LIB_OEM, NULL)) {
        lib_found = A7_PATH_OCR_LIB_OEM;
    }

    const char *model_found = NULL;
    size_t model_entries = 0;
    if (is_dir_nonempty(A7_PATH_OCR_MODELS_1, &model_entries)) {
        model_found = A7_PATH_OCR_MODELS_1;
    } else if (is_dir_nonempty(A7_PATH_OCR_MODELS_2, &model_entries)) {
        model_found = A7_PATH_OCR_MODELS_2;
    }

    bool has_rknpu = (access("/dev/rknpu", F_OK) == 0);
    check_status_t st = (lib_found && model_found) ? CHK_OK : CHK_WARN;

    char detail[A7_DETAIL_MAX];
    snprintf(detail, sizeof(detail),
             "lib=%s, models=%s (%zu files), rknpu=%s",
             lib_found ? lib_found : "missing (libYoudaoStitch.so)",
             model_found ? model_found : "missing",
             model_entries,
             has_rknpu ? "present" : "absent");
    report_add(rep, "npu_ocr", "NPU & OCR Engine", st, detail);
}

/* ---------------- Check 10: System Fonts ---------------- */

static size_t count_fonts_in_dir(const char *dir_path, int depth,
                                 char *first_name, size_t first_sz) {
    if (depth > 2) {
        return 0;
    }
    DIR *d = opendir(dir_path);
    if (!d) {
        return 0;
    }

    size_t cnt = 0;
    struct dirent *ent = NULL;
    while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
            continue;
        }
        char full[512];
        int n = snprintf(full, sizeof(full), "%s/%s", dir_path, ent->d_name);
        if (n <= 0 || (size_t)n >= sizeof(full)) {
            continue;
        }
        struct stat st;
        if (stat(full, &st) != 0) {
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            cnt += count_fonts_in_dir(full, depth + 1, first_name, first_sz);
        } else if (S_ISREG(st.st_mode)) {
            if (ascii_ends_with_ci(ent->d_name, ".ttf") ||
                ascii_ends_with_ci(ent->d_name, ".ttc") ||
                ascii_ends_with_ci(ent->d_name, ".otf")) {
                if (first_name && first_sz > 0 && first_name[0] == '\0') {
                    size_t dlen = strlen(ent->d_name);
                    if (dlen >= first_sz) {
                        dlen = first_sz - 1u;
                    }
                    memcpy(first_name, ent->d_name, dlen);
                    first_name[dlen] = '\0';
                }
                cnt++;
            }
        }
    }
    closedir(d);
    return cnt;
}

static void check_fonts(doctor_report_t *rep) {
    char sample[96];
    sample[0] = '\0';

    size_t n_user = count_fonts_in_dir(A7_PATH_FONTS_USER, 0, sample, sizeof(sample));
    size_t n_sys  = count_fonts_in_dir(A7_PATH_FONTS_SYS, 0, sample, sizeof(sample));
    size_t total  = n_user + n_sys;

    check_status_t st = (total > 0) ? CHK_OK : CHK_WARN;
    char detail[A7_DETAIL_MAX];
    if (total > 0) {
        snprintf(detail, sizeof(detail),
                 "%zu font(s) found (userdisk=%zu, system=%zu, e.g. %.64s)",
                 total, n_user, n_sys, sample);
    } else {
        snprintf(detail, sizeof(detail),
                 "no .ttf/.ttc/.otf fonts found in %s or %s",
                 A7_PATH_FONTS_USER, A7_PATH_FONTS_SYS);
    }
    report_add(rep, "fonts", "System Fonts", st, detail);
}

/* ---------------- Check 11: TLS CA Certificates ---------------- */

static void check_tls_certs(doctor_report_t *rep) {
    struct stat st;
    const char *found = NULL;

    if (is_reg_readable(A7_PATH_TLS_BUNDLE_1, &st) && st.st_size > 0) {
        found = A7_PATH_TLS_BUNDLE_1;
    } else if (is_reg_readable(A7_PATH_TLS_BUNDLE_2, &st) && st.st_size > 0) {
        found = A7_PATH_TLS_BUNDLE_2;
    }

    char detail[A7_DETAIL_MAX];
    if (found) {
        snprintf(detail, sizeof(detail), "%s (%llu KiB)",
                 found, (unsigned long long)((st.st_size + 1023) / 1024));
        report_add(rep, "tls_certs", "TLS CA Certificates", CHK_OK, detail);
    } else {
        snprintf(detail, sizeof(detail),
                 "missing CA bundle (%s or %s); HTTPS requests may fail",
                 A7_PATH_TLS_BUNDLE_1, A7_PATH_TLS_BUNDLE_2);
        report_add(rep, "tls_certs", "TLS CA Certificates", CHK_WARN, detail);
    }
}

/* ---------------- Checks 12 & 13: OCR / ASR Config ---------------- */

static bool extract_kv_field(const char *text, const char *key_name,
                             char *out, size_t out_sz) {
    out[0] = '\0';
    const char *p = text;
    while (*p != '\0') {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        char line[512];
        if (len >= sizeof(line)) {
            len = sizeof(line) - 1u;
        }
        memcpy(line, p, len);
        line[len] = '\0';
        trim_ws(line);

        if (line[0] != '\0' && line[0] != '#' && line[0] != ';') {
            char *eq = strchr(line, '=');
            if (eq) {
                *eq = '\0';
                char *k = line;
                char *v = eq + 1;
                trim_ws(k);
                trim_ws(v);
                if (strcmp(k, key_name) == 0) {
                    snprintf(out, out_sz, "%s", v);
                    return true;
                }
            }
        }
        if (!nl) {
            break;
        }
        p = nl + 1;
    }
    return false;
}

static void check_simple_conf(doctor_report_t *rep,
                              const char *id,
                              const char *name,
                              const char *path) {
    char detail[A7_DETAIL_MAX];

    if (!is_reg_readable(path, NULL)) {
        snprintf(detail, sizeof(detail), "%s missing or unreadable", path);
        report_add(rep, id, name, CHK_WARN, detail);
        return;
    }

    const size_t buf_sz = 4096u;
    char *buf = (char *)malloc(buf_sz);
    if (!buf) {
        snprintf(detail, sizeof(detail), "%s out of memory", path);
        report_add(rep, id, name, CHK_WARN, detail);
        return;
    }

    if (read_text_file(path, buf, buf_sz) < 0) {
        free(buf);
        snprintf(detail, sizeof(detail), "%s missing or unreadable", path);
        report_add(rep, id, name, CHK_WARN, detail);
        return;
    }

    char provider[64];
    bool has_provider = extract_kv_field(buf, "provider", provider, sizeof(provider)) &&
                        provider[0] != '\0';
    free(buf);

    if (has_provider) {
        snprintf(detail, sizeof(detail), "%s readable (provider=%.48s)", path, provider);
    } else {
        snprintf(detail, sizeof(detail), "%s readable", path);
    }
    report_add(rep, id, name, CHK_OK, detail);
}

/* ---------------- Check 14: AI Config & Secret Permissions ---------------- */

static bool is_local_lan_url(const char *url) {
    if (!url || url[0] == '\0') {
        return false;
    }
    if (strncmp(url, "http://127.", 11u) == 0 ||
        strncmp(url, "http://localhost", 16u) == 0 ||
        strncmp(url, "http://192.168.", 15u) == 0 ||
        strncmp(url, "http://10.", 10u) == 0) {
        return true;
    }
    if (strncmp(url, "http://172.", 11u) == 0) {
        const char *q = url + 11;
        if (q[0] >= '1' && q[0] <= '3' && q[1] >= '0' && q[1] <= '9' && q[2] == '.') {
            int oct = (q[0] - '0') * 10 + (q[1] - '0');
            return oct >= 16 && oct <= 31;
        }
    }
    return false;
}

static void secure_zero(void *p, size_t n) {
    volatile unsigned char *v = (volatile unsigned char *)p;
    while (n--) {
        *v++ = 0;
    }
}

static void check_config_ai(doctor_report_t *rep) {
    struct stat st;
    char detail[A7_DETAIL_MAX];

    if (stat(A7_PATH_AI_CONF, &st) != 0) {
        snprintf(detail, sizeof(detail), "%s not found", A7_PATH_AI_CONF);
        report_add(rep, "config_ai", "AI Configuration", CHK_WARN, detail);
        return;
    }
    if (!S_ISREG(st.st_mode) || access(A7_PATH_AI_CONF, R_OK) != 0) {
        snprintf(detail, sizeof(detail), "%s unreadable", A7_PATH_AI_CONF);
        report_add(rep, "config_ai", "AI Configuration", CHK_WARN, detail);
        return;
    }

    unsigned int perm = (unsigned int)(st.st_mode & 0777u);
    bool insecure_perm = ((st.st_mode & 0077u) != 0);

    const size_t buf_sz = 4096u;
    char *buf = (char *)malloc(buf_sz);
    if (!buf) {
        snprintf(detail, sizeof(detail), "%s out of memory", A7_PATH_AI_CONF);
        report_add(rep, "config_ai", "AI Configuration", CHK_WARN, detail);
        return;
    }

    if (read_text_file(A7_PATH_AI_CONF, buf, buf_sz) < 0) {
        int err = errno;
        secure_zero(buf, buf_sz);
        free(buf);
        snprintf(detail, sizeof(detail), "%s failed to read (%s)", A7_PATH_AI_CONF, strerror(err));
        report_add(rep, "config_ai", "AI Configuration", CHK_WARN, detail);
        return;
    }

    /* Check presence of api_key without ever copying/printing its secret value */
    bool has_api_key = false;
    char base_url[256];
    base_url[0] = '\0';
    char model[96];
    model[0] = '\0';

    const char *p = buf;
    while (*p != '\0') {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        char line[512];
        if (len >= sizeof(line)) {
            len = sizeof(line) - 1u;
        }
        memcpy(line, p, len);
        line[len] = '\0';
        trim_ws(line);

        if (line[0] != '\0' && line[0] != '#' && line[0] != ';') {
            char *eq = strchr(line, '=');
            if (eq) {
                *eq = '\0';
                char *k = line;
                char *v = eq + 1;
                trim_ws(k);
                trim_ws(v);
                if (strcmp(k, "api_key") == 0) {
                    has_api_key = (v[0] != '\0');
                } else if (strcmp(k, "base_url") == 0 || strcmp(k, "url") == 0) {
                    snprintf(base_url, sizeof(base_url), "%s", v);
                } else if (strcmp(k, "model") == 0) {
                    snprintf(model, sizeof(model), "%s", v);
                }
            }
        }
        secure_zero(line, sizeof(line));
        if (!nl) {
            break;
        }
        p = nl + 1;
    }
    secure_zero(buf, buf_sz);
    free(buf);

    bool local_lan = is_local_lan_url(base_url);
    bool configured = has_api_key || local_lan;

    const char *auth_desc = has_api_key ? "api_key=configured" :
                            local_lan   ? "local_lan_url=configured" :
                                          "unconfigured (no api_key or local LAN base_url)";

    check_status_t chk_st = CHK_OK;
    if (insecure_perm || !configured) {
        chk_st = CHK_WARN;
    }

    if (insecure_perm) {
        snprintf(detail, sizeof(detail),
                 "mode=%04o (INSECURE: group/world accessible, run chmod 600), %s%s%.48s",
                 perm, auth_desc,
                 (model[0] != '\0') ? ", model=" : "", model);
    } else {
        snprintf(detail, sizeof(detail),
                 "mode=%04o, %s%s%.48s",
                 perm, auth_desc,
                 (model[0] != '\0') ? ", model=" : "", model);
    }
    report_add(rep, "config_ai", "AI Configuration", chk_st, detail);
}

/* ---------------- Check 15: Apps Registry (app.json) ---------------- */

static void json_skip_ws(const char **pp) {
    const char *p = *pp;
    while (*p != '\0' && ascii_isspace((unsigned char)*p)) {
        p++;
    }
    *pp = p;
}

static bool json_parse_str(const char **pp, char *out, size_t out_sz) {
    const char *p = *pp;
    if (*p != '"') {
        return false;
    }
    p++;
    size_t pos = 0;
    while (*p != '\0' && *p != '"') {
        unsigned char c = (unsigned char)*p;
        if (c < 0x20u) {
            return false;
        }
        if (c == '\\') {
            p++;
            if (*p == '\0') {
                return false;
            }
            char esc = *p++;
            if (esc == 'u') {
                for (int i = 0; i < 4; i++) {
                    unsigned char h = (unsigned char)p[i];
                    bool is_hex = (h >= '0' && h <= '9') ||
                                  (h >= 'a' && h <= 'f') ||
                                  (h >= 'A' && h <= 'F');
                    if (!is_hex) {
                        return false;
                    }
                }
                p += 4;
                if (out && pos + 1u < out_sz) {
                    out[pos++] = '?';
                }
            } else {
                if (out && pos + 1u < out_sz) {
                    out[pos++] = esc;
                }
            }
        } else {
            if (out && pos + 1u < out_sz) {
                out[pos++] = (char)c;
            }
            p++;
        }
    }
    if (*p != '"') {
        return false;
    }
    if (out && out_sz > 0) {
        out[pos] = '\0';
    }
    *pp = p + 1;
    return true;
}

static bool json_skip_val(const char **pp, int depth) {
    if (depth > 12) {
        return false;
    }
    json_skip_ws(pp);
    const char *p = *pp;
    if (*p == '"') {
        return json_parse_str(pp, NULL, 0);
    }
    if (*p == '{') {
        (*pp)++;
        json_skip_ws(pp);
        if (**pp == '}') {
            (*pp)++;
            return true;
        }
        for (;;) {
            json_skip_ws(pp);
            if (!json_parse_str(pp, NULL, 0)) return false;
            json_skip_ws(pp);
            if (**pp != ':') return false;
            (*pp)++;
            if (!json_skip_val(pp, depth + 1)) return false;
            json_skip_ws(pp);
            if (**pp == ',') {
                (*pp)++;
                continue;
            }
            if (**pp == '}') {
                (*pp)++;
                return true;
            }
            return false;
        }
    }
    if (*p == '[') {
        (*pp)++;
        json_skip_ws(pp);
        if (**pp == ']') {
            (*pp)++;
            return true;
        }
        for (;;) {
            if (!json_skip_val(pp, depth + 1)) return false;
            json_skip_ws(pp);
            if (**pp == ',') {
                (*pp)++;
                continue;
            }
            if (**pp == ']') {
                (*pp)++;
                return true;
            }
            return false;
        }
    }
    if (strncmp(p, "true", 4u) == 0) {
        char nx = p[4];
        if (nx != '\0' && nx != ',' && nx != '}' && nx != ']' && !ascii_isspace((unsigned char)nx)) return false;
        *pp = p + 4;
        return true;
    }
    if (strncmp(p, "false", 5u) == 0) {
        char nx = p[5];
        if (nx != '\0' && nx != ',' && nx != '}' && nx != ']' && !ascii_isspace((unsigned char)nx)) return false;
        *pp = p + 5;
        return true;
    }
    if (strncmp(p, "null", 4u) == 0) {
        char nx = p[4];
        if (nx != '\0' && nx != ',' && nx != '}' && nx != ']' && !ascii_isspace((unsigned char)nx)) return false;
        *pp = p + 4;
        return true;
    }
    if (*p == '-' || ascii_isdigit((unsigned char)*p)) {
        char *endp = NULL;
        (void)strtod(p, &endp);
        if (!endp || endp == p) {
            return false;
        }
        *pp = endp;
        return true;
    }
    return false;
}

static bool validate_app_manifest(const char *json_text) {
    if (!json_text || json_text[0] == '\0') {
        return false;
    }
    const char *p = json_text;
    json_skip_ws(&p);
    if (*p != '{') {
        return false;
    }
    p++;

    bool has_id = false;
    bool has_name = false;
    bool has_exec = false;

    json_skip_ws(&p);
    if (*p != '}') {
        for (;;) {
            char key[64];
            json_skip_ws(&p);
            if (!json_parse_str(&p, key, sizeof(key))) {
                return false;
            }
            json_skip_ws(&p);
            if (*p != ':') {
                return false;
            }
            p++;
            json_skip_ws(&p);

            if (strcmp(key, "id") == 0) {
                char val[96];
                if (!json_parse_str(&p, val, sizeof(val))) return false;
                if (val[0] != '\0') has_id = true;
            } else if (strcmp(key, "name") == 0) {
                char val[96];
                if (!json_parse_str(&p, val, sizeof(val))) return false;
                if (val[0] != '\0') has_name = true;
            } else if (strcmp(key, "exec") == 0) {
                char val[256];
                if (!json_parse_str(&p, val, sizeof(val))) return false;
                if (val[0] == '/' && strstr(val, "..") == NULL) has_exec = true;
            } else {
                if (!json_skip_val(&p, 0)) return false;
            }

            json_skip_ws(&p);
            if (*p == ',') {
                p++;
                continue;
            }
            if (*p == '}') {
                p++;
                break;
            }
            return false;
        }
    } else {
        p++;
    }

    json_skip_ws(&p);
    if (*p != '\0') {
        return false;
    }
    return has_id && has_name && has_exec;
}

static void scan_apps_dir(const char *dir_path, size_t *valid_out, size_t *invalid_out) {
    DIR *d = opendir(dir_path);
    if (!d) {
        return;
    }
    char *json_buf = (char *)malloc(A7_MANIFEST_MAX_BYTES + 1u);
    if (!json_buf) {
        closedir(d);
        return;
    }
    struct dirent *ent = NULL;
    while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
            continue;
        }
        char sub[512];
        int n = snprintf(sub, sizeof(sub), "%s/%s", dir_path, ent->d_name);
        if (n <= 0 || (size_t)n >= sizeof(sub)) {
            continue;
        }
        struct stat st;
        if (stat(sub, &st) != 0 || !S_ISDIR(st.st_mode)) {
            continue;
        }
        char manifest_path[544];
        n = snprintf(manifest_path, sizeof(manifest_path), "%s/app.json", sub);
        if (n <= 0 || (size_t)n >= sizeof(manifest_path)) {
            continue;
        }
        if (access(manifest_path, F_OK) != 0) {
            continue;
        }
        if (read_text_file(manifest_path, json_buf, A7_MANIFEST_MAX_BYTES + 1u) > 0 &&
            validate_app_manifest(json_buf)) {
            (*valid_out)++;
        } else {
            (*invalid_out)++;
        }
    }
    free(json_buf);
    closedir(d);
}

static void check_apps_registry(doctor_report_t *rep) {
    size_t sys_valid = 0, sys_invalid = 0;
    size_t usr_valid = 0, usr_invalid = 0;

    scan_apps_dir(A7_PATH_APPS_SYS, &sys_valid, &sys_invalid);
    scan_apps_dir(A7_PATH_APPS_USER, &usr_valid, &usr_invalid);

    size_t total_valid = sys_valid + usr_valid;
    size_t total_invalid = sys_invalid + usr_invalid;

    check_status_t st = (total_valid > 0 && total_invalid == 0) ? CHK_OK : CHK_WARN;
    char detail[A7_DETAIL_MAX];
    if (total_invalid > 0) {
        snprintf(detail, sizeof(detail),
                 "%zu valid app(s) (system=%zu, userdisk=%zu), %zu invalid app.json",
                 total_valid, sys_valid, usr_valid, total_invalid);
    } else if (total_valid > 0) {
        snprintf(detail, sizeof(detail),
                 "%zu valid app(s) (system=%zu, userdisk=%zu)",
                 total_valid, sys_valid, usr_valid);
    } else {
        snprintf(detail, sizeof(detail),
                 "0 valid app.json manifests in %s or %s",
                 A7_PATH_APPS_SYS, A7_PATH_APPS_USER);
    }
    report_add(rep, "apps_registry", "Installed Apps Registry", st, detail);
}

/* ---------------- Check 16: Wi-Fi & DNS ---------------- */

static void check_network_wifi(doctor_report_t *rep) {
    char operstate[64];
    bool has_wlan = false;
    if (read_text_file(A7_PATH_WLAN_OPERSTATE, operstate, sizeof(operstate)) > 0) {
        trim_ws(operstate);
        has_wlan = (operstate[0] != '\0');
    } else {
        snprintf(operstate, sizeof(operstate), "%s", "missing");
    }

    char resolv_buf[2048];
    bool has_resolv = false;
    size_t ns_count = 0;
    if (read_text_file(A7_PATH_RESOLV_CONF, resolv_buf, sizeof(resolv_buf)) > 0) {
        has_resolv = true;
        const char *p = resolv_buf;
        while (*p != '\0') {
            const char *nl = strchr(p, '\n');
            size_t len = nl ? (size_t)(nl - p) : strlen(p);
            char line[256];
            if (len >= sizeof(line)) {
                len = sizeof(line) - 1u;
            }
            memcpy(line, p, len);
            line[len] = '\0';
            trim_ws(line);
            if (strncmp(line, "nameserver", 10u) == 0 &&
                (line[10] == ' ' || line[10] == '\t')) {
                ns_count++;
            }
            if (!nl) {
                break;
            }
            p = nl + 1;
        }
    }

    bool wlan_up = has_wlan && (strcmp(operstate, "up") == 0);
    check_status_t st = (wlan_up && ns_count > 0) ? CHK_OK : CHK_WARN;

    char detail[A7_DETAIL_MAX];
    snprintf(detail, sizeof(detail),
             "wlan0=%s, %s=%s (%zu nameserver(s))",
             operstate, A7_PATH_RESOLV_CONF,
             has_resolv ? "readable" : "missing", ns_count);
    report_add(rep, "network_wifi", "Wi-Fi & DNS", st, detail);
}

/* ---------------- Check 17: System Clock / RTC ---------------- */

static void check_clock_time(doctor_report_t *rep) {
    time_t now = time(NULL);
    struct tm tm_utc;
    char detail[A7_DETAIL_MAX];

    if (now == (time_t)-1 || gmtime_r(&now, &tm_utc) == NULL) {
        snprintf(detail, sizeof(detail), "failed to read system clock");
        report_add(rep, "clock_time", "System Clock / RTC", CHK_FAIL, detail);
        return;
    }

    int year = tm_utc.tm_year + 1900;
    if (year < 2025) {
        snprintf(detail, sizeof(detail),
                 "%04d-%02d-%02d %02d:%02d:%02d UTC (year < 2025, RTC unsynced; run a7-timesync.sh)",
                 year, tm_utc.tm_mon + 1, tm_utc.tm_mday,
                 tm_utc.tm_hour, tm_utc.tm_min, tm_utc.tm_sec);
        report_add(rep, "clock_time", "System Clock / RTC", CHK_WARN, detail);
    } else {
        snprintf(detail, sizeof(detail),
                 "%04d-%02d-%02d %02d:%02d:%02d UTC",
                 year, tm_utc.tm_mon + 1, tm_utc.tm_mday,
                 tm_utc.tm_hour, tm_utc.tm_min, tm_utc.tm_sec);
        report_add(rep, "clock_time", "System Clock / RTC", CHK_OK, detail);
    }
}

/* ---------------- Output Formatting ---------------- */

static void print_json_escaped(const char *s) {
    fputc('"', stdout);
    if (s) {
        for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; p++) {
            unsigned char c = *p;
            switch (c) {
            case '"':  fputs("\\\"", stdout); break;
            case '\\': fputs("\\\\", stdout); break;
            case '\b': fputs("\\b", stdout);  break;
            case '\f': fputs("\\f", stdout);  break;
            case '\n': fputs("\\n", stdout);  break;
            case '\r': fputs("\\r", stdout);  break;
            case '\t': fputs("\\t", stdout);  break;
            default:
                if (c < 0x20u) {
                    printf("\\u%04x", (unsigned int)c);
                } else {
                    fputc((int)c, stdout);
                }
                break;
            }
        }
    }
    fputc('"', stdout);
}

static void print_report_json(const doctor_report_t *rep) {
    printf("{\"version\":");
    print_json_escaped(A7_DOCTOR_VERSION);
    printf(",\"summary\":{\"ok\":%zu,\"warn\":%zu,\"fail\":%zu},\"checks\":[",
           rep->ok_cnt, rep->warn_cnt, rep->fail_cnt);

    for (size_t i = 0; i < rep->count; i++) {
        const doctor_check_t *c = &rep->items[i];
        if (i > 0) {
            fputc(',', stdout);
        }
        printf("{\"id\":");
        print_json_escaped(c->id);
        printf(",\"name\":");
        print_json_escaped(c->name);
        printf(",\"status\":");
        print_json_escaped(status_str(c->status));
        printf(",\"detail\":");
        print_json_escaped(c->detail);
        fputc('}', stdout);
    }
    printf("]}\n");
}

static void print_report_text(const doctor_report_t *rep) {
    bool use_color = (isatty(STDOUT_FILENO) == 1) && (getenv("NO_COLOR") == NULL);

    printf("A7-PenOS System Health Doctor v%s\n", A7_DOCTOR_VERSION);
    printf("============================================================\n");

    for (size_t i = 0; i < rep->count; i++) {
        const doctor_check_t *c = &rep->items[i];
        const char *tag = status_str(c->status);
        if (use_color) {
            const char *col = (c->status == CHK_OK)   ? "\033[32m" :
                              (c->status == CHK_WARN) ? "\033[33m" : "\033[31m";
            printf("[%s%-4s\033[0m] %-18s %s\n", col, tag, c->id, c->detail);
        } else {
            printf("[%-4s] %-18s %s\n", tag, c->id, c->detail);
        }
    }

    printf("------------------------------------------------------------\n");
    printf("Summary: %zu ok, %zu warn, %zu fail (total %zu) -> %s\n",
           rep->ok_cnt, rep->warn_cnt, rep->fail_cnt, rep->count,
           (rep->fail_cnt > 0) ? "UNHEALTHY" :
           (rep->warn_cnt > 0) ? "DEGRADED"  : "HEALTHY");
}

static void print_usage(FILE *fp) {
    fprintf(fp,
        "A7-PenOS System Health Doctor v%s\n"
        "Usage: a7-doctor [options]\n"
        "Options:\n"
        "  --json       Output structured JSON diagnostic report\n"
        "  --quiet, -q  Suppress output; return exit code only (0=ok/warn, 1=fail)\n"
        "  --help, -h   Show this help message\n",
        A7_DOCTOR_VERSION);
}

int main(int argc, char **argv) {
    bool opt_json = false;
    bool opt_quiet = false;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--json") == 0) {
            opt_json = true;
        } else if (strcmp(argv[i], "--quiet") == 0 || strcmp(argv[i], "-q") == 0) {
            opt_quiet = true;
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_usage(stdout);
            return 0;
        } else {
            fprintf(stderr, "a7-doctor: unknown option '%s'\n", argv[i]);
            print_usage(stderr);
            return 2;
        }
    }

    static doctor_report_t rep;
    memset(&rep, 0, sizeof(rep));

    check_os_version(&rep);
    check_memory(&rep);
    check_storage_mount(&rep, "storage_userdata", "Storage /userdata",
                        A7_PATH_USERDATA, 85.0, 95.0, CHK_FAIL);
    check_storage_mount(&rep, "storage_userdisk", "Storage /userdisk",
                        A7_PATH_USERDISK, 90.0, 0.0, CHK_WARN);
    check_display_drm(&rep);
    check_input_touch(&rep);
    check_scanner_hw(&rep);
    check_audio_alsa(&rep);
    check_npu_ocr(&rep);
    check_fonts(&rep);
    check_tls_certs(&rep);
    check_simple_conf(&rep, "config_ocr", "OCR Configuration", A7_PATH_OCR_CONF);
    check_simple_conf(&rep, "config_asr", "ASR Configuration", A7_PATH_ASR_CONF);
    check_config_ai(&rep);
    check_apps_registry(&rep);
    check_network_wifi(&rep);
    check_clock_time(&rep);

    if (!opt_quiet) {
        if (opt_json) {
            print_report_json(&rep);
        } else {
            print_report_text(&rep);
        }
    }

    return (rep.fail_cnt > 0) ? 1 : 0;
}
