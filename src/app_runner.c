#include "app_runner.h"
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
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define A7_MANIFEST_MAX_BYTES 8192u
#define A7_KILL_GRACE_MS      1000u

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
    char json_buf[A7_MANIFEST_MAX_BYTES + 1];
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

    closedir(dir);

    if (count > 1) {
        qsort(out, count, sizeof(out[0]), compare_manifests_by_id);
    }

    return count;
}

int app_runner_launch(const a7_app_manifest_t *app, a7_display_t *disp, a7_input_t *in) {
    if (!app || app->exec_path[0] != '/' || access(app->exec_path, X_OK) != 0) {
        return -1;
    }

    hal_display_release(disp);
    hal_input_suspend(in);

    pid_t pid = fork();
    if (pid < 0) {
        hal_input_resume(in);
        (void)hal_display_reacquire(disp);
        return -1;
    }

    if (pid == 0) {
        (void)setsid();
        (void)setenv("A7OS_IPC_SOCK", A7OS_IPC_SOCK_PATH, 1);
        if (app->id[0] != '\0') {
            (void)setenv("A7OS_APP_ID", app->id, 1);
        }
        if (app->cwd[0] == '\0' || chdir(app->cwd) != 0) {
            (void)chdir("/");
        }
        char *argv[] = { (char *)app->exec_path, NULL };
        execv(app->exec_path, argv);
        _exit(127);
    }

    int wstatus = 0;
    bool reaped = false;
    bool killed_by_combo = false;

    for (;;) {
        pid_t r = waitpid(pid, &wstatus, WNOHANG);
        if (r == pid) {
            reaped = true;
            break;
        }
        if (r < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }

        if (in) {
            if (hal_input_poll_emergency_combo(in, 50)) {
                killed_by_combo = true;
                (void)kill(-pid, SIGTERM);
                (void)kill(pid, SIGTERM);

                uint64_t deadline = runner_now_ms() + A7_KILL_GRACE_MS;
                while (runner_now_ms() < deadline) {
                    pid_t kr = waitpid(pid, &wstatus, WNOHANG);
                    if (kr == pid) {
                        reaped = true;
                        break;
                    }
                    if (kr < 0 && errno != EINTR) {
                        break;
                    }
                    runner_sleep_ms(20);
                }

                if (!reaped) {
                    (void)kill(-pid, SIGKILL);
                    (void)kill(pid, SIGKILL);
                    while (waitpid(pid, &wstatus, 0) < 0 && errno == EINTR) {
                    }
                    reaped = true;
                }
                break;
            }
        } else {
            runner_sleep_ms(50);
        }
    }

    hal_input_resume(in);
    (void)hal_display_reacquire(disp);

    if (!reaped || killed_by_combo) {
        return -1;
    }
    if (WIFEXITED(wstatus)) {
        return WEXITSTATUS(wstatus);
    }
    return -1;
}
