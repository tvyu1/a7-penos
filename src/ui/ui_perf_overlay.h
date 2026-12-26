#ifndef A7_UI_PERF_OVERLAY_H
#define A7_UI_PERF_OVERLAY_H

#include <stdbool.h>
#include <stdint.h>
#include "lvgl/lvgl.h"
#include "hal_input.h"

void ui_perf_overlay_init(lv_obj_t *layer_top, a7_input_t *input, bool is_stage2);
void ui_perf_overlay_deinit(void);

void ui_perf_overlay_set_enabled(bool enabled, bool save_prefs);
bool ui_perf_overlay_is_enabled(void);

/* Reload enabled state & (x,y) position from prefs.conf (e.g. after returning from an App) */
void ui_perf_overlay_reload_prefs(void);

/* Periodic telemetry refresh (rate-limited internally to 500ms) */
void ui_perf_overlay_tick(uint64_t now_ms);

#endif /* A7_UI_PERF_OVERLAY_H */
