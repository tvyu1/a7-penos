#ifndef A7_HAL_GESTURE_H
#define A7_HAL_GESTURE_H

#include <stdbool.h>
#include <stdint.h>

#define A7_SHADE_FULL_H          172
#define A7_SHADE_TOP_ZONE_Y      38
#define A7_SHADE_BOTTOM_ZONE_Y   136
#define A7_SHADE_DRAG_START_DY   8
#define A7_SHADE_OPEN_THRESH_Y   52
#define A7_SHADE_CLOSE_THRESH_Y  124
#define A7_SHADE_FLICK_VEL_DY    6

/* Global MIUIX edge-swipe back gesture geometry (640x172) */
#define A7_BACK_SCREEN_W         640
#define A7_BACK_EDGE_ZONE_X      26
#define A7_BACK_DRAG_START_DX    12
#define A7_BACK_COMMIT_DX        48
#define A7_BACK_FLICK_VEL_DX     6
#define A7_BACK_MAX_PULL_DX      84

typedef enum {
    A7_GESTURE_NONE = 0,
    A7_GESTURE_SHADE_DRAG,
    A7_GESTURE_SHADE_OPEN,
    A7_GESTURE_SHADE_CLOSE,
    A7_GESTURE_BACK_DRAG,
    A7_GESTURE_BACK_COMMIT,
    A7_GESTURE_BACK_CANCEL,
} a7_gesture_event_t;

typedef struct {
    bool shade_open;
    bool modal_active;
    bool back_enabled;

    /* Floating overlay hit-boxes to exclude from edge gesture arming */
    bool    ignore_rect_active;
    int32_t ignore_x;
    int32_t ignore_y;
    int32_t ignore_w;
    int32_t ignore_h;

    bool    ignore2_active;
    int32_t ignore2_x;
    int32_t ignore2_y;
    int32_t ignore2_w;
    int32_t ignore2_h;

    bool prev_down;
    bool armed_open;
    bool armed_close;
    bool armed_back_left;
    bool armed_back_right;
    bool dragging;
    bool back_dragging;
    bool back_from_right;

    int32_t start_x;
    int32_t start_y;
    int32_t last_x;
    int32_t last_y;
    int32_t vel_x;    /* smoothed per-event dx for horizontal flick */
    int32_t vel_y;    /* smoothed per-event dy for vertical flick */
    int32_t offset_y; /* 0 (hidden) .. A7_SHADE_FULL_H (open) */
    int32_t back_pull;
    int32_t back_y;
} a7_gesture_t;

void a7_gesture_init(a7_gesture_t *g);
void a7_gesture_set_state(a7_gesture_t *g, bool shade_open, bool modal_active);
void a7_gesture_set_back_enabled(a7_gesture_t *g, bool enabled);
void a7_gesture_set_ignore_rect(a7_gesture_t *g, bool active,
                                int32_t x, int32_t y, int32_t w, int32_t h);
void a7_gesture_set_ignore_rect_slot(a7_gesture_t *g, int slot, bool active,
                                     int32_t x, int32_t y, int32_t w, int32_t h);

/*
 * Feed raw touch point (x in 0..639, y in 0..171).
 * Sets *out_consume_lvgl = true when a shade or edge-back gesture owns this touch stream.
 * Sets *out_offset to shade height (0..172) for SHADE_* or pull distance (0..84) for BACK_*.
 */
a7_gesture_event_t a7_gesture_feed(a7_gesture_t *g,
                                   bool down, int32_t x, int32_t y,
                                   int32_t *out_offset,
                                   bool *out_consume_lvgl);

#endif /* A7_HAL_GESTURE_H */
