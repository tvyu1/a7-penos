#ifndef A7OS_SCANNER_H
#define A7OS_SCANNER_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t width;          /* Calibrated frame width (default 288) */
    uint32_t height;         /* Calibrated frame height (default 360) */
    uint32_t win_left;       /* Factory window left offset (default 312) */
    uint32_t win_top;        /* Factory window top offset (default 120) */
    uint32_t fps;            /* Sensor nominal fps (default 100) */
    uint8_t  led_default;    /* Factory white LED value (default 20) */
    uint8_t  mirror_flip;    /* Bit 0: HFLIP, Bit 1: VFLIP (default 3 from cmdline) */
    int      exposure;       /* SC2356 manual exposure (default 65) */
    int      analogue_gain;  /* SC2356 analogue gain (default 52) */
    char     video_dev[32];  /* Discovered V4L2 device e.g. /dev/video0 */
    char     fallback_dev[32]; /* Secondary V4L2 device e.g. /dev/video11 */
    char     subdev[32];     /* Discovered SC2356 subdev e.g. /dev/v4l-subdev2 */
} a7_scanner_calib_t;

typedef struct {
    const uint8_t *data;     /* Zero-copy V4L2 MMAP plane-0 pointer (Y8/GREY) */
    uint32_t bytesused;
    uint32_t width;
    uint32_t height;
    uint32_t stride;         /* Bytes per row of Y8 plane */
    uint32_t fourcc;         /* V4L2 pixel format fourcc */
    uint64_t timestamp_us;
    int      buf_index;
} a7_scanner_frame_t;

typedef struct a7_scanner a7_scanner_t;

/* Pure-logic helpers (host testable) */
bool a7_scanner_parse_cmdline_calib(const char *cmdline, a7_scanner_calib_t *out);
void a7_scanner_y8_to_rgb565_thumb(const uint8_t *y8,
                                   uint32_t src_w, uint32_t src_h,
                                   uint32_t src_stride,
                                   uint16_t *dst_rgb565,
                                   int dst_w, int dst_h);

/* Hardware discovery & white fill LED control */
bool a7_scanner_probe_calib(a7_scanner_calib_t *out);
bool a7_scanner_apply_sensor_calib(const a7_scanner_calib_t *cfg);
int  a7_scanner_get_led(void);
bool a7_scanner_set_led(int brightness); /* clamped 0..255 */

/* Streaming V4L2 capture API */
a7_scanner_t *a7_scanner_open(const a7_scanner_calib_t *cfg);
bool          a7_scanner_start(a7_scanner_t *sc);
bool          a7_scanner_grab(a7_scanner_t *sc, a7_scanner_frame_t *frame, int timeout_ms);
void          a7_scanner_release(a7_scanner_t *sc, const a7_scanner_frame_t *frame);
void          a7_scanner_stop(a7_scanner_t *sc);
void          a7_scanner_close(a7_scanner_t *sc);
bool          a7_scanner_is_streaming(const a7_scanner_t *sc);
const char   *a7_scanner_active_dev(const a7_scanner_t *sc);

/* File export & convenience one-shot capture */
bool a7_scanner_save_pgm(const a7_scanner_frame_t *frame, const char *path);
bool a7_scanner_capture_once(const char *pgm_path,
                             int led_brightness,
                             int timeout_ms,
                             uint32_t *out_w,
                             uint32_t *out_h);

#ifdef __cplusplus
}
#endif

#endif /* A7OS_SCANNER_H */
