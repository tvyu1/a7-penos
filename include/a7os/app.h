#ifndef A7OS_APP_H
#define A7OS_APP_H

#include <stdbool.h>
#include <stdint.h>
#include "lvgl/lvgl.h"
#include "hal_input.h"

#ifdef __cplusplus
extern "C" {
#endif

#define A7_APP_SDK_API_VERSION 1

typedef struct a7_app a7_app_t;

typedef void (*a7_app_key_cb_t)(a7_app_t *app, a7_key_event_t ev, void *ud);
typedef void (*a7_app_tick_cb_t)(a7_app_t *app, uint64_t now_ms, void *ud);

typedef struct {
    const char      *app_id;
    const char      *title;
    bool             voice_raw_mode;   /* true => A7_KEY_VOICE_DOWN/UP instead of HOME_SHORT */
    int              idle_timeout_sec; /* 0 = never sleep; default 120 */
    a7_app_key_cb_t  on_key;
    a7_app_tick_cb_t on_tick;
    void            *user_data;
} a7_app_config_t;

a7_app_t *a7_app_init(const a7_app_config_t *cfg);
int       a7_app_run(a7_app_t *app);
void      a7_app_quit(a7_app_t *app);
void      a7_app_deinit(a7_app_t *app);

/* Layout slots provided by liba7app MIUIX shell (640x172 logical) */
lv_obj_t *a7_app_content(a7_app_t *app);         /* 640x144 main body container */
lv_obj_t *a7_app_topbar_center(a7_app_t *app);   /* Center slot in 28px topbar for tabs/pills */
void      a7_app_set_status(a7_app_t *app, const char *text, uint32_t color_hex);
void      a7_app_toast(a7_app_t *app, const char *text, uint32_t duration_ms);
void      a7_app_open_shade(a7_app_t *app, bool animate);
void      a7_app_close_shade(a7_app_t *app, bool animate);

/* Utilities */
extern const lv_font_t a7_font_cn_full_18;       /* Full GB2312 (6763 CJK) 18px font for OCR/ASR text */
uint64_t  a7_app_now_ms(void);
bool      a7_app_is_scan_pressed(const a7_app_t *app);
bool      a7_app_is_voice_pressed(const a7_app_t *app);
bool      a7_app_capture_screenshot(a7_app_t *app, const char *ppm_path);

#ifdef __cplusplus
}
#endif

#endif /* A7OS_APP_H */
