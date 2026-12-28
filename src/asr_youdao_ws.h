#ifndef A7_ASR_YOUDAO_WS_H
#define A7_ASR_YOUDAO_WS_H

#include <stdbool.h>
#include "a7os/asr.h"

/* Native Slot-A Youdao WebSocket ASR (YSpeechShortAsr).
 * Zero Slot-A .so dependencies: dlopens system OpenSSL 1.1 (libssl + libcrypto),
 * streams 16kHz mono PCM16LE Base64 JSON frames over TLS WebSocket. */
bool a7_asr_youdao_ws_recognize_wav(const a7_asr_config_t *cfg,
                                    const char *wav_path,
                                    a7_asr_result_t *out);

#endif /* A7_ASR_YOUDAO_WS_H */
