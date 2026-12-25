#ifndef A7_UI_TOAST_H
#define A7_UI_TOAST_H

#include "lvgl/lvgl.h"

void ui_toast_init(lv_obj_t *parent);
void ui_toast_deinit(void);
void ui_toast_show(const char *text, uint32_t duration_ms);

#endif /* A7_UI_TOAST_H */
