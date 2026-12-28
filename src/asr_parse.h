#ifndef A7_ASR_PARSE_H
#define A7_ASR_PARSE_H

#include <stdbool.h>
#include <stddef.h>
#include "a7os/asr.h"

bool a7_asr_parse_json_response(const char *json,
                                char *out_text, size_t text_sz,
                                char *out_err, size_t err_sz);
/* Parse a Youdao WS JSON frame (asrAudioResult / asrAudioAllResult / end).
 * Returns true if the message contained recognized text or terminal end status. */
bool a7_asr_parse_youdao_ws_msg(const char *json,
                                char *out_text, size_t text_sz,
                                bool *out_is_final,
                                bool *out_is_end,
                                int  *out_end_code,
                                char *out_err, size_t err_sz);
void a7_asr_clean_text(char *text);

#endif /* A7_ASR_PARSE_H */
