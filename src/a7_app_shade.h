#ifndef A7_APP_SHADE_H
#define A7_APP_SHADE_H

#include <stdbool.h>
#include <stdint.h>
#include "lvgl/lvgl.h"
#include "hal_display.h"
#include "hal_input.h"

typedef void (*a7_app_shade_exit_cb_t)(void *ud);

void a7_app_shade_init(lv_obj_t *parent,
                       a7_display_t *disp,
                       a7_input_t *input,
                       a7_app_shade_exit_cb_t on_exit_home,
                       void *ud);
void a7_app_shade_deinit(void);
void a7_app_shade_set_drag_y(int32_t offset_y);
void a7_app_shade_open(bool animate);
void a7_app_shade_close(bool animate);
bool a7_app_shade_is_open(void);
void a7_app_shade_refresh(void);

#endif /* A7_APP_SHADE_H */
