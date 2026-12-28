#ifndef A7_HAL_INPUT_H
#define A7_HAL_INPUT_H
#include <stdbool.h>
#include <stdint.h>
#include "lvgl/lvgl.h"
#include "hal_gesture.h"

#define A7_MAX_TOUCH_SLOTS 5

typedef struct {
    bool    active;
    int32_t tracking_id;
    int32_t x;
    int32_t y;
} a7_mt_point_t;

typedef struct {
    int           max_slots;    /* Kernel-reported ABS_MT_SLOT max + 1 */
    int           active_count; /* Currently pressed finger count */
    a7_mt_point_t slots[A7_MAX_TOUCH_SLOTS];
} a7_mt_state_t;

typedef enum {
    A7_KEY_EVENT_NONE = 0,
    A7_KEY_POWER_SHORT,
    A7_KEY_POWER_LONG,
    A7_KEY_HOME_SHORT,
    A7_KEY_SCAN_DOWN,
    A7_KEY_SCAN_UP,
    A7_KEY_HEADPHONE_IN,
    A7_KEY_HEADPHONE_OUT,
    A7_KEY_VOICE_DOWN,
    A7_KEY_VOICE_UP,
} a7_key_event_t;

typedef void (*a7_gesture_cb_t)(a7_gesture_event_t ev, int32_t offset_y, void *ud);

typedef struct a7_input a7_input_t;

a7_input_t    *hal_input_init(void);
void           hal_input_deinit(a7_input_t *in);
lv_indev_t    *hal_input_create_lvgl_pointer(a7_input_t *in, lv_display_t *disp);

void           hal_input_set_gesture_cb(a7_input_t *in, a7_gesture_cb_t cb, void *ud);
void           hal_input_set_shade_state(a7_input_t *in, bool shade_open, bool modal_active);
void           hal_input_set_back_enabled(a7_input_t *in, bool enabled);
void           hal_input_set_overlay_rect(a7_input_t *in, bool active,
                                          int32_t x, int32_t y, int32_t w, int32_t h);
void           hal_input_set_overlay_rect_slot(a7_input_t *in, int slot, bool active,
                                               int32_t x, int32_t y, int32_t w, int32_t h);
void           hal_input_get_gesture_back(const a7_input_t *in,
                                          bool *out_from_right, int32_t *out_y);
void           hal_input_set_voice_raw_mode(a7_input_t *in, bool raw);
bool           hal_input_is_scan_pressed(const a7_input_t *in);
bool           hal_input_is_voice_pressed(const a7_input_t *in);
bool           hal_input_is_headphone_inserted(const a7_input_t *in);
void           hal_input_get_mt_state(const a7_input_t *in, a7_mt_state_t *out);

a7_key_event_t hal_input_poll(a7_input_t *in, int timeout_ms, bool screen_on, bool *had_activity);

void hal_input_suspend(a7_input_t *in);
void hal_input_resume(a7_input_t *in);
bool hal_input_poll_emergency_combo(a7_input_t *in, int timeout_ms);
#endif
