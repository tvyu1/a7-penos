#ifndef A7OS_OCR_H
#define A7OS_OCR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define A7OS_OCR_CONF_PATH     "/userdata/a7os/ocr.conf"
#define A7OS_OCR_DEFAULT_MODEL "/userdisk/a7os/models/ocr"
#define A7OS_OCR_DEFAULT_LIB   "/userdisk/a7os/lib"

typedef enum {
    A7_OCR_PROVIDER_NPU_LOCAL = 0, /* RV1106 RKNN + libYoudaoStitch.so (offline) */
    A7_OCR_PROVIDER_HTTP_API  = 1, /* Configurable HTTP/HTTPS OCR endpoint */
    A7_OCR_PROVIDER_HOOK      = 2, /* User script /userdisk/a7os/bin/ocr_hook.sh */
} a7_ocr_provider_t;

typedef enum {
    A7_OCR_FORMAT_PLAIN    = 0, /* Plain UTF-8 text (Unicode math symbols normalized when math_mode=1) */
    A7_OCR_FORMAT_LATEX    = 1, /* LaTeX inline/block formulas ($...$) */
    A7_OCR_FORMAT_MARKDOWN = 2, /* Markdown study note (text + $...$ + stitched image link) */
} a7_ocr_format_t;

typedef struct {
    a7_ocr_provider_t provider;
    char model_dir[160];
    char lib_dir[160];
    char url[256];
    char api_key[160];
    char model[64];
    char hook_cmd[160];
    char save_dir[160];      /* Directory for saved stitched PNG/PGM & study bundles */
    int  timeout_sec;
    int  multi_line_window_ms; /* Multi-line continuation window (default 10000 ms) */
    int  figure_gap_ms;        /* Pause hint threshold for discontinuous figure heuristic (default 3500 ms) */
    bool right_hand;
    bool insecure_tls;
    bool multi_line;         /* Toggleable multi-line scanning mode */
    bool ten_line_mode;      /* Toggleable "一目十行" multi-row full-FOV OCR + dedup + layout */
    bool math_mode;          /* Toggleable math normalization & formula formatting */
    a7_ocr_format_t format;  /* Output format: plain | latex | markdown */
    bool save_stitched_img;  /* Auto-save stitched strip/composite PNG */
} a7_ocr_config_t;

typedef struct {
    bool     ok;
    char     provider_name[24];
    char     text[2048];
    char     raw_text[2048]; /* Unformatted OCR text before math/format transform */
    char     error[160];
    uint32_t frame_count;
    uint32_t elapsed_ms;
    bool     has_math;
    a7_ocr_format_t format;
} a7_ocr_result_t;

typedef struct a7_ocr a7_ocr_t;

/* Pure-logic config helpers (host testable) */
void        a7_ocr_config_defaults(a7_ocr_config_t *out);
bool        a7_ocr_config_parse(const char *text, a7_ocr_config_t *out);
bool        a7_ocr_config_load(const char *path, a7_ocr_config_t *out);
bool        a7_ocr_config_save(const char *path, const a7_ocr_config_t *cfg);
bool        a7_ocr_config_ensure_template(const char *path);
const char *a7_ocr_format_name(a7_ocr_format_t fmt);
bool        a7_ocr_format_parse(const char *s, a7_ocr_format_t *out);

/* Engine lifecycle */
a7_ocr_t   *a7_ocr_init(const a7_ocr_config_t *cfg);
void        a7_ocr_deinit(a7_ocr_t *ocr);
bool        a7_ocr_is_npu_ready(const a7_ocr_t *ocr);
const char *a7_ocr_provider_name(a7_ocr_provider_t provider);
const char *a7_ocr_last_error(const a7_ocr_t *ocr);
void        a7_ocr_set_options(a7_ocr_t *ocr, bool multi_line, bool math_mode, a7_ocr_format_t fmt);
void        a7_ocr_set_ten_line(a7_ocr_t *ocr, bool enable);
/* Recognize all visible horizontal text rows inside a stitched grayscale strip (一目十行).
 * Filters partial-cut edge rows, preserves relative indentation & paragraph blank lines. */
bool        a7_ocr_recognize_tenline_y8(a7_ocr_t *ocr,
                                        const uint8_t *gray_y8,
                                        uint32_t w,
                                        uint32_t h,
                                        a7_ocr_result_t *out);

/* Streaming multi-frame pen-slide scanning session */
bool a7_ocr_scan_begin(a7_ocr_t *ocr, uint32_t width, uint32_t height, bool right_hand);
int  a7_ocr_scan_push_y8(a7_ocr_t *ocr, const uint8_t *y8, uint32_t stride);
bool a7_ocr_scan_finish(a7_ocr_t *ocr, a7_ocr_result_t *out);
/* Retrieve a heap-allocated (malloc) copy of the stitched grayscale strip from the last scan.
 * Caller must free(*out_gray). Works in both NPU mode (via libYoudaoStitch) and fallback C stitcher. */
bool a7_ocr_take_last_stitched_y8(a7_ocr_t *ocr,
                                  uint8_t **out_gray,
                                  uint32_t *out_w,
                                  uint32_t *out_h);

/* Single-frame / PGM convenience APIs */
bool a7_ocr_recognize_y8(a7_ocr_t *ocr,
                         const uint8_t *y8,
                         uint32_t width,
                         uint32_t height,
                         uint32_t stride,
                         a7_ocr_result_t *out);
bool a7_ocr_recognize_pgm(a7_ocr_t *ocr, const char *pgm_path, a7_ocr_result_t *out);

typedef struct {
    uint32_t x0;
    uint32_t y0;
    uint32_t x1;
    uint32_t y1;
    uint32_t indent_px;
    bool     para_break;
} a7_ocr_row_box_t;

/* Query intact row boxes corresponding to each output line of the last ten-line OCR run */
size_t a7_ocr_get_last_row_boxes(const a7_ocr_t *ocr,
                                 a7_ocr_row_box_t *out_boxes,
                                 size_t max_boxes);

#ifdef __cplusplus
}
#endif

#endif /* A7OS_OCR_H */
