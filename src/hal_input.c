#include "hal_input.h"
#include "hal_rotate.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#define A7_INPUT_SCAN_MAX        16
#define A7_PWR_LONG_PRESS_MS     2500u
#define A7_EMERGENCY_COMBO_MS    3000u
#define A7_TOUCH_MAX_X           (A7_LOGICAL_W - 1)
#define A7_TOUCH_MAX_Y           (A7_LOGICAL_H - 1)

struct a7_input {
    int touch_fd;
    int pwr_fd;
    int gpio_fd;
    int hp_fd;
    char touch_path[64];

    bool has_abs_x;
    int32_t abs_x_min;
    int32_t abs_x_max;

    bool has_abs_y;
    int32_t abs_y_min;
    int32_t abs_y_max;

    int32_t mt_slot;
    int32_t mt_max_slots;
    bool mt_seen;
    a7_mt_point_t mt_slots[A7_MAX_TOUCH_SLOTS];

    bool pending_down;
    int32_t pending_x;
    int32_t pending_y;
    bool pending_dirty;

    bool touch_pressed;
    int32_t touch_x;
    int32_t touch_y;
    bool gesture_consuming;

    a7_gesture_t gesture;
    a7_gesture_cb_t gesture_cb;
    void *gesture_ud;

    bool pwr_down;
    uint64_t pwr_down_ms;
    bool pwr_long_fired;

    bool gpio_down;
    bool voice_raw_mode;
    bool scan_down;
    bool hp_inserted;

    bool combo_active;
    uint64_t combo_start_ms;

    lv_indev_t *lv_indev;
};

static uint64_t now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000L);
}

static unsigned char ascii_lower(unsigned char c) {
    return (c >= 'A' && c <= 'Z') ? (unsigned char)(c + ('a' - 'A')) : c;
}

static bool str_contains_icase(const char *haystack, const char *needle) {
    if (!haystack || !needle || needle[0] == '\0') {
        return false;
    }
    size_t nlen = strlen(needle);
    for (const char *p = haystack; *p != '\0'; p++) {
        size_t i = 0;
        while (i < nlen && p[i] != '\0' &&
               ascii_lower((unsigned char)p[i]) == ascii_lower((unsigned char)needle[i])) {
            i++;
        }
        if (i == nlen) {
            return true;
        }
    }
    return false;
}

static int32_t clamp_i32(int32_t val, int32_t lo, int32_t hi) {
    if (val < lo) {
        return lo;
    }
    if (val > hi) {
        return hi;
    }
    return val;
}

static int32_t scale_axis(int32_t raw, bool has_abs,
                          int32_t min_v, int32_t max_v,
                          int32_t target_max) {
    int32_t scaled = raw;
    if (has_abs && max_v > min_v) {
        int64_t span = (int64_t)max_v - (int64_t)min_v;
        int64_t num = ((int64_t)raw - (int64_t)min_v) * (int64_t)target_max;
        if (num <= 0) {
            scaled = 0;
        } else {
            scaled = (int32_t)((num + span / 2) / span);
        }
    }
    return clamp_i32(scaled, 0, target_max);
}

