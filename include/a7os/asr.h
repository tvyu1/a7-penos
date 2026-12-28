#ifndef A7OS_ASR_H
#define A7OS_ASR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define A7OS_ASR_CONF_PATH    "/userdata/a7os/asr.conf"
#define A7OS_ASR_DEFAULT_HOOK "/userdisk/a7os/bin/asr_hook.sh"

typedef enum {
    A7_ASR_PROVIDER_OPENAI_COMPAT = 0, /* OpenAI / Whisper / SiliconFlow / Groq / LAN server */
    A7_ASR_PROVIDER_HOOK          = 1, /* Custom executable receiving <wav_path> */
    A7_ASR_PROVIDER_LOCAL_ONLY    = 2, /* Record & save only (no network upload) */
    A7_ASR_PROVIDER_YOUDAO_WS     = 3, /* Native Slot-A Youdao WebSocket ASR (zero API key) */
} a7_asr_provider_t;

typedef struct {
    a7_asr_provider_t provider;
    char url[256];
    char api_key[160];
    char model[96];
    char language[16];
    char hook_cmd[160];
    char device_sn[40];
    int  timeout_sec;
    bool insecure_tls;
    bool auto_gain;
} a7_asr_config_t;

typedef struct {
    bool     ok;
    bool     unconfigured;
    char     provider_name[24];
    char     text[2048];
    char     error[160];
    uint32_t elapsed_ms;
} a7_asr_result_t;

/* Pure-logic config & response helpers (host testable) */
void        a7_asr_config_defaults(a7_asr_config_t *out);
bool        a7_asr_config_parse(const char *text, a7_asr_config_t *out);
bool        a7_asr_config_is_ready(const a7_asr_config_t *cfg);
const char *a7_asr_provider_name(a7_asr_provider_t provider);

/* File config & recognition API */
bool a7_asr_config_load(const char *path, a7_asr_config_t *out);
bool a7_asr_config_ensure_template(const char *path);
bool a7_asr_recognize_wav(const a7_asr_config_t *cfg,
                          const char *wav_path,
                          a7_asr_result_t *out);

#ifdef __cplusplus
}
#endif

#endif /* A7OS_ASR_H */
