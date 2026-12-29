/*
 * A7-PenOS Native App: 系统终端 (a7-term)
 *
 * MIUIX Dark ultra-wide (640x172, UI_CONTENT_H=144) System Terminal,
 * Health Doctor GUI, and System Backup Manager:
 *  - Topbar: 3 pill tabs (终端 | 体检 | 备份) + dynamic status pill
 *      (就绪 / 运行中 / 体检中 / 备份中)
 *  - Tab 0 (终端):
 *      * Horizontal scrollable quick-command chip strip (自由输入 via a7_ime_open,
 *        系统体检, 内存, 磁盘, 网络, 进程, 包列表, 校时, 内核日志) + 停止 / 清空
 *      * Dark console card (#0B1018 bg, #1E293B border, radius 10) showing
 *        stdout+stderr in #A7F3D0 (or #FCA5A5 on error), heap-capped at 12 KB
 *      * Detached pthread execution via fork()+setsid()+pipe()+poll()+execv(),
 *        15s hard timeout, clean kill(-child_pid, SIGKILL) on cancel/teardown
 *      * Instant uname()/sysinfo() welcoming banner on startup (zero fork)
 *  - Tab 1 (体检):
 *      * Header summary badge + 开始体检 button
 *      * Runs `a7-doctor --json` (searching /usr/bin/a7-doctor,
 *        ./build/arm/a7-doctor, or PATH), parses JSON in pure C (zero <ctype.h>,
 *        zero external JSON lib), renders rounded rows with 通过 / 警告 / 异常 pills
 *  - Tab 2 (备份):
 *      * 立即备份 (`a7-backup create`) + 刷新列表 + status hint (不含 API 密钥 · 安全打包)
 *      * Lists backups via `a7-backup list --json` with instant fallback scan of
 *        `/userdisk/a7os/backups` (.tar.gz via opendir + stat), showing filename,
 *        KB size, date, plus 校验 and 2-tap-confirmed 恢复 buttons
 *  - Host preview support via `A7_PREVIEW_TAB` (0/1/2) and `--tab`.
 *
 * Pure C11, strictly zero <ctype.h> usage, zero >4 KB stack arrays.
 */

#if !defined(_POSIX_C_SOURCE) && !defined(_GNU_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "a7os/app.h"
#include "a7os/clipboard.h"
#include "a7os/ime.h"
#include "a7os/notify.h"
#include "ui/ui_anim.h"
#include "ui/ui_theme.h"

#include <dirent.h>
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
#include <sys/stat.h>
#include <sys/sysinfo.h>
#include <sys/types.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* ---------------- Constants & Theme Tokens ---------------- */

#define TERM_BUF_CAP            12288u
#define TERM_TRIM_TARGET        9216u
#define TERM_CMD_MAX            256u
#define TERM_TIMEOUT_MS         15000ULL

#define DOC_RAW_CAP             16384u
#define DOC_MAX_CHECKS          32u
#define DOC_TIMEOUT_MS          15000ULL

#define BAK_RAW_CAP             8192u
#define BAK_MAX_ITEMS           32u
#define BAK_TIMEOUT_MS          30000ULL
#define BAK_CONFIRM_WINDOW_MS   5000ULL
#define BAK_DIR_PATH            "/userdisk/a7os/backups"

#define TERM_COL_CONSOLE_BG     0x0B1018u
#define TERM_COL_CONSOLE_BORDER 0x1E293Bu
#define TERM_COL_OUT_OK         0xA7F3D0u
#define TERM_COL_OUT_ERR        0xFCA5A5u
#define TERM_COL_TINT_RED       0x3A1214u

typedef enum {
    TAB_TERM   = 0,
    TAB_DOCTOR = 1,
    TAB_BACKUP = 2,
} term_tab_t;

typedef enum {
    DOC_PASS = 0,
    DOC_WARN = 1,
    DOC_FAIL = 2,
} doc_status_t;

typedef enum {
    BAK_OP_NONE    = 0,
    BAK_OP_LIST    = 1,
    BAK_OP_CREATE  = 2,
    BAK_OP_VERIFY  = 3,
    BAK_OP_RESTORE = 4,
} bak_op_t;

typedef struct {
    const char *label;
    const char *cmd;   /* NULL => open IME free input */
} quick_cmd_t;

static const quick_cmd_t k_quick_cmds[] = {
    { "自由输入", NULL },
    { "系统体检", "a7-doctor" },
    { "内存",     "free -m || cat /proc/meminfo | head -n 6" },
    { "磁盘",     "df -h" },
    { "网络",     "ip addr show wlan0 || ifconfig" },
    { "进程",     "ps | head -n 20" },
    { "包列表",   "a7-pkg list" },
    { "校时",     "a7-timesync.sh" },
    { "内核日志", "dmesg | tail -n 25" },
};

#define QUICK_CMD_COUNT (sizeof(k_quick_cmds) / sizeof(k_quick_cmds[0]))

typedef struct {
    char         name[96];
    doc_status_t status;
    char         detail[224];
} doc_item_t;

typedef struct {
    char     name[96];
    char     path[256];
    uint64_t size_bytes;
    time_t   mtime;
    char     date_str[24];
} bak_item_t;

typedef struct {
    a7_app_t       *app;
    term_tab_t      active_tab;

    /* Topbar tabs & tab pages */
    lv_obj_t       *tab_btns[3];
    lv_obj_t       *pages[3];
    lv_obj_t       *ime_modal;

    /* Tab 0 (终端) widgets */
    lv_obj_t       *btn_stop;
    lv_obj_t       *btn_clear;
    lv_obj_t       *btn_copy;
    lv_obj_t       *term_box;
    lv_obj_t       *term_lbl;
    char            last_ime_cmd[TERM_CMD_MAX];

    /* Tab 1 (体检) widgets */
    lv_obj_t       *doc_summary_lbl;
    lv_obj_t       *doc_run_btn;
    lv_obj_t       *doc_run_lbl;
    lv_obj_t       *doc_list;

    /* Tab 2 (备份) widgets */
    lv_obj_t       *bak_create_btn;
    lv_obj_t       *bak_create_lbl;
    lv_obj_t       *bak_refresh_btn;
    lv_obj_t       *bak_status_lbl;
    lv_obj_t       *bak_list;
    lv_obj_t       *bak_restore_btns[BAK_MAX_ITEMS];
    lv_obj_t       *bak_restore_lbls[BAK_MAX_ITEMS];
    int             restore_confirm_idx;
    uint64_t        restore_confirm_until_ms;

    /* UI-thread owned backup view model (heap allocated) */
    bak_item_t     *bak_items;
    size_t          bak_count;

    /* UI-thread scratch copy for rendering terminal text (heap allocated) */
    char           *term_ui_buf;

    /* Cross-thread synchronized state (strictly guarded by mu) */
    pthread_mutex_t mu;

    /* Terminal worker state */
    bool            cmd_busy;
    bool            cmd_done;
    bool            cmd_cancel;
    pid_t           cmd_child_pid;
    int             cmd_exit_code;
    bool            cmd_timed_out;
    bool            cmd_was_cancelled;
    bool            term_dirty;
    bool            term_error_color;
    char           *term_buf;
    size_t          term_len;

    /* Doctor worker state */
    bool            doc_busy;
    bool            doc_done;
    bool            doc_cancel;
    pid_t           doc_child_pid;
    bool            doc_exec_ok;
    doc_item_t     *doc_items;
    size_t          doc_count;
    size_t          doc_pass_cnt;
    size_t          doc_warn_cnt;
    size_t          doc_fail_cnt;
    char            doc_err_msg[160];

    /* Backup worker state */
    bool            bak_busy;
    bool            bak_done;
    bool            bak_cancel;
    pid_t           bak_child_pid;
    bak_op_t        bak_op;
    bool            bak_ok;
    bool            bak_has_list;
    char            bak_msg[160];
    bak_item_t     *bak_worker_items;
    size_t          bak_worker_count;
} term_ctx_t;

typedef struct {
    term_ctx_t *ctx;
    char        cmd[TERM_CMD_MAX];
} cmd_job_t;

typedef struct {
    term_ctx_t *ctx;
    bak_op_t    op;
    char        target_path[256];
    char        target_name[96];
} bak_job_t;

typedef struct {
    int  ansi_state; /* 0=normal, 1=saw ESC, 2=in CSI */
} ansi_filter_t;

static term_ctx_t g_term;

/* ---------------- Pure ASCII Helpers (strictly zero <ctype.h>) ---------------- */

