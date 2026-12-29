#include "asr_parse.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool is_ws(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

static size_t encode_utf8(uint32_t cp, char *out, size_t avail) {
    if (cp < 0x80u) {
        if (avail < 1) return 0;
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800u) {
        if (avail < 2) return 0;
        out[0] = (char)(0xC0u | (cp >> 6));
        out[1] = (char)(0x80u | (cp & 0x3Fu));
        return 2;
    }
    if (cp < 0x10000u) {
        if (avail < 3) return 0;
        out[0] = (char)(0xE0u | (cp >> 12));
        out[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[2] = (char)(0x80u | (cp & 0x3Fu));
        return 3;
    }
    if (cp <= 0x10FFFFu) {
        if (avail < 4) return 0;
        out[0] = (char)(0xF0u | (cp >> 18));
        out[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
        out[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[3] = (char)(0x80u | (cp & 0x3Fu));
        return 4;
    }
    return 0;
}

static bool decode_u4(const char *p, uint32_t *out) {
    int h0 = hex_val(p[0]);
    int h1 = hex_val(p[1]);
    int h2 = hex_val(p[2]);
    int h3 = hex_val(p[3]);
    if (h0 < 0 || h1 < 0 || h2 < 0 || h3 < 0) return false;
    *out = ((uint32_t)h0 << 12) | ((uint32_t)h1 << 8) | ((uint32_t)h2 << 4) | (uint32_t)h3;
    return true;
}

static void trim_inplace(char *s) {
    if (!s) return;
    char *start = s;
    while (*start && is_ws(*start)) start++;
    size_t len = strlen(start);
    while (len > 0 && is_ws(start[len - 1])) len--;
    if (start != s) {
        memmove(s, start, len);
    }
    s[len] = '\0';
}

static bool extract_json_str(const char *json, const char *key,
                             char *out, size_t out_sz) {
    if (!json || !key || !out || out_sz == 0) return false;
    char pat[64];
    int pn = snprintf(pat, sizeof(pat), "\"%s\"", key);
    if (pn <= 0 || (size_t)pn >= sizeof(pat)) return false;

    const char *p = json;
    while ((p = strstr(p, pat)) != NULL) {
        if (p > json && *(p - 1) == '\\') {
            p += (size_t)pn;
            continue;
        }
        p += (size_t)pn;
        while (*p && is_ws(*p)) p++;
        if (*p != ':') continue;
        p++;
        while (*p && is_ws(*p)) p++;
        if (*p != '"') continue;
        p++;

        size_t pos = 0;
        while (*p && *p != '"') {
            if (*p == '\\') {
                p++;
                if (*p == '\0') break;
                char esc = *p++;
                if (esc == 'u' && p[0] && p[1] && p[2] && p[3]) {
                    uint32_t cp = 0;
                    if (decode_u4(p, &cp)) {
                        p += 4;
                        if (cp >= 0xD800u && cp <= 0xDBFFu &&
                            p[0] == '\\' && p[1] == 'u' &&
                            p[2] && p[3] && p[4] && p[5]) {
                            uint32_t lo = 0;
                            if (decode_u4(p + 2, &lo) && lo >= 0xDC00u && lo <= 0xDFFFu) {
                                cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
                                p += 6;
                            }
                        }
                        if (pos + 4 < out_sz) {
                            pos += encode_utf8(cp, out + pos, out_sz - 1 - pos);
                        }
                        continue;
                    }
                }
                char mapped = esc;
                switch (esc) {
                case 'n':  mapped = '\n'; break;
                case 'r':  mapped = '\r'; break;
                case 't':  mapped = '\t'; break;
                case '"':  mapped = '"';  break;
                case '\\': mapped = '\\'; break;
                case '/':  mapped = '/';  break;
                default:   break;
                }
                if (pos + 1 < out_sz) {
                    out[pos++] = mapped;
                }
            } else {
                if (pos + 1 < out_sz) {
                    out[pos++] = *p;
                }
                p++;
            }
        }
        if (*p == '"') {
            out[pos] = '\0';
            return true;
        }
    }
    return false;
}

const char *a7_asr_provider_name(a7_asr_provider_t provider) {
    switch (provider) {
    case A7_ASR_PROVIDER_OPENAI_COMPAT: return "openai_compat";
    case A7_ASR_PROVIDER_HOOK:          return "hook";
    case A7_ASR_PROVIDER_LOCAL_ONLY:    return "local_only";
    case A7_ASR_PROVIDER_YOUDAO_WS:     return "youdao_ws";
    default:                            return "unknown";
    }
}

void a7_asr_config_defaults(a7_asr_config_t *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->provider = A7_ASR_PROVIDER_YOUDAO_WS;
    snprintf(out->url, sizeof(out->url),
             "https://api.siliconflow.cn/v1/audio/transcriptions");
    snprintf(out->model, sizeof(out->model), "FunAudioLLM/SenseVoiceSmall");
    snprintf(out->language, sizeof(out->language), "zh");
    snprintf(out->hook_cmd, sizeof(out->hook_cmd), "%s", A7OS_ASR_DEFAULT_HOOK);
    out->timeout_sec = 15;
    out->insecure_tls = false;
    out->auto_gain = true;
}

bool a7_asr_config_parse(const char *text, a7_asr_config_t *out) {
    if (!out) return false;
    a7_asr_config_defaults(out);
    if (!text) return false;

    bool any = false;
    const char *p = text;
    while (*p != '\0') {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        char line[384];
        if (len >= sizeof(line)) len = sizeof(line) - 1;
        memcpy(line, p, len);
        line[len] = '\0';

        char *hash = strchr(line, '#');
        if (hash) *hash = '\0';
        trim_inplace(line);

        char *eq = strchr(line, '=');
        if (eq) {
            *eq = '\0';
            char *k = line;
            char *v = eq + 1;
            trim_inplace(k);
            trim_inplace(v);
            if (strcmp(k, "provider") == 0) {
                if (strcmp(v, "youdao_ws") == 0 || strcmp(v, "youdao") == 0 || strcmp(v, "stock") == 0) {
                    out->provider = A7_ASR_PROVIDER_YOUDAO_WS;
                } else if (strcmp(v, "hook") == 0) {
                    out->provider = A7_ASR_PROVIDER_HOOK;
                } else if (strcmp(v, "local_only") == 0 || strcmp(v, "local") == 0) {
                    out->provider = A7_ASR_PROVIDER_LOCAL_ONLY;
                } else {
                    out->provider = A7_ASR_PROVIDER_OPENAI_COMPAT;
                }
                any = true;
            } else if (strcmp(k, "url") == 0) {
                snprintf(out->url, sizeof(out->url), "%s", v);
                any = true;
            } else if (strcmp(k, "api_key") == 0) {
                snprintf(out->api_key, sizeof(out->api_key), "%s", v);
                any = true;
            } else if (strcmp(k, "model") == 0) {
                snprintf(out->model, sizeof(out->model), "%s", v);
                any = true;
            } else if (strcmp(k, "language") == 0) {
                snprintf(out->language, sizeof(out->language), "%s", v);
                any = true;
            } else if (strcmp(k, "hook_cmd") == 0 && v[0] != '\0') {
                snprintf(out->hook_cmd, sizeof(out->hook_cmd), "%s", v);
                any = true;
            } else if (strcmp(k, "device_sn") == 0) {
                snprintf(out->device_sn, sizeof(out->device_sn), "%s", v);
                any = true;
            } else if (strcmp(k, "timeout_sec") == 0) {
                int tv = (int)strtol(v, NULL, 10);
                if (tv >= 2 && tv <= 120) {
                    out->timeout_sec = tv;
                    any = true;
                }
            } else if (strcmp(k, "insecure_tls") == 0) {
                out->insecure_tls = (strcmp(v, "1") == 0 || strcmp(v, "true") == 0);
                any = true;
            } else if (strcmp(k, "auto_gain") == 0) {
                out->auto_gain = (strcmp(v, "0") != 0 && strcmp(v, "false") != 0);
                any = true;
            }
        }

        if (!nl) break;
        p = nl + 1;
    }
    return any;
}

bool a7_asr_config_is_ready(const a7_asr_config_t *cfg) {
    if (!cfg) return false;
    if (cfg->provider == A7_ASR_PROVIDER_YOUDAO_WS) {
        return true;
    }
    if (cfg->provider == A7_ASR_PROVIDER_LOCAL_ONLY) {
        return false;
    }
    if (cfg->provider == A7_ASR_PROVIDER_HOOK) {
        return cfg->hook_cmd[0] != '\0';
    }
    if (cfg->url[0] == '\0') {
        return false;
    }
    /* Local HTTP LAN servers (http://...) do not require an API key */
    if (strncmp(cfg->url, "http://", 7) == 0) {
        return true;
    }
    return cfg->api_key[0] != '\0';
}

void a7_asr_clean_text(char *text) {
    if (!text) return;
    size_t r = 0, w = 0;
    while (text[r] != '\0') {
        if (text[r] == '\r') {
            r++;
            continue;
        }
        text[w++] = text[r++];
    }
    text[w] = '\0';
    trim_inplace(text);
}

bool a7_asr_parse_json_response(const char *json,
                                char *out_text, size_t text_sz,
                                char *out_err, size_t err_sz) {
    if (out_text && text_sz > 0) out_text[0] = '\0';
    if (out_err && err_sz > 0) out_err[0] = '\0';
    if (!json || json[0] == '\0') {
        if (out_err && err_sz > 0) snprintf(out_err, err_sz, "empty ASR response");
        return false;
    }

    if (extract_json_str(json, "text", out_text, text_sz) ||
        extract_json_str(json, "result", out_text, text_sz) ||
        extract_json_str(json, "transcript", out_text, text_sz)) {
        a7_asr_clean_text(out_text);
        return true;
    }

    if (out_err && err_sz > 0) {
        if (!extract_json_str(json, "message", out_err, err_sz) &&
            !extract_json_str(json, "error", out_err, err_sz)) {
            snprintf(out_err, err_sz, "invalid ASR JSON response");
        }
    }
    return false;
}

bool a7_asr_parse_youdao_ws_msg(const char *json,
                                char *out_text, size_t text_sz,
                                bool *out_is_final,
                                bool *out_is_end,
                                int  *out_end_code,
                                char *out_err, size_t err_sz) {
    if (out_is_final) *out_is_final = false;
    if (out_is_end) *out_is_end = false;
    if (out_end_code) *out_end_code = 0;
    if (!json || json[0] == '\0') return false;

    char action[48] = {0};
    if (!extract_json_str(json, "action", action, sizeof(action))) {
        return false;
    }

    if (strcmp(action, "asrAudioAllResult") == 0) {
        if (out_is_final) *out_is_final = true;
        if (out_text && text_sz > 0 && extract_json_str(json, "content", out_text, text_sz)) {
            a7_asr_clean_text(out_text);
            return true;
        }
        return false;
    }

    if (strcmp(action, "asrAudioResult") == 0) {
        if (out_text && text_sz > 0 && extract_json_str(json, "content", out_text, text_sz)) {
            a7_asr_clean_text(out_text);
            return true;
        }
        return false;
    }

    if (strcmp(action, "end") == 0) {
        if (out_is_end) *out_is_end = true;
        const char *cp = json;
        while ((cp = strstr(cp, "\"code\"")) != NULL) {
            if (cp > json && *(cp - 1) == '\\') {
                cp += 6;
                continue;
            }
            const char *vp = cp + 6;
            while (*vp && is_ws(*vp)) vp++;
            if (*vp != ':') {
                cp += 6;
                continue;
            }
            cp = vp + 1;
            while (*cp && is_ws(*cp)) cp++;
            break;
        }
        int code = 0;
        if (cp) {
            code = (int)strtol(cp, NULL, 10);
        }
        if (out_end_code) *out_end_code = code;
        if (code != 0 && out_err && err_sz > 0) {
            char msg[128] = {0};
            if (extract_json_str(json, "msg", msg, sizeof(msg)) && msg[0] != '\0') {
                snprintf(out_err, err_sz, "云端错误(%d): %s", code, msg);
            } else {
                snprintf(out_err, err_sz, "云端错误码 %d", code);
            }
        }
        return true;
    }

    return false;
}
