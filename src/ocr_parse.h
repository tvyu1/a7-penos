#ifndef A7_OCR_PARSE_H
#define A7_OCR_PARSE_H

#include <stdbool.h>
#include <stddef.h>
#include "a7os/ocr.h"

/* Pure-logic parsers shared across host tests and ARM runtime (no <ctype.h>). */
bool a7_ocr_parse_json_response(const char *json,
                                char *out_text, size_t text_sz,
                                char *out_err, size_t err_sz);
void a7_ocr_clean_text(char *text);

#endif /* A7_OCR_PARSE_H */
