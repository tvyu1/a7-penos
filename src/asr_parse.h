#ifndef A7_ASR_PARSE_H
#define A7_ASR_PARSE_H

#include <stdbool.h>
#include <stddef.h>
#include "a7os/asr.h"

bool a7_asr_parse_json_response(const char *json,
                                char *out_text, size_t text_sz,
                                char *out_err, size_t err_sz);
void a7_asr_clean_text(char *text);

#endif /* A7_ASR_PARSE_H */
