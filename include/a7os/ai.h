#ifndef A7OS_AI_H
#define A7OS_AI_H

/*
 * A7-PenOS Standard OpenAI-Compatible AI SDK (liba7hal)
 *
 * Pure-C11, low-RAM client for standard OpenAI API endpoints:
 *  - POST /v1/chat/completions  (sync & SSE streaming, multi-turn, Vision image_url,
 *                                reasoning_content for DeepSeek-R1/QwQ, structured JSON output)
 *  - GET  /v1/models            (connectivity check & model discovery)
 *  - POST /v1/audio/speech      (TTS speech synthesis to WAV/MP3)
 *  - Study Bundle Bridge        (one-call scan_xxx.json + stitched PNG -> VLM/LLM solver)
 *
 * Compatible out-of-the-box with:
 *  OpenAI, DeepSeek, Qwen (DashScope), SiliconFlow, Gemini OpenAI-compat,
 *  Moonshot/Kimi, Volcengine/Doubao, OpenRouter, Ollama / vLLM / LM Studio LAN servers.
 *
 * Security & Embedded Guarantees:
 *  - API keys are passed via 0600 temp config file (never visible in /proc/<pid>/cmdline or ps).
 *  - Large grayscale scan PNGs are automatically downscaled & zlib-compressed before Base64
 *    encoding to protect RV1106G's 90 MiB RAM and Wi-Fi bandwidth.
 *  - Returning false from the streaming callback cancels the active HTTP request immediately.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define A7OS_AI_CONF_PATH        "/userdata/a7os/ai.conf"
#define A7_AI_MAX_MESSAGES       64u
#define A7_AI_MAX_MODELS         64u
#define A7_AI_DEFAULT_MAX_IMG    1280u
#define A7_AI_MAX_SOURCES        8u

typedef enum {
    A7_AI_ROLE_SYSTEM          = 0,
    A7_AI_ROLE_USER            = 1,
    A7_AI_ROLE_ASSISTANT       = 2,
    A7_AI_ROLE_TOOL            = 3,
    A7_AI_ROLE_LATEST_REMINDER = 4,
} a7_ai_role_t;

typedef enum {
    A7_AI_RESP_TEXT        = 0, /* Standard free-form text / markdown */
    A7_AI_RESP_JSON_OBJECT = 1, /* response_format: {"type":"json_object"} */
    A7_AI_RESP_JSON_SCHEMA = 2, /* response_format: {"type":"json_schema","json_schema":...} */
} a7_ai_resp_fmt_t;

typedef struct {
    char  base_url[256];         /* e.g. https://api.openai.com/v1 or http://192.168.1.5:11434/v1 */
    char  api_key[192];          /* Bearer token (optional for local Ollama/vLLM) */
    char  model[96];             /* Default text/chat model (e.g. gpt-4o-mini / deepseek-chat) */
    char  vision_model[96];      /* Optional multimodal VLM model (falls back to model if empty) */
    char  tts_model[64];         /* Default TTS model (e.g. tts-1) */
    char  tts_voice[32];         /* Default TTS voice (e.g. alloy) */
    char  system_prompt[512];    /* Default system instruction */
    char  proxy[160];            /* Optional HTTP/SOCKS5 proxy (e.g. http://192.168.1.2:7890) */
    char  extra_header[192];     /* Optional custom header line, e.g. "X-Title: A7-PenOS" */
    float temperature;           /* Default 0.3f; < 0 omits temperature from request JSON */
    int   max_tokens;            /* Default 1024; <= 0 omits max_tokens from request JSON */
    int   timeout_sec;           /* Total request timeout in seconds (default 45) */
    int   connect_timeout_sec;   /* TCP/TLS connect timeout in seconds (default 10) */
    bool  stream;                /* Default true (SSE real-time streaming) */
    bool  insecure_tls;          /* 1 skips TLS cert verification (LAN self-signed only) */
    char  reasoning_effort[16];  /* "" | "off" | "low" | "medium" | "high" | "max" */
    bool  web_search;            /* Default true: DeepSeek server-side deepseek_web_search */
    bool  web_fetch;             /* Default true: DeepSeek server-side deepseek_read_url */
    bool  cloud_ocr;             /* Default true: prefer DeepSeek /v1/tools/ocr */
    bool  cloud_asr;             /* Default true: prefer DeepSeek /v1/tools/asr */
} a7_ai_config_t;

