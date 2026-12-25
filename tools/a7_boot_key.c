/*
 * a7-boot-key: Minimal evdev EVIOCGKEY probe for Youdao A7 Voice/Home key.
 *
 * Checks whether KEY_HOME (102 / GPIO0_A1) is currently held on gpio-keys.
 * Usage: a7-boot-key [--confirm-ms <ms>] [--key <code>]
 * Exit codes:
 *   0 = target key is currently held (confirmed across confirm-ms)
 *   1 = target key is not held
 *   2 = no readable input device found
 */
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

static void sleep_ms(int ms) {
    if (ms <= 0) {
        return;
    }
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

static bool test_bit(const uint8_t *bits, int bit) {
    return (bits[bit / 8] & (1u << (bit % 8))) != 0;
}

static int find_gpio_keys_fd(int key_code) {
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
        if (ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name) >= 0) {
            if (strcmp(name, "gpio-keys") == 0) {
                if (fallback_fd >= 0) {
                    close(fallback_fd);
                }
                return fd;
            }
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
    uint8_t state[(KEY_MAX + 7) / 8];
    memset(state, 0, sizeof(state));
    if (ioctl(fd, EVIOCGKEY(sizeof(state)), state) < 0) {
        return false;
    }
    return test_bit(state, key_code);
}

int main(int argc, char **argv) {
    int key_code = KEY_HOME; /* 102 (0x66) = A7 side Voice/Home key */
    int confirm_ms = 150;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--confirm-ms") == 0 && i + 1 < argc) {
            confirm_ms = (int)strtol(argv[++i], NULL, 10);
            if (confirm_ms < 0) {
                confirm_ms = 0;
            }
            if (confirm_ms > 5000) {
                confirm_ms = 5000;
            }
        } else if (strcmp(argv[i], "--key") == 0 && i + 1 < argc) {
            key_code = (int)strtol(argv[++i], NULL, 0);
        }
    }

    if (key_code < 0 || key_code > KEY_MAX) {
        return 2;
    }

    int fd = find_gpio_keys_fd(key_code);
    if (fd < 0) {
        return 2;
    }

    bool pressed = is_key_pressed(fd, key_code);
    if (pressed && confirm_ms > 0) {
        sleep_ms(confirm_ms);
        pressed = is_key_pressed(fd, key_code);
    }

    close(fd);
    return pressed ? 0 : 1;
}
