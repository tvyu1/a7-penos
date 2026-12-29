#include "app_runner.h"
#include "a7_playerd_ctl.h"
#include "a7os/scanner.h"
#include "a7os/system.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define A7_MANIFEST_MAX_BYTES 8192u
#define A7_KILL_GRACE_MS      800u

static uint64_t runner_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000L);
}

static void runner_sleep_ms(int ms) {
    if (ms <= 0) {
        return;
    }
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

static void write_oom_score_adj(int score) {
    int fd = open("/proc/self/oom_score_adj", O_WRONLY | O_CLOEXEC);
    if (fd < 0) return;
    char buf[16];
    int n = snprintf(buf, sizeof(buf), "%d\n", score);
    if (n > 0) (void)write(fd, buf, (size_t)n);
    close(fd);
}

static void write_active_pid(pid_t pid) {
    (void)mkdir("/run/a7os", 0755);
    int fd = open(A7_APP_ACTIVE_PID, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return;
    char buf[24];
    int n = snprintf(buf, sizeof(buf), "%d\n", (int)pid);
    if (n > 0) (void)write(fd, buf, (size_t)n);
    close(fd);
}

static void sanitize_hw_after_app(a7_display_t *disp, a7_input_t *in) {
    /* Never allow a misbehaving or crashed app to leave LED stuck ON or DRM locked */
    (void)a7_scanner_set_led(0);
    if (in) {
        hal_input_resume(in);
    }
    if (disp) {
        for (int attempt = 0; attempt < 6; attempt++) {
            if (hal_display_reacquire(disp)) {
                break;
            }
            runner_sleep_ms(80);
        }
    }
}

static void terminate_process_group(pid_t pid, bool already_reaped, int *wstatus) {
    /* Always sweep the entire session/process group so orphan workers/curl cannot linger */
    (void)kill(-pid, SIGTERM);
    if (!already_reaped) {
        (void)kill(pid, SIGTERM);
    }

    uint64_t deadline = runner_now_ms() + A7_KILL_GRACE_MS;
    bool reaped = already_reaped;
    while (runner_now_ms() < deadline) {
        if (!reaped) {
            pid_t kr = waitpid(pid, wstatus, WNOHANG);
            if (kr == pid || (kr < 0 && errno != EINTR)) {
                reaped = true;
            }
        }
        if (reaped && kill(-pid, 0) != 0 && errno == ESRCH) {
            return;
        }
        runner_sleep_ms(25);
    }

    (void)kill(-pid, SIGKILL);
    if (!reaped) {
        (void)kill(pid, SIGKILL);
        while (waitpid(pid, wstatus, 0) < 0 && errno == EINTR) {}
    }
}

static int compare_manifests_by_id(const void *a, const void *b) {
    const a7_app_manifest_t *ma = (const a7_app_manifest_t *)a;
    const a7_app_manifest_t *mb = (const a7_app_manifest_t *)b;
    return strcmp(ma->id, mb->id);
}

static bool read_manifest_file(const char *path, char *buf, size_t max_bytes) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }

    size_t total = 0;
    for (;;) {
        ssize_t n = read(fd, buf + total, max_bytes - total);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            close(fd);
            return false;
        }
        if (n == 0) {
            break;
        }
        total += (size_t)n;
        if (total == max_bytes) {
            char extra = 0;
            ssize_t more = read(fd, &extra, 1);
            if (more > 0) {
                close(fd);
                return false;
            }
            break;
        }
    }

    close(fd);
    if (total == 0) {
        return false;
    }
    buf[total] = '\0';
    return true;
}