typedef struct {
    a7_ai_role_t role;
    const char  *content;        /* UTF-8 text content (may be NULL if image-only) */
    const char  *image_path;     /* Optional local image path (.png/.jpg/.jpeg/.webp/.pgm) */
    const char  *image_url;      /* Optional pre-built https:// or data:image/... URI */
    const char  *image_detail;   /* Optional "auto" | "low" | "high" (NULL -> "auto") */
} a7_ai_message_t;

typedef struct {
    const a7_ai_message_t *messages;
    size_t                 message_count;
    const char            *model_override;   /* NULL/empty -> cfg.model (or vision_model if image) */
    float                  temperature;      /* < 0 -> use cfg.temperature (use -2.0f to force omit) */
    int                    max_tokens;       /* < 0 -> use cfg.max_tokens (0 -> force omit) */
    int                    stream;           /* -1 -> use cfg.stream, 0 -> off, 1 -> on */
    a7_ai_resp_fmt_t       response_format;
    const char            *json_schema_name; /* Required when A7_AI_RESP_JSON_SCHEMA */
    const char            *json_schema_body; /* Raw JSON schema object string */
    uint32_t               max_image_dim;    /* 0 -> A7_AI_DEFAULT_MAX_IMG (1280px) */
    const char            *reasoning_effort; /* NULL -> inherit cfg.reasoning_effort; ""/"off" omits */
    int                    enable_web_search;/* -1 -> inherit cfg.web_search, 0 -> off, 1 -> on */
    int                    enable_web_fetch; /* -1 -> inherit cfg.web_fetch, 0 -> off, 1 -> on */
    bool                   enable_title;     /* DeepSeek first-turn auto title ("title":{"enabled":true}) */
} a7_ai_request_t;

typedef struct {
    const char *content;           /* Incremental UTF-8 text token(s), "" if none */
    const char *reasoning_content; /* Incremental reasoning/thinking token(s), "" if none */
    const char *finish_reason;     /* Non-empty on final chunk ("stop", "length", ...) */
    bool        done;              /* True on [DONE] / stream end */
    int         prompt_tokens;
    int         completion_tokens;
    int         total_tokens;
    const char *tool_event;        /* Streaming server_tool_event status hint, "" if none */
    const char *title;             /* Incremental/complete conversation title, "" if none */
    int         prompt_cache_hit_tokens;
    int         prompt_cache_miss_tokens;
} a7_ai_delta_t;

/* Streaming callback invoked per SSE chunk. Return false to cancel request immediately. */
typedef bool (*a7_ai_stream_cb)(const a7_ai_delta_t *delta, void *ud);

typedef struct {
    char title[128];
    char site_name[48];
    char url[256];
} a7_ai_source_t;

typedef struct {
    bool           ok;
    bool           cancelled;
    int            http_status;          /* HTTP status code (200, 401, 429, ...), 0 if network error */
    uint32_t       elapsed_ms;
    uint32_t       first_token_ms;       /* Time to first streaming token (0 if non-streaming) */
    int            prompt_tokens;
    int            completion_tokens;
    int            total_tokens;
    int            prompt_cache_hit_tokens;
    int            prompt_cache_miss_tokens;
    char           model_used[96];
    char           finish_reason[32];
    char          *content;              /* Heap-allocated full assistant reply (free via a7_ai_result_free) */
    char          *reasoning_content;    /* Heap-allocated reasoning trace if returned by model */
    char           error[256];
    char           title[128];
    size_t         source_count;
    a7_ai_source_t sources[A7_AI_MAX_SOURCES];
} a7_ai_result_t;

typedef struct {
    bool     ok;
    int      http_status;
    uint32_t elapsed_ms;
    size_t   count;
    char     ids[A7_AI_MAX_MODELS][96];
    char     error[256];
} a7_ai_model_list_t;

typedef struct {
    bool     ok;
    int      http_status;
    uint32_t elapsed_ms;
    int      page_count;
    int      total_tokens;
    char    *text;                 /* Heap-allocated pages[*].text (free via a7_ai_ocr_result_free) */
    char     error[256];
} a7_ai_ocr_result_t;

typedef struct {
    bool     ok;
    int      http_status;
    uint32_t elapsed_ms;
    int      duration_ms;
    char     text[2048];
    char     error[256];
} a7_ai_asr_result_t;

