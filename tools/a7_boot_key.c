/*
 * a7-boot-key: Minimal evdev EVIOCGKEY + poll() trigger for Youdao A7 dual-boot.
 *
 * Modes:
 *   1) One-shot boot check (default):
 *      a7-boot-key [--confirm-ms <ms>] [--key <code>]
 *      Exits 0 if KEY_HOME (102 / GPIO0_A1) is held, 1 if not held, 2 on error.
 *
 *   2) Boot check + 0%-CPU runtime combo watcher:
 *      a7-boot-key --confirm-ms 150 --watch-combo-ms 1500
 *      - Immediately exits 0 if KEY_HOME is already held at startup (confirmed across confirm-ms).
 *      - Otherwise blocks in poll() on rk805 pwrkey (KEY_POWER) + gpio-keys (KEY_HOME)
 *        and exits 0 as soon as BOTH keys are held simultaneously for watch-combo-ms.
 *      - Exits 1 on SIGTERM/SIGINT.
 */
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t g_stop = 0;

static void on_signal(int sig) {
    (void)sig;
    g_stop = 1;
}

static uint64_t now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000L);
}

static void sleep_ms(int ms) {
    if (ms <= 0) {
        return;
    }
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    while (!g_stop && nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

static bool test_bit(const uint8_t *bits, int bit) {
    return (bits[bit / 8] & (1u << (bit % 8))) != 0;
}

static int find_input_fd(const char *preferred_name, int key_code) {
    char path[64];
    char name[128];
    int fallback_fd = -1;

    for (int i = 0; i < 8; i++) {
        snprintf(path, sizeof(path), "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) {
            continue;
        }
        memset(name, 0, sizeof(name));
        if (preferred_name &&
            ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name) >= 0 &&
            strcmp(name, preferred_name) == 0) {
            if (fallback_fd >= 0) {
                close(fallback_fd);
            }
            return fd;
        }
        uint8_t cap[(KEY_MAX + 7) / 8];
        memset(cap, 0, sizeof(cap));
        if (fallback_fd < 0 &&
            ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(cap)), cap) >= 0 &&
            key_code >= 0 && key_code <= KEY_MAX &&
            test_bit(cap, key_code)) {
            fallback_fd = fd;
            continue;
        }
        close(fd);
    }
    return fallback_fd;
}

static bool is_key_pressed(int fd, int key_code) {
    if (fd < 0 || key_code < 0 || key_code > KEY_MAX) {
        return false;
    }
    uint8_t state[(KEY_MAX + 7) / 8];
    memset(state, 0, sizeof(state));
    if (ioctl(fd, EVIOCGKEY(sizeof(state)), state) < 0) {
        return false;
    }
    return test_bit(state, key_code);
}

static void drain_events(int fd) {
    if (fd < 0) {
        return;
    }
    struct input_event ev[16];
    for (;;) {
        ssize_t n = read(fd, ev, sizeof(ev));
        if (n <= 0) {
            break;
        }
    }
}

int main(int argc, char **argv) {
    int key_code = KEY_HOME; /* 102 (0x66) = A7 side Voice/Home key */
    int confirm_ms = 150;
    int watch_combo_ms = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--confirm-ms") == 0 && i + 1 < argc) {
            confirm_ms = (int)strtol(argv[++i], NULL, 10);
            if (confirm_ms < 0) {
                confirm_ms = 0;
            }
            if (confirm_ms > 5000) {
                confirm_ms = 5000;
            }
        } else if (strcmp(argv[i], "--watch-combo-ms") == 0 && i + 1 < argc) {
            watch_combo_ms = (int)strtol(argv[++i], NULL, 10);
            if (watch_combo_ms < 0) {
                watch_combo_ms = 0;
            }
            if (watch_combo_ms > 10000) {
                watch_combo_ms = 10000;
            }
        } else if (strcmp(argv[i], "--key") == 0 && i + 1 < argc) {
            key_code = (int)strtol(argv[++i], NULL, 0);
        }
    }

    if (key_code < 0 || key_code > KEY_MAX) {
        return 2;
    }

    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);

    int fd_gpio = find_input_fd("gpio-keys", key_code);
    if (fd_gpio < 0) {
        return 2;
    }

    /* Phase 1: immediate startup check (Voice key already held when S99 runs) */
    bool pressed = is_key_pressed(fd_gpio, key_code);
    if (pressed && confirm_ms > 0) {
        sleep_ms(confirm_ms);
        pressed = !g_stop && is_key_pressed(fd_gpio, key_code);
    }
    if (pressed) {
        close(fd_gpio);
        return 0;
    }

    if (watch_combo_ms <= 0) {
        close(fd_gpio);
        return 1;
    }

    /* Phase 2: 0%-CPU poll() waiting for Voice (KEY_HOME) + Power (KEY_POWER) held together */
    int fd_pwr = find_input_fd("rk805 pwrkey", KEY_POWER);
    if (fd_pwr < 0) {
        close(fd_gpio);
        return 2;
    }

    drain_events(fd_gpio);
    drain_events(fd_pwr);

    uint64_t combo_start_ms = 0;
    while (!g_stop) {
        bool home_down = is_key_pressed(fd_gpio, key_code);
        bool pwr_down  = is_key_pressed(fd_pwr, KEY_POWER);

        if (home_down && pwr_down) {
            uint64_t t = now_ms();
            if (combo_start_ms == 0) {
                combo_start_ms = t;
            } else if (t >= combo_start_ms && (t - combo_start_ms) >= (uint64_t)watch_combo_ms) {
                close(fd_pwr);
                close(fd_gpio);
                return 0;
            }
        } else {
            combo_start_ms = 0;
        }

        struct pollfd pfds[2];
        pfds[0].fd = fd_gpio;
        pfds[0].events = POLLIN;
        pfds[0].revents = 0;
        pfds[1].fd = fd_pwr;
        pfds[1].events = POLLIN;
        pfds[1].revents = 0;

        int timeout = (combo_start_ms != 0) ? 80 : -1;
        int rc = poll(pfds, 2, timeout);
        if (rc > 0) {
            if (pfds[0].revents & POLLIN) {
                drain_events(fd_gpio);
            }
            if (pfds[1].revents & POLLIN) {
                drain_events(fd_pwr);
            }
        }
    }

    close(fd_pwr);
    close(fd_gpio);
    return 1;
}