static void query_touch_abs_ranges(a7_input_t *in) {
    in->has_abs_x = false;
    in->has_abs_y = false;
    if (in->touch_fd < 0) {
        return;
    }

    struct input_absinfo abs_x;
    memset(&abs_x, 0, sizeof(abs_x));
    if (ioctl(in->touch_fd, EVIOCGABS(ABS_MT_POSITION_X), &abs_x) == 0 &&
        abs_x.maximum > abs_x.minimum) {
        in->has_abs_x = true;
        in->abs_x_min = abs_x.minimum;
        in->abs_x_max = abs_x.maximum;
    } else if (ioctl(in->touch_fd, EVIOCGABS(ABS_X), &abs_x) == 0 &&
               abs_x.maximum > abs_x.minimum) {
        in->has_abs_x = true;
        in->abs_x_min = abs_x.minimum;
        in->abs_x_max = abs_x.maximum;
    }

    struct input_absinfo abs_y;
    memset(&abs_y, 0, sizeof(abs_y));
    if (ioctl(in->touch_fd, EVIOCGABS(ABS_MT_POSITION_Y), &abs_y) == 0 &&
        abs_y.maximum > abs_y.minimum) {
        in->has_abs_y = true;
        in->abs_y_min = abs_y.minimum;
        in->abs_y_max = abs_y.maximum;
    } else if (ioctl(in->touch_fd, EVIOCGABS(ABS_Y), &abs_y) == 0 &&
               abs_y.maximum > abs_y.minimum) {
        in->has_abs_y = true;
        in->abs_y_min = abs_y.minimum;
        in->abs_y_max = abs_y.maximum;
    }

    struct input_absinfo abs_slot;
    memset(&abs_slot, 0, sizeof(abs_slot));
    if (ioctl(in->touch_fd, EVIOCGABS(ABS_MT_SLOT), &abs_slot) == 0 &&
        abs_slot.maximum >= 0) {
        in->mt_max_slots = abs_slot.maximum + 1;
        if (in->mt_max_slots > A7_MAX_TOUCH_SLOTS) {
            in->mt_max_slots = A7_MAX_TOUCH_SLOTS;
        }
    } else {
        in->mt_max_slots = 1;
    }
}

static void drain_fd(int fd) {
    if (fd < 0) {
        return;
    }
    struct input_event ev;
    for (;;) {
        ssize_t n = read(fd, &ev, sizeof(ev));
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n != (ssize_t)sizeof(ev)) {
            break;
        }
    }
}

static int open_evdev_ro(const char *path) {
    return open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
}

static void open_touch_device(a7_input_t *in) {
    if (in->touch_fd >= 0) {
        return;
    }

    if (in->touch_path[0] != '\0') {
        int fd = open_evdev_ro(in->touch_path);
        if (fd >= 0) {
            in->touch_fd = fd;
            query_touch_abs_ranges(in);
            return;
        }
    }

    for (int i = 0; i < A7_INPUT_SCAN_MAX; i++) {
        char path[64];
        snprintf(path, sizeof(path), "/dev/input/event%d", i);
        int fd = open_evdev_ro(path);
        if (fd < 0) {
            continue;
        }
        char name[128];
        memset(name, 0, sizeof(name));
        if (ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name) >= 0 &&
            str_contains_icase(name, "axs_ts")) {
            in->touch_fd = fd;
            snprintf(in->touch_path, sizeof(in->touch_path), "%s", path);
            query_touch_abs_ranges(in);
            return;
        }
        close(fd);
    }

    static const char *const touch_fallbacks[] = {
        "/dev/input/by-path/axs_ts",
        "/dev/input/event2",
    };
    for (size_t i = 0; i < sizeof(touch_fallbacks) / sizeof(touch_fallbacks[0]); i++) {
        int fd = open_evdev_ro(touch_fallbacks[i]);
        if (fd >= 0) {
            in->touch_fd = fd;
            snprintf(in->touch_path, sizeof(in->touch_path), "%s",
                     touch_fallbacks[i]);
            query_touch_abs_ranges(in);
            return;
        }
    }
}

static void lvgl_pointer_read_cb(lv_indev_t *indev, lv_indev_data_t *data) {
    a7_input_t *in = (a7_input_t *)lv_indev_get_user_data(indev);
    if (!in) {
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }

    data->point.x = in->touch_x;
    data->point.y = in->touch_y;
    data->state = (in->touch_pressed && !in->gesture_consuming)
                      ? LV_INDEV_STATE_PRESSED
                      : LV_INDEV_STATE_RELEASED;
}

