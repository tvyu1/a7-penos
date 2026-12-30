/*
 * A7-PenOS Standard OpenAI-Compatible AI Protocol Engine (Pure C11)
 *
 * Host unit-testable, zero external dependencies:
 *  - Configuration parser, key masking, endpoint URL normalization
 *  - RFC 4648 Base64 encoder
 *  - RFC 8259 JSON string escaping & full Unicode (\uXXXX + surrogate pair) unescaping
 *  - OpenAI /v1/chat/completions JSON request builder (multi-turn, Vision, JSON mode)
 *  - Non-streaming JSON response parser & /v1/models parser & error extractor
 *  - Incremental SSE (Server-Sent Events) chunked stream parser (content + reasoning_content + usage)
 */
#include "a7os/ai.h"

#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ---------------- Growable String Buffer ---------------- */

typedef struct {
    char  *data;
    size_t len;
    size_t cap;
    bool   oom;
} strbuf_t;

static void sb_init(strbuf_t *sb, size_t init_cap) {
    sb->len = 0;
    sb->cap = init_cap ? init_cap : 256u;
    sb->data = (char *)malloc(sb->cap);
    sb->oom = (sb->data == NULL);
    if (sb->data) sb->data[0] = '\0';
}

static bool sb_reserve(strbuf_t *sb, size_t extra) {
    if (sb->oom) return false;
    if (sb->len + extra + 1u <= sb->cap) return true;
    size_t ncap = sb->cap ? sb->cap : 256u;
    while (ncap < sb->len + extra + 1u) {
        if (ncap > (64u * 1024u * 1024u)) {
            sb->oom = true;
            return false;
        }
        ncap *= 2u;
    }
    char *nb = (char *)realloc(sb->data, ncap);
    if (!nb) {
        sb->oom = true;
        return false;
    }
    sb->data = nb;
    sb->cap = ncap;
    return true;
}

static void sb_append_mem(strbuf_t *sb, const char *s, size_t n) {
    if (!s || n == 0 || !sb_reserve(sb, n)) return;
    memcpy(sb->data + sb->len, s, n);
    sb->len += n;
    sb->data[sb->len] = '\0';
}

static void sb_append_str(strbuf_t *sb, const char *s) {
    if (!s) return;
    sb_append_mem(sb, s, strlen(s));
}

static void sb_append_char(strbuf_t *sb, char c) {
    if (!sb_reserve(sb, 1u)) return;
    sb->data[sb->len++] = c;
    sb->data[sb->len] = '\0';
}

static void sb_append_json_escaped(strbuf_t *sb, const char *s) {
    sb_append_char(sb, '"');
    if (s) {
        for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
            unsigned char c = *p;
            switch (c) {
            case '"':  sb_append_mem(sb, "\\\"", 2); break;
            case '\\': sb_append_mem(sb, "\\\\", 2); break;
            case '\b': sb_append_mem(sb, "\\b", 2);  break;
            case '\f': sb_append_mem(sb, "\\f", 2);  break;
            case '\n': sb_append_mem(sb, "\\n", 2);  break;
            case '\r': sb_append_mem(sb, "\\r", 2);  break;
            case '\t': sb_append_mem(sb, "\\t", 2);  break;
            default:
                if (c < 0x20u) {
                    char esc[8];
                    snprintf(esc, sizeof(esc), "\\u%04x", (unsigned)c);
                    sb_append_mem(sb, esc, 6);
                } else {
                    sb_append_char(sb, (char)c);
                }
                break;
            }
        }
    }
    sb_append_char(sb, '"');
}

static void sb_free(strbuf_t *sb) {
    free(sb->data);
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
}

/* ---------------- Config & URL Helpers ---------------- */

static char ascii_tolower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static bool ascii_contains_ci(const char *haystack, const char *needle) {
    if (!haystack || !needle || needle[0] == '\0') return false;
    size_t nlen = strlen(needle);
    for (const char *p = haystack; *p; p++) {
        size_t i = 0;
        while (i < nlen && p[i] && ascii_tolower(p[i]) == ascii_tolower(needle[i])) {
            i++;
        }
        if (i == nlen) return true;
    }
    return false;
}

bool a7_ai_is_deepseek_url(const char *base_url) {
    return ascii_contains_ci(base_url, "deepseek.com");
}

/* Normalize reasoning_effort aliases (case-insensitive) into "", "off", "low", "medium", "high", "max".
 * Returns canonical string pointer or NULL if unrecognized. */
static const char *normalize_reasoning_effort(const char *raw) {
    if (!raw) return "";
    char tmp[32];
    size_t n = 0;
    while (*raw == ' ' || *raw == '\t' || *raw == '\r' || *raw == '\n') raw++;
    while (*raw && n + 1u < sizeof(tmp)) {
        char c = *raw++;
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') break;
        tmp[n++] = ascii_tolower(c);
    }
    tmp[n] = '\0';
    if (n == 0) return "";
    if (strcmp(tmp, "off") == 0 || strcmp(tmp, "none") == 0 ||
        strcmp(tmp, "false") == 0 || strcmp(tmp, "0") == 0 ||
        strcmp(tmp, "disabled") == 0 || strcmp(tmp, "disable") == 0) {
        return "off";
    }
    if (strcmp(tmp, "low") == 0 || strcmp(tmp, "l") == 0 ||
        strcmp(tmp, "1") == 0 || strcmp(tmp, "minimal") == 0) {
        return "low";
    }
    if (strcmp(tmp, "medium") == 0 || strcmp(tmp, "med") == 0 ||
        strcmp(tmp, "mid") == 0 || strcmp(tmp, "m") == 0 ||
        strcmp(tmp, "2") == 0 || strcmp(tmp, "normal") == 0) {
        return "medium";
    }
    if (strcmp(tmp, "high") == 0 || strcmp(tmp, "hi") == 0 ||
        strcmp(tmp, "h") == 0 || strcmp(tmp, "3") == 0) {
        return "high";
    }
    if (strcmp(tmp, "max") == 0 || strcmp(tmp, "xhigh") == 0 ||
        strcmp(tmp, "4") == 0) {
        return "max";
    }
    return NULL;
}

static void trim_ws(char *s) {
    if (!s) return;
    char *p = s;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (p != s) memmove(s, p, strlen(p) + 1u);
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n')) {
        s[--n] = '\0';
    }
}

void a7_ai_config_defaults(a7_ai_config_t *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    snprintf(out->base_url, sizeof(out->base_url), "%s", "https://api.openai.com/v1");
    snprintf(out->model, sizeof(out->model), "%s", "gpt-4o-mini");
    snprintf(out->tts_model, sizeof(out->tts_model), "%s", "tts-1");
    snprintf(out->tts_voice, sizeof(out->tts_voice), "%s", "alloy");
    snprintf(out->system_prompt, sizeof(out->system_prompt), "%s",
             "你是运行在词典笔上的学习助手，请用简洁清晰的中文回答，数学公式使用标准 LaTeX。");
    out->temperature = 0.3f;
    out->max_tokens = 1024;
    out->timeout_sec = 45;
    out->connect_timeout_sec = 10;
    out->stream = true;
    out->insecure_tls = false;
    out->web_search = true;
    out->web_fetch = true;
    out->cloud_ocr = true;
    out->cloud_asr = true;
}

