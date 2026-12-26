#ifndef A7_UI_CONTROL_CENTER_H
#define A7_UI_CONTROL_CENTER_H

#include <stdbool.h>
#include <stdint.h>

#if defined(LV_LVGL_H_INCLUDE_SIMPLE)
#include "lvgl.h"
#else
#include "lvgl/lvgl.h"
#endif

#define A7_CC_W             640
#define A7_CC_H             172
#define A7_CC_PREV_W        64
#define A7_CC_PREV_H        40

typedef enum {
    A7_CC_MEDIA_NONE = 0,
    A7_CC_MEDIA_VIDEO,
    A7_CC_MEDIA_AUDIO
} a7_cc_media_kind_t;

typedef enum {
    A7_CC_MCMD_TOGGLE_PLAY = 0,
    A7_CC_MCMD_PREV_OR_REW,
    A7_CC_MCMD_NEXT_OR_FWD,
    A7_CC_MCMD_STOP
} a7_cc_media_cmd_t;

typedef struct {
    a7_cc_media_kind_t kind;
    bool               playing;
    char               title[128];
    char               subtitle[64];
    int64_t            pos_ms;
    int64_t            dur_ms;
    bool               has_preview;
    uint16_t           preview_rgb565[A7_CC_PREV_W * A7_CC_PREV_H];
} a7_cc_media_state_t;

typedef struct {
    const lv_font_t *font_14;
    const lv_font_t *font_12;
    const char      *context_name; /* e.g. "桌面", "笔上哔哩", "扫词语音" */
    bool             is_app;       /* true => show "返回桌面" button */

    void (*on_shade_state_changed)(bool open, void *ud);
    void (*on_exit_desktop)(void *ud);
    void (*on_sleep)(void *ud);
    bool (*on_screenshot)(const char *path, void *ud);
    void (*on_volume_changed)(int vol_0_30, void *ud);

    /* Optional system hooks (default built-in sysfs/init.d fallback if NULL) */
    bool (*get_overlay_enabled)(void *ud);
    void (*set_overlay_enabled)(bool en, void *ud);
    bool (*get_debug_log)(void *ud);
    void (*set_debug_log)(bool en, void *ud);
    bool (*get_wifi_info)(char *out_ssid, size_t sz, bool *out_connected, void *ud);
    void (*on_wifi_click)(void *ud);

    /* Optional live Now-Playing media hooks */
    bool (*get_media_state)(a7_cc_media_state_t *out, void *ud);
    void (*on_media_cmd)(a7_cc_media_cmd_t cmd, void *ud);

    void *ud;
} a7_cc_config_t;

void a7_cc_init(lv_obj_t *layer_top, const a7_cc_config_t *cfg);
void a7_cc_deinit(void);

void a7_cc_set_drag_y(int32_t offset_y);
void a7_cc_open(bool animate);
void a7_cc_close(bool animate);
bool a7_cc_is_open(void);

/* Periodic refresh (call every ~500ms when open or on HW update) */
void a7_cc_refresh(void);
void a7_cc_tick(uint64_t now_ms);

/* Shared hardware helpers */
int  a7_cc_read_brightness(void);
void a7_cc_write_brightness(int val_10_255);
int  a7_cc_read_volume(void);
void a7_cc_write_volume(int val_0_30);
void a7_cc_write_led(bool on);

#endif /* A7_UI_CONTROL_CENTER_H */