static void process_touch_fd(a7_input_t *in, bool screen_on, bool *had_activity) {
    if (in->touch_fd < 0) {
        return;
    }

    struct input_event ev;
    for (;;) {
        ssize_t n = read(in->touch_fd, &ev, sizeof(ev));
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n != (ssize_t)sizeof(ev)) {
            break;
        }

        if (!screen_on) {
            continue;
        }

        if (ev.type == EV_ABS) {
            switch (ev.code) {
            case ABS_MT_SLOT:
                in->mt_slot = ev.value;
                in->mt_seen = true;
                break;
            case ABS_MT_TRACKING_ID:
                in->mt_seen = true;
                if (in->mt_slot >= 0 && in->mt_slot < A7_MAX_TOUCH_SLOTS) {
                    in->mt_slots[in->mt_slot].active = (ev.value >= 0);
                    in->mt_slots[in->mt_slot].tracking_id = ev.value;
                }
                if (in->mt_slot == 0) {
                    in->pending_down = (ev.value >= 0);
                    in->pending_dirty = true;
                }
                break;
            case ABS_MT_POSITION_X: {
                in->mt_seen = true;
                int32_t sx = scale_axis(ev.value, in->has_abs_x,
                                        in->abs_x_min, in->abs_x_max,
                                        A7_TOUCH_MAX_X);
                if (in->mt_slot >= 0 && in->mt_slot < A7_MAX_TOUCH_SLOTS) {
                    in->mt_slots[in->mt_slot].x = sx;
                }
                if (in->mt_slot == 0) {
                    in->pending_x = sx;
                    in->pending_dirty = true;
                }
                break;
            }
            case ABS_MT_POSITION_Y: {
                in->mt_seen = true;
                int32_t sy = scale_axis(ev.value, in->has_abs_y,
                                        in->abs_y_min, in->abs_y_max,
                                        A7_TOUCH_MAX_Y);
                if (in->mt_slot >= 0 && in->mt_slot < A7_MAX_TOUCH_SLOTS) {
                    in->mt_slots[in->mt_slot].y = sy;
                }
                if (in->mt_slot == 0) {
                    in->pending_y = sy;
                    in->pending_dirty = true;
                }
                break;
            }
            case ABS_X:
                if (!in->mt_seen) {
                    in->pending_x = scale_axis(ev.value, in->has_abs_x,
                                               in->abs_x_min, in->abs_x_max,
                                               A7_TOUCH_MAX_X);
                    in->pending_dirty = true;
                }
                break;
            case ABS_Y:
                if (!in->mt_seen) {
                    in->pending_y = scale_axis(ev.value, in->has_abs_y,
                                               in->abs_y_min, in->abs_y_max,
                                               A7_TOUCH_MAX_Y);
                    in->pending_dirty = true;
                }
                break;
            default:
                break;
            }
        } else if (ev.type == EV_KEY && ev.code == BTN_TOUCH) {
            if (!in->mt_seen) {
                in->pending_down = (ev.value != 0);
                in->pending_dirty = true;
            } else if (ev.value == 0) {
                in->pending_down = false;
                in->pending_dirty = true;
                for (int s = 0; s < A7_MAX_TOUCH_SLOTS; s++) {
                    in->mt_slots[s].active = false;
                    in->mt_slots[s].tracking_id = -1;
                }
            }
        } else if (ev.type == EV_SYN) {
            if (ev.code == SYN_DROPPED) {
                in->mt_slot = 0;
                in->pending_down = false;
                in->pending_dirty = false;
                in->touch_pressed = false;
                for (int s = 0; s < A7_MAX_TOUCH_SLOTS; s++) {
                    in->mt_slots[s].active = false;
                    in->mt_slots[s].tracking_id = -1;
                }
            } else if (ev.code == SYN_REPORT && in->pending_dirty) {
                if (in->pending_down && had_activity) {
                    *had_activity = true;
                }
                in->touch_x = in->pending_x;
                in->touch_y = in->pending_y;
                in->touch_pressed = in->pending_down;
                in->pending_dirty = false;

                int32_t shade_y = 0;
                bool consume = false;
                a7_gesture_event_t gev = a7_gesture_feed(
                    &in->gesture, in->touch_pressed, in->touch_x, in->touch_y,
                    &shade_y, &consume);
                in->gesture_consuming = consume;
                if (gev != A7_GESTURE_NONE && in->gesture_cb) {
                    in->gesture_cb(gev, shade_y, in->gesture_ud);
                }
            }
        }
    }
}