bool a7_ai_config_parse(const char *text, a7_ai_config_t *out) {
    if (!out) return false;
    a7_ai_config_defaults(out);
    if (!text || text[0] == '\0') return true;

    const char *p = text;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        char line[768];
        if (len >= sizeof(line)) len = sizeof(line) - 1u;
        memcpy(line, p, len);
        line[len] = '\0';
        trim_ws(line);

        if (line[0] != '\0' && line[0] != '#' && line[0] != ';') {
            char *eq = strchr(line, '=');
            if (eq) {
                *eq = '\0';
                char *k = line;
                char *v = eq + 1;
                trim_ws(k);
                trim_ws(v);

                if (strcmp(k, "base_url") == 0 || strcmp(k, "url") == 0) {
                    snprintf(out->base_url, sizeof(out->base_url), "%s", v);
                } else if (strcmp(k, "api_key") == 0) {
                    snprintf(out->api_key, sizeof(out->api_key), "%s", v);
                } else if (strcmp(k, "model") == 0) {
                    snprintf(out->model, sizeof(out->model), "%s", v);
                } else if (strcmp(k, "vision_model") == 0) {
                    snprintf(out->vision_model, sizeof(out->vision_model), "%s", v);
                } else if (strcmp(k, "tts_model") == 0) {
                    snprintf(out->tts_model, sizeof(out->tts_model), "%s", v);
                } else if (strcmp(k, "tts_voice") == 0) {
                    snprintf(out->tts_voice, sizeof(out->tts_voice), "%s", v);
                } else if (strcmp(k, "system_prompt") == 0) {
                    snprintf(out->system_prompt, sizeof(out->system_prompt), "%s", v);
                } else if (strcmp(k, "proxy") == 0) {
                    snprintf(out->proxy, sizeof(out->proxy), "%s", v);
                } else if (strcmp(k, "extra_header") == 0) {
                    snprintf(out->extra_header, sizeof(out->extra_header), "%s", v);
                } else if (strcmp(k, "temperature") == 0) {
                    char *endp = NULL;
                    float t = strtof(v, &endp);
                    if (endp && endp != v && isfinite(t) && t >= 0.0f && t <= 2.0f) {
                        out->temperature = t;
                    }
                } else if (strcmp(k, "max_tokens") == 0) {
                    char *endp = NULL;
                    long mt = strtol(v, &endp, 10);
                    if (endp && endp != v && mt >= 1L && mt <= 65536L) {
                        out->max_tokens = (int)mt;
                    }
                } else if (strcmp(k, "timeout_sec") == 0) {
                    int t = (int)strtol(v, NULL, 10);
                    if (t >= 5 && t <= 300) out->timeout_sec = t;
                } else if (strcmp(k, "connect_timeout_sec") == 0) {
                    int t = (int)strtol(v, NULL, 10);
                    if (t >= 2 && t <= 60) out->connect_timeout_sec = t;
                } else if (strcmp(k, "stream") == 0) {
                    out->stream = (strcmp(v, "1") == 0 || strcmp(v, "true") == 0 || strcmp(v, "yes") == 0);
                } else if (strcmp(k, "insecure_tls") == 0) {
                    out->insecure_tls = (strcmp(v, "1") == 0 || strcmp(v, "true") == 0);
                } else if (strcmp(k, "reasoning_effort") == 0 || strcmp(k, "reasoning") == 0) {
                    const char *norm = normalize_reasoning_effort(v);
                    if (norm) {
                        snprintf(out->reasoning_effort, sizeof(out->reasoning_effort), "%s", norm);
                    }
                } else if (strcmp(k, "web_search") == 0) {
                    out->web_search = (strcmp(v, "1") == 0 || strcmp(v, "true") == 0 || strcmp(v, "yes") == 0);
                } else if (strcmp(k, "web_fetch") == 0) {
                    out->web_fetch = (strcmp(v, "1") == 0 || strcmp(v, "true") == 0 || strcmp(v, "yes") == 0);
                } else if (strcmp(k, "cloud_ocr") == 0) {
                    out->cloud_ocr = (strcmp(v, "1") == 0 || strcmp(v, "true") == 0 || strcmp(v, "yes") == 0);
                } else if (strcmp(k, "cloud_asr") == 0) {
                    out->cloud_asr = (strcmp(v, "1") == 0 || strcmp(v, "true") == 0 || strcmp(v, "yes") == 0);
                }
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
    return true;
}

static bool is_local_url(const char *url) {
    if (!url) return false;
    if (strncmp(url, "http://127.", 11) == 0 ||
        strncmp(url, "http://localhost", 16) == 0 ||
        strncmp(url, "http://192.168.", 15) == 0 ||
        strncmp(url, "http://10.", 10) == 0) {
        return true;
    }
    if (strncmp(url, "http://172.", 11) == 0) {
        const char *q = url + 11;
        if (q[0] >= '1' && q[0] <= '3' && q[1] >= '0' && q[1] <= '9' && q[2] == '.') {
            int oct = (q[0] - '0') * 10 + (q[1] - '0');
            return oct >= 16 && oct <= 31;
        }
    }
    return false;
}

bool a7_ai_config_is_ready(const a7_ai_config_t *cfg) {
    if (!cfg || cfg->base_url[0] == '\0' || cfg->model[0] == '\0') return false;
    if (strncmp(cfg->base_url, "http://", 7) != 0 &&
        strncmp(cfg->base_url, "https://", 8) != 0) {
        return false;
    }
    /* Local LAN servers (Ollama / vLLM / LM Studio) do not require an API key */
    if (is_local_url(cfg->base_url)) return true;
    return cfg->api_key[0] != '\0';
}

void a7_ai_config_mask_key(const char *api_key, char *out, size_t out_sz) {
    if (!out || out_sz == 0) return;
    if (!api_key || api_key[0] == '\0') {
        snprintf(out, out_sz, "%s", "(未配置)");
        return;
    }
    size_t n = strlen(api_key);
    if (n <= 8u) {
        snprintf(out, out_sz, "****(%zu)", n);
        return;
    }
    snprintf(out, out_sz, "%.3s****%.4s", api_key, api_key + (n - 4u));
}

bool a7_ai_build_endpoint_url(const char *base_url, const char *endpoint_path,
                              char *out_url, size_t out_sz) {
    if (!base_url || base_url[0] == '\0' || !endpoint_path || !out_url || out_sz < 16u) {
        return false;
    }
    char base[256];
    snprintf(base, sizeof(base), "%s", base_url);
    size_t blen = strlen(base);
    while (blen > 0 && base[blen - 1] == '/') {
        base[--blen] = '\0';
    }
    if (blen == 0) return false;

    const char *ep = endpoint_path;
    while (*ep == '/') ep++;

    /* If user already pasted full endpoint URL (e.g. .../chat/completions), use directly */
    size_t eplen = strlen(ep);
    if (blen >= eplen && strcmp(base + (blen - eplen), ep) == 0) {
        snprintf(out_url, out_sz, "%s", base);
        return true;
    }

    snprintf(out_url, out_sz, "%s/%s", base, ep);
    return true;
}

bool a7_ai_build_origin_url(const char *base_url, const char *abs_path,
                            char *out_url, size_t out_sz) {
    if (!base_url || base_url[0] == '\0' || !abs_path || !out_url || out_sz < 16u) {
        return false;
    }
    char base[256];
    snprintf(base, sizeof(base), "%s", base_url);
    size_t blen = strlen(base);
    while (blen > 0 && base[blen - 1] == '/') {
        base[--blen] = '\0';
    }
    if (blen == 0) return false;

    /* Strip trailing /chat/completions and /v1 so /v1/tools/ocr and /user/balance never duplicate /v1 */
    static const char *k_ep = "/chat/completions";
    size_t ep_len = strlen(k_ep);
    if (blen > ep_len && strcmp(base + (blen - ep_len), k_ep) == 0) {
        blen -= ep_len;
        base[blen] = '\0';
    }
    while (blen > 0 && base[blen - 1] == '/') base[--blen] = '\0';

    if (blen > 3u && strcmp(base + (blen - 3u), "/v1") == 0) {
        blen -= 3u;
        base[blen] = '\0';
    }
    while (blen > 0 && base[blen - 1] == '/') base[--blen] = '\0';
    if (blen == 0) return false;

    const char *ap = abs_path;
    while (*ap == '/') ap++;
    snprintf(out_url, out_sz, "%s/%s", base, ap);
    return true;
}

const char *a7_ai_role_name(a7_ai_role_t role) {
    switch (role) {
    case A7_AI_ROLE_SYSTEM:          return "system";
    case A7_AI_ROLE_USER:            return "user";
    case A7_AI_ROLE_ASSISTANT:       return "assistant";
    case A7_AI_ROLE_TOOL:            return "tool";
    case A7_AI_ROLE_LATEST_REMINDER: return "latest_reminder";
    default:                         return "user";
    }
}

void a7_ai_format_latest_reminder(int64_t unix_sec_utc,
                                  const char *location,
                                  char *out,
                                  size_t out_sz) {
    if (!out || out_sz == 0) return;
    if (unix_sec_utc <= 0) {
        unix_sec_utc = (int64_t)time(NULL);
    }
    time_t bj_sec = (time_t)(unix_sec_utc + 8LL * 3600LL);
    struct tm tm_bj;
    memset(&tm_bj, 0, sizeof(tm_bj));
    (void)gmtime_r(&bj_sec, &tm_bj);

    static const char *const k_weekdays[7] = {
        "星期日", "星期一", "星期二", "星期三", "星期四", "星期五", "星期六"
    };
    int wd = (tm_bj.tm_wday >= 0 && tm_bj.tm_wday <= 6) ? tm_bj.tm_wday : 0;
    snprintf(out, out_sz, "%04d-%02d-%02d,%s,%s,App,中文",
             tm_bj.tm_year + 1900,
             tm_bj.tm_mon + 1,
             tm_bj.tm_mday,
             k_weekdays[wd],
             location ? location : "");
}

void a7_ai_request_init(a7_ai_request_t *req) {
    if (!req) return;
    memset(req, 0, sizeof(*req));
    req->temperature = -1.0f; /* Inherit cfg.temperature */
    req->max_tokens = -1;     /* Inherit cfg.max_tokens */
    req->stream = -1;         /* Inherit cfg.stream */
    req->response_format = A7_AI_RESP_TEXT;
    req->max_image_dim = A7_AI_DEFAULT_MAX_IMG;
    req->enable_web_search = -1;
    req->enable_web_fetch = -1;
}

void a7_ai_result_free(a7_ai_result_t *res) {
    if (!res) return;
    free(res->content);
    free(res->reasoning_content);
    res->content = NULL;
    res->reasoning_content = NULL;
}

void a7_ai_ocr_result_free(a7_ai_ocr_result_t *res) {
    if (!res) return;
    free(res->text);
    res->text = NULL;
}

/* ---------------- RFC 4648 Base64 Encoder ---------------- */

char *a7_ai_base64_encode(const uint8_t *data, size_t len, size_t *out_len) {
    static const char tbl[64] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    if (!data && len > 0) return NULL;

    size_t olen = ((len + 2u) / 3u) * 4u;
    char *out = (char *)malloc(olen + 1u);
    if (!out) return NULL;

    size_t j = 0;
    for (size_t i = 0; i < len; i += 3u) {
        uint32_t a = data[i];
        uint32_t b = (i + 1u < len) ? data[i + 1u] : 0u;
        uint32_t c = (i + 2u < len) ? data[i + 2u] : 0u;
        uint32_t triple = (a << 16) | (b << 8) | c;
        out[j++] = tbl[(triple >> 18) & 0x3Fu];
        out[j++] = tbl[(triple >> 12) & 0x3Fu];
        out[j++] = (i + 1u < len) ? tbl[(triple >> 6) & 0x3Fu] : '=';
        out[j++] = (i + 2u < len) ? tbl[triple & 0x3Fu] : '=';
    }
    out[j] = '\0';
    if (out_len) *out_len = j;
    return out;
}

/* ---------------- OpenAI Chat Completions JSON Request Builder ---------------- */

char *a7_ai_build_chat_json(const a7_ai_config_t *cfg, const a7_ai_request_t *req) {
    if (!cfg || !req || !req->messages || req->message_count == 0) return NULL;

    bool has_any_image = false;
    for (size_t i = 0; i < req->message_count; i++) {
        if ((req->messages[i].image_url && req->messages[i].image_url[0]) ||
            (req->messages[i].image_path && req->messages[i].image_path[0])) {
            has_any_image = true;
            break;
        }
    }

    const char *model = (req->model_override && req->model_override[0])
                            ? req->model_override
                            : ((has_any_image && cfg->vision_model[0]) ? cfg->vision_model : cfg->model);
    if (!model || model[0] == '\0') return NULL;

    bool use_stream = (req->stream < 0) ? cfg->stream : (req->stream != 0);
    float temp = (req->temperature < -1.5f) ? -1.0f
                 : ((req->temperature < 0.0f) ? cfg->temperature : req->temperature);
    int max_tok = (req->max_tokens < 0) ? cfg->max_tokens : req->max_tokens;

    strbuf_t sb;
    sb_init(&sb, 1024u);
    sb_append_str(&sb, "{\"model\":");
    sb_append_json_escaped(&sb, model);

    sb_append_str(&sb, ",\"messages\":[");
    for (size_t i = 0; i < req->message_count; i++) {
        const a7_ai_message_t *m = &req->messages[i];
        if (i > 0) sb_append_char(&sb, ',');
        sb_append_str(&sb, "{\"role\":");
        sb_append_json_escaped(&sb, a7_ai_role_name(m->role));
        sb_append_str(&sb, ",\"content\":");

        if (m->image_url && m->image_url[0] != '\0') {
            sb_append_char(&sb, '[');
            bool need_comma = false;
            if (m->content && m->content[0] != '\0') {
                sb_append_str(&sb, "{\"type\":\"text\",\"text\":");
                sb_append_json_escaped(&sb, m->content);
                sb_append_char(&sb, '}');
                need_comma = true;
            }
            if (need_comma) sb_append_char(&sb, ',');
            sb_append_str(&sb, "{\"type\":\"image_url\",\"image_url\":{\"url\":");
            sb_append_json_escaped(&sb, m->image_url);
            if (m->image_detail && m->image_detail[0] != '\0') {
                sb_append_str(&sb, ",\"detail\":");
                sb_append_json_escaped(&sb, m->image_detail);
            }
            sb_append_str(&sb, "}}]");
        } else {
            sb_append_json_escaped(&sb, m->content ? m->content : "");
        }
        sb_append_char(&sb, '}');
    }
    sb_append_char(&sb, ']');

    if (temp >= 0.0f) {
        char tbuf[32];
        snprintf(tbuf, sizeof(tbuf), ",\"temperature\":%.3g", (double)temp);
        sb_append_str(&sb, tbuf);
    }
    if (max_tok > 0) {
        char mbuf[32];
        snprintf(mbuf, sizeof(mbuf), ",\"max_tokens\":%d", max_tok);
        sb_append_str(&sb, mbuf);
    }

    sb_append_str(&sb, use_stream ? ",\"stream\":true" : ",\"stream\":false");
    if (use_stream) {
        sb_append_str(&sb, ",\"stream_options\":{\"include_usage\":true}");
    }

    bool is_deepseek = a7_ai_is_deepseek_url(cfg->base_url);
    const char *eff_effort = (req->reasoning_effort != NULL)
                                 ? req->reasoning_effort
                                 : cfg->reasoning_effort;
    const char *norm_effort = normalize_reasoning_effort(eff_effort);

    if (is_deepseek) {
        if (norm_effort && strcmp(norm_effort, "off") == 0) {
            sb_append_str(&sb, ",\"thinking\":{\"type\":\"disabled\"}");
        } else if (norm_effort &&
                   (strcmp(norm_effort, "low") == 0 ||
                    strcmp(norm_effort, "medium") == 0 ||
                    strcmp(norm_effort, "high") == 0 ||
                    strcmp(norm_effort, "max") == 0)) {
            const char *ds_lvl = (strcmp(norm_effort, "medium") == 0) ? "high" : norm_effort;
            sb_append_str(&sb, ",\"thinking\":{\"type\":\"enabled\"},\"reasoning_effort\":");
            sb_append_json_escaped(&sb, ds_lvl);
        }

        bool do_search = (req->enable_web_search < 0) ? cfg->web_search : (req->enable_web_search != 0);
        bool do_fetch  = (req->enable_web_fetch < 0)  ? cfg->web_fetch  : (req->enable_web_fetch != 0);
        if (do_search || do_fetch) {
            sb_append_str(&sb, ",\"tools\":[");
            if (do_search) sb_append_str(&sb, "{\"type\":\"deepseek_web_search\"}");
            if (do_search && do_fetch) sb_append_char(&sb, ',');
            if (do_fetch) sb_append_str(&sb, "{\"type\":\"deepseek_read_url\"}");
            sb_append_char(&sb, ']');
        }
        if (req->enable_title) {
            sb_append_str(&sb, ",\"title\":{\"enabled\":true}");
        }
    } else {
        if (norm_effort &&
            (strcmp(norm_effort, "low") == 0 ||
             strcmp(norm_effort, "medium") == 0 ||
             strcmp(norm_effort, "high") == 0 ||
             strcmp(norm_effort, "max") == 0)) {
            sb_append_str(&sb, ",\"reasoning_effort\":");
            sb_append_json_escaped(&sb, norm_effort);
        }
    }

    if (req->response_format == A7_AI_RESP_JSON_OBJECT) {
        sb_append_str(&sb, ",\"response_format\":{\"type\":\"json_object\"}");
    } else if (req->response_format == A7_AI_RESP_JSON_SCHEMA &&
               req->json_schema_body && req->json_schema_body[0] != '\0') {
        sb_append_str(&sb, ",\"response_format\":{\"type\":\"json_schema\",\"json_schema\":{\"name\":");
        sb_append_json_escaped(&sb, (req->json_schema_name && req->json_schema_name[0])
                                        ? req->json_schema_name
                                        : "response");
        sb_append_str(&sb, ",\"strict\":true,\"schema\":");
        sb_append_str(&sb, req->json_schema_body);
        sb_append_str(&sb, "}}");
    }

    sb_append_char(&sb, '}');
    if (sb.oom) {
        sb_free(&sb);
        return NULL;
    }
    return sb.data;
}

/* ---------------- Lightweight RFC 8259 JSON Scanner & Unescaper ---------------- */

static const char *skip_ws(const char *p) {
    while (p && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
    return p;
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

static bool parse_hex4(const char *p, uint32_t *out) {
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        int h = hex_val(p[i]);
        if (h < 0) return false;
        v = (v << 4) | (uint32_t)h;
    }
    *out = v;
    return true;
}

static void sb_append_utf8(strbuf_t *sb, uint32_t cp) {
    char u[4];
    if (cp < 0x80u) {
        u[0] = (char)cp;
        sb_append_mem(sb, u, 1);
    } else if (cp < 0x800u) {
        u[0] = (char)(0xC0u | (cp >> 6));
        u[1] = (char)(0x80u | (cp & 0x3Fu));
        sb_append_mem(sb, u, 2);
    } else if (cp < 0x10000u) {
        u[0] = (char)(0xE0u | (cp >> 12));
        u[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        u[2] = (char)(0x80u | (cp & 0x3Fu));
        sb_append_mem(sb, u, 3);
    } else if (cp <= 0x10FFFFu) {
        u[0] = (char)(0xF0u | (cp >> 18));
        u[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
        u[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        u[3] = (char)(0x80u | (cp & 0x3Fu));
        sb_append_mem(sb, u, 4);
    }
}

/* Parse JSON string starting at opening '"'; returns pointer after closing '"' or NULL. */
static const char *parse_json_string(const char *p, strbuf_t *out) {
    if (!p || *p != '"') return NULL;
    p++;
    while (*p && *p != '"') {
        if (*p == '\\') {
            p++;
            if (!*p) return NULL;
            switch (*p) {
            case '"':  if (out) sb_append_char(out, '"');  p++; break;
            case '\\': if (out) sb_append_char(out, '\\'); p++; break;
            case '/':  if (out) sb_append_char(out, '/');  p++; break;
            case 'b':  if (out) sb_append_char(out, '\b'); p++; break;
            case 'f':  if (out) sb_append_char(out, '\f'); p++; break;
            case 'n':  if (out) sb_append_char(out, '\n'); p++; break;
            case 'r':  if (out) sb_append_char(out, '\r'); p++; break;
            case 't':  if (out) sb_append_char(out, '\t'); p++; break;
            case 'u': {
                p++;
                uint32_t hi = 0;
                if (!parse_hex4(p, &hi)) return NULL;
                p += 4;
                uint32_t cp = hi;
                if (hi >= 0xD800u && hi <= 0xDBFFu) {
                    if (p[0] == '\\' && p[1] == 'u') {
                        uint32_t lo = 0;
                        if (parse_hex4(p + 2, &lo) && lo >= 0xDC00u && lo <= 0xDFFFu) {
                            cp = 0x10000u + (((hi - 0xD800u) << 10) | (lo - 0xDC00u));
                            p += 6;
                            if (out) sb_append_utf8(out, cp);
                        }
                    }
                    /* Lone high surrogate ignored */
                } else if (hi >= 0xDC00u && hi <= 0xDFFFu) {
                    /* Lone low surrogate ignored */
                } else {
                    if (out) sb_append_utf8(out, cp);
                }
                break;
            }
            default:
                if (out) sb_append_char(out, *p);
                p++;
                break;
            }
        } else {
            if (out) sb_append_char(out, *p);
            p++;
        }
    }
    if (*p != '"') return NULL;
    return p + 1;
}

/* Skip any JSON value cleanly (string, object, array, number, bool, null) */
static const char *skip_json_value(const char *p) {
    p = skip_ws(p);
    if (!p || !*p) return NULL;
    if (*p == '"') return parse_json_string(p, NULL);
    if (*p == '{' || *p == '[') {
        char open_c = *p;
        char close_c = (open_c == '{') ? '}' : ']';
        int depth = 1;
        p++;
        while (*p && depth > 0) {
            if (*p == '"') {
                p = parse_json_string(p, NULL);
                if (!p) return NULL;
                continue;
            }
            if (*p == open_c) depth++;
            else if (*p == close_c) depth--;
            p++;
        }
        return (depth == 0) ? p : NULL;
    }
    while (*p && *p != ',' && *p != '}' && *p != ']' &&
           *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') {
        p++;
    }
    return p;
}

/* Find direct member `key` inside JSON object starting at '{'. Returns pointer to value. */
static const char *json_obj_get(const char *obj, const char *key) {
    const char *p = skip_ws(obj);
    if (!p || *p != '{') return NULL;
    p = skip_ws(p + 1);
    while (*p && *p != '}') {
        if (*p != '"') return NULL;
        strbuf_t ksb;
        sb_init(&ksb, 32u);
        p = parse_json_string(p, &ksb);
        if (!p) { sb_free(&ksb); return NULL; }
        p = skip_ws(p);
        if (*p != ':') { sb_free(&ksb); return NULL; }
        p = skip_ws(p + 1);
        bool match = (!ksb.oom && ksb.data && strcmp(ksb.data, key) == 0);
        sb_free(&ksb);
        if (match) return p;
        p = skip_json_value(p);
        if (!p) return NULL;
        p = skip_ws(p);
        if (*p == ',') p = skip_ws(p + 1);
    }
    return NULL;
}

/* Get element `idx` inside JSON array starting at '['. */
static const char *json_arr_get(const char *arr, size_t idx) {
    const char *p = skip_ws(arr);
    if (!p || *p != '[') return NULL;
    p = skip_ws(p + 1);
    size_t cur = 0;
    while (*p && *p != ']') {
        if (cur == idx) return p;
        p = skip_json_value(p);
        if (!p) return NULL;
        p = skip_ws(p);
        if (*p == ',') p = skip_ws(p + 1);
        cur++;
    }
    return NULL;
}

static bool json_val_to_strbuf(const char *val, strbuf_t *out) {
    const char *p = skip_ws(val);
    if (!p || *p != '"') return false;
    return parse_json_string(p, out) != NULL;
}

static bool json_val_to_cstr(const char *val, char *dst, size_t dst_sz) {
    if (!dst || dst_sz == 0) return false;
    dst[0] = '\0';
    strbuf_t sb;
    sb_init(&sb, 64u);
    bool ok = json_val_to_strbuf(val, &sb) && !sb.oom;
    if (ok && sb.data) {
        snprintf(dst, dst_sz, "%s", sb.data);
    }
    sb_free(&sb);
    return ok;
}

static bool json_val_to_int(const char *val, int *out) {
    const char *p = skip_ws(val);
    if (!p || ((*p < '0' || *p > '9') && *p != '-')) return false;
    errno = 0;
    char *endp = NULL;
    long v = strtol(p, &endp, 10);
    if (!endp || endp == p || errno == ERANGE || v < INT_MIN || v > INT_MAX) return false;
    if (out) *out = (int)v;
    return true;
}

/* ---------------- OpenAI JSON Response Parsers ---------------- */

bool a7_ai_parse_error_json(const char *json, char *out_err, size_t err_sz) {
    if (!json || !out_err || err_sz == 0) return false;
    out_err[0] = '\0';
    const char *err_v = json_obj_get(json, "error");
    if (!err_v) return false;

    err_v = skip_ws(err_v);
    if (*err_v == '"') {
        return json_val_to_cstr(err_v, out_err, err_sz);
    }
    if (*err_v == '{') {
        char msg[200] = {0}, code[48] = {0};
        const char *mv = json_obj_get(err_v, "message");
        if (mv) (void)json_val_to_cstr(mv, msg, sizeof(msg));
        const char *cv = json_obj_get(err_v, "code");
        if (cv) (void)json_val_to_cstr(cv, code, sizeof(code));
        if (msg[0] && code[0]) {
            snprintf(out_err, err_sz, "[%s] %s", code, msg);
            return true;
        }
        if (msg[0]) {
            snprintf(out_err, err_sz, "%s", msg);
            return true;
        }
    }
    return false;
}

static void parse_usage_obj(const char *root, int *pt, int *ct, int *tt,
                            int *cache_hit, int *cache_miss) {
    const char *uv = json_obj_get(root, "usage");
    if (!uv) return;
    uv = skip_ws(uv);
    if (*uv != '{') return;
    const char *v;
    if ((v = json_obj_get(uv, "prompt_tokens")) != NULL) (void)json_val_to_int(v, pt);
    if ((v = json_obj_get(uv, "completion_tokens")) != NULL) (void)json_val_to_int(v, ct);
    if ((v = json_obj_get(uv, "total_tokens")) != NULL) (void)json_val_to_int(v, tt);
    if (cache_hit) {
        if ((v = json_obj_get(uv, "prompt_cache_hit_tokens")) != NULL) {
            (void)json_val_to_int(v, cache_hit);
        } else {
            const char *det = json_obj_get(uv, "prompt_tokens_details");
            if (det && *skip_ws(det) == '{') {
                const char *cv = json_obj_get(skip_ws(det), "cached_tokens");
                if (cv) (void)json_val_to_int(cv, cache_hit);
            }
        }
    }
    if (cache_miss) {
        if ((v = json_obj_get(uv, "prompt_cache_miss_tokens")) != NULL) {
            (void)json_val_to_int(v, cache_miss);
        } else if (cache_hit && *pt > 0 && *cache_hit >= 0 && *pt >= *cache_hit) {
            *cache_miss = *pt - *cache_hit;
        }
    }
}

bool a7_ai_parse_chat_json(const char *json, a7_ai_result_t *out) {
    if (!json || !out) return false;

    if (a7_ai_parse_error_json(json, out->error, sizeof(out->error))) {
        out->ok = false;
        return false;
    }

    const char *mv = json_obj_get(json, "model");
    if (mv) (void)json_val_to_cstr(mv, out->model_used, sizeof(out->model_used));
    parse_usage_obj(json, &out->prompt_tokens, &out->completion_tokens, &out->total_tokens,
                    &out->prompt_cache_hit_tokens, &out->prompt_cache_miss_tokens);

    const char *choices = json_obj_get(json, "choices");
    const char *c0 = choices ? json_arr_get(choices, 0) : NULL;
    if (!c0) {
        snprintf(out->error, sizeof(out->error), "响应缺少 choices[0]");
        return false;
    }

    const char *fr = json_obj_get(c0, "finish_reason");
    if (fr) (void)json_val_to_cstr(fr, out->finish_reason, sizeof(out->finish_reason));

    const char *msg = json_obj_get(c0, "message");
    if (!msg) msg = json_obj_get(c0, "delta");
    if (!msg) {
        snprintf(out->error, sizeof(out->error), "响应缺少 message 字段");
        return false;
    }

    const char *cv = json_obj_get(msg, "content");
    if (cv) {
        strbuf_t sb;
        sb_init(&sb, 256u);
        if (json_val_to_strbuf(cv, &sb) && !sb.oom) {
            free(out->content);
            out->content = sb.data;
        } else {
            sb_free(&sb);
        }
    }

    const char *rv = json_obj_get(msg, "reasoning_content");
    if (!rv) rv = json_obj_get(msg, "reasoning");
    if (rv) {
        strbuf_t sb;
        sb_init(&sb, 256u);
        if (json_val_to_strbuf(rv, &sb) && !sb.oom) {
            free(out->reasoning_content);
            out->reasoning_content = sb.data;
        } else {
            sb_free(&sb);
        }
    }

    const char *tv = json_obj_get(msg, "title");
    if (!tv) tv = json_obj_get(c0, "title");
    if (!tv) tv = json_obj_get(json, "title");
    if (tv) (void)json_val_to_cstr(tv, out->title, sizeof(out->title));

    out->ok = (out->content != NULL && out->content[0] != '\0') ||
              (out->reasoning_content != NULL && out->reasoning_content[0] != '\0');
    if (!out->ok && out->error[0] == '\0') {
        snprintf(out->error, sizeof(out->error), "模型返回空内容");
    }
    return out->ok;
}

bool a7_ai_parse_models_json(const char *json, a7_ai_model_list_t *out) {
    if (!json || !out) return false;
    out->count = 0;

    if (a7_ai_parse_error_json(json, out->error, sizeof(out->error))) {
        out->ok = false;
        return false;
    }

    const char *data = json_obj_get(json, "data");
    if (!data) {
        snprintf(out->error, sizeof(out->error), "模型列表响应缺少 data 字段");
        return false;
    }
    const char *p = skip_ws(data);
    if (*p != '[') {
        snprintf(out->error, sizeof(out->error), "模型列表 data 字段格式无效");
        return false;
    }
    p = skip_ws(p + 1);
    while (*p && *p != ']' && out->count < A7_AI_MAX_MODELS) {
        if (*p == '{') {
            const char *idv = json_obj_get(p, "id");
            if (idv && json_val_to_cstr(idv, out->ids[out->count], sizeof(out->ids[0])) &&
                out->ids[out->count][0] != '\0') {
                out->count++;
            }
        }
        p = skip_json_value(p);
        if (!p) break;
        p = skip_ws(p);
        if (*p == ',') p = skip_ws(p + 1);
    }
    out->ok = true;
    return true;
}

static bool json_val_to_bool(const char *val, bool *out) {
    const char *p = skip_ws(val);
    if (!p) return false;
    if (strncmp(p, "true", 4) == 0 &&
        (p[4] == '\0' || p[4] == ',' || p[4] == '}' || p[4] == ']' ||
         p[4] == ' ' || p[4] == '\t' || p[4] == '\r' || p[4] == '\n')) {
        if (out) *out = true;
        return true;
    }
    if (strncmp(p, "false", 5) == 0 &&
        (p[5] == '\0' || p[5] == ',' || p[5] == '}' || p[5] == ']' ||
         p[5] == ' ' || p[5] == '\t' || p[5] == '\r' || p[5] == '\n')) {
        if (out) *out = false;
        return true;
    }
    return false;
}

static bool json_val_to_scalar_str(const char *val, char *dst, size_t dst_sz) {
    const char *p = skip_ws(val);
    if (!p || !dst || dst_sz < 2u) return false;
    if (*p == '"') {
        return json_val_to_cstr(p, dst, dst_sz);
    }
    size_t w = 0;
    while (*p && *p != ',' && *p != '}' && *p != ']' &&
           *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n' &&
           w + 1u < dst_sz) {
        dst[w++] = *p++;
    }
    dst[w] = '\0';
    return w > 0;
}

bool a7_ai_parse_deepseek_ocr_json(const char *json, a7_ai_ocr_result_t *out) {
    if (!json || !out) return false;
    free(out->text);
    out->text = NULL;
    out->page_count = 0;
    out->total_tokens = 0;

    if (a7_ai_parse_error_json(json, out->error, sizeof(out->error))) {
        out->ok = false;
        return false;
    }

    int pt = 0, ct = 0, tt = 0;
    parse_usage_obj(json, &pt, &ct, &tt, NULL, NULL);
    if (tt == 0) {
        const char *tv = json_obj_get(json, "total_tokens");
        if (tv) (void)json_val_to_int(tv, &tt);
    }
    if (tt == 0 && (pt > 0 || ct > 0)) tt = pt + ct;
    out->total_tokens = tt;

    strbuf_t acc;
    sb_init(&acc, 256u);

    const char *pages = json_obj_get(json, "pages");
    if (pages) {
        const char *p = skip_ws(pages);
        if (*p == '[') {
            p = skip_ws(p + 1);
            while (*p && *p != ']') {
                if (*p == '{') {
                    out->page_count++;
                    const char *tv = json_obj_get(p, "text");
                    if (!tv) tv = json_obj_get(p, "markdown");
                    if (!tv) tv = json_obj_get(p, "content");
                    if (tv) {
                        strbuf_t pg;
                        sb_init(&pg, 128u);
                        if (json_val_to_strbuf(tv, &pg) && !pg.oom && pg.len > 0) {
                            if (acc.len > 0) sb_append_mem(&acc, "\n\n", 2);
                            sb_append_mem(&acc, pg.data, pg.len);
                        }
                        sb_free(&pg);
                    }
                }
                p = skip_json_value(p);
                if (!p) break;
                p = skip_ws(p);
                if (*p == ',') p = skip_ws(p + 1);
            }
        }
    } else {
        const char *tv = json_obj_get(json, "text");
        if (tv && json_val_to_strbuf(tv, &acc) && !acc.oom) {
            out->page_count = 1;
        }
    }

    if (acc.oom) {
        sb_free(&acc);
        snprintf(out->error, sizeof(out->error), "OCR 文本解析内存不足");
        out->ok = false;
        return false;
    }

    if (acc.len > 0) {
        out->text = acc.data;
        out->ok = true;
        return true;
    }
    sb_free(&acc);
    out->ok = false;
    if (out->error[0] == '\0') {
        snprintf(out->error, sizeof(out->error), "云端 OCR 未识别出文字");
    }
    return false;
}

bool a7_ai_parse_deepseek_asr_json(const char *json, a7_ai_asr_result_t *out) {
    if (!json || !out) return false;
    out->text[0] = '\0';
    out->duration_ms = 0;

    if (a7_ai_parse_error_json(json, out->error, sizeof(out->error))) {
        out->ok = false;
        return false;
    }

    const char *tv = json_obj_get(json, "text");
    if (!tv || !json_val_to_cstr(tv, out->text, sizeof(out->text))) {
        snprintf(out->error, sizeof(out->error), "ASR 响应缺少 text 字段");
        out->ok = false;
        return false;
    }
    const char *dv = json_obj_get(json, "duration_ms");
    if (dv) (void)json_val_to_int(dv, &out->duration_ms);

    trim_ws(out->text);
    out->ok = (out->text[0] != '\0');
    if (!out->ok && out->error[0] == '\0') {
        snprintf(out->error, sizeof(out->error), "未识别到有效语音内容");
    }
    return out->ok;
}

bool a7_ai_parse_deepseek_balance_json(const char *json, a7_ai_balance_t *out) {
    if (!json || !out) return false;
    out->is_available = false;
    out->currency[0] = '\0';
    out->total_balance[0] = '\0';
    out->granted_balance[0] = '\0';
    out->topped_up_balance[0] = '\0';
    out->usd_total_balance[0] = '\0';

    if (a7_ai_parse_error_json(json, out->error, sizeof(out->error))) {
        out->ok = false;
        return false;
    }

    const char *av = json_obj_get(json, "is_available");
    bool has_avail = (av != NULL) && json_val_to_bool(av, &out->is_available);

    const char *infos = json_obj_get(json, "balance_infos");
    if (!infos) {
        if (!has_avail) {
            snprintf(out->error, sizeof(out->error), "余额响应缺少 balance_infos 字段");
            out->ok = false;
            return false;
        }
        snprintf(out->currency, sizeof(out->currency), "CNY");
        snprintf(out->total_balance, sizeof(out->total_balance), "0.00");
        snprintf(out->granted_balance, sizeof(out->granted_balance), "0.00");
        snprintf(out->topped_up_balance, sizeof(out->topped_up_balance), "0.00");
        out->ok = true;
        return true;
    }

    const char *p = skip_ws(infos);
    if (*p != '[') {
        snprintf(out->error, sizeof(out->error), "余额 balance_infos 格式无效");
        out->ok = false;
        return false;
    }

    bool have_cny = false;
    bool have_any = false;
    p = skip_ws(p + 1);
    while (*p && *p != ']') {
        if (*p == '{') {
            char cur[16] = {0}, tot[32] = {0}, gr[32] = {0}, top[32] = {0};
            const char *v;
            if ((v = json_obj_get(p, "currency")) != NULL) (void)json_val_to_cstr(v, cur, sizeof(cur));
            if ((v = json_obj_get(p, "total_balance")) != NULL) (void)json_val_to_scalar_str(v, tot, sizeof(tot));
            if ((v = json_obj_get(p, "granted_balance")) != NULL) (void)json_val_to_scalar_str(v, gr, sizeof(gr));
            if ((v = json_obj_get(p, "topped_up_balance")) != NULL) (void)json_val_to_scalar_str(v, top, sizeof(top));

            if (strcmp(cur, "USD") == 0 && tot[0] != '\0') {
                snprintf(out->usd_total_balance, sizeof(out->usd_total_balance), "%s", tot);
            }
            if (cur[0] != '\0' && tot[0] != '\0') {
                if (strcmp(cur, "CNY") == 0 || (!have_cny && !have_any)) {
                    snprintf(out->currency, sizeof(out->currency), "%s", cur);
                    snprintf(out->total_balance, sizeof(out->total_balance), "%s", tot);
                    snprintf(out->granted_balance, sizeof(out->granted_balance), "%s", gr[0] ? gr : "0.00");
                    snprintf(out->topped_up_balance, sizeof(out->topped_up_balance), "%s", top[0] ? top : "0.00");
                    have_any = true;
                    if (strcmp(cur, "CNY") == 0) have_cny = true;
                }
            }
        }
        p = skip_json_value(p);
        if (!p) break;
        p = skip_ws(p);
        if (*p == ',') p = skip_ws(p + 1);
    }

    if (!have_any && has_avail) {
        snprintf(out->currency, sizeof(out->currency), "CNY");
        snprintf(out->total_balance, sizeof(out->total_balance), "0.00");
        snprintf(out->granted_balance, sizeof(out->granted_balance), "0.00");
        snprintf(out->topped_up_balance, sizeof(out->topped_up_balance), "0.00");
        have_any = true;
    }

    out->ok = have_any;
    if (!out->ok && out->error[0] == '\0') {
        snprintf(out->error, sizeof(out->error), "未能解析账户余额");
    }
    return out->ok;
}

/* ---------------- DeepSeek Official Beijing (UTC+8) Peak/Off-Peak Pricing ---------------- */

static void format_rem_duration(int rem_min, char *out, size_t out_sz) {
    if (rem_min < 1) rem_min = 1;
    if (rem_min < 60) {
        snprintf(out, out_sz, "%d分", rem_min);
    } else if (rem_min < 1440) {
        int h = rem_min / 60;
        int m = rem_min % 60;
        if (m == 0) snprintf(out, out_sz, "%dh", h);
        else snprintf(out, out_sz, "%dh%dm", h, m);
    } else {
        int d = rem_min / 1440;
        int h = (rem_min % 1440) / 60;
        snprintf(out, out_sz, "%d天%dh", d, h);
    }
}

void a7_ai_deepseek_pricing_now(const char *model,
                                int64_t unix_sec_utc,
                                a7_ai_pricing_info_t *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));

    if (unix_sec_utc <= 0) {
        unix_sec_utc = (int64_t)time(NULL);
    }

    time_t bj_sec = (time_t)(unix_sec_utc + 8LL * 3600LL);
    struct tm tm_bj;
    memset(&tm_bj, 0, sizeof(tm_bj));
    (void)gmtime_r(&bj_sec, &tm_bj);

    int wday = tm_bj.tm_wday; /* 0=Sun, 1=Mon..5=Fri, 6=Sat */
    int mins = tm_bj.tm_hour * 60 + tm_bj.tm_min;
    bool is_weekday = (wday >= 1 && wday <= 5);
    bool is_peak = is_weekday && ((mins >= 540 && mins < 720) || (mins >= 840 && mins < 1080));

    bool is_pro = ascii_contains_ci(model, "pro");

    out->is_peak = is_peak;
    out->is_pro = is_pro;
    out->beijing_wday = wday;
    out->beijing_hour = tm_bj.tm_hour;
    out->beijing_min = tm_bj.tm_min;

    if (is_pro) {
        snprintf(out->model_tier, sizeof(out->model_tier), "deepseek-v4-pro");
        out->offpeak_hit_price    = 0.15;
        out->offpeak_miss_price   = 4.50;
        out->offpeak_output_price = 13.50;
        out->peak_hit_price       = 0.30;
        out->peak_miss_price      = 9.00;
        out->peak_output_price    = 27.00;
    } else {
        snprintf(out->model_tier, sizeof(out->model_tier), "deepseek-flash");
        out->offpeak_hit_price    = 0.02;
        out->offpeak_miss_price   = 1.00;
        out->offpeak_output_price = 4.00;
        out->peak_hit_price       = 0.04;
        out->peak_miss_price      = 2.00;
        out->peak_output_price    = 8.00;
    }

    if (is_peak) {
        out->cache_hit_price  = out->peak_hit_price;
        out->cache_miss_price = out->peak_miss_price;
        out->output_price     = out->peak_output_price;
        snprintf(out->period_label, sizeof(out->period_label), "高峰标准");
        snprintf(out->short_badge, sizeof(out->short_badge), "高峰");
    } else {
        out->cache_hit_price  = out->offpeak_hit_price;
        out->cache_miss_price = out->offpeak_miss_price;
        out->output_price     = out->offpeak_output_price;
        snprintf(out->period_label, sizeof(out->period_label), "谷时 5折");
        snprintf(out->short_badge, sizeof(out->short_badge), "谷时5折");
    }

    char dur[24];
    if (is_peak && mins < 720) {
        format_rem_duration(720 - mins, dur, sizeof(dur));
        snprintf(out->next_switch_hint, sizeof(out->next_switch_hint), "距谷时 12:00 剩 %s", dur);
    } else if (is_peak && mins < 1080) {
        format_rem_duration(1080 - mins, dur, sizeof(dur));
        snprintf(out->next_switch_hint, sizeof(out->next_switch_hint), "距谷时 18:00 剩 %s", dur);
    } else if (is_weekday && mins < 540) {
        format_rem_duration(540 - mins, dur, sizeof(dur));
        snprintf(out->next_switch_hint, sizeof(out->next_switch_hint), "距高峰 09:00 剩 %s", dur);
    } else if (is_weekday && mins >= 720 && mins < 840) {
        format_rem_duration(840 - mins, dur, sizeof(dur));
        snprintf(out->next_switch_hint, sizeof(out->next_switch_hint), "距高峰 14:00 剩 %s", dur);
    } else if (wday >= 1 && wday <= 4 && mins >= 1080) {
        format_rem_duration((1440 - mins) + 540, dur, sizeof(dur));
        snprintf(out->next_switch_hint, sizeof(out->next_switch_hint), "距明早高峰 09:00 剩 %s", dur);
    } else {
        int rem = 0;
        if (wday == 5) rem = (1440 - mins) + 2 * 1440 + 540;      /* Fri >= 18:00 -> Mon 09:00 */
        else if (wday == 6) rem = (1440 - mins) + 1440 + 540;     /* Sat -> Mon 09:00 */
        else rem = (1440 - mins) + 540;                           /* Sun -> Mon 09:00 */
        format_rem_duration(rem, dur, sizeof(dur));
        snprintf(out->next_switch_hint, sizeof(out->next_switch_hint), "距周一高峰 09:00 剩 %s", dur);
    }

    snprintf(out->summary, sizeof(out->summary),
             "%s %s | 命中¥%.2f 输入¥%.2f 输出¥%.2f /百万tok (%s)",
             out->model_tier, out->period_label,
             out->cache_hit_price, out->cache_miss_price, out->output_price,
             out->next_switch_hint);
}

/* ---------------- Incremental SSE (Server-Sent Events) Parser ---------------- */

struct a7_ai_sse {
    a7_ai_stream_cb cb;
    void           *ud;
    strbuf_t        line_buf;
    strbuf_t        raw_buf;       /* Fallback if server returned non-SSE JSON error/body */
    strbuf_t        content_acc;
    strbuf_t        reasoning_acc;
    char            model_used[96];
    char            finish_reason[32];
    char            error[256];
    char            title[128];
    size_t          source_count;
    a7_ai_source_t  sources[A7_AI_MAX_SOURCES];
    int             prompt_tokens;
    int             completion_tokens;
    int             total_tokens;
    int             prompt_cache_hit_tokens;
    int             prompt_cache_miss_tokens;
    bool            saw_sse;
    bool            saw_done;
    bool            cancelled;
    /* Streaming <think>...</think> splitter state */
    bool            in_think;
    char            think_tag_buf[16];
    size_t          think_tag_len;
};

static bool ci_prefix_match(const char *buf, size_t len, const char *target) {
    for (size_t i = 0; i < len; i++) {
        if (target[i] == '\0') return false;
        if (ascii_tolower(buf[i]) != target[i]) return false;
    }
    return true;
}

static void sse_split_think_byte(a7_ai_sse_t *sse, char c, strbuf_t *out_c, strbuf_t *out_r) {
    const char *tag = sse->in_think ? "</think>" : "<think>";
    size_t tag_target_len = sse->in_think ? 8u : 7u;

    if (sse->think_tag_len == 0 && c != '<') {
        sb_append_char(sse->in_think ? out_r : out_c, c);
        return;
    }

    if (sse->think_tag_len < sizeof(sse->think_tag_buf)) {
        sse->think_tag_buf[sse->think_tag_len++] = c;
    }

    while (sse->think_tag_len > 0) {
        tag = sse->in_think ? "</think>" : "<think>";
        tag_target_len = sse->in_think ? 8u : 7u;

        if (ci_prefix_match(sse->think_tag_buf, sse->think_tag_len, tag)) {
            if (sse->think_tag_len == tag_target_len) {
                sse->in_think = !sse->in_think;
                sse->think_tag_len = 0;
            }
            return;
        }
        /* First buffered byte cannot start the tag: emit it and re-evaluate remainder */
        sb_append_char(sse->in_think ? out_r : out_c, sse->think_tag_buf[0]);
        sse->think_tag_len--;
        if (sse->think_tag_len > 0) {
            memmove(sse->think_tag_buf, sse->think_tag_buf + 1, sse->think_tag_len);
        }
    }
}

static void sse_split_think(a7_ai_sse_t *sse, const char *in, size_t len,
                            strbuf_t *out_c, strbuf_t *out_r) {
    if (!in || len == 0) return;
    for (size_t i = 0; i < len; i++) {
        sse_split_think_byte(sse, in[i], out_c, out_r);
    }
}

static void sse_flush_think(a7_ai_sse_t *sse, strbuf_t *out_c, strbuf_t *out_r) {
    if (sse->think_tag_len == 0) return;
    sb_append_mem(sse->in_think ? out_r : out_c, sse->think_tag_buf, sse->think_tag_len);
    sse->think_tag_len = 0;
}

a7_ai_sse_t *a7_ai_sse_create(a7_ai_stream_cb cb, void *ud) {
    a7_ai_sse_t *sse = (a7_ai_sse_t *)calloc(1, sizeof(*sse));
    if (!sse) return NULL;
    sse->cb = cb;
    sse->ud = ud;
    sb_init(&sse->line_buf, 512u);
    sb_init(&sse->raw_buf, 512u);
    sb_init(&sse->content_acc, 512u);
    sb_init(&sse->reasoning_acc, 128u);
    return sse;
}

static void sse_append_title(a7_ai_sse_t *sse, const char *s, size_t len) {
    if (!sse || !s || len == 0) return;
    size_t cur = strlen(sse->title);
    if (cur + 1u >= sizeof(sse->title)) return;
    size_t avail = sizeof(sse->title) - 1u - cur;
    size_t take = (len <= avail) ? len : avail;
    if (take < len) {
        while (take > 0 && ((unsigned char)s[take] & 0xC0u) == 0x80u) {
            take--;
        }
    }
    if (take == 0) return;
    memcpy(sse->title + cur, s, take);
    sse->title[cur + take] = '\0';
}

static void extract_server_tool_sources(const char *ste, a7_ai_sse_t *sse) {
    if (!ste || !sse || sse->source_count >= A7_AI_MAX_SOURCES) return;
    ste = skip_ws(ste);
    if (*ste != '{') return;

    const char *srcs = json_obj_get(ste, "sources");
    if (!srcs) {
        static const char *const k_nested[4] = { "result", "data", "output", "tool_result" };
        for (size_t i = 0; i < 4u && !srcs; i++) {
            const char *sub = json_obj_get(ste, k_nested[i]);
            if (sub && *skip_ws(sub) == '{') {
                srcs = json_obj_get(sub, "sources");
            }
        }
    }
    if (!srcs) return;

    const char *p = skip_ws(srcs);
    if (*p != '[') return;
    p = skip_ws(p + 1);

    while (*p && *p != ']' && sse->source_count < A7_AI_MAX_SOURCES) {
        if (*p == '{') {
            char url[256] = {0};
            const char *uv = json_obj_get(p, "url");
            if (!uv) uv = json_obj_get(p, "link");
            if (uv && json_val_to_cstr(uv, url, sizeof(url)) && url[0] != '\0') {
                bool dup = false;
                for (size_t k = 0; k < sse->source_count; k++) {
                    if (strcmp(sse->sources[k].url, url) == 0) {
                        dup = true;
                        break;
                    }
                }
                if (!dup) {
                    a7_ai_source_t *dst = &sse->sources[sse->source_count];
                    memset(dst, 0, sizeof(*dst));
                    snprintf(dst->url, sizeof(dst->url), "%s", url);
                    const char *tv = json_obj_get(p, "title");
                    if (!tv) tv = json_obj_get(p, "name");
                    if (tv) (void)json_val_to_cstr(tv, dst->title, sizeof(dst->title));
                    const char *sv = json_obj_get(p, "site_name");
                    if (!sv) sv = json_obj_get(p, "site");
                    if (!sv) sv = json_obj_get(p, "domain");
                    if (!sv) sv = json_obj_get(p, "source");
                    if (sv) (void)json_val_to_cstr(sv, dst->site_name, sizeof(dst->site_name));
                    sse->source_count++;
                }
            }
        }
        p = skip_json_value(p);
        if (!p) break;
        p = skip_ws(p);
        if (*p == ',') p = skip_ws(p + 1);
    }
}

static void extract_server_tool_event(const char *root, const char *c0,
                                      const char *delta, a7_ai_sse_t *sse,
                                      char *out, size_t out_sz) {
    if (!out || out_sz == 0) return;
    out[0] = '\0';

    const char *ste = json_obj_get(root, "server_tool_event");
    if (!ste && c0) ste = json_obj_get(c0, "server_tool_event");
    if (!ste && delta) ste = json_obj_get(delta, "server_tool_event");
    if (!ste) return;

    ste = skip_ws(ste);
    if (*ste != '{') return;

    if (sse) {
        extract_server_tool_sources(ste, sse);
    }

    char ev_type[48] = {0};
    char tool_name[64] = {0};
    const char *v;

    if ((v = json_obj_get(ste, "type")) != NULL) (void)json_val_to_cstr(v, ev_type, sizeof(ev_type));
    if (!ev_type[0] && (v = json_obj_get(ste, "event")) != NULL) (void)json_val_to_cstr(v, ev_type, sizeof(ev_type));
    if (!ev_type[0] && (v = json_obj_get(ste, "status")) != NULL) (void)json_val_to_cstr(v, ev_type, sizeof(ev_type));

    if ((v = json_obj_get(ste, "tool")) != NULL) (void)json_val_to_cstr(v, tool_name, sizeof(tool_name));
    if (!tool_name[0] && (v = json_obj_get(ste, "tool_type")) != NULL) (void)json_val_to_cstr(v, tool_name, sizeof(tool_name));
    if (!tool_name[0] && (v = json_obj_get(ste, "tool_name")) != NULL) (void)json_val_to_cstr(v, tool_name, sizeof(tool_name));
    if (!tool_name[0] && (v = json_obj_get(ste, "name")) != NULL) (void)json_val_to_cstr(v, tool_name, sizeof(tool_name));

    if (!tool_name[0]) {
        const char *tc = json_obj_get(ste, "tool_call");
        if (!tc) tc = json_obj_get(ste, "call");
        if (tc && *skip_ws(tc) == '{') {
            if ((v = json_obj_get(tc, "type")) != NULL) (void)json_val_to_cstr(v, tool_name, sizeof(tool_name));
            if (!tool_name[0] && (v = json_obj_get(tc, "name")) != NULL) (void)json_val_to_cstr(v, tool_name, sizeof(tool_name));
            if (!tool_name[0] && (v = json_obj_get(tc, "tool")) != NULL) (void)json_val_to_cstr(v, tool_name, sizeof(tool_name));
        }
    }

    if (ascii_contains_ci(ev_type, "call_started") || strcmp(ev_type, "started") == 0) {
        if (ascii_contains_ci(tool_name, "web_search")) {
            snprintf(out, out_sz, "正在联网搜索...");
        } else if (ascii_contains_ci(tool_name, "read_url") || ascii_contains_ci(tool_name, "web_fetch")) {
            snprintf(out, out_sz, "正在抓取网页...");
        } else {
            snprintf(out, out_sz, "正在调用工具...");
        }
    } else if (ascii_contains_ci(ev_type, "call_completed") || strcmp(ev_type, "completed") == 0) {
        snprintf(out, out_sz, "联网检索完成");
    }
}

static bool sse_process_line(a7_ai_sse_t *sse, const char *line, size_t len) {
    while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == '\n')) len--;
    if (len == 0) return true;

    /* Preserve raw non-SSE response (up to 64KB) in case server returned plain JSON or error */
    if (!sse->saw_sse && sse->raw_buf.len < 65536u) {
        sb_append_mem(&sse->raw_buf, line, len);
        sb_append_char(&sse->raw_buf, '\n');
    }

    if (len < 5u || strncmp(line, "data:", 5) != 0) {
        return true;
    }

    sse->saw_sse = true;
    const char *payload = line + 5;
    size_t plen = len - 5u;
    while (plen > 0 && (*payload == ' ' || *payload == '\t')) {
        payload++;
        plen--;
    }
    if (plen == 0) return true;

    if (plen == 6u && strncmp(payload, "[DONE]", 6) == 0) {
        sse->saw_done = true;
        strbuf_t fc, fr;
        sb_init(&fc, 16u);
        sb_init(&fr, 16u);
        sse_flush_think(sse, &fc, &fr);
        if (fc.len > 0) sb_append_mem(&sse->content_acc, fc.data, fc.len);
        if (fr.len > 0) sb_append_mem(&sse->reasoning_acc, fr.data, fr.len);
        bool keep = true;
        if (sse->cb) {
            a7_ai_delta_t d;
            memset(&d, 0, sizeof(d));
            d.content = (fc.len > 0 && fc.data) ? fc.data : "";
            d.reasoning_content = (fr.len > 0 && fr.data) ? fr.data : "";
            d.finish_reason = sse->finish_reason;
            d.done = true;
            d.prompt_tokens = sse->prompt_tokens;
            d.completion_tokens = sse->completion_tokens;
            d.total_tokens = sse->total_tokens;
            d.prompt_cache_hit_tokens = sse->prompt_cache_hit_tokens;
            d.prompt_cache_miss_tokens = sse->prompt_cache_miss_tokens;
            d.tool_event = "";
            d.title = "";
            if (!sse->cb(&d, sse->ud)) {
                sse->cancelled = true;
                keep = false;
            }
        }
        sb_free(&fc);
        sb_free(&fr);
        return keep;
    }

    /* Null-terminated copy for JSON parsing (supports arbitrary large server_tool_event lines) */
    char *jcopy = (char *)malloc(plen + 1u);
    if (!jcopy) return true;
    memcpy(jcopy, payload, plen);
    jcopy[plen] = '\0';

    if (a7_ai_parse_error_json(jcopy, sse->error, sizeof(sse->error))) {
        free(jcopy);
        return true;
    }

    const char *mv = json_obj_get(jcopy, "model");
    if (mv && sse->model_used[0] == '\0') {
        (void)json_val_to_cstr(mv, sse->model_used, sizeof(sse->model_used));
    }
    parse_usage_obj(jcopy, &sse->prompt_tokens, &sse->completion_tokens, &sse->total_tokens,
                    &sse->prompt_cache_hit_tokens, &sse->prompt_cache_miss_tokens);

    strbuf_t raw_dc, dc, dr, dt;
    sb_init(&raw_dc, 64u);
    sb_init(&dc, 64u);
    sb_init(&dr, 64u);
    sb_init(&dt, 32u);
    char fr[32] = {0};
    char tool_ev[48] = {0};

    const char *choices = json_obj_get(jcopy, "choices");
    const char *c0 = choices ? json_arr_get(choices, 0) : NULL;
    const char *delta = NULL;
    if (c0) {
        const char *frv = json_obj_get(c0, "finish_reason");
        if (frv && json_val_to_cstr(frv, fr, sizeof(fr)) && fr[0] != '\0') {
            snprintf(sse->finish_reason, sizeof(sse->finish_reason), "%s", fr);
        }
        delta = json_obj_get(c0, "delta");
        if (!delta) delta = json_obj_get(c0, "message");
        if (delta) {
            const char *cv = json_obj_get(delta, "content");
            if (cv) (void)json_val_to_strbuf(cv, &raw_dc);
            const char *rv = json_obj_get(delta, "reasoning_content");
            if (!rv) rv = json_obj_get(delta, "reasoning");
            if (rv) (void)json_val_to_strbuf(rv, &dr);
            const char *tv = json_obj_get(delta, "title");
            if (tv) (void)json_val_to_strbuf(tv, &dt);
        }
    }

    extract_server_tool_event(jcopy, c0, delta, sse, tool_ev, sizeof(tool_ev));

    if (raw_dc.len > 0) {
        sse_split_think(sse, raw_dc.data, raw_dc.len, &dc, &dr);
    }

    if (dc.len > 0) sb_append_mem(&sse->content_acc, dc.data, dc.len);
    if (dr.len > 0) sb_append_mem(&sse->reasoning_acc, dr.data, dr.len);
    if (dt.len > 0) sse_append_title(sse, dt.data, dt.len);

    bool keep_going = true;
    if (sse->cb && (dc.len > 0 || dr.len > 0 || dt.len > 0 || fr[0] != '\0' || tool_ev[0] != '\0')) {
        a7_ai_delta_t d;
        memset(&d, 0, sizeof(d));
        d.content = dc.data ? dc.data : "";
        d.reasoning_content = dr.data ? dr.data : "";
        d.finish_reason = fr;
        d.done = false;
        d.prompt_tokens = sse->prompt_tokens;
        d.completion_tokens = sse->completion_tokens;
        d.total_tokens = sse->total_tokens;
        d.prompt_cache_hit_tokens = sse->prompt_cache_hit_tokens;
        d.prompt_cache_miss_tokens = sse->prompt_cache_miss_tokens;
        d.tool_event = tool_ev;
        d.title = dt.data ? dt.data : "";
        keep_going = sse->cb(&d, sse->ud);
        if (!keep_going) sse->cancelled = true;
    }

    sb_free(&raw_dc);
    sb_free(&dc);
    sb_free(&dr);
    sb_free(&dt);
    free(jcopy);
    return keep_going;
}

bool a7_ai_sse_feed(a7_ai_sse_t *sse, const char *chunk, size_t len) {
    if (!sse || sse->cancelled) return false;
    if (!chunk || len == 0) return true;

    for (size_t i = 0; i < len; i++) {
        char c = chunk[i];
        if (c == '\n') {
            if (!sse_process_line(sse, sse->line_buf.data ? sse->line_buf.data : "",
                                  sse->line_buf.len)) {
                sse->line_buf.len = 0;
                if (sse->line_buf.data) sse->line_buf.data[0] = '\0';
                return false;
            }
            sse->line_buf.len = 0;
            if (sse->line_buf.cap > 262144u) {
                /* Release oversized server_tool_event line buffer to protect 90 MiB RAM */
                sb_free(&sse->line_buf);
                sb_init(&sse->line_buf, 4096u);
            } else if (sse->line_buf.data) {
                sse->line_buf.data[0] = '\0';
            }
        } else {
            sb_append_char(&sse->line_buf, c);
        }
    }
    return true;
}

bool a7_ai_sse_finish(a7_ai_sse_t *sse, a7_ai_result_t *out) {
    if (!sse || !out) return false;
    if (!sse->cancelled && sse->line_buf.len > 0) {
        (void)sse_process_line(sse, sse->line_buf.data, sse->line_buf.len);
        sse->line_buf.len = 0;
    }
    if (!sse->cancelled && sse->think_tag_len > 0) {
        sse_flush_think(sse, &sse->content_acc, &sse->reasoning_acc);
    }

    out->cancelled = sse->cancelled;
    if (!sse->saw_sse && sse->raw_buf.len > 0) {
        /* Server ignored stream=true and returned a standard JSON response or JSON error */
        return a7_ai_parse_chat_json(sse->raw_buf.data, out);
    }

    snprintf(out->model_used, sizeof(out->model_used), "%s", sse->model_used);
    snprintf(out->finish_reason, sizeof(out->finish_reason), "%s", sse->finish_reason);
    snprintf(out->title, sizeof(out->title), "%s", sse->title);
    out->source_count = sse->source_count;
    if (sse->source_count > 0) {
        memcpy(out->sources, sse->sources, sse->source_count * sizeof(a7_ai_source_t));
    }
    out->prompt_tokens = sse->prompt_tokens;
    out->completion_tokens = sse->completion_tokens;
    out->total_tokens = sse->total_tokens;
    out->prompt_cache_hit_tokens = sse->prompt_cache_hit_tokens;
    out->prompt_cache_miss_tokens = sse->prompt_cache_miss_tokens;

    if (sse->error[0] != '\0') {
        snprintf(out->error, sizeof(out->error), "%s", sse->error);
        out->ok = false;
        return false;
    }

    if (sse->content_acc.len > 0) {
        free(out->content);
        out->content = strdup(sse->content_acc.data);
    }
    if (sse->reasoning_acc.len > 0) {
        free(out->reasoning_content);
        out->reasoning_content = strdup(sse->reasoning_acc.data);
    }

    out->ok = (!sse->cancelled) &&
              ((out->content && out->content[0] != '\0') ||
               (out->reasoning_content && out->reasoning_content[0] != '\0'));
    if (!out->ok && !sse->cancelled && out->error[0] == '\0') {
        snprintf(out->error, sizeof(out->error), "流式响应未返回内容");
    }
    return out->ok;
}

void a7_ai_sse_destroy(a7_ai_sse_t *sse) {
    if (!sse) return;
    sb_free(&sse->line_buf);
    sb_free(&sse->raw_buf);
    sb_free(&sse->content_acc);
    sb_free(&sse->reasoning_acc);
    free(sse);
}