static bool a_is_ws(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

static bool a_is_digit(unsigned char c) {
    return c >= '0' && c <= '9';
}

static bool a_is_hex(unsigned char c) {
    return (c >= '0' && c <= '9') ||
           (c >= 'a' && c <= 'f') ||
           (c >= 'A' && c <= 'F');
}

static unsigned char a_lower(unsigned char c) {
    if (c >= 'A' && c <= 'Z') {
        return (unsigned char)(c + ('a' - 'A'));
    }
    return c;
}

static bool a_streq_ci(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a != '\0' && *b != '\0') {
        if (a_lower((unsigned char)*a) != a_lower((unsigned char)*b)) {
            return false;
        }
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static bool a_ends_with_ci(const char *s, const char *suffix) {
    if (!s || !suffix) return false;
    size_t sl = strlen(s);
    size_t sufl = strlen(suffix);
    if (sl < sufl) return false;
    const char *tail = s + (sl - sufl);
    for (size_t i = 0; i < sufl; i++) {
        if (a_lower((unsigned char)tail[i]) != a_lower((unsigned char)suffix[i])) {
            return false;
        }
    }
    return true;
}

static void a_trim_ws(char *s) {
    if (!s) return;
    char *p = s;
    while (*p != '\0' && a_is_ws((unsigned char)*p)) p++;
    if (p != s) memmove(s, p, strlen(p) + 1u);
    size_t n = strlen(s);
    while (n > 0u && a_is_ws((unsigned char)s[n - 1u])) {
        s[--n] = '\0';
    }
}

static uint64_t real_mono_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0ULL;
    }
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static const char *path_basename_ptr(const char *path) {
    if (!path) return "";
    const char *slash = strrchr(path, '/');
    return slash ? (slash + 1) : path;
}

static void format_mtime_str(time_t t, char *out, size_t out_sz) {
    if (!out || out_sz == 0u) return;
    if (t <= 0) {
        snprintf(out, out_sz, "--");
        return;
    }
    struct tm tmv;
    memset(&tmv, 0, sizeof(tmv));
    if (!localtime_r(&t, &tmv)) {
        snprintf(out, out_sz, "--");
        return;
    }
    if (strftime(out, out_sz, "%Y-%m-%d %H:%M", &tmv) == 0u) {
        snprintf(out, out_sz, "--");
    }
}

static void format_kb_str(uint64_t bytes, char *out, size_t out_sz) {
    if (!out || out_sz == 0u) return;
    if (bytes >= 1024ULL * 1024ULL) {
        uint64_t tenths = (bytes * 10ULL) / (1024ULL * 1024ULL);
        snprintf(out, out_sz, "%u.%uMB",
                 (unsigned)(tenths / 10ULL), (unsigned)(tenths % 10ULL));
    } else {
        unsigned kb = (unsigned)((bytes + 512ULL) / 1024ULL);
        if (kb == 0u && bytes > 0u) kb = 1u;
        snprintf(out, out_sz, "%uKB", kb);
    }
}

/* Locate an executable by candidate paths and finally $PATH without <ctype.h>. */
static bool find_executable(const char *const *candidates, size_t cand_cnt,
                            const char *prog_name, char *out_path, size_t out_sz) {
    if (!out_path || out_sz < 4u) return false;
    out_path[0] = '\0';

    for (size_t i = 0u; i < cand_cnt; i++) {
        if (candidates[i] && access(candidates[i], X_OK) == 0) {
            snprintf(out_path, out_sz, "%s", candidates[i]);
            return true;
        }
    }

    if (!prog_name || prog_name[0] == '\0') return false;
    const char *env_path = getenv("PATH");
    if (!env_path || env_path[0] == '\0') {
        env_path = "/usr/bin:/bin:/usr/sbin:/sbin";
    }

    const char *p = env_path;
    while (*p != '\0') {
        const char *colon = strchr(p, ':');
        size_t dlen = colon ? (size_t)(colon - p) : strlen(p);
        if (dlen > 0u && dlen + 1u + strlen(prog_name) + 1u < out_sz) {
            memcpy(out_path, p, dlen);
            if (out_path[dlen - 1u] != '/') {
                out_path[dlen++] = '/';
            }
            snprintf(out_path + dlen, out_sz - dlen, "%s", prog_name);
            if (access(out_path, X_OK) == 0) {
                return true;
            }
        }
        if (!colon) break;
        p = colon + 1;
    }

    out_path[0] = '\0';
    return false;
}

/* ---------------- Pure-C Minimal JSON Parser (zero <ctype.h>) ---------------- */

static void j_skip_ws(const char **pp) {
    const char *p = *pp;
    while (*p != '\0' && a_is_ws((unsigned char)*p)) p++;
    *pp = p;
}

static bool j_parse_str(const char **pp, char *out, size_t out_sz) {
    const char *p = *pp;
    if (*p != '"') return false;
    p++;
    size_t pos = 0u;
    while (*p != '\0' && *p != '"') {
        unsigned char c = (unsigned char)*p;
        if (c < 0x20u) return false;
        if (c == '\\') {
            p++;
            if (*p == '\0') return false;
            char esc = *p++;
            char rep = esc;
            if (esc == 'n') rep = '\n';
            else if (esc == 'r') rep = '\r';
            else if (esc == 't') rep = '\t';
            else if (esc == 'b') rep = ' ';
            else if (esc == 'f') rep = ' ';
            else if (esc == 'u') {
                for (int i = 0; i < 4; i++) {
                    if (!a_is_hex((unsigned char)p[i])) return false;
                }
                p += 4;
                rep = '?';
            }
            if (out && pos + 1u < out_sz) {
                out[pos++] = rep;
            }
        } else {
            if (out && pos + 1u < out_sz) {
                out[pos++] = (char)c;
            }
            p++;
        }
    }
    if (*p != '"') return false;
    if (out && out_sz > 0u) out[pos] = '\0';
    *pp = p + 1;
    return true;
}

static bool j_parse_uint64(const char **pp, uint64_t *out_val) {
    j_skip_ws(pp);
    const char *p = *pp;
    if (*p == '-') {
        char *ep = NULL;
        (void)strtod(p, &ep);
        if (!ep || ep == p) return false;
        if (out_val) *out_val = 0ULL;
        *pp = ep;
        return true;
    }
    if (!a_is_digit((unsigned char)*p)) return false;
    char *ep = NULL;
    unsigned long long v = strtoull(p, &ep, 10);
    if (!ep || ep == p) return false;
    /* Skip optional fractional/exponent part if present */
    if (*ep == '.' || *ep == 'e' || *ep == 'E') {
        char *fp = NULL;
        (void)strtod(p, &fp);
        if (fp && fp > ep) ep = fp;
    }
    if (out_val) *out_val = (uint64_t)v;
    *pp = ep;
    return true;
}

static bool j_skip_val(const char **pp, int depth) {
    if (depth > 16) return false;
    j_skip_ws(pp);
    const char *p = *pp;
    if (*p == '"') {
        return j_parse_str(pp, NULL, 0u);
    }
    if (*p == '{') {
        (*pp)++;
        j_skip_ws(pp);
        if (**pp == '}') {
            (*pp)++;
            return true;
        }
        for (;;) {
            j_skip_ws(pp);
            if (!j_parse_str(pp, NULL, 0u)) return false;
            j_skip_ws(pp);
            if (**pp != ':') return false;
            (*pp)++;
            if (!j_skip_val(pp, depth + 1)) return false;
            j_skip_ws(pp);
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
        j_skip_ws(pp);
        if (**pp == ']') {
            (*pp)++;
            return true;
        }
        for (;;) {
            if (!j_skip_val(pp, depth + 1)) return false;
            j_skip_ws(pp);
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
    if (strncmp(p, "true", 4u) == 0) { *pp = p + 4; return true; }
    if (strncmp(p, "false", 5u) == 0) { *pp = p + 5; return true; }
    if (strncmp(p, "null", 4u) == 0) { *pp = p + 4; return true; }
    if (*p == '-' || a_is_digit((unsigned char)*p)) {
        char *ep = NULL;
        (void)strtod(p, &ep);
        if (!ep || ep == p) return false;
        *pp = ep;
        return true;
    }
    return false;
}

/* ---------------- Terminal Buffer & ANSI Sanitizer ---------------- */

static void term_buf_append_locked(term_ctx_t *c, const char *data, size_t len) {
    if (!c->term_buf || !data || len == 0u) return;

    if (len >= TERM_BUF_CAP - 32u) {
        data += (len - (TERM_BUF_CAP - 32u));
        len = TERM_BUF_CAP - 32u;
    }

    if (c->term_len + len >= TERM_BUF_CAP - 1u) {
        static const char k_trunc[] = "[已截断历史输出]\n";
        size_t tlen = sizeof(k_trunc) - 1u;
        size_t keep_max = (TERM_TRIM_TARGET > len + tlen)
                              ? (TERM_TRIM_TARGET - len - tlen)
                              : 0u;
        if (keep_max > c->term_len) keep_max = c->term_len;

        size_t drop = c->term_len - keep_max;
        /* Advance drop to the next newline for clean line boundaries */
        while (drop < c->term_len && c->term_buf[drop] != '\n') {
            drop++;
        }
        if (drop < c->term_len && c->term_buf[drop] == '\n') {
            drop++;
        }
        size_t remain = c->term_len - drop;
        if (remain + tlen + len >= TERM_BUF_CAP - 1u) {
            remain = 0u;
        }
        if (remain > 0u) {
            memmove(c->term_buf + tlen, c->term_buf + drop, remain);
        }
        memcpy(c->term_buf, k_trunc, tlen);
        c->term_len = tlen + remain;
    }

    if (c->term_len + len >= TERM_BUF_CAP) {
        len = (TERM_BUF_CAP - 1u) - c->term_len;
    }
    if (len > 0u) {
        memcpy(c->term_buf + c->term_len, data, len);
        c->term_len += len;
        c->term_buf[c->term_len] = '\0';
        c->term_dirty = true;
    }
}

static void term_buf_append_str_locked(term_ctx_t *c, const char *s) {
    if (!s) return;
    term_buf_append_locked(c, s, strlen(s));
}

static size_t sanitize_term_chunk(ansi_filter_t *af, const char *in, size_t in_len,
                                  char *out, size_t out_cap) {
    size_t w = 0u;
    for (size_t i = 0u; i < in_len && w + 2u < out_cap; i++) {
        unsigned char ch = (unsigned char)in[i];
        if (af->ansi_state == 1) {
            if (ch == '[') {
                af->ansi_state = 2;
            } else {
                af->ansi_state = 0;
            }
            continue;
        }
        if (af->ansi_state == 2) {
            if (ch >= 0x40u && ch <= 0x7Eu) {
                af->ansi_state = 0;
            }
            continue;
        }

        if (ch == 0x1Bu) {
            af->ansi_state = 1;
            continue;
        }
        if (ch == '\r') {
            continue;
        }
        if (ch == '\t') {
            out[w++] = ' ';
            out[w++] = ' ';
            continue;
        }
        if (ch == '\n' || (ch >= 0x20u && ch <= 0x7Eu) || ch >= 0x80u) {
            out[w++] = (char)ch;
        }
    }
    out[w] = '\0';
    return w;
}

static void build_welcome_banner(char *out, size_t out_sz) {
    struct utsname uts;
    memset(&uts, 0, sizeof(uts));
    bool has_uts = (uname(&uts) == 0);

    struct sysinfo si;
    memset(&si, 0, sizeof(si));
    bool has_si = (sysinfo(&si) == 0);

    const char *host = (has_uts && uts.nodename[0]) ? uts.nodename : "a7-penos";
    const char *sysn = (has_uts && uts.sysname[0])  ? uts.sysname  : "Linux";
    const char *rel  = (has_uts && uts.release[0])  ? uts.release  : "unknown";
    const char *mach = (has_uts && uts.machine[0])  ? uts.machine  : "armv7l";

    unsigned long up_h = 0ul;
    unsigned long up_m = 0ul;
    unsigned long total_mb = 0ul;
    unsigned long avail_mb = 0ul;

    if (has_si) {
        unsigned long up_s = (si.uptime > 0) ? (unsigned long)si.uptime : 0ul;
        up_h = up_s / 3600ul;
        up_m = (up_s % 3600ul) / 60ul;
        uint64_t unit = (si.mem_unit > 0u) ? (uint64_t)si.mem_unit : 1ULL;
        total_mb = (unsigned long)(((uint64_t)si.totalram * unit) / (1024ULL * 1024ULL));
        avail_mb = (unsigned long)(((uint64_t)si.freeram * unit) / (1024ULL * 1024ULL));
    }

    /* Prefer MemAvailable from /proc/meminfo if readable (instant, zero fork) */
    int fd = open("/proc/meminfo", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        char mbuf[512];
        ssize_t n = read(fd, mbuf, sizeof(mbuf) - 1u);
        close(fd);
        if (n > 0) {
            mbuf[n] = '\0';
            const char *ma = strstr(mbuf, "MemAvailable:");
            if (ma) {
                ma += 13;
                while (*ma == ' ' || *ma == '\t') ma++;
                if (a_is_digit((unsigned char)*ma)) {
                    unsigned long long kb = strtoull(ma, NULL, 10);
                    avail_mb = (unsigned long)(kb / 1024ULL);
                }
            }
        }
    }

    snprintf(out, out_sz,
             "A7-PenOS v2.2 系统终端 · %.48s\n"
             "内核: %.24s %.48s (%.24s)\n"
             "运行: %lu时%02lu分 · 可用内存 %luMB / %luMB  (点击上方快捷命令或自由输入)",
             host, sysn, rel, mach, up_h, up_m, avail_mb, total_mb);
}

/* ---------------- Safe Subprocess Execution Helper ---------------- */

/*
 * Run argv[0] via fork()+setsid()+pipe()+poll()+execv(), collecting stdout+stderr
 * into out_buf (up to out_cap-1 bytes). Tracks child_pid under ctx->mu so UI
 * cancel or app teardown can kill(-child_pid, SIGKILL) cleanly.
 */
static int run_subproc_capture(term_ctx_t *c,
                               const char *exec_path,
                               char *const argv[],
                               pid_t *pid_slot,
                               const bool *cancel_flag,
                               uint64_t timeout_ms,
                               char *out_buf,
                               size_t out_cap,
                               bool *out_timed_out,
                               bool *out_cancelled) {
    if (out_buf && out_cap > 0u) out_buf[0] = '\0';
    if (out_timed_out) *out_timed_out = false;
    if (out_cancelled) *out_cancelled = false;

    int pfd[2] = { -1, -1 };
    if (pipe(pfd) != 0) {
        return -1;
    }
    (void)fcntl(pfd[0], F_SETFD, FD_CLOEXEC);
    (void)fcntl(pfd[1], F_SETFD, FD_CLOEXEC);
    int fl = fcntl(pfd[0], F_GETFL, 0);
    if (fl >= 0) (void)fcntl(pfd[0], F_SETFL, fl | O_NONBLOCK);

    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return -1;
    }

    if (pid == 0) {
        (void)setsid();
        int dn = open("/dev/null", O_RDONLY);
        if (dn >= 0) {
            (void)dup2(dn, STDIN_FILENO);
            if (dn > STDERR_FILENO) close(dn);
        }
        (void)dup2(pfd[1], STDOUT_FILENO);
        (void)dup2(pfd[1], STDERR_FILENO);
        close(pfd[0]);
        if (pfd[1] > STDERR_FILENO) close(pfd[1]);
        for (int fd = 3; fd < 64; fd++) {
            close(fd);
        }
        execv(exec_path, argv);
        _exit(127);
    }

    close(pfd[1]);

    pthread_mutex_lock(&c->mu);
    *pid_slot = pid;
    bool already_cancelled = *cancel_flag;
    pthread_mutex_unlock(&c->mu);

    if (already_cancelled) {
        (void)kill(-pid, SIGKILL);
    }

    uint64_t start_ms = real_mono_ms();
    size_t pos = 0u;
    bool timed_out = false;
    bool cancelled = already_cancelled;

    for (;;) {
        pthread_mutex_lock(&c->mu);
        if (*cancel_flag) cancelled = true;
        pthread_mutex_unlock(&c->mu);

        if (cancelled) {
            (void)kill(-pid, SIGKILL);
            break;
        }

        uint64_t elapsed = real_mono_ms() - start_ms;
        if (elapsed >= timeout_ms) {
            timed_out = true;
            (void)kill(-pid, SIGKILL);
            break;
        }

        struct pollfd fds;
        fds.fd = pfd[0];
        fds.events = POLLIN;
        fds.revents = 0;

        int pr = poll(&fds, 1, 100);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0) continue;

        if (fds.revents & (POLLIN | POLLHUP | POLLERR)) {
            char chunk[512];
            ssize_t n = read(pfd[0], chunk, sizeof(chunk));
            if (n > 0) {
                if (out_buf && out_cap > 1u && pos + 1u < out_cap) {
                    size_t avail = (out_cap - 1u) - pos;
                    size_t cp = ((size_t)n < avail) ? (size_t)n : avail;
                    memcpy(out_buf + pos, chunk, cp);
                    pos += cp;
                    out_buf[pos] = '\0';
                }
            } else if (n == 0) {
                break;
            } else if (errno != EAGAIN && errno != EINTR) {
                break;
            }
        }
    }

    close(pfd[0]);

    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}

    pthread_mutex_lock(&c->mu);
    *pid_slot = -1;
    pthread_mutex_unlock(&c->mu);

    if (out_timed_out) *out_timed_out = timed_out;
    if (out_cancelled) *out_cancelled = cancelled;

    if (timed_out) return 124;
    if (cancelled) return 137;
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return 1;
}

/* ---------------- Tab 0: Terminal Background Worker ---------------- */

static void *cmd_worker(void *arg) {
    cmd_job_t *job = (cmd_job_t *)arg;
    term_ctx_t *c = job->ctx;

    int pfd[2] = { -1, -1 };
    if (pipe(pfd) != 0) {
        pthread_mutex_lock(&c->mu);
        term_buf_append_str_locked(c, "[错误: 创建管道失败]\n");
        c->cmd_exit_code = -1;
        c->term_error_color = true;
        c->cmd_busy = false;
        c->cmd_done = true;
        pthread_mutex_unlock(&c->mu);
        free(job);
        return NULL;
    }

    (void)fcntl(pfd[0], F_SETFD, FD_CLOEXEC);
    (void)fcntl(pfd[1], F_SETFD, FD_CLOEXEC);
    int fl = fcntl(pfd[0], F_GETFL, 0);
    if (fl >= 0) (void)fcntl(pfd[0], F_SETFL, fl | O_NONBLOCK);

    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        pthread_mutex_lock(&c->mu);
        term_buf_append_str_locked(c, "[错误: fork 进程失败]\n");
        c->cmd_exit_code = -1;
        c->term_error_color = true;
        c->cmd_busy = false;
        c->cmd_done = true;
        pthread_mutex_unlock(&c->mu);
        free(job);
        return NULL;
    }

    if (pid == 0) {
        (void)setsid();
        int dn = open("/dev/null", O_RDONLY);
        if (dn >= 0) {
            (void)dup2(dn, STDIN_FILENO);
            if (dn > STDERR_FILENO) close(dn);
        }
        (void)dup2(pfd[1], STDOUT_FILENO);
        (void)dup2(pfd[1], STDERR_FILENO);
        close(pfd[0]);
        if (pfd[1] > STDERR_FILENO) close(pfd[1]);
        for (int fd = 3; fd < 64; fd++) {
            close(fd);
        }
        char *argv[] = {
            (char *)"/bin/sh",
            (char *)"-c",
            job->cmd,
            NULL
        };
        execv("/bin/sh", argv);
        _exit(127);
    }

    close(pfd[1]);

    pthread_mutex_lock(&c->mu);
    c->cmd_child_pid = pid;
    bool cancelled = c->cmd_cancel;
    pthread_mutex_unlock(&c->mu);

    if (cancelled) {
        (void)kill(-pid, SIGKILL);
    }

    ansi_filter_t af;
    af.ansi_state = 0;
    uint64_t start_ms = real_mono_ms();
    bool timed_out = false;
    bool got_output = false;

    for (;;) {
        pthread_mutex_lock(&c->mu);
        if (c->cmd_cancel) cancelled = true;
        pthread_mutex_unlock(&c->mu);

        if (cancelled) {
            (void)kill(-pid, SIGKILL);
            break;
        }

        if (real_mono_ms() - start_ms >= TERM_TIMEOUT_MS) {
            timed_out = true;
            (void)kill(-pid, SIGKILL);
            break;
        }

        struct pollfd fds;
        fds.fd = pfd[0];
        fds.events = POLLIN;
        fds.revents = 0;

        int pr = poll(&fds, 1, 100);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0) continue;

        if (fds.revents & (POLLIN | POLLHUP | POLLERR)) {
            char raw[512];
            char clean[1024];
            ssize_t n = read(pfd[0], raw, sizeof(raw));
            if (n > 0) {
                size_t clen = sanitize_term_chunk(&af, raw, (size_t)n, clean, sizeof(clean));
                if (clen > 0u) {
                    got_output = true;
                    pthread_mutex_lock(&c->mu);
                    term_buf_append_locked(c, clean, clen);
                    pthread_mutex_unlock(&c->mu);
                }
            } else if (n == 0) {
                break;
            } else if (errno != EAGAIN && errno != EINTR) {
                break;
            }
        }
    }

    close(pfd[0]);

    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}

    int exit_code = 0;
    if (cancelled) exit_code = 137;
    else if (timed_out) exit_code = 124;
    else if (WIFEXITED(status)) exit_code = WEXITSTATUS(status);
    else if (WIFSIGNALED(status)) exit_code = 128 + WTERMSIG(status);
    else exit_code = 1;

    char footer[96];
    if (cancelled) {
        snprintf(footer, sizeof(footer), "%s[已停止]\n", got_output ? "\n" : "");
    } else if (timed_out) {
        snprintf(footer, sizeof(footer), "%s[超时 15s 已终止]\n", got_output ? "\n" : "");
    } else if (!got_output) {
        snprintf(footer, sizeof(footer), "(无输出 · 退出码 %d)\n", exit_code);
    } else {
        snprintf(footer, sizeof(footer), "\n[退出码 %d]\n", exit_code);
    }

    pthread_mutex_lock(&c->mu);
    c->cmd_child_pid = -1;
    term_buf_append_str_locked(c, footer);
    c->cmd_exit_code = exit_code;
    c->cmd_timed_out = timed_out;
    c->cmd_was_cancelled = cancelled;
    c->term_error_color = (exit_code != 0);
    c->cmd_busy = false;
    c->cmd_done = true;
    pthread_mutex_unlock(&c->mu);

    free(job);
    return NULL;
}