static a7_key_event_t process_pwr_fd(a7_input_t *in, bool *had_activity) {
    a7_key_event_t key_ev = A7_KEY_EVENT_NONE;
    if (in->pwr_fd < 0) {
        return key_ev;
    }

    struct input_event ev;
    for (;;) {
        ssize_t n = read(in->pwr_fd, &ev, sizeof(ev));
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n != (ssize_t)sizeof(ev)) {
            break;
        }

        if (ev.type == EV_KEY && ev.code == KEY_POWER) {
            if (ev.value == 1) {
                in->pwr_down = true;
                in->pwr_down_ms = now_ms();
                in->pwr_long_fired = false;
                if (had_activity) {
                    *had_activity = true;
                }
            } else if (ev.value == 0) {
                if (in->pwr_down && !in->pwr_long_fired) {
                    key_ev = A7_KEY_POWER_SHORT;
                }
                in->pwr_down = false;
                in->pwr_long_fired = false;
            }
        }
    }

    return key_ev;
}

static a7_key_event_t process_gpio_fd(a7_input_t *in, bool *had_activity) {
    a7_key_event_t key_ev = A7_KEY_EVENT_NONE;
    if (in->gpio_fd < 0) {
        return key_ev;
    }

    struct input_event ev;
    for (;;) {
        ssize_t n = read(in->gpio_fd, &ev, sizeof(ev));
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n != (ssize_t)sizeof(ev)) {
            break;
        }

        if (ev.type == EV_KEY) {
            if (ev.code == KEY_CAMERA) {
                if (ev.value == 1) {
                    in->scan_down = true;
                    key_ev = A7_KEY_SCAN_DOWN;
                    if (had_activity) {
                        *had_activity = true;
                    }
                } else if (ev.value == 0) {
                    in->scan_down = false;
                    key_ev = A7_KEY_SCAN_UP;
                }
            } else {
                if (ev.value == 1) {
                    in->gpio_down = true;
                    if (in->voice_raw_mode) {
                        key_ev = A7_KEY_VOICE_DOWN;
                    }
                    if (had_activity) {
                        *had_activity = true;
                    }
                } else if (ev.value == 0) {
                    if (in->gpio_down) {
                        in->gpio_down = false;
                        key_ev = in->voice_raw_mode ? A7_KEY_VOICE_UP : A7_KEY_HOME_SHORT;
                    }
                }
            }
        }
    }

    return key_ev;
}

static a7_key_event_t process_hp_fd(a7_input_t *in, bool *had_activity) {
    a7_key_event_t key_ev = A7_KEY_EVENT_NONE;
    if (in->hp_fd < 0) {
        return key_ev;
    }

    struct input_event ev;
    for (;;) {
        ssize_t n = read(in->hp_fd, &ev, sizeof(ev));
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n != (ssize_t)sizeof(ev)) {
            break;
        }
        if (ev.type == EV_SW && ev.code == SW_HEADPHONE_INSERT) {
            in->hp_inserted = (ev.value != 0);
            key_ev = in->hp_inserted ? A7_KEY_HEADPHONE_IN : A7_KEY_HEADPHONE_OUT;
            if (had_activity) {
                *had_activity = true;
            }
        }
    }
    return key_ev;
}

