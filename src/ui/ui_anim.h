#ifndef A7_UI_ANIM_H
#define A7_UI_ANIM_H

#include <stdbool.h>
#include <stdint.h>
#include "lvgl/lvgl.h"

typedef void (*ui_anim_done_cb_t)(lv_obj_t *obj, void *ud);

void ui_anim_set_enabled(bool enabled);
bool ui_anim_is_enabled(void);

void ui_anim_slide_y(lv_obj_t *obj, int32_t from_y, int32_t to_y,
                     uint32_t ms, bool overshoot,
                     ui_anim_done_cb_t done_cb, void *ud);

void ui_anim_slide_x(lv_obj_t *obj, int32_t from_x, int32_t to_x,
                     uint32_t ms,
                     ui_anim_done_cb_t done_cb, void *ud);

void ui_anim_opa(lv_obj_t *obj, lv_opa_t from_opa, lv_opa_t to_opa, uint32_t ms);

void ui_anim_modal_in(lv_obj_t *backdrop, lv_obj_t *card);

void ui_anim_bind_press_feedback(lv_obj_t *obj);

#endif /* A7_UI_ANIM_H */
