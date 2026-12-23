#include "sys_log.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define A7_LOG_DIR           "/userdisk/a7os/logs"
#define A7_LOG_OLD_PATH      "/userdisk/a7os/logs/a7-shell.log.old"
#define A7_LOG_FLAG_STAGE1   "/userdisk/a7os/etc/debug_log"
#define A7_LOG_FLAG_STAGE2   "/userdata/a7os/debug_log"
#define A7_LOG_MAX_BYTES     (512 * 1024)

static pthread_mutex_t g_log_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_log_enabled = 0;
static const char *g_flag_path = A7_LOG_FLAG_STAGE1;

static bool log_mkdir_p(const char *dir_path, mode_t mode) {
    if (!dir_path || dir_path[0] == '\0') {
        return false;
    }

    char tmp[256];
    size_t len = strlen(dir_path);
    if (len >= sizeof(tmp)) {
        return false;
    }
    memcpy(tmp, dir_path, len + 1);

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

static bool ensure_parent_dir(const char *file_path) {
    if (!file_path) {
        return false;
    }
    const char *slash = strrchr(file_path, '/');
    if (!slash || slash == file_path) {
        return true;
    }

    char dir[256];
    size_t len = (size_t)(slash - file_path);
    if (len >= sizeof(dir)) {
        return false;
    }
    memcpy(dir, file_path, len);
    dir[len] = '\0';
    return log_mkdir_p(dir, 0755);
}

static bool write_flag_file(const char *path, bool enabled) {
    if (!path || !ensure_parent_dir(path)) {
        return false;
    }

    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) {
        return false;
    }

    const char *val = enabled ? "1\n" : "0\n";
    size_t len = 2;
    size_t written = 0;
    while (written < len) {
        ssize_t n = write(fd, val + written, len - written);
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

static bool read_flag_file(const char *path) {
    if (!path) {
        return false;
    }

    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }

    char buf[32];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) {
        return false;
    }
    buf[n] = '\0';

    const char *p = buf;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
        p++;
    }
    return (*p == '1');
}

static void append_log_locked(const char *tag, const char *msg) {
    struct stat st;
    if (stat(A7_LOG_FILE_PATH, &st) == 0 && st.st_size >= A7_LOG_MAX_BYTES) {
        (void)rename(A7_LOG_FILE_PATH, A7_LOG_OLD_PATH);
    }

    int fd = open(A7_LOG_FILE_PATH, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (fd < 0) {
        (void)log_mkdir_p(A7_LOG_DIR, 0755);
        fd = open(A7_LOG_FILE_PATH, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
        if (fd < 0) {
            return;
        }
    }

    FILE *fp = fdopen(fd, "a");
    if (!fp) {
        close(fd);
        return;
    }

    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) {
        ts.tv_sec = time(NULL);
        ts.tv_nsec = 0;
    }

    struct tm tm_now;
    if (localtime_r(&ts.tv_sec, &tm_now) == NULL) {
        memset(&tm_now, 0, sizeof(tm_now));
    }

    long ms = ts.tv_nsec / 1000000L;
    if (ms < 0) {
        ms = 0;
    } else if (ms > 999) {
        ms = 999;
    }

    fprintf(fp, "[%04d-%02d-%02d %02d:%02d:%02d.%03ld] [%s] %s\n",
            tm_now.tm_year + 1900,
            tm_now.tm_mon + 1,
            tm_now.tm_mday,
            tm_now.tm_hour,
            tm_now.tm_min,
            tm_now.tm_sec,
            ms,
            (tag && tag[0] != '\0') ? tag : "LOG",
            msg ? msg : "");
    (void)fflush(fp);
    (void)fclose(fp);
}

void a7_log_init(bool is_stage2) {
    pthread_mutex_lock(&g_log_lock);
    g_flag_path = is_stage2 ? A7_LOG_FLAG_STAGE2 : A7_LOG_FLAG_STAGE1;
    bool enabled = read_flag_file(g_flag_path);
    if (enabled) {
        (void)log_mkdir_p(A7_LOG_DIR, 0755);
    }
    __atomic_store_n(&g_log_enabled, enabled ? 1 : 0, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_log_lock);
}

bool a7_log_is_enabled(void) {
    return __atomic_load_n(&g_log_enabled, __ATOMIC_ACQUIRE) != 0;
}

bool a7_log_set_enabled(bool enabled) {
    bool ok = false;

    pthread_mutex_lock(&g_log_lock);
    bool was_enabled = (__atomic_load_n(&g_log_enabled, __ATOMIC_RELAXED) != 0);

    if (enabled) {
        bool dir_ok = log_mkdir_p(A7_LOG_DIR, 0755);
        bool flag_ok = write_flag_file(g_flag_path, true);
        __atomic_store_n(&g_log_enabled, 1, __ATOMIC_RELEASE);
        append_log_locked("LOG", "debug logging enabled");
        ok = dir_ok && flag_ok;
    } else {
        if (was_enabled) {
            append_log_locked("LOG", "debug logging disabled");
        }
        __atomic_store_n(&g_log_enabled, 0, __ATOMIC_RELEASE);
        ok = write_flag_file(g_flag_path, false);
    }

    pthread_mutex_unlock(&g_log_lock);
    return ok;
}

void a7_logf(const char *tag, const char *fmt, ...) {
    if (__atomic_load_n(&g_log_enabled, __ATOMIC_ACQUIRE) == 0 || !fmt) {
        return;
    }

    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    if (n < 0) {
        return;
    }

    size_t len = strlen(msg);
    while (len > 0 && (msg[len - 1] == '\n' || msg[len - 1] == '\r')) {
        msg[--len] = '\0';
    }

    pthread_mutex_lock(&g_log_lock);
    if (__atomic_load_n(&g_log_enabled, __ATOMIC_RELAXED) != 0) {
        append_log_locked(tag, msg);
    }
    pthread_mutex_unlock(&g_log_lock);
}