typedef struct {
    bool     ok;
    bool     is_available;
    int      http_status;
    uint32_t elapsed_ms;
    char     currency[16];          /* Preferred "CNY", fallback "USD" */
    char     total_balance[32];
    char     granted_balance[32];
    char     topped_up_balance[32];
    char     usd_total_balance[32]; /* Optional secondary USD total */
    char     error[256];
} a7_ai_balance_t;

typedef struct {
    bool     is_peak;
    bool     is_pro;
    int      beijing_wday;          /* 0=Sun .. 6=Sat */
    int      beijing_hour;          /* 0..23 */
    int      beijing_min;           /* 0..59 */
    double   cache_hit_price;       /* Active CNY / 1M tokens */
    double   cache_miss_price;      /* Active CNY / 1M tokens */
    double   output_price;          /* Active CNY / 1M tokens */
    double   offpeak_hit_price;     /* Off-peak CNY / 1M tokens */
    double   offpeak_miss_price;    /* Off-peak CNY / 1M tokens */
    double   offpeak_output_price;  /* Off-peak CNY / 1M tokens */
    double   peak_hit_price;        /* Peak CNY / 1M tokens */
    double   peak_miss_price;       /* Peak CNY / 1M tokens */
    double   peak_output_price;     /* Peak CNY / 1M tokens */
    char     model_tier[32];        /* "deepseek-flash" | "deepseek-v4-pro" */
    char     period_label[32];      /* "谷时 5折" | "高峰标准" */
    char     short_badge[24];       /* "谷时5折" | "高峰" */
    char     next_switch_hint[64];  /* e.g. "距高峰 14:00 剩 52分" */
    char     summary[192];          /* Complete pricing summary string */
} a7_ai_pricing_info_t;

/* ---------------- Config Lifecycle ---------------- */

void a7_ai_config_defaults(a7_ai_config_t *out);
bool a7_ai_config_parse(const char *text, a7_ai_config_t *out);
bool a7_ai_config_load(const char *path, a7_ai_config_t *out);
bool a7_ai_config_save(const char *path, const a7_ai_config_t *cfg);
bool a7_ai_config_ensure_template(const char *path);
bool a7_ai_config_is_ready(const a7_ai_config_t *cfg);
bool a7_ai_is_deepseek_url(const char *base_url);
void a7_ai_config_mask_key(const char *api_key, char *out, size_t out_sz);
bool a7_ai_build_endpoint_url(const char *base_url, const char *endpoint_path,
                              char *out_url, size_t out_sz);
bool a7_ai_build_origin_url(const char *base_url, const char *abs_path,
                            char *out_url, size_t out_sz);

const char *a7_ai_role_name(a7_ai_role_t role);
void        a7_ai_request_init(a7_ai_request_t *req);
void        a7_ai_result_free(a7_ai_result_t *res);
void        a7_ai_ocr_result_free(a7_ai_ocr_result_t *res);

/* ---------------- Core Standard OpenAI Endpoints ---------------- */

/* POST {base_url}/chat/completions (sync or SSE streaming) */
bool a7_ai_chat_complete(const a7_ai_config_t *cfg,
                         const a7_ai_request_t *req,
                         a7_ai_stream_cb stream_cb,
                         void *ud,
                         a7_ai_result_t *out);

/* Convenience one-shot helper (optional image_path for Vision) */
bool a7_ai_ask(const a7_ai_config_t *cfg,
               const char *system_prompt,
               const char *user_prompt,
               const char *image_path,
               a7_ai_stream_cb stream_cb,
               void *ud,
               a7_ai_result_t *out);

/* GET {base_url}/models — verifies connectivity, auth & lists available model IDs */
bool a7_ai_list_models(const a7_ai_config_t *cfg, a7_ai_model_list_t *out);

/* POST {base_url}/audio/speech — synthesizes speech to local file (format: "wav"|"mp3"|"pcm") */
bool a7_ai_tts_to_file(const a7_ai_config_t *cfg,
                       const char *text,
                       const char *voice_override,
                       const char *response_format,
                       const char *out_path,
                       char *out_err,
                       size_t err_sz);

/* ---------------- DeepSeek Official Standalone Tool APIs ---------------- */

/* POST {origin}/v1/tools/ocr — purpose: "text_recognition" (default) | "rich_layout_recognition" */
bool a7_ai_deepseek_ocr(const a7_ai_config_t *cfg,
                        const char *image_path,
                        const char *purpose,
                        a7_ai_ocr_result_t *out);