/* ---------------- Tab 1: Doctor JSON Parser & Worker ---------------- */

static doc_status_t parse_doc_status_str(const char *s) {
    if (!s) return DOC_FAIL;
    if (a_streq_ci(s, "OK") || a_streq_ci(s, "PASS")) return DOC_PASS;
    if (a_streq_ci(s, "WARN") || a_streq_ci(s, "WARNING")) return DOC_WARN;
    return DOC_FAIL;
}

static bool parse_doctor_check_obj(const char **pp, doc_item_t *item) {
    j_skip_ws(pp);
    if (**pp != '{') return false;
    (*pp)++;

    memset(item, 0, sizeof(*item));
    item->status = DOC_FAIL;
    bool has_name = false;
    bool has_status = false;

    j_skip_ws(pp);
    if (**pp == '}') {
        (*pp)++;
        return false;
    }

    for (;;) {
        char key[48];
        j_skip_ws(pp);
        if (!j_parse_str(pp, key, sizeof(key))) return false;
        j_skip_ws(pp);
        if (**pp != ':') return false;
        (*pp)++;
        j_skip_ws(pp);

        if (strcmp(key, "name") == 0) {
            if (!j_parse_str(pp, item->name, sizeof(item->name))) return false;
            has_name = (item->name[0] != '\0');
        } else if (strcmp(key, "id") == 0 && !has_name) {
            char tmp_id[96];
            if (!j_parse_str(pp, tmp_id, sizeof(tmp_id))) return false;
            if (tmp_id[0] != '\0') {
                snprintf(item->name, sizeof(item->name), "%s", tmp_id);
                has_name = true;
            }
        } else if (strcmp(key, "status") == 0) {
            char st_str[32];
            if (!j_parse_str(pp, st_str, sizeof(st_str))) return false;
            item->status = parse_doc_status_str(st_str);
            has_status = true;
        } else if (strcmp(key, "detail") == 0 || strcmp(key, "message") == 0) {
            if (!j_parse_str(pp, item->detail, sizeof(item->detail))) return false;
        } else {
            if (!j_skip_val(pp, 0)) return false;
        }

        j_skip_ws(pp);
        if (**pp == ',') {
            (*pp)++;
            continue;
        }
        if (**pp == '}') {
            (*pp)++;
            break;
        }
        return false;
    }

    return has_name && has_status;
}

static bool parse_doctor_array(const char **pp, doc_item_t *items, size_t max_items,
                               size_t *out_cnt, size_t *out_pass,
                               size_t *out_warn, size_t *out_fail) {
    j_skip_ws(pp);
    if (**pp != '[') return false;
    (*pp)++;

    size_t cnt = 0u, pass = 0u, warn = 0u, fail = 0u;
    j_skip_ws(pp);
    if (**pp == ']') {
        (*pp)++;
        *out_cnt = 0u;
        *out_pass = 0u;
        *out_warn = 0u;
        *out_fail = 0u;
        return true;
    }

    for (;;) {
        doc_item_t tmp;
        if (!parse_doctor_check_obj(pp, &tmp)) return false;
        if (cnt < max_items) {
            items[cnt++] = tmp;
            if (tmp.status == DOC_PASS) pass++;
            else if (tmp.status == DOC_WARN) warn++;
            else fail++;
        }
        j_skip_ws(pp);
        if (**pp == ',') {
            (*pp)++;
            continue;
        }
        if (**pp == ']') {
            (*pp)++;
            break;
        }
        return false;
    }

    *out_cnt = cnt;
    *out_pass = pass;
    *out_warn = warn;
    *out_fail = fail;
    return true;
}