static int clamp_timeout_for_deadline(int timeout_ms, uint64_t start_ms,
                                      uint64_t threshold_ms) {
    uint64_t now = now_ms();
    uint64_t elapsed = (now >= start_ms) ? (now - start_ms) : 0u;
    if (elapsed >= threshold_ms) {
        return 0;
    }
    uint64_t rem = threshold_ms - elapsed;
    int rem_i = (rem > (uint64_t)INT32_MAX) ? INT32_MAX : (int)rem;
    if (timeout_ms < 0 || timeout_ms > rem_i) {
        return rem_i;
    }
    return timeout_ms;
}

a7_input_t *hal_input_init(void) {
    a7_input_t *in = (a7_input_t *)calloc(1, sizeof(*in));
    if (!in) {
        return NULL;
    }

    in->touch_fd = -1;
    in->pwr_fd = -1;
    in->gpio_fd = -1;
    in->hp_fd = -1;
    a7_gesture_init(&in->gesture);

    int claimed[A7_INPUT_SCAN_MAX];
    memset(claimed, 0, sizeof(claimed));

    for (int i = 0; i < A7_INPUT_SCAN_MAX; i++) {
        char path[64];
        snprintf(path, sizeof(path), "/dev/input/event%d", i);
        int fd = open_evdev_ro(path);
        if (fd < 0) {
            continue;
        }

        char name[128];
        memset(name, 0, sizeof(name));
        bool matched = false;
        if (ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name) >= 0) {
            if (in->touch_fd < 0 && str_contains_icase(name, "axs_ts")) {
                in->touch_fd = fd;
                snprintf(in->touch_path, sizeof(in->touch_path), "%s", path);
                matched = true;
            } else if (in->pwr_fd < 0 &&
                       (str_contains_icase(name, "pwrkey") ||
                        str_contains_icase(name, "rk805"))) {
                in->pwr_fd = fd;
                matched = true;
            } else if (in->gpio_fd < 0 &&
                       str_contains_icase(name, "gpio-keys")) {
                in->gpio_fd = fd;
                matched = true;
            } else if (in->hp_fd < 0 &&
                       str_contains_icase(name, "headphone")) {
                in->hp_fd = fd;
                matched = true;
            }
        }

        if (matched) {
            claimed[i] = 1;
        } else {
            close(fd);
        }
    }

    if (in->touch_fd < 0) {
        int fd = open_evdev_ro("/dev/input/by-path/axs_ts");
        if (fd >= 0) {
            in->touch_fd = fd;
            snprintf(in->touch_path, sizeof(in->touch_path),
                     "/dev/input/by-path/axs_ts");
        } else if (!claimed[2]) {
            fd = open_evdev_ro("/dev/input/event2");
            if (fd >= 0) {
                in->touch_fd = fd;
                snprintf(in->touch_path, sizeof(in->touch_path),
                         "/dev/input/event2");
                claimed[2] = 1;
            }
        }
    }

    if (in->pwr_fd < 0 && !claimed[0]) {
        in->pwr_fd = open_evdev_ro("/dev/input/event0");
        if (in->pwr_fd >= 0) {
            claimed[0] = 1;
        }
    }

    if (in->gpio_fd < 0 && !claimed[1]) {
        in->gpio_fd = open_evdev_ro("/dev/input/event1");
        if (in->gpio_fd >= 0) {
            claimed[1] = 1;
        }
    }

    query_touch_abs_ranges(in);
    drain_fd(in->touch_fd);
    drain_fd(in->pwr_fd);
    drain_fd(in->gpio_fd);
    if (in->hp_fd >= 0) {
        uint8_t sw_bits[(SW_MAX + 7) / 8];
        memset(sw_bits, 0, sizeof(sw_bits));
        if (ioctl(in->hp_fd, EVIOCGSW(sizeof(sw_bits)), sw_bits) >= 0) {
            in->hp_inserted =
                (sw_bits[SW_HEADPHONE_INSERT / 8] &
                 (1u << (SW_HEADPHONE_INSERT % 8))) != 0;
        }
        drain_fd(in->hp_fd);
    }

    return in;
}

