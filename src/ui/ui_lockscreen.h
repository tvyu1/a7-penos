#ifndef A7_UI_LOCKSCREEN_H
#define A7_UI_LOCKSCREEN_H

#include <stdbool.h>
#include "lvgl/lvgl.h"
#include "sys_hw.h"
#include "sys_wifi.h"

void ui_lockscreen_init(lv_obj_t *layer);
void ui_lockscreen_show(const a7_hw_state_t *hw, const a7_wifi_snapshot_t *wifi);
void ui_lockscreen_hide(void);
bool ui_lockscreen_is_visible(void);
void ui_lockscreen_update(const a7_hw_state_t *hw, const a7_wifi_snapshot_t *wifi);

#endif /* A7_UI_LOCKSCREEN_H */
