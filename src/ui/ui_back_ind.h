#ifndef A7_UI_BACK_IND_H
#define A7_UI_BACK_IND_H

#include <stdbool.h>
#include <stdint.h>
#include "lvgl/lvgl.h"

void ui_back_ind_init(lv_obj_t *layer_top);
void ui_back_ind_deinit(void);
void ui_back_ind_update(bool from_right, int32_t y, int32_t pull_px, bool ready);
void ui_back_ind_hide(void);

#endif /* A7_UI_BACK_IND_H */
