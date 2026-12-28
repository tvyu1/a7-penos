#ifndef A7_UI_MUSIC_FLOAT_H
#define A7_UI_MUSIC_FLOAT_H

#include <stdint.h>
#include "lvgl/lvgl.h"
#include "ui/ui_manager.h"

void ui_music_float_init(lv_obj_t *layer_top, a7_ui_ctx_t *ctx);
void ui_music_float_deinit(void);
void ui_music_float_tick(uint64_t now_ms);

#endif /* A7_UI_MUSIC_FLOAT_H */