static bool parse_doctor_json(const char *json, doc_item_t *items, size_t max_items,
                              size_t *out_cnt, size_t *out_pass,
                              size_t *out_warn, size_t *out_fail) {
    if (!json || json[0] == '\0') return false;

    /* Skip any non-JSON preamble lines until first '{' or '[' */
    const char *p = json;
    while (*p != '\0' && *p != '{' && *p != '[') p++;
    if (*p == '\0') return false;

    if (*p == '[') {
        return parse_doctor_array(&p, items, max_items,
                                  out_cnt, out_pass, out_warn, out_fail);
    }

    p++; /* consume '{' */
    j_skip_ws(&p);
    if (*p == '}') return false;

    bool found_checks = false;
    for (;;) {
        char key[48];
        j_skip_ws(&p);
        if (!j_parse_str(&p, key, sizeof(key))) return false;
        j_skip_ws(&p);
        if (*p != ':') return false;
        p++;
        j_skip_ws(&p);

        if (strcmp(key, "checks") == 0) {
            if (!parse_doctor_array(&p, items, max_items,
                                    out_cnt, out_pass, out_warn, out_fail)) {
                return false;
            }
            found_checks = true;
        } else {
            if (!j_skip_val(&p, 0)) return false;
        }

        j_skip_ws(&p);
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

    return found_checks;
}

static void *doctor_worker(void *arg) {
    term_ctx_t *c = (term_ctx_t *)arg;

    static const char *const k_doc_cands[] = {
        "/usr/bin/a7-doctor",
        "./build/arm/a7-doctor",
    };

    char bin_path[256];
    if (!find_executable(k_doc_cands, 2u, "a7-doctor", bin_path, sizeof(bin_path))) {
        pthread_mutex_lock(&c->mu);
        c->doc_exec_ok = false;
        c->doc_count = 0u;
        snprintf(c->doc_err_msg, sizeof(c->doc_err_msg),
                 "点击开始体检运行 a7-doctor --json (未找到可执行文件)");
        c->doc_busy = false;
        c->doc_done = true;
        pthread_mutex_unlock(&c->mu);
        return NULL;
    }

    char *raw = (char *)calloc(1u, DOC_RAW_CAP);
    doc_item_t *parsed = (doc_item_t *)calloc(DOC_MAX_CHECKS, sizeof(*parsed));
    if (!raw || !parsed) {
        free(raw);
        free(parsed);
        pthread_mutex_lock(&c->mu);
        c->doc_exec_ok = false;
        snprintf(c->doc_err_msg, sizeof(c->doc_err_msg), "内存不足，无法运行体检");
        c->doc_busy = false;
        c->doc_done = true;
        pthread_mutex_unlock(&c->mu);
        return NULL;
    }

    char *argv[] = {
        bin_path,
        (char *)"--json",
        NULL
    };
    bool timed_out = false;
    bool cancelled = false;
    int rc = run_subproc_capture(c, bin_path, argv,
                                 &c->doc_child_pid, &c->doc_cancel,
                                 DOC_TIMEOUT_MS, raw, DOC_RAW_CAP,
                                 &timed_out, &cancelled);

    size_t cnt = 0u, pass = 0u, warn = 0u, fail = 0u;
    bool ok = !cancelled && !timed_out &&
              parse_doctor_json(raw, parsed, DOC_MAX_CHECKS, &cnt, &pass, &warn, &fail);

    pthread_mutex_lock(&c->mu);
    if (ok && c->doc_items) {
        memcpy(c->doc_items, parsed, cnt * sizeof(*parsed));
        c->doc_count = cnt;
        c->doc_pass_cnt = pass;
        c->doc_warn_cnt = warn;
        c->doc_fail_cnt = fail;
        c->doc_exec_ok = true;
        c->doc_err_msg[0] = '\0';
    } else {
        c->doc_exec_ok = false;
        c->doc_count = 0u;
        if (timed_out) {
            snprintf(c->doc_err_msg, sizeof(c->doc_err_msg), "a7-doctor 运行超时");
        } else if (cancelled) {
            snprintf(c->doc_err_msg, sizeof(c->doc_err_msg), "体检已取消");
        } else {
            snprintf(c->doc_err_msg, sizeof(c->doc_err_msg),
                     "点击开始体检运行 a7-doctor --json (退出码 %d)", rc);
        }
    }
    c->doc_busy = false;
    c->doc_done = true;
    pthread_mutex_unlock(&c->mu);

    free(raw);
    free(parsed);
    return NULL;
}

/* ---------------- Tab 2: Backup Scanner, JSON Parser & Worker ---------------- */

static int cmp_bak_desc(const void *a, const void *b) {
    const bak_item_t *ba = (const bak_item_t *)a;
    const bak_item_t *bb = (const bak_item_t *)b;
    if (bb->mtime != ba->mtime) {
        return (bb->mtime > ba->mtime) ? 1 : -1;
    }
    int dc = strcmp(bb->date_str, ba->date_str);
    if (dc != 0) return dc;
    return strcmp(bb->name, ba->name);
}

/* Direct opendir() + stat() scan of /userdisk/a7os/backups (.tar.gz, instant) */
static size_t scan_backup_dir(bak_item_t *out_items, size_t max_items) {
    if (!out_items || max_items == 0u) return 0u;

    DIR *dp = opendir(BAK_DIR_PATH);
    if (!dp) return 0u;

    bak_item_t *all = (bak_item_t *)calloc(128u, sizeof(*all));
    if (!all) {
        closedir(dp);
        return 0u;
    }

    size_t total = 0u;
    struct dirent *de = NULL;
    while ((de = readdir(dp)) != NULL && total < 128u) {
        if (de->d_name[0] == '.') continue;
        if (!a_ends_with_ci(de->d_name, ".tar.gz")) continue;
        if (strlen(de->d_name) >= sizeof(all[0].name)) continue;

        char full[256];
        int n = snprintf(full, sizeof(full), "%s/%s", BAK_DIR_PATH, de->d_name);
        if (n <= 0 || (size_t)n >= sizeof(full)) continue;

        struct stat st;
        if (stat(full, &st) != 0 || !S_ISREG(st.st_mode)) continue;

        bak_item_t *it = &all[total++];
        memset(it, 0, sizeof(*it));
        snprintf(it->name, sizeof(it->name), "%.95s", de->d_name);
        snprintf(it->path, sizeof(it->path), "%s", full);
        it->size_bytes = (st.st_size > 0) ? (uint64_t)st.st_size : 0ULL;
        it->mtime = st.st_mtime;
        format_mtime_str(it->mtime, it->date_str, sizeof(it->date_str));
    }
    closedir(dp);

    if (total > 1u) {
        qsort(all, total, sizeof(all[0]), cmp_bak_desc);
    }

    size_t keep = (total > max_items) ? max_items : total;
    for (size_t i = 0u; i < keep; i++) {
        out_items[i] = all[i];
    }
    free(all);
    return keep;
}

static bool parse_backup_item_obj(const char **pp, bak_item_t *it) {
    j_skip_ws(pp);
    if (**pp != '{') return false;
    (*pp)++;

    memset(it, 0, sizeof(*it));
    j_skip_ws(pp);
    if (**pp == '}') {
        (*pp)++;
        return false;
    }

    for (;;) {
        char key[48];
        j_skip_ws(pp);
        if (!j_parse_str(pp, key, sizeof(key))) return false;
        j_skip_ws(pp);
        if (**pp != ':') return false;
        (*pp)++;
        j_skip_ws(pp);

        if (strcmp(key, "name") == 0 || strcmp(key, "filename") == 0 ||
            strcmp(key, "file") == 0) {
            if (!j_parse_str(pp, it->name, sizeof(it->name))) return false;
        } else if (strcmp(key, "path") == 0) {
            if (!j_parse_str(pp, it->path, sizeof(it->path))) return false;
        } else if (strcmp(key, "size") == 0 || strcmp(key, "size_bytes") == 0 ||
                   strcmp(key, "bytes") == 0) {
            uint64_t v = 0ULL;
            if (!j_parse_uint64(pp, &v)) return false;
            it->size_bytes = v;
        } else if (strcmp(key, "size_kb") == 0) {
            uint64_t kb = 0ULL;
            if (!j_parse_uint64(pp, &kb)) return false;
            it->size_bytes = kb * 1024ULL;
        } else if (strcmp(key, "date") == 0 || strcmp(key, "created") == 0 ||
                   strcmp(key, "time") == 0) {
            if (**pp == '"') {
                if (!j_parse_str(pp, it->date_str, sizeof(it->date_str))) return false;
            } else {
                uint64_t ts = 0ULL;
                if (!j_parse_uint64(pp, &ts)) return false;
                it->mtime = (time_t)ts;
                format_mtime_str(it->mtime, it->date_str, sizeof(it->date_str));
            }
        } else if (strcmp(key, "mtime") == 0 || strcmp(key, "timestamp") == 0) {
            uint64_t ts = 0ULL;
            if (!j_parse_uint64(pp, &ts)) return false;
            it->mtime = (time_t)ts;
            if (it->date_str[0] == '\0') {
                format_mtime_str(it->mtime, it->date_str, sizeof(it->date_str));
            }
        } else {
            if (!j_skip_val(pp, 0)) return false;
        }

        j_skip_ws(pp);
        if (**pp == ',') {
            (*pp)++;
            continue;
        }
        if (**pp == '}') {
            (*pp)++;
            break;
        }
        return false;
    }

    if (it->path[0] == '\0' && it->name[0] != '\0') {
        snprintf(it->path, sizeof(it->path), "%s/%s", BAK_DIR_PATH, it->name);
    } else if (it->name[0] == '\0' && it->path[0] != '\0') {
        snprintf(it->name, sizeof(it->name), "%.95s", path_basename_ptr(it->path));
    }
    if (it->date_str[0] == '\0') {
        snprintf(it->date_str, sizeof(it->date_str), "--");
    }
    return it->name[0] != '\0';
}

static bool parse_backup_array(const char **pp, bak_item_t *items,
                               size_t max_items, size_t *out_cnt) {
    j_skip_ws(pp);
    if (**pp != '[') return false;
    (*pp)++;

    size_t cnt = 0u;
    j_skip_ws(pp);
    if (**pp == ']') {
        (*pp)++;
        *out_cnt = 0u;
        return true;
    }

    for (;;) {
        bak_item_t tmp;
        if (!parse_backup_item_obj(pp, &tmp)) return false;
        if (cnt < max_items) {
            items[cnt++] = tmp;
        }
        j_skip_ws(pp);
        if (**pp == ',') {
            (*pp)++;
            continue;
        }
        if (**pp == ']') {
            (*pp)++;
            break;
        }
        return false;
    }

    *out_cnt = cnt;
    return true;
}

static bool parse_backup_json(const char *json, bak_item_t *items,
                              size_t max_items, size_t *out_cnt) {
    if (!json || json[0] == '\0') return false;
    const char *p = json;
    while (*p != '\0' && *p != '{' && *p != '[') p++;
    if (*p == '\0') return false;

    if (*p == '[') {
        return parse_backup_array(&p, items, max_items, out_cnt);
    }

    p++;
    j_skip_ws(&p);
    if (*p == '}') return false;

    bool found = false;
    for (;;) {
        char key[48];
        j_skip_ws(&p);
        if (!j_parse_str(&p, key, sizeof(key))) return false;
        j_skip_ws(&p);
        if (*p != ':') return false;
        p++;
        j_skip_ws(&p);

        if (strcmp(key, "backups") == 0 || strcmp(key, "items") == 0 ||
            strcmp(key, "files") == 0) {
            if (!parse_backup_array(&p, items, max_items, out_cnt)) return false;
            found = true;
        } else {
            if (!j_skip_val(&p, 0)) return false;
        }

        j_skip_ws(&p);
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
    return found;
}

static void *backup_worker(void *arg) {
    bak_job_t *job = (bak_job_t *)arg;
    term_ctx_t *c = job->ctx;

    static const char *const k_bak_cands[] = {
        "/usr/bin/a7-backup",
        "./rootfs-overlay/usr/bin/a7-backup",
    };

    char bin_path[256];
    bool has_cli = find_executable(k_bak_cands, 2u, "a7-backup", bin_path, sizeof(bin_path));

    char *raw = (char *)calloc(1u, BAK_RAW_CAP);
    bak_item_t *list_buf = (bak_item_t *)calloc(BAK_MAX_ITEMS, sizeof(*list_buf));
    if (!raw || !list_buf) {
        free(raw);
        free(list_buf);
        pthread_mutex_lock(&c->mu);
        c->bak_op = job->op;
        c->bak_ok = false;
        c->bak_has_list = false;
        snprintf(c->bak_msg, sizeof(c->bak_msg), "内存不足");
        c->bak_busy = false;
        c->bak_done = true;
        pthread_mutex_unlock(&c->mu);
        free(job);
        return NULL;
    }

    bool ok = false;
    bool has_list = false;
    size_t list_cnt = 0u;
    char msg[160];
    msg[0] = '\0';

    bool timed_out = false;
    bool cancelled = false;

    if (job->op == BAK_OP_LIST) {
        if (has_cli) {
            char *argv[] = { bin_path, (char *)"list", (char *)"--json", NULL };
            int rc = run_subproc_capture(c, bin_path, argv,
                                         &c->bak_child_pid, &c->bak_cancel,
                                         BAK_TIMEOUT_MS, raw, BAK_RAW_CAP,
                                         &timed_out, &cancelled);
            if (rc == 0 && parse_backup_json(raw, list_buf, BAK_MAX_ITEMS, &list_cnt)) {
                if (list_cnt > 1u) {
                    qsort(list_buf, list_cnt, sizeof(list_buf[0]), cmp_bak_desc);
                }
                ok = true;
                has_list = true;
            }
        }
        if (!has_list) {
            list_cnt = scan_backup_dir(list_buf, BAK_MAX_ITEMS);
            ok = true;
            has_list = true;
        }
        snprintf(msg, sizeof(msg), "不含 API 密钥 · 共 %u 份备份", (unsigned)list_cnt);
    } else if (job->op == BAK_OP_CREATE) {
        if (!has_cli) {
            ok = false;
            snprintf(msg, sizeof(msg), "未找到 /usr/bin/a7-backup");
        } else {
            char *argv[] = { bin_path, (char *)"create", NULL };
            int rc = run_subproc_capture(c, bin_path, argv,
                                         &c->bak_child_pid, &c->bak_cancel,
                                         BAK_TIMEOUT_MS, raw, BAK_RAW_CAP,
                                         &timed_out, &cancelled);
            ok = (rc == 0 && !timed_out && !cancelled);
            if (ok) {
                snprintf(msg, sizeof(msg), "✓ 备份创建成功");
            } else if (timed_out) {
                snprintf(msg, sizeof(msg), "✕ 创建备份超时");
            } else {
                a_trim_ws(raw);
                snprintf(msg, sizeof(msg), "✕ 备份失败 (退出码 %d)", rc);
            }
            /* Refresh list after create */
            char *largv[] = { bin_path, (char *)"list", (char *)"--json", NULL };
            raw[0] = '\0';
            if (run_subproc_capture(c, bin_path, largv,
                                    &c->bak_child_pid, &c->bak_cancel,
                                    10000ULL, raw, BAK_RAW_CAP,
                                    &timed_out, &cancelled) == 0 &&
                parse_backup_json(raw, list_buf, BAK_MAX_ITEMS, &list_cnt)) {
                if (list_cnt > 1u) {
                    qsort(list_buf, list_cnt, sizeof(list_buf[0]), cmp_bak_desc);
                }
                has_list = true;
            } else {
                list_cnt = scan_backup_dir(list_buf, BAK_MAX_ITEMS);
                has_list = true;
            }
        }
    } else if (job->op == BAK_OP_VERIFY) {
        if (has_cli) {
            char *argv[] = { bin_path, (char *)"verify", job->target_path, NULL };
            int rc = run_subproc_capture(c, bin_path, argv,
                                         &c->bak_child_pid, &c->bak_cancel,
                                         BAK_TIMEOUT_MS, raw, BAK_RAW_CAP,
                                         &timed_out, &cancelled);
            ok = (rc == 0 && !timed_out && !cancelled);
            snprintf(msg, sizeof(msg), ok ? "✓ 校验通过: %.64s" : "✕ 校验失败: %.64s",
                     job->target_name);
        } else {
            /* Fallback: verify gzip+tar archive integrity via gzip -dc | tar -tf - (BusyBox compatible) */
            char *argv[] = {
                (char *)"/bin/sh", (char *)"-c",
                (char *)"gzip -dc \"$1\" >/dev/null && gzip -dc \"$1\" | tar -tf - >/dev/null",
                (char *)"_", job->target_path, NULL
            };
            int rc = run_subproc_capture(c, "/bin/sh", argv,
                                         &c->bak_child_pid, &c->bak_cancel,
                                         BAK_TIMEOUT_MS, raw, BAK_RAW_CAP,
                                         &timed_out, &cancelled);
            ok = (rc == 0 && !timed_out && !cancelled);
            snprintf(msg, sizeof(msg), ok ? "✓ 归档完整: %.64s" : "✕ 归档损坏: %.64s",
                     job->target_name);
        }
    } else if (job->op == BAK_OP_RESTORE) {
        if (!has_cli) {
            ok = false;
            snprintf(msg, sizeof(msg), "未找到 /usr/bin/a7-backup");
        } else {
            char *argv[] = { bin_path, (char *)"restore", job->target_path, NULL };
            int rc = run_subproc_capture(c, bin_path, argv,
                                         &c->bak_child_pid, &c->bak_cancel,
                                         BAK_TIMEOUT_MS, raw, BAK_RAW_CAP,
                                         &timed_out, &cancelled);
            ok = (rc == 0 && !timed_out && !cancelled);
            if (ok) {
                snprintf(msg, sizeof(msg), "✓ 恢复完成: %.64s", job->target_name);
            } else {
                snprintf(msg, sizeof(msg), "✕ 恢复失败 (退出码 %d)", rc);
            }
        }
    }

    pthread_mutex_lock(&c->mu);
    c->bak_op = job->op;
    c->bak_ok = ok;
    c->bak_has_list = has_list;
    snprintf(c->bak_msg, sizeof(c->bak_msg), "%s", msg);
    if (has_list && c->bak_worker_items) {
        memcpy(c->bak_worker_items, list_buf, list_cnt * sizeof(*list_buf));
        c->bak_worker_count = list_cnt;
    }
    c->bak_busy = false;
    c->bak_done = true;
    pthread_mutex_unlock(&c->mu);

    free(raw);
    free(list_buf);
    free(job);
    return NULL;
}

/* ---------------- Forward Declarations ---------------- */

static void update_status_badge(term_ctx_t *c);
static void sync_term_controls(term_ctx_t *c);
static void sync_doc_controls(term_ctx_t *c);
static void sync_bak_controls(term_ctx_t *c);
static void rebuild_doc_list(term_ctx_t *c);
static void rebuild_bak_list(term_ctx_t *c);

/* ---------------- Status Badge & UI Sync ---------------- */

static void update_status_badge(term_ctx_t *c) {
    if (!c->app) return;
    pthread_mutex_lock(&c->mu);
    bool cb = c->cmd_busy;
    bool db = c->doc_busy;
    bool bb = c->bak_busy;
    pthread_mutex_unlock(&c->mu);

    if (cb) {
        a7_app_set_status(c->app, "运行中", UI_COL_BLUE);
    } else if (db) {
        a7_app_set_status(c->app, "体检中", UI_COL_ORANGE);
    } else if (bb) {
        a7_app_set_status(c->app, "备份中", UI_COL_INDIGO);
    } else {
        a7_app_set_status(c->app, "就绪", UI_COL_GREEN);
    }
}

static void sync_term_controls(term_ctx_t *c) {
    pthread_mutex_lock(&c->mu);
    bool busy = c->cmd_busy;
    pthread_mutex_unlock(&c->mu);

    if (c->btn_stop) {
        if (busy) {
            lv_obj_remove_state(c->btn_stop, LV_STATE_DISABLED);
            lv_obj_set_style_bg_color(c->btn_stop, UI_COLOR(UI_COL_RED), 0);
        } else {
            lv_obj_add_state(c->btn_stop, LV_STATE_DISABLED);
            lv_obj_set_style_bg_color(c->btn_stop, UI_COLOR(UI_COL_SURFACE_HI), 0);
        }
    }
    update_status_badge(c);
}

static void flush_term_output_ui(term_ctx_t *c, bool force) {
    if (!c->term_lbl || !c->term_ui_buf || !c->term_buf) return;

    bool dirty = false;
    bool err_col = false;
    pthread_mutex_lock(&c->mu);
    if (force || c->term_dirty) {
        size_t len = c->term_len;
        if (len >= TERM_BUF_CAP) len = TERM_BUF_CAP - 1u;
        memcpy(c->term_ui_buf, c->term_buf, len);
        c->term_ui_buf[len] = '\0';
        c->term_dirty = false;
        err_col = c->term_error_color;
        dirty = true;
    }
    pthread_mutex_unlock(&c->mu);

    if (!dirty) return;

    lv_label_set_text(c->term_lbl, c->term_ui_buf);
    lv_obj_set_style_text_color(c->term_lbl,
                                UI_COLOR(err_col ? TERM_COL_OUT_ERR : TERM_COL_OUT_OK), 0);
    if (c->term_box) {
        lv_obj_scroll_to_y(c->term_box, LV_COORD_MAX, LV_ANIM_OFF);
    }
}

static void sync_doc_controls(term_ctx_t *c) {
    pthread_mutex_lock(&c->mu);
    bool busy = c->doc_busy;
    pthread_mutex_unlock(&c->mu);

    if (c->doc_run_btn && c->doc_run_lbl) {
        if (busy) {
            lv_obj_add_state(c->doc_run_btn, LV_STATE_DISABLED);
            lv_obj_set_style_bg_color(c->doc_run_btn, UI_COLOR(UI_COL_ORANGE), 0);
            lv_label_set_text(c->doc_run_lbl, "体检中...");
        } else {
            lv_obj_remove_state(c->doc_run_btn, LV_STATE_DISABLED);
            lv_obj_set_style_bg_color(c->doc_run_btn, UI_COLOR(UI_COL_BLUE), 0);
            lv_label_set_text(c->doc_run_lbl, "开始体检");
        }
    }
    update_status_badge(c);
}

static void sync_bak_controls(term_ctx_t *c) {
    pthread_mutex_lock(&c->mu);
    bool busy = c->bak_busy;
    pthread_mutex_unlock(&c->mu);

    if (c->bak_create_btn && c->bak_create_lbl) {
        if (busy) {
            lv_obj_add_state(c->bak_create_btn, LV_STATE_DISABLED);
            lv_label_set_text(c->bak_create_lbl, "执行中...");
        } else {
            lv_obj_remove_state(c->bak_create_btn, LV_STATE_DISABLED);
            lv_label_set_text(c->bak_create_lbl, "立即备份");
        }
    }
    if (c->bak_refresh_btn) {
        if (busy) lv_obj_add_state(c->bak_refresh_btn, LV_STATE_DISABLED);
        else      lv_obj_remove_state(c->bak_refresh_btn, LV_STATE_DISABLED);
    }
    update_status_badge(c);
}

static void clear_restore_confirm(term_ctx_t *c) {
    int prev = c->restore_confirm_idx;
    c->restore_confirm_idx = -1;
    c->restore_confirm_until_ms = 0ULL;
    if (prev >= 0 && (size_t)prev < c->bak_count) {
        if (c->bak_restore_btns[prev]) {
            lv_obj_set_style_bg_color(c->bak_restore_btns[prev], UI_COLOR(UI_COL_ORANGE), 0);
        }
        if (c->bak_restore_lbls[prev]) {
            lv_label_set_text(c->bak_restore_lbls[prev], "恢复");
        }
    }
}

/* ---------------- Command / Doctor / Backup Launchers ---------------- */

static void start_shell_cmd(term_ctx_t *c, const char *cmd) {
    if (!cmd || cmd[0] == '\0') return;

    pthread_mutex_lock(&c->mu);
    if (c->cmd_busy) {
        pthread_mutex_unlock(&c->mu);
        a7_app_toast(c->app, "有命令正在运行，请先点「停止」", 1500);
        return;
    }

    cmd_job_t *job = (cmd_job_t *)calloc(1u, sizeof(*job));
    if (!job) {
        pthread_mutex_unlock(&c->mu);
        a7_app_toast(c->app, "内存不足", 1400);
        return;
    }
    job->ctx = c;
    snprintf(job->cmd, sizeof(job->cmd), "%s", cmd);

    c->cmd_busy = true;
    c->cmd_done = false;
    c->cmd_cancel = false;
    c->cmd_child_pid = -1;
    c->cmd_exit_code = 0;
    c->cmd_timed_out = false;
    c->cmd_was_cancelled = false;
    c->term_error_color = false;
    c->term_len = 0u;
    if (c->term_buf) {
        c->term_buf[0] = '\0';
        char hdr[TERM_CMD_MAX + 16u];
        snprintf(hdr, sizeof(hdr), "$ %s\n", job->cmd);
        term_buf_append_str_locked(c, hdr);
    }
    pthread_mutex_unlock(&c->mu);

    flush_term_output_ui(c, true);
    sync_term_controls(c);

    pthread_t th;
    if (pthread_create(&th, NULL, cmd_worker, job) == 0) {
        pthread_detach(th);
    } else {
        free(job);
        pthread_mutex_lock(&c->mu);
        c->cmd_busy = false;
        term_buf_append_str_locked(c, "[错误: 启动执行线程失败]\n");
        c->term_error_color = true;
        pthread_mutex_unlock(&c->mu);
        flush_term_output_ui(c, true);
        sync_term_controls(c);
    }
}

static void start_doctor_run(term_ctx_t *c) {
    pthread_mutex_lock(&c->mu);
    if (c->doc_busy) {
        pthread_mutex_unlock(&c->mu);
        return;
    }
    c->doc_busy = true;
    c->doc_done = false;
    c->doc_cancel = false;
    c->doc_child_pid = -1;
    pthread_mutex_unlock(&c->mu);

    if (c->doc_summary_lbl) {
        lv_label_set_text(c->doc_summary_lbl, "正在运行 17 项系统体检...");
        lv_obj_set_style_text_color(c->doc_summary_lbl, UI_COLOR(UI_COL_ORANGE), 0);
    }
    sync_doc_controls(c);

    pthread_t th;
    if (pthread_create(&th, NULL, doctor_worker, c) == 0) {
        pthread_detach(th);
    } else {
        pthread_mutex_lock(&c->mu);
        c->doc_busy = false;
        pthread_mutex_unlock(&c->mu);
        sync_doc_controls(c);
        a7_app_toast(c->app, "启动体检线程失败", 1500);
    }
}

static void start_backup_op(term_ctx_t *c, bak_op_t op,
                            const char *target_path, const char *target_name) {
    pthread_mutex_lock(&c->mu);
    if (c->bak_busy) {
        pthread_mutex_unlock(&c->mu);
        a7_app_toast(c->app, "备份任务执行中，请稍候", 1400);
        return;
    }

    bak_job_t *job = (bak_job_t *)calloc(1u, sizeof(*job));
    if (!job) {
        pthread_mutex_unlock(&c->mu);
        a7_app_toast(c->app, "内存不足", 1400);
        return;
    }
    job->ctx = c;
    job->op = op;
    if (target_path) snprintf(job->target_path, sizeof(job->target_path), "%s", target_path);
    if (target_name) snprintf(job->target_name, sizeof(job->target_name), "%s", target_name);

    c->bak_busy = true;
    c->bak_done = false;
    c->bak_cancel = false;
    c->bak_child_pid = -1;
    pthread_mutex_unlock(&c->mu);

    if (c->bak_status_lbl) {
        const char *st = "执行中...";
        if (op == BAK_OP_CREATE)       st = "正在创建安全备份...";
        else if (op == BAK_OP_VERIFY)  st = "正在校验备份归档...";
        else if (op == BAK_OP_RESTORE) st = "正在恢复系统备份...";
        else if (op == BAK_OP_LIST)    st = "正在刷新备份列表...";
        lv_label_set_text(c->bak_status_lbl, st);
        lv_obj_set_style_text_color(c->bak_status_lbl, UI_COLOR(UI_COL_BLUE), 0);
    }
    sync_bak_controls(c);

    pthread_t th;
    if (pthread_create(&th, NULL, backup_worker, job) == 0) {
        pthread_detach(th);
    } else {
        free(job);
        pthread_mutex_lock(&c->mu);
        c->bak_busy = false;
        pthread_mutex_unlock(&c->mu);
        sync_bak_controls(c);
        a7_app_toast(c->app, "启动备份线程失败", 1500);
    }
}

/* ---------------- Dynamic List Builders (Tab 1 & Tab 2) ---------------- */

static void rebuild_doc_list(term_ctx_t *c) {
    if (!c->doc_list) return;
    lv_obj_clean(c->doc_list);

    pthread_mutex_lock(&c->mu);
    bool exec_ok = c->doc_exec_ok;
    size_t cnt = c->doc_count;
    size_t pass = c->doc_pass_cnt;
    size_t warn = c->doc_warn_cnt;
    size_t fail = c->doc_fail_cnt;
    char err_copy[160];
    snprintf(err_copy, sizeof(err_copy), "%s", c->doc_err_msg);
    pthread_mutex_unlock(&c->mu);

    if (!exec_ok || cnt == 0u) {
        lv_obj_t *hint = lv_label_create(c->doc_list);
        lv_label_set_text(hint,
                          (err_copy[0] != '\0')
                              ? err_copy
                              : "点击开始体检运行 a7-doctor --json");
        lv_obj_set_width(hint, 600);
        lv_label_set_long_mode(hint, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_align(hint, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(hint, UI_FONT_14, 0);
        lv_obj_set_style_text_color(hint, UI_COLOR(UI_COL_MUTED), 0);
        lv_obj_set_style_pad_top(hint, 36, 0);
        return;
    }

    if (c->doc_summary_lbl) {
        char sbuf[96];
        snprintf(sbuf, sizeof(sbuf), "健康检查: %u 通过 / %u 警告 / %u 异常",
                 (unsigned)pass, (unsigned)warn, (unsigned)fail);
        lv_label_set_text(c->doc_summary_lbl, sbuf);
        uint32_t scol = (fail > 0u) ? UI_COL_RED :
                        (warn > 0u) ? UI_COL_ORANGE : UI_COL_GREEN;
        lv_obj_set_style_text_color(c->doc_summary_lbl, UI_COLOR(scol), 0);
    }

    for (size_t i = 0u; i < cnt; i++) {
        doc_item_t it;
        pthread_mutex_lock(&c->mu);
        it = c->doc_items[i];
        pthread_mutex_unlock(&c->mu);

        lv_obj_t *row = lv_obj_create(c->doc_list);
        ui_style_clear_container(row);
        lv_obj_set_width(row, 610);
        lv_obj_set_height(row, LV_SIZE_CONTENT);
        lv_obj_set_style_min_height(row, 28, 0);
        lv_obj_set_style_bg_color(row, UI_COLOR(UI_COL_SURFACE_ROW), 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(row, 8, 0);
        lv_obj_set_style_pad_hor(row, 8, 0);
        lv_obj_set_style_pad_ver(row, 4, 0);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START,
                              LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(row, 8, 0);

        uint32_t pill_bg = UI_COL_TINT_GREEN;
        uint32_t pill_fg = UI_COL_GREEN;
        const char *pill_txt = "通过";
        if (it.status == DOC_WARN) {
            pill_bg = UI_COL_TINT_ORANGE;
            pill_fg = UI_COL_ORANGE;
            pill_txt = "警告";
        } else if (it.status == DOC_FAIL) {
            pill_bg = TERM_COL_TINT_RED;
            pill_fg = UI_COL_RED;
            pill_txt = "异常";
        }

        lv_obj_t *pill = lv_obj_create(row);
        ui_style_clear_container(pill);
        lv_obj_set_size(pill, 44, 20);
        lv_obj_set_style_bg_color(pill, UI_COLOR(pill_bg), 0);
        lv_obj_set_style_bg_opa(pill, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(pill, 10, 0);

        lv_obj_t *plbl = lv_label_create(pill);
        lv_label_set_text(plbl, pill_txt);
        lv_obj_set_style_text_font(plbl, UI_FONT_14, 0);
        lv_obj_set_style_text_color(plbl, UI_COLOR(pill_fg), 0);
        lv_obj_center(plbl);

        lv_obj_t *txt_col = lv_obj_create(row);
        ui_style_clear_container(txt_col);
        lv_obj_set_width(txt_col, 540);
        lv_obj_set_height(txt_col, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(txt_col, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(txt_col, LV_FLEX_ALIGN_START,
                              LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        lv_obj_set_style_pad_row(txt_col, 1, 0);

        lv_obj_t *nlbl = lv_label_create(txt_col);
        lv_label_set_text(nlbl, it.name);
        lv_obj_set_width(nlbl, 540);
        lv_label_set_long_mode(nlbl, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_font(nlbl, UI_FONT_14, 0);
        lv_obj_set_style_text_color(nlbl, UI_COLOR(UI_COL_TEXT), 0);

        if (it.detail[0] != '\0') {
            lv_obj_t *dlbl = lv_label_create(txt_col);
            lv_label_set_text(dlbl, it.detail);
            lv_obj_set_width(dlbl, 540);
            lv_label_set_long_mode(dlbl, LV_LABEL_LONG_WRAP);
            lv_obj_set_style_text_font(dlbl, UI_FONT_14, 0);
            lv_obj_set_style_text_color(dlbl, UI_COLOR(UI_COL_MUTED), 0);
        }
    }
    lv_obj_scroll_to_y(c->doc_list, 0, LV_ANIM_OFF);
}

static void on_bak_verify_clicked(lv_event_t *e) {
    term_ctx_t *c = &g_term;
    size_t idx = (size_t)(uintptr_t)lv_event_get_user_data(e);
    if (idx >= c->bak_count) return;
    clear_restore_confirm(c);
    start_backup_op(c, BAK_OP_VERIFY, c->bak_items[idx].path, c->bak_items[idx].name);
}

static void on_bak_restore_clicked(lv_event_t *e) {
    term_ctx_t *c = &g_term;
    size_t idx = (size_t)(uintptr_t)lv_event_get_user_data(e);
    if (idx >= c->bak_count) return;

    uint64_t now = a7_app_now_ms();
    if (c->restore_confirm_idx == (int)idx && now <= c->restore_confirm_until_ms) {
        clear_restore_confirm(c);
        start_backup_op(c, BAK_OP_RESTORE, c->bak_items[idx].path, c->bak_items[idx].name);
        return;
    }

    clear_restore_confirm(c);
    c->restore_confirm_idx = (int)idx;
    c->restore_confirm_until_ms = now + BAK_CONFIRM_WINDOW_MS;
    if (c->bak_restore_btns[idx]) {
        lv_obj_set_style_bg_color(c->bak_restore_btns[idx], UI_COLOR(UI_COL_RED), 0);
    }
    if (c->bak_restore_lbls[idx]) {
        lv_label_set_text(c->bak_restore_lbls[idx], "确认?");
    }
    a7_app_toast(c->app, "再次点击「确认?」以恢复此备份（5秒内有效）", 2000);
}

static void rebuild_bak_list(term_ctx_t *c) {
    if (!c->bak_list) return;
    lv_obj_clean(c->bak_list);
    memset(c->bak_restore_btns, 0, sizeof(c->bak_restore_btns));
    memset(c->bak_restore_lbls, 0, sizeof(c->bak_restore_lbls));
    c->restore_confirm_idx = -1;
    c->restore_confirm_until_ms = 0ULL;

    if (c->bak_count == 0u) {
        lv_obj_t *empty = lv_label_create(c->bak_list);
        lv_label_set_text(empty, "暂无备份文件 · 点击「立即备份」安全打包系统配置与数据");
        lv_obj_set_width(empty, 600);
        lv_label_set_long_mode(empty, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_align(empty, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(empty, UI_FONT_14, 0);
        lv_obj_set_style_text_color(empty, UI_COLOR(UI_COL_MUTED), 0);
        lv_obj_set_style_pad_top(empty, 36, 0);
        return;
    }

    for (size_t i = 0u; i < c->bak_count && i < BAK_MAX_ITEMS; i++) {
        const bak_item_t *it = &c->bak_items[i];

        lv_obj_t *row = lv_obj_create(c->bak_list);
        ui_style_clear_container(row);
        lv_obj_set_size(row, 610, 30);
        lv_obj_set_style_bg_color(row, UI_COLOR(UI_COL_SURFACE_ROW), 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(row, 8, 0);
        lv_obj_set_style_pad_hor(row, 8, 0);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN,
                              LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(row, 6, 0);

        lv_obj_t *nlbl = lv_label_create(row);
        lv_label_set_text(nlbl, it->name);
        lv_obj_set_width(nlbl, 270);
        lv_label_set_long_mode(nlbl, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_font(nlbl, UI_FONT_14, 0);
        lv_obj_set_style_text_color(nlbl, UI_COLOR(UI_COL_TEXT), 0);

        char kb_str[24];
        format_kb_str(it->size_bytes, kb_str, sizeof(kb_str));
        char meta[64];
        snprintf(meta, sizeof(meta), "%s · %s", kb_str, it->date_str);

        lv_obj_t *mlbl = lv_label_create(row);
        lv_label_set_text(mlbl, meta);
        lv_obj_set_width(mlbl, 198);
        lv_label_set_long_mode(mlbl, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_font(mlbl, UI_FONT_14, 0);
        lv_obj_set_style_text_color(mlbl, UI_COLOR(UI_COL_MUTED), 0);

        lv_obj_t *acts = lv_obj_create(row);
        ui_style_clear_container(acts);
        lv_obj_set_size(acts, 110, 24);
        lv_obj_set_flex_flow(acts, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(acts, LV_FLEX_ALIGN_END,
                              LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(acts, 6, 0);

        lv_obj_t *vbtn = lv_button_create(acts);
        lv_obj_set_size(vbtn, 50, 22);
        ui_style_button(vbtn, UI_COL_INDIGO, UI_COL_TEXT, 8);
        ui_anim_bind_press_feedback(vbtn);
        lv_obj_add_event_cb(vbtn, on_bak_verify_clicked, LV_EVENT_CLICKED, (void *)(uintptr_t)i);
        lv_obj_t *vlbl = lv_label_create(vbtn);
        lv_label_set_text(vlbl, "校验");
        lv_obj_set_style_text_font(vlbl, UI_FONT_14, 0);
        lv_obj_center(vlbl);

        lv_obj_t *rbtn = lv_button_create(acts);
        lv_obj_set_size(rbtn, 52, 22);
        ui_style_button(rbtn, UI_COL_ORANGE, UI_COL_TEXT, 8);
        ui_anim_bind_press_feedback(rbtn);
        lv_obj_add_event_cb(rbtn, on_bak_restore_clicked, LV_EVENT_CLICKED, (void *)(uintptr_t)i);
        lv_obj_t *rlbl = lv_label_create(rbtn);
        lv_label_set_text(rlbl, "恢复");
        lv_obj_set_style_text_font(rlbl, UI_FONT_14, 0);
        lv_obj_center(rlbl);

        c->bak_restore_btns[i] = rbtn;
        c->bak_restore_lbls[i] = rlbl;
    }
    lv_obj_scroll_to_y(c->bak_list, 0, LV_ANIM_OFF);
}

/* ---------------- Tab Switching ---------------- */

static void switch_tab(term_ctx_t *c, term_tab_t tab) {
    c->active_tab = tab;
    clear_restore_confirm(c);
    for (int i = 0; i < 3; i++) {
        bool active = ((int)tab == i);
        if (c->pages[i]) {
            if (active) lv_obj_remove_flag(c->pages[i], LV_OBJ_FLAG_HIDDEN);
            else        lv_obj_add_flag(c->pages[i], LV_OBJ_FLAG_HIDDEN);
        }
        if (c->tab_btns[i]) {
            lv_obj_set_style_bg_color(c->tab_btns[i],
                                      UI_COLOR(active ? UI_COL_BLUE : UI_COL_SURFACE), 0);
        }
    }
    if (tab == TAB_BACKUP && c->bak_items) {
        c->bak_count = scan_backup_dir(c->bak_items, BAK_MAX_ITEMS);
        rebuild_bak_list(c);
    }
    update_status_badge(c);
}

/* ---------------- Event Handlers ---------------- */

static void on_tab_clicked(lv_event_t *e) {
    term_ctx_t *c = &g_term;
    intptr_t idx = (intptr_t)lv_event_get_user_data(e);
    if (idx >= 0 && idx < 3) {
        switch_tab(c, (term_tab_t)idx);
    }
}

static void on_ime_cmd_done(bool confirmed, const char *text, void *ud) {
    term_ctx_t *c = (term_ctx_t *)ud;
    c->ime_modal = NULL;
    if (!confirmed || !text) return;

    char buf[TERM_CMD_MAX];
    snprintf(buf, sizeof(buf), "%s", text);
    a_trim_ws(buf);
    if (buf[0] == '\0') return;

    snprintf(c->last_ime_cmd, sizeof(c->last_ime_cmd), "%s", buf);
    start_shell_cmd(c, buf);
}

static void on_quick_chip_clicked(lv_event_t *e) {
    term_ctx_t *c = &g_term;
    size_t idx = (size_t)(uintptr_t)lv_event_get_user_data(e);
    if (idx >= QUICK_CMD_COUNT) return;

    if (!k_quick_cmds[idx].cmd) {
        if (c->ime_modal) return;
        a7_ime_opts_t opts;
        memset(&opts, 0, sizeof(opts));
        opts.title = "输入命令";
        opts.initial_text = c->last_ime_cmd;
        opts.placeholder = "例如: uname -a && df -h";
        opts.max_len = TERM_CMD_MAX - 1u;
        opts.password_mode = false;
        opts.on_done = on_ime_cmd_done;
        opts.user_data = c;
        c->ime_modal = a7_ime_open(lv_layer_top(), &opts);
        return;
    }

    start_shell_cmd(c, k_quick_cmds[idx].cmd);
}

static void on_stop_clicked(lv_event_t *e) {
    term_ctx_t *c = (term_ctx_t *)lv_event_get_user_data(e);
    pid_t pid_to_kill = -1;
    pthread_mutex_lock(&c->mu);
    if (c->cmd_busy) {
        c->cmd_cancel = true;
        pid_to_kill = c->cmd_child_pid;
    }
    pthread_mutex_unlock(&c->mu);

    if (pid_to_kill > 0) {
        (void)kill(-pid_to_kill, SIGKILL);
        a7_app_toast(c->app, "正在终止命令...", 1200);
    }
}

static void on_clear_clicked(lv_event_t *e) {
    term_ctx_t *c = (term_ctx_t *)lv_event_get_user_data(e);
    char banner[512];
    build_welcome_banner(banner, sizeof(banner));

    pthread_mutex_lock(&c->mu);
    c->term_len = 0u;
    c->term_error_color = false;
    if (c->term_buf) {
        c->term_buf[0] = '\0';
        term_buf_append_str_locked(c, banner);
    }
    pthread_mutex_unlock(&c->mu);

    flush_term_output_ui(c, true);
}

static void on_copy_term_clicked(lv_event_t *e) {
    term_ctx_t *c = (term_ctx_t *)lv_event_get_user_data(e);
    if (!c) return;

    char clip_buf[512];
    size_t take = 0u;
    pthread_mutex_lock(&c->mu);
    if (c->term_buf && c->term_len > 0u) {
        take = (c->term_len > 500u) ? 500u : c->term_len;
        const char *src = c->term_buf + (c->term_len - take);
        while (take > 0u && (((unsigned char)*src) & 0xC0u) == 0x80u) {
            src++;
            take--;
        }
        if (take > 0u) {
            memcpy(clip_buf, src, take);
        }
    }
    pthread_mutex_unlock(&c->mu);
    clip_buf[take] = '\0';

    if (take == 0u) {
        a7_app_toast(c->app, "暂无可复制输出", 1200);
        return;
    }

    (void)a7_clip_set(clip_buf, "term");
    a7_app_toast(c->app, "已复制终端输出", 1400);
}

static void on_doc_run_clicked(lv_event_t *e) {
    term_ctx_t *c = (term_ctx_t *)lv_event_get_user_data(e);
    start_doctor_run(c);
}

static void on_bak_create_clicked(lv_event_t *e) {
    term_ctx_t *c = (term_ctx_t *)lv_event_get_user_data(e);
    clear_restore_confirm(c);
    start_backup_op(c, BAK_OP_CREATE, NULL, NULL);
}

static void on_bak_refresh_clicked(lv_event_t *e) {
    term_ctx_t *c = (term_ctx_t *)lv_event_get_user_data(e);
    clear_restore_confirm(c);
    start_backup_op(c, BAK_OP_LIST, NULL, NULL);
}

/* ---------------- App Runtime Callbacks ---------------- */

static void on_app_key(a7_app_t *app, a7_key_event_t ev, void *ud) {
    term_ctx_t *c = (term_ctx_t *)ud;
    if (ev == A7_KEY_HOME_SHORT) {
        if (c->ime_modal) {
            a7_ime_close(c->ime_modal);
            c->ime_modal = NULL;
        } else {
            a7_app_quit(app);
        }
    }
}

static void on_app_tick(a7_app_t *app, uint64_t now_ms, void *ud) {
    (void)app;
    term_ctx_t *c = (term_ctx_t *)ud;

    /* 1. Stream terminal output & handle completion */
    flush_term_output_ui(c, false);

    bool cmd_finished = false;
    bool cmd_timed_out = false;
    bool cmd_cancelled = false;
    int  cmd_exit = 0;
    pthread_mutex_lock(&c->mu);
    if (c->cmd_done) {
        cmd_finished = true;
        cmd_timed_out = c->cmd_timed_out;
        cmd_cancelled = c->cmd_was_cancelled;
        cmd_exit = c->cmd_exit_code;
        c->cmd_done = false;
    }
    pthread_mutex_unlock(&c->mu);

    if (cmd_finished) {
        flush_term_output_ui(c, true);
        sync_term_controls(c);
        if (cmd_cancelled) {
            a7_app_toast(c->app, "命令已停止", 1300);
        } else if (cmd_timed_out) {
            a7_app_toast(c->app, "命令超时 (15秒) 已终止", 1800);
        } else if (cmd_exit != 0) {
            char tbuf[48];
            snprintf(tbuf, sizeof(tbuf), "命令结束 (退出码 %d)", cmd_exit);
            a7_app_toast(c->app, tbuf, 1500);
        }
    }

    /* 2. Handle doctor completion */
    bool doc_finished = false;
    bool doc_ok = false;
    pthread_mutex_lock(&c->mu);
    if (c->doc_done) {
        doc_finished = true;
        doc_ok = c->doc_exec_ok;
        c->doc_done = false;
    }
    pthread_mutex_unlock(&c->mu);

    if (doc_finished) {
        sync_doc_controls(c);
        rebuild_doc_list(c);
        if (!doc_ok && c->doc_summary_lbl) {
            lv_label_set_text(c->doc_summary_lbl, "未能执行 a7-doctor --json");
            lv_obj_set_style_text_color(c->doc_summary_lbl, UI_COLOR(UI_COL_ORANGE), 0);
        }
        a7_app_toast(c->app, doc_ok ? "系统体检完成" : "当前环境未找到 a7-doctor", 1600);
    }

    /* 3. Handle backup worker completion */
    bool bak_finished = false;
    bool bak_ok = false;
    bool bak_has_list = false;
    bak_op_t bak_op = BAK_OP_NONE;
    char bak_msg[160];
    bak_msg[0] = '\0';

    pthread_mutex_lock(&c->mu);
    if (c->bak_done) {
        bak_finished = true;
        bak_ok = c->bak_ok;
        bak_has_list = c->bak_has_list;
        bak_op = c->bak_op;
        snprintf(bak_msg, sizeof(bak_msg), "%s", c->bak_msg);
        if (bak_has_list && c->bak_items && c->bak_worker_items) {
            size_t cnt = c->bak_worker_count;
            if (cnt > BAK_MAX_ITEMS) cnt = BAK_MAX_ITEMS;
            memcpy(c->bak_items, c->bak_worker_items, cnt * sizeof(*c->bak_items));
            c->bak_count = cnt;
        }
        c->bak_done = false;
    }
    pthread_mutex_unlock(&c->mu);

    if (bak_finished) {
        sync_bak_controls(c);
        if (bak_has_list) {
            rebuild_bak_list(c);
        }
        if (c->bak_status_lbl && bak_msg[0] != '\0') {
            lv_label_set_text(c->bak_status_lbl, bak_msg);
            uint32_t mcol = (bak_op == BAK_OP_LIST)
                                ? UI_COL_MUTED
                                : (bak_ok ? UI_COL_GREEN : UI_COL_RED);
            lv_obj_set_style_text_color(c->bak_status_lbl, UI_COLOR(mcol), 0);
        }
        if (bak_op != BAK_OP_LIST && bak_msg[0] != '\0') {
            a7_app_toast(c->app, bak_msg, 1800);
        }
        if (bak_op == BAK_OP_CREATE && bak_ok) {
            (void)a7_notify_push(A7_NOTIFY_INFO, "backup", "系统备份完成",
                                 "已安全打包至 /userdisk/a7os/backups");
        }
    }

    /* 4. Expire 2-tap restore confirmation after 5 seconds */
    if (c->restore_confirm_idx >= 0 && now_ms > c->restore_confirm_until_ms) {
        clear_restore_confirm(c);
    }
}

/* ---------------- UI Builders ---------------- */

static lv_obj_t *make_pill_btn(lv_obj_t *parent, const char *txt, uint32_t bg,
                               int32_t w, int32_t h, int32_t radius,
                               lv_event_cb_t cb, void *ud, lv_obj_t **out_lbl) {
    lv_obj_t *btn = lv_button_create(parent);
    if (w > 0) lv_obj_set_width(btn, w);
    else       lv_obj_set_width(btn, LV_SIZE_CONTENT);
    lv_obj_set_height(btn, h);
    ui_style_button(btn, bg, UI_COL_TEXT, radius);
    if (w <= 0) lv_obj_set_style_pad_hor(btn, 9, 0);
    ui_anim_bind_press_feedback(btn);
    if (cb) lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, ud);

    lv_obj_t *lbl = lv_label_create(btn);
    lv_label_set_text(lbl, txt);
    lv_obj_set_style_text_font(lbl, UI_FONT_14, 0);
    lv_obj_center(lbl);
    if (out_lbl) *out_lbl = lbl;
    return btn;
}

static void build_topbar_tabs(term_ctx_t *c) {
    lv_obj_t *tc = a7_app_topbar_center(c->app);
    lv_obj_set_width(tc, 206);

    static const char *const k_tab_names[3] = { "终端", "体检", "备份" };

    for (int i = 0; i < 3; i++) {
        lv_obj_t *btn = lv_button_create(tc);
        lv_obj_set_size(btn, 62, 22);
        ui_style_button(btn, (i == 0) ? UI_COL_BLUE : UI_COL_SURFACE, UI_COL_TEXT, 11);
        ui_anim_bind_press_feedback(btn);
        lv_obj_add_event_cb(btn, on_tab_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)i);

        lv_obj_t *lbl = lv_label_create(btn);
        lv_label_set_text(lbl, k_tab_names[i]);
        lv_obj_set_style_text_font(lbl, UI_FONT_14, 0);
        lv_obj_center(lbl);
        c->tab_btns[i] = btn;
    }
}

static void build_tab_term(term_ctx_t *c, lv_obj_t *body) {
    lv_obj_t *page = lv_obj_create(body);
    ui_style_clear_container(page);
    lv_obj_set_pos(page, 0, 0);
    lv_obj_set_size(page, UI_W, UI_CONTENT_H);
    c->pages[TAB_TERM] = page;

    /* Top bar row (y=4, h=28): scrollable quick-command chips + Stop/Clear */
    lv_obj_t *top_row = lv_obj_create(page);
    ui_style_clear_container(top_row);
    lv_obj_set_pos(top_row, 8, 4);
    lv_obj_set_size(top_row, 624, 28);
    lv_obj_set_flex_flow(top_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(top_row, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *chips = lv_obj_create(top_row);
    ui_style_clear_container(chips);
    lv_obj_set_size(chips, 470, 28);
    lv_obj_add_flag(chips, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(chips, LV_DIR_HOR);
    lv_obj_set_scrollbar_mode(chips, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_flex_flow(chips, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(chips, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(chips, 5, 0);

    for (size_t i = 0u; i < QUICK_CMD_COUNT; i++) {
        uint32_t bg = (i == 0u) ? UI_COL_BLUE : UI_COL_SURFACE_HI;
        (void)make_pill_btn(chips, k_quick_cmds[i].label, bg,
                            0, 24, 12, on_quick_chip_clicked,
                            (void *)(uintptr_t)i, NULL);
    }

    lv_obj_t *rbtns = lv_obj_create(top_row);
    ui_style_clear_container(rbtns);
    lv_obj_set_size(rbtns, 148, 28);
    lv_obj_set_flex_flow(rbtns, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(rbtns, LV_FLEX_ALIGN_END,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(rbtns, 4, 0);

    c->btn_stop = make_pill_btn(rbtns, "停止", UI_COL_SURFACE_HI,
                                46, 24, 10, on_stop_clicked, c, NULL);
    lv_obj_add_state(c->btn_stop, LV_STATE_DISABLED);

    c->btn_clear = make_pill_btn(rbtns, "清空", UI_COL_BTN_SEC,
                                 46, 24, 10, on_clear_clicked, c, NULL);

    c->btn_copy = make_pill_btn(rbtns, "复制", UI_COL_SURFACE_HI,
                                46, 24, 10, on_copy_term_clicked, c, NULL);

    /* Dark terminal console card (y=36, h=102, w=624) */
    c->term_box = lv_obj_create(page);
    ui_style_clear_container(c->term_box);
    lv_obj_set_pos(c->term_box, 8, 36);
    lv_obj_set_size(c->term_box, 624, 102);
    lv_obj_set_style_bg_color(c->term_box, UI_COLOR(TERM_COL_CONSOLE_BG), 0);
    lv_obj_set_style_bg_opa(c->term_box, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(c->term_box, UI_COLOR(TERM_COL_CONSOLE_BORDER), 0);
    lv_obj_set_style_border_width(c->term_box, 1, 0);
    lv_obj_set_style_radius(c->term_box, 10, 0);
    lv_obj_set_style_pad_hor(c->term_box, 8, 0);
    lv_obj_set_style_pad_ver(c->term_box, 6, 0);
    lv_obj_add_flag(c->term_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(c->term_box, LV_DIR_VER);

    c->term_lbl = lv_label_create(c->term_box);
    lv_obj_set_width(c->term_lbl, 604);
    lv_label_set_long_mode(c->term_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(c->term_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(c->term_lbl, UI_COLOR(TERM_COL_OUT_OK), 0);
    lv_obj_set_style_text_line_space(c->term_lbl, 2, 0);
    lv_label_set_text(c->term_lbl, "");
}

static void build_tab_doctor(term_ctx_t *c, lv_obj_t *body) {
    lv_obj_t *page = lv_obj_create(body);
    ui_style_clear_container(page);
    lv_obj_set_pos(page, 0, 0);
    lv_obj_set_size(page, UI_W, UI_CONTENT_H);
    c->pages[TAB_DOCTOR] = page;

    /* Header strip (y=4, h=26, w=624) */
    lv_obj_t *hdr = lv_obj_create(page);
    ui_style_clear_container(hdr);
    lv_obj_set_pos(hdr, 8, 4);
    lv_obj_set_size(hdr, 624, 26);
    lv_obj_set_style_bg_color(hdr, UI_COLOR(UI_COL_SURFACE), 0);
    lv_obj_set_style_bg_opa(hdr, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(hdr, 8, 0);
    lv_obj_set_style_pad_hor(hdr, 10, 0);
    lv_obj_set_flex_flow(hdr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(hdr, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    c->doc_summary_lbl = lv_label_create(hdr);
    lv_label_set_text(c->doc_summary_lbl, "点击右侧运行 17 项深度系统体检");
    lv_obj_set_width(c->doc_summary_lbl, 500);
    lv_label_set_long_mode(c->doc_summary_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(c->doc_summary_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(c->doc_summary_lbl, UI_COLOR(UI_COL_MUTED), 0);

    c->doc_run_btn = make_pill_btn(hdr, "开始体检", UI_COL_BLUE,
                                   84, 22, 10, on_doc_run_clicked, c, &c->doc_run_lbl);

    /* Scrollable checklist (y=34, h=104, w=624) */
    c->doc_list = lv_obj_create(page);
    ui_style_clear_container(c->doc_list);
    lv_obj_set_pos(c->doc_list, 8, 34);
    lv_obj_set_size(c->doc_list, 624, 104);
    lv_obj_set_style_bg_color(c->doc_list, UI_COLOR(UI_COL_SURFACE), 0);
    lv_obj_set_style_bg_opa(c->doc_list, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(c->doc_list, 10, 0);
    lv_obj_set_style_pad_hor(c->doc_list, 6, 0);
    lv_obj_set_style_pad_ver(c->doc_list, 5, 0);
    lv_obj_set_style_pad_row(c->doc_list, 4, 0);
    lv_obj_set_flex_flow(c->doc_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(c->doc_list, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(c->doc_list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(c->doc_list, LV_DIR_VER);

    rebuild_doc_list(c);
}

static void build_tab_backup(term_ctx_t *c, lv_obj_t *body) {
    lv_obj_t *page = lv_obj_create(body);
    ui_style_clear_container(page);
    lv_obj_set_pos(page, 0, 0);
    lv_obj_set_size(page, UI_W, UI_CONTENT_H);
    c->pages[TAB_BACKUP] = page;

    /* Top strip (y=4, h=28, w=624) */
    lv_obj_t *top = lv_obj_create(page);
    ui_style_clear_container(top);
    lv_obj_set_pos(top, 8, 4);
    lv_obj_set_size(top, 624, 28);
    lv_obj_set_flex_flow(top, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(top, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *lbtns = lv_obj_create(top);
    ui_style_clear_container(lbtns);
    lv_obj_set_size(lbtns, 166, 28);
    lv_obj_set_flex_flow(lbtns, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(lbtns, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(lbtns, 6, 0);

    c->bak_create_btn = make_pill_btn(lbtns, "立即备份", UI_COL_BLUE,
                                      80, 26, 10, on_bak_create_clicked, c, &c->bak_create_lbl);
    c->bak_refresh_btn = make_pill_btn(lbtns, "刷新列表", UI_COL_BTN_SEC,
                                       76, 26, 10, on_bak_refresh_clicked, c, NULL);

    c->bak_status_lbl = lv_label_create(top);
    lv_label_set_text(c->bak_status_lbl, "不含 API 密钥 · 安全打包");
    lv_obj_set_width(c->bak_status_lbl, 446);
    lv_label_set_long_mode(c->bak_status_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(c->bak_status_lbl, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_style_text_font(c->bak_status_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(c->bak_status_lbl, UI_COLOR(UI_COL_MUTED), 0);

    /* Scrollable backup list (y=36, h=102, w=624) */
    c->bak_list = lv_obj_create(page);
    ui_style_clear_container(c->bak_list);
    lv_obj_set_pos(c->bak_list, 8, 36);
    lv_obj_set_size(c->bak_list, 624, 102);
    lv_obj_set_style_bg_color(c->bak_list, UI_COLOR(UI_COL_SURFACE), 0);
    lv_obj_set_style_bg_opa(c->bak_list, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(c->bak_list, 10, 0);
    lv_obj_set_style_pad_hor(c->bak_list, 6, 0);
    lv_obj_set_style_pad_ver(c->bak_list, 5, 0);
    lv_obj_set_style_pad_row(c->bak_list, 4, 0);
    lv_obj_set_flex_flow(c->bak_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(c->bak_list, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(c->bak_list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(c->bak_list, LV_DIR_VER);

    rebuild_bak_list(c);
}

static void build_ui(term_ctx_t *c) {
    build_topbar_tabs(c);
    lv_obj_t *body = a7_app_content(c->app);
    build_tab_term(c, body);
    build_tab_doctor(c, body);
    build_tab_backup(c, body);
}

/* ---------------- Tab Argument / Env Parsing ---------------- */

static term_tab_t parse_tab_value(const char *s, term_tab_t fallback) {
    if (!s || s[0] == '\0') return fallback;
    if (strcmp(s, "0") == 0 || a_streq_ci(s, "term"))   return TAB_TERM;
    if (strcmp(s, "1") == 0 || a_streq_ci(s, "doctor")) return TAB_DOCTOR;
    if (strcmp(s, "2") == 0 || a_streq_ci(s, "backup")) return TAB_BACKUP;
    return fallback;
}

/* ---------------- Entry Point ---------------- */

int main(int argc, char **argv) {
    term_tab_t init_tab = parse_tab_value(getenv("A7_PREVIEW_TAB"), TAB_TERM);
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--tab") == 0 && i + 1 < argc) {
            init_tab = parse_tab_value(argv[i + 1], init_tab);
            i++;
        }
    }

    memset(&g_term, 0, sizeof(g_term));
    pthread_mutex_init(&g_term.mu, NULL);
    g_term.cmd_child_pid = -1;
    g_term.doc_child_pid = -1;
    g_term.bak_child_pid = -1;
    g_term.restore_confirm_idx = -1;

    /* Heap-allocate all large buffers (zero >4 KB stack arrays) */
    g_term.term_buf         = (char *)calloc(1u, TERM_BUF_CAP);
    g_term.term_ui_buf      = (char *)calloc(1u, TERM_BUF_CAP);
    g_term.doc_items        = (doc_item_t *)calloc(DOC_MAX_CHECKS, sizeof(*g_term.doc_items));
    g_term.bak_items        = (bak_item_t *)calloc(BAK_MAX_ITEMS, sizeof(*g_term.bak_items));
    g_term.bak_worker_items = (bak_item_t *)calloc(BAK_MAX_ITEMS, sizeof(*g_term.bak_worker_items));

    if (!g_term.term_buf || !g_term.term_ui_buf || !g_term.doc_items ||
        !g_term.bak_items || !g_term.bak_worker_items) {
        fprintf(stderr, "a7-term: heap allocation failed\n");
        free(g_term.term_buf);
        free(g_term.term_ui_buf);
        free(g_term.doc_items);
        free(g_term.bak_items);
        free(g_term.bak_worker_items);
        pthread_mutex_destroy(&g_term.mu);
        return 1;
    }

    /* Populate welcoming 3-line system banner via uname() & sysinfo() (zero fork) */
    char banner[512];
    build_welcome_banner(banner, sizeof(banner));
    term_buf_append_str_locked(&g_term, banner);

    a7_app_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.app_id = "a7-term";
    cfg.title = "系统终端";
    cfg.voice_raw_mode = false;
    cfg.idle_timeout_sec = 120;
    cfg.on_key = on_app_key;
    cfg.on_tick = on_app_tick;
    cfg.user_data = &g_term;

    g_term.app = a7_app_init(&cfg);
    if (!g_term.app) {
        fprintf(stderr, "a7-term: a7_app_init failed\n");
        free(g_term.term_buf);
        free(g_term.term_ui_buf);
        free(g_term.doc_items);
        free(g_term.bak_items);
        free(g_term.bak_worker_items);
        pthread_mutex_destroy(&g_term.mu);
        return 1;
    }

    build_ui(&g_term);
    flush_term_output_ui(&g_term, true);
    switch_tab(&g_term, init_tab);
    sync_term_controls(&g_term);
    sync_doc_controls(&g_term);
    sync_bak_controls(&g_term);

    int rc = a7_app_run(g_term.app);

    if (g_term.ime_modal) {
        a7_ime_close(g_term.ime_modal);
        g_term.ime_modal = NULL;
    }

    /* Cancel and terminate any running child process groups cleanly */
    pid_t pids_to_kill[3] = { -1, -1, -1 };
    pthread_mutex_lock(&g_term.mu);
    g_term.cmd_cancel = true;
    g_term.doc_cancel = true;
    g_term.bak_cancel = true;
    pids_to_kill[0] = g_term.cmd_child_pid;
    pids_to_kill[1] = g_term.doc_child_pid;
    pids_to_kill[2] = g_term.bak_child_pid;
    pthread_mutex_unlock(&g_term.mu);

    for (int i = 0; i < 3; i++) {
        if (pids_to_kill[i] > 0) {
            (void)kill(-pids_to_kill[i], SIGKILL);
        }
    }

    /* Briefly wait for detached workers to reap killed children */
    for (int w = 0; w < 15; w++) {
        pthread_mutex_lock(&g_term.mu);
        bool busy = g_term.cmd_busy || g_term.doc_busy || g_term.bak_busy;
        pthread_mutex_unlock(&g_term.mu);
        if (!busy) break;
        usleep(10000);
    }

    a7_app_deinit(g_term.app);

    pthread_mutex_lock(&g_term.mu);
    bool workers_busy = g_term.cmd_busy || g_term.doc_busy || g_term.bak_busy;
    pthread_mutex_unlock(&g_term.mu);

    if (workers_busy) {
        /* Detached worker still running; exit immediately without destroying mutex/state */
        fflush(NULL);
        _exit(rc);
    }

    pthread_mutex_destroy(&g_term.mu);
    free(g_term.term_buf);
    free(g_term.term_ui_buf);
    free(g_term.doc_items);
    free(g_term.bak_items);
    free(g_term.bak_worker_items);
    return rc;
}
