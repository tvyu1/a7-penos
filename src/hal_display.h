#ifndef A7_HAL_DISPLAY_H
#define A7_HAL_DISPLAY_H
#include <stdbool.h>
#include <stdint.h>
#include "lvgl/lvgl.h"

typedef struct a7_display a7_display_t;

a7_display_t *hal_display_init(const char *drm_path);
void          hal_display_deinit(a7_display_t *d);
lv_display_t *hal_display_create_lvgl(a7_display_t *d);

bool hal_display_set_power(a7_display_t *d, bool on);
bool hal_display_is_on(const a7_display_t *d);

void hal_display_release(a7_display_t *d);
bool hal_display_reacquire(a7_display_t *d);

bool hal_display_capture_ppm(const a7_display_t *d, const char *ppm_path);
#endif
