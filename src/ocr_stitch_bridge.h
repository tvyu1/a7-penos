#ifndef A7_OCR_STITCH_BRIDGE_H
#define A7_OCR_STITCH_BRIDGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Pure C bridge to stock RV1106 NPU libYoudaoStitch.so + librknnmrt.so via dlopen. */
bool a7_npu_ocr_load(const char *lib_dir, const char *model_dir,
                     char *err_buf, size_t err_sz);
void a7_npu_ocr_unload(void);
bool a7_npu_ocr_is_loaded(void);

bool a7_npu_ocr_start(int width, int height, bool right_hand);
int  a7_npu_ocr_push_y8(const uint8_t *y8_packed);
void a7_npu_ocr_end(void);
bool a7_npu_ocr_get_result(bool multi_line,
                           char *out_text, size_t text_sz,
                           int *out_err_code);

/* Deep-copy the optical stitched grayscale strip from libYoudaoStitch.so (ydstitch_get_img).
 * Caller owns *out_gray and must free() it. */
bool a7_npu_ocr_get_stitched_img(uint8_t **out_gray, uint32_t *out_w, uint32_t *out_h);
bool a7_npu_ocr_set_handwritten(bool enable);
bool a7_npu_ocr_set_choiceqa(bool enable);

#ifdef __cplusplus
}
#endif

#endif /* A7_OCR_STITCH_BRIDGE_H */
