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

typedef struct {
    a7_ocr_provider_t provider;
    char model_dir[160];
    char lib_dir[160];
    char url[256];
    char api_key[160];
    char model[64];
    char hook_cmd[160];
    int  timeout_sec;
    bool right_hand;
    bool insecure_tls;
} a7_ocr_config_t;

typedef struct {
    bool     ok;
    char     provider_name[24];
    char     text[2048];
    char     error[160];
    uint32_t frame_count;
    uint32_t elapsed_ms;
} a7_ocr_result_t;

typedef struct a7_ocr a7_ocr_t;

/* Pure-logic config helpers (host testable) */
void a7_ocr_config_defaults(a7_ocr_config_t *out);
bool a7_ocr_config_parse(const char *text, a7_ocr_config_t *out);
bool a7_ocr_config_load(const char *path, a7_ocr_config_t *out);
bool a7_ocr_config_ensure_template(const char *path);

/* Engine lifecycle */
a7_ocr_t   *a7_ocr_init(const a7_ocr_config_t *cfg);
void        a7_ocr_deinit(a7_ocr_t *ocr);
bool        a7_ocr_is_npu_ready(const a7_ocr_t *ocr);
const char *a7_ocr_provider_name(a7_ocr_provider_t provider);
const char *a7_ocr_last_error(const a7_ocr_t *ocr);

/* Streaming multi-frame pen-slide scanning session */
bool a7_ocr_scan_begin(a7_ocr_t *ocr, uint32_t width, uint32_t height, bool right_hand);
int  a7_ocr_scan_push_y8(a7_ocr_t *ocr, const uint8_t *y8, uint32_t stride);
bool a7_ocr_scan_finish(a7_ocr_t *ocr, a7_ocr_result_t *out);

/* Single-frame / PGM convenience APIs */
bool a7_ocr_recognize_y8(a7_ocr_t *ocr,
                         const uint8_t *y8,
                         uint32_t width,
                         uint32_t height,
                         uint32_t stride,
                         a7_ocr_result_t *out);
bool a7_ocr_recognize_pgm(a7_ocr_t *ocr, const char *pgm_path, a7_ocr_result_t *out);

#ifdef __cplusplus
}
#endif

#endif /* A7OS_OCR_H */