/* POST {origin}/v1/tools/asr — 16-bit PCM WAV / Ogg Opus (<= 8 MiB), auto-detects 21 languages */
bool a7_ai_deepseek_asr(const a7_ai_config_t *cfg,
                        const char *audio_path,
                        a7_ai_asr_result_t *out);

/* GET {origin}/user/balance — queries CNY/USD account balance */
bool a7_ai_deepseek_balance(const a7_ai_config_t *cfg, a7_ai_balance_t *out);

/* Pure-C real-time Beijing (UTC+8) peak/off-peak DeepSeek pricing calculator */
void a7_ai_deepseek_pricing_now(const char *model,
                                int64_t unix_sec_utc,
                                a7_ai_pricing_info_t *out);

/* Format DeepSeek latest_reminder metadata in Beijing time (UTC+8):
 * "YYYY-MM-DD,星期X,<location>,App,中文" */
void a7_ai_format_latest_reminder(int64_t unix_sec_utc,
                                  const char *location,
                                  char *out,
                                  size_t out_sz);

/* ---------------- Study Bundle (Scan -> AI Solver) Bridge ---------------- */

/* Reads a scan_xxx.json Study Bundle (+ stitched PNG when include_image is true)
 * and sends a structured multimodal/text prompt to the configured OpenAI endpoint. */
bool a7_ai_ask_study_bundle(const a7_ai_config_t *cfg,
                            const char *bundle_json_path,
                            const char *question_override,
                            bool include_image,
                            a7_ai_stream_cb stream_cb,
                            void *ud,
                            a7_ai_result_t *out);

/* ---------------- Stateful Multi-Turn Chat Session ---------------- */

typedef struct a7_ai_chat a7_ai_chat_t;

a7_ai_chat_t *a7_ai_chat_create(const a7_ai_config_t *cfg, const char *system_prompt);
void          a7_ai_chat_destroy(a7_ai_chat_t *chat);
void          a7_ai_chat_clear(a7_ai_chat_t *chat);
void          a7_ai_chat_set_system(a7_ai_chat_t *chat, const char *system_prompt);
void          a7_ai_chat_set_max_turns(a7_ai_chat_t *chat, size_t max_turns);
size_t        a7_ai_chat_turn_count(const a7_ai_chat_t *chat);
bool          a7_ai_chat_send(a7_ai_chat_t *chat,
                              const char *user_text,
                              const char *image_path,
                              a7_ai_stream_cb stream_cb,
                              void *ud,
                              a7_ai_result_t *out);

/* ---------------- Pure-Logic Protocol Helpers (Host Unit-Testable) ---------------- */

char *a7_ai_base64_encode(const uint8_t *data, size_t len, size_t *out_len);

/* Build standard OpenAI /v1/chat/completions JSON body (caller frees returned string).
 * Messages must already have image_url populated (or text-only) when calling directly. */
char *a7_ai_build_chat_json(const a7_ai_config_t *cfg, const a7_ai_request_t *req);

bool  a7_ai_parse_error_json(const char *json, char *out_err, size_t err_sz);
bool  a7_ai_parse_chat_json(const char *json, a7_ai_result_t *out);
bool  a7_ai_parse_models_json(const char *json, a7_ai_model_list_t *out);
bool  a7_ai_parse_deepseek_ocr_json(const char *json, a7_ai_ocr_result_t *out);
bool  a7_ai_parse_deepseek_asr_json(const char *json, a7_ai_asr_result_t *out);
bool  a7_ai_parse_deepseek_balance_json(const char *json, a7_ai_balance_t *out);

/* Incremental SSE ("data: {...}\n\n") parser for real-time streaming */
typedef struct a7_ai_sse a7_ai_sse_t;

a7_ai_sse_t *a7_ai_sse_create(a7_ai_stream_cb cb, void *ud);
/* Feed raw bytes from HTTP stream. Returns false if callback requested cancellation. */
bool         a7_ai_sse_feed(a7_ai_sse_t *sse, const char *chunk, size_t len);
/* Flush any trailing buffered line and populate aggregated a7_ai_result_t. */
bool         a7_ai_sse_finish(a7_ai_sse_t *sse, a7_ai_result_t *out);
void         a7_ai_sse_destroy(a7_ai_sse_t *sse);

#ifdef __cplusplus
}
#endif

#endif /* A7OS_AI_H */