void hal_input_deinit(a7_input_t *in) {
    if (!in) {
        return;
    }

    if (in->lv_indev) {
        lv_indev_delete(in->lv_indev);
        in->lv_indev = NULL;
    }

    if (in->touch_fd >= 0) {
        close(in->touch_fd);
        in->touch_fd = -1;
    }
    if (in->pwr_fd >= 0) {
        close(in->pwr_fd);
        in->pwr_fd = -1;
    }
    if (in->gpio_fd >= 0) {
        close(in->gpio_fd);
        in->gpio_fd = -1;
    }
    if (in->hp_fd >= 0) {
        close(in->hp_fd);
        in->hp_fd = -1;
    }

    free(in);
}

void hal_input_set_gesture_cb(a7_input_t *in, a7_gesture_cb_t cb, void *ud) {
    if (!in) {
        return;
    }
    in->gesture_cb = cb;
    in->gesture_ud = ud;
}

void hal_input_set_shade_state(a7_input_t *in, bool shade_open, bool modal_active) {
    if (!in) {
        return;
    }
    a7_gesture_set_state(&in->gesture, shade_open, modal_active);
    if (modal_active) {
        in->gesture_consuming = false;
    }
}

void hal_input_set_back_enabled(a7_input_t *in, bool enabled) {
    if (!in) {
        return;
    }
    a7_gesture_set_back_enabled(&in->gesture, enabled);
}

void hal_input_set_overlay_rect(a7_input_t *in, bool active,
                                int32_t x, int32_t y, int32_t w, int32_t h) {
    if (!in) {
        return;
    }
    a7_gesture_set_ignore_rect(&in->gesture, active, x, y, w, h);
}

void hal_input_set_overlay_rect_slot(a7_input_t *in, int slot, bool active,
                                     int32_t x, int32_t y, int32_t w, int32_t h) {
    if (!in) {
        return;
    }
    a7_gesture_set_ignore_rect_slot(&in->gesture, slot, active, x, y, w, h);
}

void hal_input_get_gesture_back(const a7_input_t *in,
                                bool *out_from_right, int32_t *out_y) {
    if (out_from_right) {
        *out_from_right = in ? in->gesture.back_from_right : false;
    }
    if (out_y) {
        *out_y = in ? in->gesture.back_y : (A7_SHADE_FULL_H / 2);
    }
}

void hal_input_set_voice_raw_mode(a7_input_t *in, bool raw) {
    if (in) {
        in->voice_raw_mode = raw;
    }
}

bool hal_input_is_scan_pressed(const a7_input_t *in) {
    return in ? in->scan_down : false;
}

bool hal_input_is_voice_pressed(const a7_input_t *in) {
    return in ? in->gpio_down : false;
}

bool hal_input_is_headphone_inserted(const a7_input_t *in) {
    return in ? in->hp_inserted : false;
}

void hal_input_get_mt_state(const a7_input_t *in, a7_mt_state_t *out) {
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (!in) {
        out->max_slots = 1;
        return;
    }
    out->max_slots = in->mt_max_slots > 0 ? in->mt_max_slots : 1;
    int cnt = 0;
    for (int i = 0; i < A7_MAX_TOUCH_SLOTS; i++) {
        out->slots[i] = in->mt_slots[i];
        if (out->slots[i].active) {
            cnt++;
        }
    }
    if (cnt == 0 && in->touch_pressed) {
        out->slots[0].active = true;
        out->slots[0].x = in->touch_x;
        out->slots[0].y = in->touch_y;
        cnt = 1;
    }
    out->active_count = cnt;
}

