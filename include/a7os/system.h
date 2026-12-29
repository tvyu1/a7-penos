#ifndef A7OS_SYSTEM_H
#define A7OS_SYSTEM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define A7OS_IPC_SOCK_PATH "/run/a7os/ipc.sock"

typedef struct {
    bool has_scanner;
    bool has_white_led;
    bool has_rga;
    bool has_npu;
    bool has_audio_out;
    bool has_audio_in;
    bool has_rtc;
    bool has_ipc;
    char scanner_dev[32];
    char device_sn[48];
} a7_hw_caps_t;

typedef struct {
    int  idle_timeout_sec;      /* 0, 30, 60, 180 */
    bool anim_enabled;          /* true = smooth MIUIX animations */
    int  scan_led_default;      /* 0..255 */
    int  last_brightness;       /* 10..255 */
    bool perf_overlay_enabled;  /* Global draggable CPU/NPU/RAM overlay */
    int  perf_overlay_x;        /* 0..639 */
    int  perf_overlay_y;        /* 0..171 */
    bool lockscreen_enabled;    /* Optional HyperOS wake lock screen */
    int  power_profile;         /* 0=balanced, 1=powersave, 2=performance */
} a7_prefs_t;

void a7_sys_probe_caps(a7_hw_caps_t *out);

/* Persistent KV preferences (pure parse/format helpers are host testable) */
void a7_prefs_defaults(a7_prefs_t *out);
bool a7_prefs_parse(const char *text, a7_prefs_t *out);
int  a7_prefs_format(const a7_prefs_t *prefs, char *buf, size_t buf_sz);

bool a7_prefs_load(bool is_stage2, a7_prefs_t *out);
bool a7_prefs_save(bool is_stage2, const a7_prefs_t *prefs);

#ifdef __cplusplus
}
#endif

#endif /* A7OS_SYSTEM_H */
