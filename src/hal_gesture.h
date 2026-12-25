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

typedef enum {
    A7_GESTURE_NONE = 0,
    A7_GESTURE_SHADE_DRAG,
    A7_GESTURE_SHADE_OPEN,
    A7_GESTURE_SHADE_CLOSE,
} a7_gesture_event_t;

typedef struct {
    bool shade_open;
    bool modal_active;

    bool prev_down;
    bool armed_open;
    bool armed_close;
    bool dragging;

    int32_t start_x;
    int32_t start_y;
    int32_t last_y;
    int32_t vel_y;    /* smoothed per-event dy for flick detection */
    int32_t offset_y; /* 0 (hidden) .. A7_SHADE_FULL_H (open) */
} a7_gesture_t;

void a7_gesture_init(a7_gesture_t *g);
void a7_gesture_set_state(a7_gesture_t *g, bool shade_open, bool modal_active);

/*
 * Feed raw touch point (x in 0..639, y in 0..171).
 * Sets *out_consume_lvgl = true when the shade gesture owns this touch stream.
 * Sets *out_offset_y to the live shade height (0..172) for DRAG/OPEN/CLOSE.
 */
a7_gesture_event_t a7_gesture_feed(a7_gesture_t *g,
                                   bool down, int32_t x, int32_t y,
                                   int32_t *out_offset_y,
                                   bool *out_consume_lvgl);

#endif /* A7_HAL_GESTURE_H */