size_t app_runner_scan(const char *apps_dir, a7_app_manifest_t *out, size_t max_apps) {
    if (!out || max_apps == 0) {
        return 0;
    }

    const char *dir_path = (apps_dir && apps_dir[0] != '\0') ? apps_dir : A7_APPS_DEFAULT_DIR;
    DIR *dir = opendir(dir_path);
    if (!dir) {
        return 0;
    }

    size_t count = 0;
    char *json_buf = (char *)malloc(A7_MANIFEST_MAX_BYTES + 1);
    if (!json_buf) {
        closedir(dir);
        return 0;
    }
    struct dirent *ent = NULL;

    while ((ent = readdir(dir)) != NULL && count < max_apps) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
            continue;
        }

        char sub_path[512];
        int n = snprintf(sub_path, sizeof(sub_path), "%s/%s", dir_path, ent->d_name);
        if (n <= 0 || (size_t)n >= sizeof(sub_path)) {
            continue;
        }

        struct stat st;
        if (stat(sub_path, &st) != 0 || !S_ISDIR(st.st_mode)) {
            continue;
        }

        char manifest_path[544];
        n = snprintf(manifest_path, sizeof(manifest_path), "%s/app.json", sub_path);
        if (n <= 0 || (size_t)n >= sizeof(manifest_path)) {
            continue;
        }

        if (!read_manifest_file(manifest_path, json_buf, A7_MANIFEST_MAX_BYTES)) {
            continue;
        }

        a7_app_manifest_t m;
        if (!a7_parse_app_manifest(json_buf, &m)) {
            continue;
        }

        struct stat exec_st;
        if (access(m.exec_path, X_OK) != 0 ||
            stat(m.exec_path, &exec_st) != 0 ||
            !S_ISREG(exec_st.st_mode)) {
            continue;
        }

        out[count++] = m;
    }

    free(json_buf);
    closedir(dir);

    if (count > 1) {
        qsort(out, count, sizeof(out[0]), compare_manifests_by_id);
    }

    return count;
}

size_t app_runner_scan_all(a7_app_manifest_t *out, size_t max_apps) {
    if (!out || max_apps == 0) {
        return 0;
    }

    a7_app_manifest_t *sys_apps = (a7_app_manifest_t *)calloc(A7_MAX_EXTERNAL_APPS, sizeof(*sys_apps));
    a7_app_manifest_t *usr_apps = (a7_app_manifest_t *)calloc(A7_MAX_EXTERNAL_APPS, sizeof(*usr_apps));
    if (!sys_apps || !usr_apps) {
        free(sys_apps);
        free(usr_apps);
        return 0;
    }
    size_t n_sys = app_runner_scan(A7_APPS_SYSTEM_DIR, sys_apps, A7_MAX_EXTERNAL_APPS);
    size_t n_usr = app_runner_scan(A7_APPS_DEFAULT_DIR, usr_apps, A7_MAX_EXTERNAL_APPS);

    size_t count = 0;
    for (size_t i = 0; i < n_sys && count < max_apps; i++) {
        out[count++] = sys_apps[i];
    }

    for (size_t i = 0; i < n_usr; i++) {
        bool replaced = false;
        for (size_t j = 0; j < count; j++) {
            if (strcmp(out[j].id, usr_apps[i].id) == 0) {
                out[j] = usr_apps[i];
                replaced = true;
                break;
            }
        }
        if (!replaced && count < max_apps) {
            out[count++] = usr_apps[i];
        }
    }

    free(sys_apps);
    free(usr_apps);
    if (count > 1) {
        qsort(out, count, sizeof(out[0]), compare_manifests_by_id);
    }
    return count;
}

bool app_runner_find_by_id(const char *id, a7_app_manifest_t *out) {
    if (!id || id[0] == '\0' || !out) {
        return false;
    }
    a7_app_manifest_t *list = (a7_app_manifest_t *)calloc(A7_MAX_EXTERNAL_APPS, sizeof(*list));
    if (!list) {
        return false;
    }
    size_t n = app_runner_scan_all(list, A7_MAX_EXTERNAL_APPS);
    bool found = false;
    for (size_t i = 0; i < n; i++) {
        if (strcmp(list[i].id, id) == 0) {
            *out = list[i];
            found = true;
            break;
        }
    }
    free(list);
    return found;
}

int app_runner_launch(const a7_app_manifest_t *app, a7_display_t *disp, a7_input_t *in) {
    return app_runner_launch_ex(app, disp, in, NULL, NULL, NULL);
}

