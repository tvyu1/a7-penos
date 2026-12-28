#include "hal_gesture.h"

#include <string.h>

static int32_t clamp_i32(int32_t v, int32_t lo, int32_t hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static int32_t abs_i32(int32_t v) {
    return (v < 0) ? -v : v;
}

static bool point_in_ignore_rect(const a7_gesture_t *g, int32_t x, int32_t y) {
    if (!g) return false;
    const int32_t pad = 6;
    if (g->ignore_rect_active && g->ignore_w > 0 && g->ignore_h > 0 &&
        x >= (g->ignore_x - pad) && x <= (g->ignore_x + g->ignore_w + pad) &&
        y >= (g->ignore_y - pad) && y <= (g->ignore_y + g->ignore_h + pad)) {
        return true;
    }
    if (g->ignore2_active && g->ignore2_w > 0 && g->ignore2_h > 0 &&
        x >= (g->ignore2_x - pad) && x <= (g->ignore2_x + g->ignore2_w + pad) &&
        y >= (g->ignore2_y - pad) && y <= (g->ignore2_y + g->ignore2_h + pad)) {
        return true;
    }
    return false;
}

void a7_gesture_init(a7_gesture_t *g) {
    if (!g) {
        return;
    }
    memset(g, 0, sizeof(*g));
    g->back_enabled = true;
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

void a7_gesture_set_back_enabled(a7_gesture_t *g, bool enabled) {
    if (!g) {
        return;
    }
    g->back_enabled = enabled;
    if (!enabled) {
        g->armed_back_left = false;
        g->armed_back_right = false;
        g->back_dragging = false;
        g->back_pull = 0;
    }
}

void a7_gesture_set_ignore_rect(a7_gesture_t *g, bool active,
                                int32_t x, int32_t y, int32_t w, int32_t h) {
    a7_gesture_set_ignore_rect_slot(g, 0, active, x, y, w, h);
}

void a7_gesture_set_ignore_rect_slot(a7_gesture_t *g, int slot, bool active,
                                     int32_t x, int32_t y, int32_t w, int32_t h) {
    if (!g) return;
    if (slot == 1) {
        g->ignore2_active = active;
        g->ignore2_x = x;
        g->ignore2_y = y;
        g->ignore2_w = w;
        g->ignore2_h = h;
    } else {
        g->ignore_rect_active = active;
        g->ignore_x = x;
        g->ignore_y = y;
        g->ignore_w = w;
        g->ignore_h = h;
    }
}

a7_gesture_event_t a7_gesture_feed(a7_gesture_t *g,
                                   bool down, int32_t x, int32_t y,
                                   int32_t *out_offset,
                                   bool *out_consume_lvgl) {
    if (out_offset) {
        *out_offset = g ? g->offset_y : 0;
    }
    if (out_consume_lvgl) {
        *out_consume_lvgl = false;
    }
    if (!g) {
        return A7_GESTURE_NONE;
    }

    a7_gesture_event_t ev = A7_GESTURE_NONE;

    if (down && !g->prev_down) {
        /* Finger just touched down */
        g->start_x = x;
        g->start_y = y;
        g->last_x = x;
        g->last_y = y;
        g->vel_x = 0;
        g->vel_y = 0;
        g->dragging = false;
        g->back_dragging = false;
        g->back_pull = 0;

        bool hit_overlay = point_in_ignore_rect(g, x, y);
        if (hit_overlay) {
            g->armed_open = false;
            g->armed_close = false;
            g->armed_back_left = false;
            g->armed_back_right = false;
        } else {
            g->armed_open = (!g->modal_active && !g->shade_open &&
                             y <= A7_SHADE_TOP_ZONE_Y);
            g->armed_close = (!g->modal_active && g->shade_open &&
                              y >= A7_SHADE_BOTTOM_ZONE_Y);
            bool allow_back = g->back_enabled || g->shade_open || g->modal_active;
            g->armed_back_left = (allow_back && x <= A7_BACK_EDGE_ZONE_X);
            g->armed_back_right = (allow_back && x >= (A7_BACK_SCREEN_W - 1 - A7_BACK_EDGE_ZONE_X));
        }
    } else if (down && g->prev_down) {
        /* Finger moving */
        int32_t dx = x - g->start_x;
        int32_t dy = y - g->start_y;
        int32_t step_dx = x - g->last_x;
        int32_t step_dy = y - g->last_y;
        g->vel_x = (g->vel_x + step_dx * 3) / 4;
        g->vel_y = (g->vel_y + step_dy * 3) / 4;
        g->last_x = x;
        g->last_y = y;

        if (!g->dragging && !g->back_dragging) {
            /* Check horizontal edge-back first when finger started on left/right edge */
            if (g->armed_back_left) {
                if (abs_i32(dy) > 28 && abs_i32(dy) > dx) {
                    g->armed_back_left = false;
                } else if (dx >= A7_BACK_DRAG_START_DX && dx > abs_i32(dy)) {
                    g->back_dragging = true;
                    g->back_from_right = false;
                    g->armed_open = false;
                    g->armed_close = false;
                    g->back_pull = clamp_i32(dx, 0, A7_BACK_MAX_PULL_DX);
                    g->back_y = clamp_i32(y, 20, A7_SHADE_FULL_H - 20);
                    ev = A7_GESTURE_BACK_DRAG;
                }
            } else if (g->armed_back_right) {
                int32_t in_dx = -dx;
                if (abs_i32(dy) > 28 && abs_i32(dy) > in_dx) {
                    g->armed_back_right = false;
                } else if (in_dx >= A7_BACK_DRAG_START_DX && in_dx > abs_i32(dy)) {
                    g->back_dragging = true;
                    g->back_from_right = true;
                    g->armed_open = false;
                    g->armed_close = false;
                    g->back_pull = clamp_i32(in_dx, 0, A7_BACK_MAX_PULL_DX);
                    g->back_y = clamp_i32(y, 20, A7_SHADE_FULL_H - 20);
                    ev = A7_GESTURE_BACK_DRAG;
                }
            }

            if (!g->back_dragging) {
                if (g->armed_open) {
                    if (abs_i32(dx) > 32 && abs_i32(dx) > dy) {
                        g->armed_open = false;
                    } else if (dy >= A7_SHADE_DRAG_START_DY && dy > abs_i32(dx)) {
                        g->dragging = true;
                        g->armed_back_left = false;
                        g->armed_back_right = false;
                        g->offset_y = clamp_i32(y, 0, A7_SHADE_FULL_H);
                        ev = A7_GESTURE_SHADE_DRAG;
                    }
                } else if (g->armed_close) {
                    int32_t up_dy = -dy;
                    if (abs_i32(dx) > 32 && abs_i32(dx) > up_dy) {
                        g->armed_close = false;
                    } else if (up_dy >= A7_SHADE_DRAG_START_DY && up_dy > abs_i32(dx)) {
                        g->dragging = true;
                        g->armed_back_left = false;
                        g->armed_back_right = false;
                        g->offset_y = clamp_i32(A7_SHADE_FULL_H - up_dy, 0, A7_SHADE_FULL_H);
                        ev = A7_GESTURE_SHADE_DRAG;
                    }
                }
            }
        } else if (g->back_dragging) {
            int32_t pull = g->back_from_right ? (g->start_x - x) : (x - g->start_x);
            g->back_pull = clamp_i32(pull, 0, A7_BACK_MAX_PULL_DX);
            g->back_y = clamp_i32(y, 20, A7_SHADE_FULL_H - 20);
            ev = A7_GESTURE_BACK_DRAG;
        } else {
            if (g->armed_open) {
                g->offset_y = clamp_i32(y, 0, A7_SHADE_FULL_H);
            } else if (g->armed_close) {
                int32_t up_dy = g->start_y - y;
                g->offset_y = clamp_i32(A7_SHADE_FULL_H - up_dy, 0, A7_SHADE_FULL_H);
            }
            ev = A7_GESTURE_SHADE_DRAG;
        }
    } else if (!down && g->prev_down) {
        /* Finger lifted */
        if (g->back_dragging) {
            int32_t inward_vel = g->back_from_right ? -g->vel_x : g->vel_x;
            bool should_commit = (inward_vel >= A7_BACK_FLICK_VEL_DX) ||
                                 (inward_vel > -A7_BACK_FLICK_VEL_DX &&
                                  g->back_pull >= A7_BACK_COMMIT_DX);
            ev = should_commit ? A7_GESTURE_BACK_COMMIT : A7_GESTURE_BACK_CANCEL;
            if (out_consume_lvgl) {
                *out_consume_lvgl = true;
            }
        } else if (g->dragging) {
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
        g->armed_back_left = false;
        g->armed_back_right = false;
        g->dragging = false;
        g->back_dragging = false;
        g->vel_x = 0;
        g->vel_y = 0;
    }

    g->prev_down = down;

    if ((g->dragging || g->back_dragging) && out_consume_lvgl) {
        *out_consume_lvgl = true;
    }
    if (out_offset) {
        if (ev == A7_GESTURE_BACK_DRAG || ev == A7_GESTURE_BACK_COMMIT ||
            ev == A7_GESTURE_BACK_CANCEL) {
            *out_offset = g->back_pull;
        } else {
            *out_offset = g->offset_y;
        }
    }
    return ev;
}
