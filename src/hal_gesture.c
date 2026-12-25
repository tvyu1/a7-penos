#include "hal_gesture.h"

#include <string.h>

static int32_t clamp_y(int32_t v) {
    if (v < 0) {
        return 0;
    }
    if (v > A7_SHADE_FULL_H) {
        return A7_SHADE_FULL_H;
    }
    return v;
}

static int32_t abs_i32(int32_t v) {
    return (v < 0) ? -v : v;
}

void a7_gesture_init(a7_gesture_t *g) {
    if (!g) {
        return;
    }
    memset(g, 0, sizeof(*g));
}

void a7_gesture_set_state(a7_gesture_t *g, bool shade_open, bool modal_active) {
    if (!g) {
        return;
    }
    g->shade_open = shade_open;
    g->modal_active = modal_active;
    if (!g->dragging) {
        g->offset_y = shade_open ? A7_SHADE_FULL_H : 0;
    }
    if (modal_active) {
        g->armed_open = false;
        g->armed_close = false;
        g->dragging = false;
    }
}

a7_gesture_event_t a7_gesture_feed(a7_gesture_t *g,
                                   bool down, int32_t x, int32_t y,
                                   int32_t *out_offset_y,
                                   bool *out_consume_lvgl) {
    if (out_offset_y) {
        *out_offset_y = g ? g->offset_y : 0;
    }
    if (out_consume_lvgl) {
        *out_consume_lvgl = false;
    }
    if (!g) {
        return A7_GESTURE_NONE;
    }

    if (g->modal_active) {
        g->prev_down = down;
        g->armed_open = false;
        g->armed_close = false;
        g->dragging = false;
        return A7_GESTURE_NONE;
    }

    a7_gesture_event_t ev = A7_GESTURE_NONE;

    if (down && !g->prev_down) {
        /* Finger just touched down */
        g->start_x = x;
        g->start_y = y;
        g->last_y = y;
        g->vel_y = 0;
        g->dragging = false;
        g->armed_open = (!g->shade_open && y <= A7_SHADE_TOP_ZONE_Y);
        g->armed_close = (g->shade_open && y >= A7_SHADE_BOTTOM_ZONE_Y);
    } else if (down && g->prev_down) {
        /* Finger moving */
        int32_t dx = x - g->start_x;
        int32_t dy = y - g->start_y;
        int32_t step_dy = y - g->last_y;
        g->vel_y = (g->vel_y + step_dy * 3) / 4;
        g->last_y = y;

        if (!g->dragging) {
            if (g->armed_open) {
                if (abs_i32(dx) > 32 && abs_i32(dx) > dy) {
                    g->armed_open = false;
                } else if (dy >= A7_SHADE_DRAG_START_DY && dy > abs_i32(dx)) {
                    g->dragging = true;
                    g->offset_y = clamp_y(y);
                    ev = A7_GESTURE_SHADE_DRAG;
                }
            } else if (g->armed_close) {
                int32_t up_dy = -dy;
                if (abs_i32(dx) > 32 && abs_i32(dx) > up_dy) {
                    g->armed_close = false;
                } else if (up_dy >= A7_SHADE_DRAG_START_DY && up_dy > abs_i32(dx)) {
                    g->dragging = true;
                    g->offset_y = clamp_y(A7_SHADE_FULL_H - up_dy);
                    ev = A7_GESTURE_SHADE_DRAG;
                }
            }
        } else {
            if (g->armed_open) {
                g->offset_y = clamp_y(y);
            } else if (g->armed_close) {
                int32_t up_dy = g->start_y - y;
                g->offset_y = clamp_y(A7_SHADE_FULL_H - up_dy);
            }
            ev = A7_GESTURE_SHADE_DRAG;
        }
    } else if (!down && g->prev_down) {
        /* Finger lifted — use distance threshold OR flick velocity */
        if (g->dragging) {
            if (g->armed_open) {
                bool should_open = (g->vel_y >= A7_SHADE_FLICK_VEL_DY) ||
                                   (g->vel_y > -A7_SHADE_FLICK_VEL_DY &&
                                    g->offset_y >= A7_SHADE_OPEN_THRESH_Y);
                if (should_open) {
                    g->shade_open = true;
                    g->offset_y = A7_SHADE_FULL_H;
                    ev = A7_GESTURE_SHADE_OPEN;
                } else {
                    g->shade_open = false;
                    g->offset_y = 0;
                    ev = A7_GESTURE_SHADE_CLOSE;
                }
            } else if (g->armed_close) {
                bool should_close = (g->vel_y <= -A7_SHADE_FLICK_VEL_DY) ||
                                    (g->vel_y < A7_SHADE_FLICK_VEL_DY &&
                                     g->offset_y <= A7_SHADE_CLOSE_THRESH_Y);
                if (should_close) {
                    g->shade_open = false;
                    g->offset_y = 0;
                    ev = A7_GESTURE_SHADE_CLOSE;
                } else {
                    g->shade_open = true;
                    g->offset_y = A7_SHADE_FULL_H;
                    ev = A7_GESTURE_SHADE_OPEN;
                }
            }
            if (out_consume_lvgl) {
                *out_consume_lvgl = true;
            }
        }
        g->armed_open = false;
        g->armed_close = false;
        g->dragging = false;
        g->vel_y = 0;
    }

    g->prev_down = down;

    if (g->dragging && out_consume_lvgl) {
        *out_consume_lvgl = true;
    }
    if (out_offset_y) {
        *out_offset_y = g->offset_y;
    }
    return ev;
}