int app_runner_launch_ex(const a7_app_manifest_t *app,
                         a7_display_t *disp,
                         a7_input_t *in,
                         a7_app_wait_cb_t on_wait_tick,
                         void *wait_ud,
                         int *out_term_sig) {
    if (out_term_sig) {
        *out_term_sig = 0;
    }
    if (!app || app->exec_path[0] != '/' || access(app->exec_path, X_OK) != 0) {
        return -1;
    }

    /* Yield tinyalsa exclusively to other audio apps (e.g. bilipen) while saving music breakpoint */
    if (strcmp(app->id, "music") != 0 &&
        ((app->permissions & A7_APP_PERM_AUDIO) != 0u || strcmp(app->id, "bilipen") == 0)) {
        (void)a7_playerd_pause_release_audio();
    }

    hal_display_release(disp);
    hal_input_suspend(in);

    pid_t pid = fork();
    if (pid < 0) {
        sanitize_hw_after_app(disp, in);
        return -1;
    }

    if (pid == 0) {
        (void)setsid();
        (void)setpgid(0, 0);

        /* Sandbox & decouple child app from system stability:
         * 1. Make OOM killer always prefer sacrificing leaky app over a7-shell/adbd
         * 2. Disable core dumps, bound FDs and process count */
        write_oom_score_adj(500);
        struct rlimit rl_core = { 0, 0 };
        (void)setrlimit(RLIMIT_CORE, &rl_core);
        struct rlimit rl_nofile = { 256, 256 };
        (void)setrlimit(RLIMIT_NOFILE, &rl_nofile);
        struct rlimit rl_nproc = { 128, 128 };
        (void)setrlimit(RLIMIT_NPROC, &rl_nproc);

        (void)setenv("A7OS_IPC_SOCK", A7OS_IPC_SOCK_PATH, 1);
        (void)setenv("A7OS_SDK_API", "1", 1);
        (void)setenv("LD_LIBRARY_PATH", "/userdisk/a7os/lib:/usr/lib:/lib", 1);
        if (app->id[0] != '\0') {
            (void)setenv("A7OS_APP_ID", app->id, 1);
            char data_dir[160];
            (void)mkdir("/userdata/a7os", 0755);
            (void)mkdir("/userdata/a7os/apps", 0755);
            snprintf(data_dir, sizeof(data_dir), "/userdata/a7os/apps/%s", app->id);
            (void)mkdir(data_dir, 0755);
            (void)setenv("A7OS_DATA_DIR", data_dir, 1);
        }
        if (app->cwd[0] != '\0') {
            (void)setenv("A7OS_APP_DIR", app->cwd, 1);
        }
        if (app->cwd[0] == '\0' || chdir(app->cwd) != 0) {
            (void)chdir("/");
        }
        char *argv[] = { (char *)app->exec_path, NULL };
        execv(app->exec_path, argv);
        _exit(127);
    }

    write_active_pid(pid);

    int wstatus = 0;
    bool reaped = false;
    bool killed_externally = false;

    for (;;) {
        pid_t r = waitpid(pid, &wstatus, WNOHANG);
        if (r == pid) {
            reaped = true;
            break;
        }
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }

        if (on_wait_tick && on_wait_tick(wait_ud)) {
            killed_externally = true;
            terminate_process_group(pid, false, &wstatus);
            reaped = true;
            break;
        }

        if (in) {
            if (hal_input_poll_emergency_combo(in, 50)) {
                killed_externally = true;
                terminate_process_group(pid, false, &wstatus);
                reaped = true;
                break;
            }
        } else {
            runner_sleep_ms(50);
        }
    }

    /* Even after clean exit, sweep any stray orphan processes in the app's group */
    terminate_process_group(pid, reaped, &wstatus);
    (void)unlink(A7_APP_ACTIVE_PID);
    sanitize_hw_after_app(disp, in);

    if (killed_externally) {
        if (out_term_sig) *out_term_sig = SIGKILL;
        return -1;
    }
    if (!reaped) {
        return -1;
    }
    if (WIFSIGNALED(wstatus)) {
        if (out_term_sig) *out_term_sig = WTERMSIG(wstatus);
        return -(WTERMSIG(wstatus));
    }
    if (WIFEXITED(wstatus)) {
        return WEXITSTATUS(wstatus);
    }
    return -1;
}