lv_indev_t *hal_input_create_lvgl_pointer(a7_input_t *in, lv_display_t *disp) {
    if (!in) {
        return NULL;
    }
    if (in->lv_indev) {
        return in->lv_indev;
    }

    lv_indev_t *indev = lv_indev_create();
    if (!indev) {
        return NULL;
    }

    lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
    if (disp) {
        lv_indev_set_display(indev, disp);
    }
    lv_indev_set_user_data(indev, in);
    lv_indev_set_read_cb(indev, lvgl_pointer_read_cb);

    /* Sample pointer at 125 Hz (8 ms) for crisp scrolling and drag response */
    lv_timer_t *rd_timer = lv_indev_get_read_timer(indev);
    if (rd_timer) {
        lv_timer_set_period(rd_timer, 8);
    }

    in->lv_indev = indev;
    return indev;
}

a7_key_event_t hal_input_poll(a7_input_t *in, int timeout_ms, bool screen_on,
                              bool *had_activity) {
    if (had_activity) {
        *had_activity = false;
    }
    if (!in) {
        return A7_KEY_EVENT_NONE;
    }

    if (!screen_on) {
        in->touch_pressed = false;
        in->pending_down = false;
        in->pending_dirty = false;
    }

    if (in->pwr_down && !in->pwr_long_fired) {
        uint64_t now = now_ms();
        if (now >= in->pwr_down_ms &&
            (now - in->pwr_down_ms) >= A7_PWR_LONG_PRESS_MS) {
            in->pwr_long_fired = true;
            return A7_KEY_POWER_LONG;
        }
    }

    struct pollfd pfds[4];
    nfds_t nfds = 0;
    int idx_touch = -1;
    int idx_pwr = -1;
    int idx_gpio = -1;
    int idx_hp = -1;

    if (in->touch_fd >= 0) {
        idx_touch = (int)nfds;
        pfds[nfds].fd = in->touch_fd;
        pfds[nfds].events = POLLIN;
        pfds[nfds].revents = 0;
        nfds++;
    }
    if (in->pwr_fd >= 0) {
        idx_pwr = (int)nfds;
        pfds[nfds].fd = in->pwr_fd;
        pfds[nfds].events = POLLIN;
        pfds[nfds].revents = 0;
        nfds++;
    }
    if (in->gpio_fd >= 0) {
        idx_gpio = (int)nfds;
        pfds[nfds].fd = in->gpio_fd;
        pfds[nfds].events = POLLIN;
        pfds[nfds].revents = 0;
        nfds++;
    }
    if (in->hp_fd >= 0) {
        idx_hp = (int)nfds;
        pfds[nfds].fd = in->hp_fd;
        pfds[nfds].events = POLLIN;
        pfds[nfds].revents = 0;
        nfds++;
    }

    int poll_timeout = timeout_ms;
    if (in->pwr_down && !in->pwr_long_fired) {
        poll_timeout = clamp_timeout_for_deadline(poll_timeout,
                                                  in->pwr_down_ms,
                                                  A7_PWR_LONG_PRESS_MS);
    }

    int rc = poll(nfds > 0 ? pfds : NULL, nfds, poll_timeout);
    a7_key_event_t key_ev = A7_KEY_EVENT_NONE;

    if (rc > 0) {
        if (idx_touch >= 0 && (pfds[idx_touch].revents & POLLIN) != 0) {
            process_touch_fd(in, screen_on, had_activity);
        }
        if (idx_pwr >= 0 && (pfds[idx_pwr].revents & POLLIN) != 0) {
            a7_key_event_t pwr_ev = process_pwr_fd(in, had_activity);
            if (pwr_ev != A7_KEY_EVENT_NONE) {
                key_ev = pwr_ev;
            }
        }
        if (idx_gpio >= 0 && (pfds[idx_gpio].revents & POLLIN) != 0) {
            a7_key_event_t gpio_ev = process_gpio_fd(in, had_activity);
            if (key_ev == A7_KEY_EVENT_NONE && gpio_ev != A7_KEY_EVENT_NONE) {
                key_ev = gpio_ev;
            }
        }
        if (idx_hp >= 0 && (pfds[idx_hp].revents & POLLIN) != 0) {
            a7_key_event_t hp_ev = process_hp_fd(in, had_activity);
            if (key_ev == A7_KEY_EVENT_NONE && hp_ev != A7_KEY_EVENT_NONE) {
                key_ev = hp_ev;
            }
        }
    }

    if (in->pwr_down && !in->pwr_long_fired) {
        uint64_t now = now_ms();
        if (now >= in->pwr_down_ms &&
            (now - in->pwr_down_ms) >= A7_PWR_LONG_PRESS_MS) {
            in->pwr_long_fired = true;
            return A7_KEY_POWER_LONG;
        }
    }

    return key_ev;
}

