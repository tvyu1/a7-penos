#ifndef A7_HAL_INPUT_H
#define A7_HAL_INPUT_H
#include <stdbool.h>
#include <stdint.h>
#include "lvgl/lvgl.h"

typedef enum {
    A7_KEY_EVENT_NONE = 0,
    A7_KEY_POWER_SHORT,
    A7_KEY_POWER_LONG,
    A7_KEY_HOME_SHORT,
} a7_key_event_t;

typedef struct a7_input a7_input_t;

a7_input_t    *hal_input_init(void);
void           hal_input_deinit(a7_input_t *in);
lv_indev_t    *hal_input_create_lvgl_pointer(a7_input_t *in, lv_display_t *disp);

a7_key_event_t hal_input_poll(a7_input_t *in, int timeout_ms, bool screen_on, bool *had_activity);

void hal_input_suspend(a7_input_t *in);
void hal_input_resume(a7_input_t *in);
bool hal_input_poll_emergency_combo(a7_input_t *in, int timeout_ms);
#endif
