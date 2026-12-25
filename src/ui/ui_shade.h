#ifndef A7_UI_SHADE_H
#define A7_UI_SHADE_H

#include <stdbool.h>
#include <stdint.h>
#include "lvgl/lvgl.h"
#include "ui/ui_manager.h"

void ui_shade_init(lv_obj_t *parent, a7_ui_ctx_t *ctx);
void ui_shade_deinit(void);

void ui_shade_set_drag_y(int32_t offset_y);
void ui_shade_open(bool animate);
void ui_shade_close(bool animate);
bool ui_shade_is_open(void);

void ui_shade_update(const a7_hw_state_t *hw, const a7_wifi_snapshot_t *wifi);

#endif /* A7_UI_SHADE_H */