void hal_input_suspend(a7_input_t *in) {
    if (!in) {
        return;
    }

    if (in->touch_fd >= 0) {
        close(in->touch_fd);
        in->touch_fd = -1;
    }

    in->touch_pressed = false;
    in->pending_down = false;
    in->pending_dirty = false;
    in->mt_slot = 0;
    in->combo_active = false;
}

void hal_input_resume(a7_input_t *in) {
    if (!in) {
        return;
    }

    open_touch_device(in);
    drain_fd(in->touch_fd);
    drain_fd(in->pwr_fd);
    drain_fd(in->gpio_fd);

    in->touch_pressed = false;
    in->pending_down = false;
    in->pending_dirty = false;
    in->mt_slot = 0;
    in->pwr_down = false;
    in->pwr_long_fired = false;
    in->gpio_down = false;
    in->scan_down = false;
    in->combo_active = false;
}

bool hal_input_poll_emergency_combo(a7_input_t *in, int timeout_ms) {
    if (!in) {
        return false;
    }

    if (in->combo_active) {
        uint64_t now = now_ms();
        if (now >= in->combo_start_ms &&
            (now - in->combo_start_ms) >= A7_EMERGENCY_COMBO_MS) {
            in->combo_active = false;
            in->pwr_long_fired = true;
            return true;
        }
    }

    struct pollfd pfds[2];
    nfds_t nfds = 0;
    int idx_pwr = -1;
    int idx_gpio = -1;

    if (in->pwr_fd >= 0) {
        idx_pwr = (int)nfds;
        pfds[nfds].fd = in->pwr_fd;
        pfds[nfds].events = POLLIN;
        pfds[nfds].revents = 0;
        nfds++;
    }
    if (in->gpio_fd >= 0) {
        idx_gpio = (int)nfds;
        pfds[nfds].fd = in->gpio_fd;
        pfds[nfds].events = POLLIN;
        pfds[nfds].revents = 0;
        nfds++;
    }

    int poll_timeout = timeout_ms;
    if (in->combo_active) {
        poll_timeout = clamp_timeout_for_deadline(poll_timeout,
                                                  in->combo_start_ms,
                                                  A7_EMERGENCY_COMBO_MS);
    }

    int rc = poll(nfds > 0 ? pfds : NULL, nfds, poll_timeout);
    if (rc > 0) {
        if (idx_pwr >= 0 && (pfds[idx_pwr].revents & POLLIN) != 0) {
            (void)process_pwr_fd(in, NULL);
        }
        if (idx_gpio >= 0 && (pfds[idx_gpio].revents & POLLIN) != 0) {
            (void)process_gpio_fd(in, NULL);
        }
    }

    if (in->pwr_down && in->gpio_down) {
        uint64_t now = now_ms();
        if (!in->combo_active) {
            in->combo_active = true;
            in->combo_start_ms = now;
        } else if (now >= in->combo_start_ms &&
                   (now - in->combo_start_ms) >= A7_EMERGENCY_COMBO_MS) {
            in->combo_active = false;
            in->pwr_long_fired = true;
            return true;
        }
    } else {
        in->combo_active = false;
    }

    return false;
}
