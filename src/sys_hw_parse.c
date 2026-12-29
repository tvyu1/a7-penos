#include "sys_hw_parse.h"

#include <errno.h>
#include <limits.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

static bool ascii_isdigit(unsigned char c) {
    return c >= '0' && c <= '9';
}

static bool ascii_isspace(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

static void copy_str_bounded(char *dst, size_t dst_sz, const char *src, size_t src_len) {
    if (!dst || dst_sz == 0) {
        return;
    }
    if (src_len >= dst_sz) {
        src_len = dst_sz - 1;
    }
    if (src_len > 0) {
        memcpy(dst, src, src_len);
    }
    dst[src_len] = '\0';
}

bool a7_parse_proc_stat(const char *text, a7_cpu_sample_t *out) {
    if (!text || !out) {
        return false;
    }

    const char *p = text;
    while (*p != '\0') {
        const char *line_end = strchr(p, '\n');
        size_t line_len = line_end ? (size_t)(line_end - p) : strlen(p);

        if (line_len >= 4 && memcmp(p, "cpu ", 4) == 0) {
            const char *cur = p + 4;
            const char *end = p + line_len;
            uint64_t vals[8];
            int count = 0;

            memset(vals, 0, sizeof(vals));
            while (count < 8 && cur < end) {
                while (cur < end && (*cur == ' ' || *cur == '\t')) {
                    cur++;
                }
                if (cur >= end || !ascii_isdigit((unsigned char)*cur)) {
                    break;
                }
                char *next = NULL;
                unsigned long long v = strtoull(cur, &next, 10);
                if (!next || next == cur) {
                    break;
                }
                vals[count++] = (uint64_t)v;
                cur = next;
            }

            if (count < 4) {
                return false;
            }

            uint64_t total = 0;
            for (int i = 0; i < count; i++) {
                total += vals[i];
            }
            out->total = total;
            out->idle = vals[3] + vals[4];
            return true;
        }

        if (!line_end) {
            break;
        }
        p = line_end + 1;
    }

    return false;
}

int a7_calc_cpu_percent(a7_cpu_sample_t prev, a7_cpu_sample_t cur) {
    if (cur.total <= prev.total || cur.idle < prev.idle) {
        return 0;
    }

    uint64_t dt = cur.total - prev.total;
    uint64_t di = cur.idle - prev.idle;
    if (di >= dt) {
        return 0;
    }

    uint64_t busy = dt - di;
    uint64_t pct = (busy * 100ULL) / dt;
    if (pct > 100ULL) {
        return 100;
    }
    return (int)pct;
}

bool a7_parse_rknpu_load(const char *text, int *out_pct) {
    if (!text || !out_pct) {
        return false;
    }
    /* Handles single-core ("NPU load:  0%") and multi-core ("NPU load: Core0: 45%, Core1: 30%") */
    int max_pct = -1;
    const char *p = text;
    while (*p != '\0') {
        if (*p >= '0' && *p <= '9') {
            char *endp = NULL;
            long v = strtol(p, &endp, 10);
            if (endp && endp != p) {
                const char *q = endp;
                while (*q == ' ' || *q == '\t') q++;
                if (*q == '%') {
                    if (v < 0) v = 0;
                    if (v > 100) v = 100;
                    if ((int)v > max_pct) {
                        max_pct = (int)v;
                    }
                }
                p = endp;
                continue;
            }
        }
        p++;
    }
    if (max_pct < 0) {
        return false;
    }
    *out_pct = max_pct;
    return true;
}

static bool parse_meminfo_field(const char *line, size_t line_len,
                                const char *key, uint32_t *out_val) {
    size_t klen = strlen(key);
    if (line_len < klen || memcmp(line, key, klen) != 0) {
        return false;
    }

    const char *p = line + klen;
    const char *end = line + line_len;
    while (p < end && (*p == ' ' || *p == '\t')) {
        p++;
    }
    if (p >= end || !ascii_isdigit((unsigned char)*p)) {
        return false;
    }

    char *next = NULL;
    unsigned long val = strtoul(p, &next, 10);
    if (!next || next == p) {
        return false;
    }
    *out_val = (val > UINT32_MAX) ? UINT32_MAX : (uint32_t)val;
    return true;
}

bool a7_parse_meminfo(const char *text, a7_mem_info_t *out) {
    if (!text || !out) {
        return false;
    }

    memset(out, 0, sizeof(*out));
    bool has_avail = false;
    uint32_t mem_free_kb = 0;

    const char *p = text;
    while (*p != '\0') {
        const char *line_end = strchr(p, '\n');
        size_t line_len = line_end ? (size_t)(line_end - p) : strlen(p);
        if (line_len > 0 && p[line_len - 1] == '\r') {
            line_len--;
        }

        uint32_t val = 0;
        if (parse_meminfo_field(p, line_len, "MemTotal:", &val)) {
            out->mem_total_kb = val;
        } else if (parse_meminfo_field(p, line_len, "MemAvailable:", &val)) {
            out->mem_avail_kb = val;
            has_avail = true;
        } else if (parse_meminfo_field(p, line_len, "MemFree:", &val)) {
            mem_free_kb = val;
        } else if (parse_meminfo_field(p, line_len, "SwapTotal:", &val)) {
            out->swap_total_kb = val;
        } else if (parse_meminfo_field(p, line_len, "SwapFree:", &val)) {
            out->swap_free_kb = val;
        }

        if (!line_end) {
            break;
        }
        p = line_end + 1;
    }

    if (!has_avail) {
        out->mem_avail_kb = mem_free_kb;
    }

    return out->mem_total_kb > 0;
}

bool a7_parse_battery_uevent(const char *text, a7_battery_info_t *out) {
    if (!text || !out) {
        return false;
    }

    memset(out, 0, sizeof(*out));
    bool parsed_any = false;

    const char *p = text;
    while (*p != '\0') {
        const char *line_end = strchr(p, '\n');
        size_t line_len = line_end ? (size_t)(line_end - p) : strlen(p);
        if (line_len > 0 && p[line_len - 1] == '\r') {
            line_len--;
        }

        const char *eq = (const char *)memchr(p, '=', line_len);
        if (eq) {
            size_t klen = (size_t)(eq - p);
            const char *val = eq + 1;
            size_t vlen = line_len - klen - 1;

            if (klen == 21 && memcmp(p, "POWER_SUPPLY_CAPACITY", 21) == 0) {
                char buf[32];
                copy_str_bounded(buf, sizeof(buf), val, vlen);
                char *endp = NULL;
                long v = strtol(buf, &endp, 10);
                if (endp && endp != buf) {
                    out->capacity_pct = (int)v;
                    parsed_any = true;
                }
            } else if (klen == 24 && memcmp(p, "POWER_SUPPLY_VOLTAGE_NOW", 24) == 0) {
                char buf[32];
                copy_str_bounded(buf, sizeof(buf), val, vlen);
                char *endp = NULL;
                long uv = strtol(buf, &endp, 10);
                if (endp && endp != buf) {
                    out->voltage_mv = (int)(uv / 1000L);
                    parsed_any = true;
                }
            } else if (klen == 17 && memcmp(p, "POWER_SUPPLY_TEMP", 17) == 0) {
                char buf[32];
                copy_str_bounded(buf, sizeof(buf), val, vlen);
                char *endp = NULL;
                long v = strtol(buf, &endp, 10);
                if (endp && endp != buf) {
                    out->temp_deci_c = (int)v;
                    parsed_any = true;
                }
            } else if (klen == 19 && memcmp(p, "POWER_SUPPLY_STATUS", 19) == 0) {
                copy_str_bounded(out->status, sizeof(out->status), val, vlen);
                out->charging = (strcmp(out->status, "Charging") == 0);
                parsed_any = true;
            }
        }

        if (!line_end) {
            break;
        }
        p = line_end + 1;
    }

    return parsed_any;
}

bool a7_parse_cmdline_slot(const char *cmdline, char *out_slot) {
    if (out_slot) {
        *out_slot = '?';
    }
    if (!cmdline || !out_slot) {
        return false;
    }

    char fallback = '?';
    const char *p = cmdline;

    while (*p != '\0') {
        while (*p != '\0' && ascii_isspace((unsigned char)*p)) {
            p++;
        }
        if (*p == '\0') {
            break;
        }

        const char *tok_start = p;
        while (*p != '\0' && !ascii_isspace((unsigned char)*p)) {
            p++;
        }
        size_t tok_len = (size_t)(p - tok_start);

        if (tok_len == 26 && memcmp(tok_start, "androidboot.slot_suffix=_a", 26) == 0) {
            *out_slot = 'a';
            return true;
        }
        if (tok_len == 26 && memcmp(tok_start, "androidboot.slot_suffix=_b", 26) == 0) {
            *out_slot = 'b';
            return true;
        }
        if (tok_len == 19 && memcmp(tok_start, "root=/dev/mmcblk0p9", 19) == 0) {
            fallback = 'a';
        } else if (tok_len == 20 && memcmp(tok_start, "root=/dev/mmcblk0p10", 20) == 0) {
            fallback = 'b';
        }
    }

    if (fallback != '?') {
        *out_slot = fallback;
        return true;
    }
    return false;
}

static bool parse_slot_int(const char *line, size_t line_len,
                           const char *pattern, int *out_val) {
    size_t plen = strlen(pattern);
    if (line_len < plen) {
        return false;
    }

    /* Search for pattern within bounded line */
    const char *found = NULL;
    for (size_t i = 0; i + plen <= line_len; i++) {
        if (memcmp(line + i, pattern, plen) == 0) {
            found = line + i + plen;
            break;
        }
    }
    if (!found) {
        return false;
    }

    const char *end = line + line_len;
    const char *eq = (const char *)memchr(found, '=', (size_t)(end - found));
    if (!eq) {
        return false;
    }

    const char *p = eq + 1;
    while (p < end && (*p == ' ' || *p == '\t')) {
        p++;
    }
    if (p >= end) {
        return false;
    }

    char buf[32];
    copy_str_bounded(buf, sizeof(buf), p, (size_t)(end - p));
    char *endp = NULL;
    long v = strtol(buf, &endp, 10);
    if (!endp || endp == buf) {
        return false;
    }
    *out_val = (int)v;
    return true;
}

bool a7_parse_update_engine_display(const char *text, a7_slot_info_t *out) {
    if (!text || !out) {
        return false;
    }

    memset(out, 0, sizeof(*out));
    out->active_slot = '?';
    out->valid = false;

    uint8_t seen = 0;
    const char *p = text;

    while (*p != '\0') {
        const char *line_end = strchr(p, '\n');
        size_t line_len = line_end ? (size_t)(line_end - p) : strlen(p);
        if (line_len > 0 && p[line_len - 1] == '\r') {
            line_len--;
        }

        int val = 0;
        if (parse_slot_int(p, line_len, "slot.[0]->priority", &val)) {
            out->slot_a_priority = val;
            seen |= (1u << 0);
        } else if (parse_slot_int(p, line_len, "slot.[0]->successful_boot", &val)) {
            out->slot_a_successful = val;
            seen |= (1u << 1);
        } else if (parse_slot_int(p, line_len, "slot.[0]->tries_remaining", &val)) {
            out->slot_a_tries = val;
            seen |= (1u << 2);
        } else if (parse_slot_int(p, line_len, "slot.[1]->priority", &val)) {
            out->slot_b_priority = val;
            seen |= (1u << 3);
        } else if (parse_slot_int(p, line_len, "slot.[1]->successful_boot", &val)) {
            out->slot_b_successful = val;
            seen |= (1u << 4);
        } else if (parse_slot_int(p, line_len, "slot.[1]->tries_remaining", &val)) {
            out->slot_b_tries = val;
            seen |= (1u << 5);
        }

        if (!line_end) {
            break;
        }
        p = line_end + 1;
    }

    if (seen == 0x3Fu) {
        out->valid = true;
        return true;
    }
    return false;
}

/* Lightweight JSON parser helpers for flat app manifests */
static void json_skip_ws(const char **pp) {
    const char *p = *pp;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
        p++;
    }
    *pp = p;
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool parse_hex4(const char *p, uint32_t *out) {
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        int h = hex_val(p[i]);
        if (h < 0) {
            return false;
        }
        v = (v << 4) | (uint32_t)h;
    }
    *out = v;
    return true;
}

static void emit_utf8(uint32_t cp, char *out, size_t out_sz, size_t *pos) {
    if (!out || out_sz == 0) {
        return;
    }
    uint8_t bytes[4];
    size_t n = 0;
    if (cp == 0) {
        return;
    } else if (cp <= 0x7Fu) {
        bytes[0] = (uint8_t)cp;
        n = 1;
    } else if (cp <= 0x7FFu) {
        bytes[0] = (uint8_t)(0xC0u | (cp >> 6));
        bytes[1] = (uint8_t)(0x80u | (cp & 0x3Fu));
        n = 2;
    } else if (cp <= 0xFFFFu) {
        bytes[0] = (uint8_t)(0xE0u | (cp >> 12));
        bytes[1] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
        bytes[2] = (uint8_t)(0x80u | (cp & 0x3Fu));
        n = 3;
    } else if (cp <= 0x10FFFFu) {
        bytes[0] = (uint8_t)(0xF0u | (cp >> 18));
        bytes[1] = (uint8_t)(0x80u | ((cp >> 12) & 0x3Fu));
        bytes[2] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
        bytes[3] = (uint8_t)(0x80u | (cp & 0x3Fu));
        n = 4;
    } else {
        return;
    }

    if (*pos + n < out_sz) {
        memcpy(out + *pos, bytes, n);
        *pos += n;
    }
}

static bool json_parse_string(const char **pp, char *out, size_t out_sz) {
    const char *p = *pp;
    if (*p != '"') {
        return false;
    }
    p++;

    size_t pos = 0;
    while (*p != '\0' && *p != '"') {
        if ((unsigned char)*p < 0x20u) {
            return false;
        }
        if (*p == '\\') {
            p++;
            char esc = *p;
            if (esc == '\0') {
                return false;
            }
            p++;
            char ch = 0;
            switch (esc) {
                case '"':  ch = '"';  break;
                case '\\': ch = '\\'; break;
                case '/':  ch = '/';  break;
                case 'b':  ch = '\b'; break;
                case 'f':  ch = '\f'; break;
                case 'n':  ch = '\n'; break;
                case 'r':  ch = '\r'; break;
                case 't':  ch = '\t'; break;
                case 'u': {
                    uint32_t cp = 0;
                    if (!parse_hex4(p, &cp)) {
                        return false;
                    }
                    p += 4;
                    if (cp >= 0xD800u && cp <= 0xDBFFu) {
                        if (p[0] != '\\' || p[1] != 'u') {
                            return false;
                        }
                        uint32_t low = 0;
                        if (!parse_hex4(p + 2, &low) || low < 0xDC00u || low > 0xDFFFu) {
                            return false;
                        }
                        p += 6;
                        cp = 0x10000u + (((cp - 0xD800u) << 10) | (low - 0xDC00u));
                    } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                        return false;
                    }
                    emit_utf8(cp, out, out_sz, &pos);
                    continue;
                }
                default:
                    return false;
            }
            if (out && pos + 1 < out_sz) {
                out[pos++] = ch;
            }
        } else {
            if (out && pos + 1 < out_sz) {
                out[pos++] = *p;
            }
            p++;
        }
    }

    if (*p != '"') {
        return false;
    }
    if (out && out_sz > 0) {
        out[pos] = '\0';
    }
    *pp = p + 1;
    return true;
}

static bool json_skip_value(const char **pp, int depth) {
    if (depth > 16) {
        return false;
    }
    json_skip_ws(pp);
    const char *p = *pp;

    if (*p == '"') {
        return json_parse_string(pp, NULL, 0);
    }
    if (*p == '{') {
        p++;
        *pp = p;
        json_skip_ws(pp);
        if (**pp == '}') {
            (*pp)++;
            return true;
        }
        while (true) {
            json_skip_ws(pp);
            if (!json_parse_string(pp, NULL, 0)) {
                return false;
            }
            json_skip_ws(pp);
            if (**pp != ':') {
                return false;
            }
            (*pp)++;
            if (!json_skip_value(pp, depth + 1)) {
                return false;
            }
            json_skip_ws(pp);
            if (**pp == ',') {
                (*pp)++;
                continue;
            }
            if (**pp == '}') {
                (*pp)++;
                return true;
            }
            return false;
        }
    }
    if (*p == '[') {
        p++;
        *pp = p;
        json_skip_ws(pp);
        if (**pp == ']') {
            (*pp)++;
            return true;
        }
        while (true) {
            if (!json_skip_value(pp, depth + 1)) {
                return false;
            }
            json_skip_ws(pp);
            if (**pp == ',') {
                (*pp)++;
                continue;
            }
            if (**pp == ']') {
                (*pp)++;
                return true;
            }
            return false;
        }
    }
    if (strncmp(p, "true", 4) == 0) {
        char nx = p[4];
        if (nx != '\0' && nx != ',' && nx != '}' && nx != ']' && !ascii_isspace((unsigned char)nx)) {
            return false;
        }
        *pp = p + 4;
        return true;
    }
    if (strncmp(p, "false", 5) == 0) {
        char nx = p[5];
        if (nx != '\0' && nx != ',' && nx != '}' && nx != ']' && !ascii_isspace((unsigned char)nx)) {
            return false;
        }
        *pp = p + 5;
        return true;
    }
    if (strncmp(p, "null", 4) == 0) {
        char nx = p[4];
        if (nx != '\0' && nx != ',' && nx != '}' && nx != ']' && !ascii_isspace((unsigned char)nx)) {
            return false;
        }
        *pp = p + 4;
        return true;
    }
    if (*p == '-' || ascii_isdigit((unsigned char)*p)) {
        char *endp = NULL;
        (void)strtod(p, &endp);
        if (!endp || endp == p) {
            return false;
        }
        *pp = endp;
        return true;
    }
    return false;
}

static bool path_has_dotdot(const char *path) {
    const char *p = path;
    while (*p != '\0') {
        while (*p == '/') {
            p++;
        }
        const char *seg = p;
        while (*p != '\0' && *p != '/') {
            p++;
        }
        if ((size_t)(p - seg) == 2 && seg[0] == '.' && seg[1] == '.') {
            return true;
        }
    }
    return false;
}

static bool parse_hex_color(const char *s, uint32_t *out) {
    if (!s || !out) return false;
    if (s[0] == '#') s++;
    else if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
    if (strlen(s) != 6) return false;
    uint32_t v = 0;
    for (int i = 0; i < 6; i++) {
        char c = s[i];
        uint32_t d;
        if (c >= '0' && c <= '9') d = (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f') d = 10u + (uint32_t)(c - 'a');
        else if (c >= 'A' && c <= 'F') d = 10u + (uint32_t)(c - 'A');
        else return false;
        v = (v << 4) | d;
    }
    *out = v;
    return true;
}

static bool parse_permissions_array(const char **pp, uint32_t *out_perms) {
    const char *p = *pp;
    json_skip_ws(&p);
    if (*p != '[') return false;
    p++;
    uint32_t perms = 0;
    json_skip_ws(&p);
    if (*p != ']') {
        for (;;) {
            char item[32];
            json_skip_ws(&p);
            if (!json_parse_string(&p, item, sizeof(item))) return false;
            if (strcmp(item, "scanner") == 0) perms |= A7_APP_PERM_SCANNER;
            else if (strcmp(item, "ocr") == 0) perms |= A7_APP_PERM_OCR;
            else if (strcmp(item, "audio") == 0) perms |= A7_APP_PERM_AUDIO;
            else if (strcmp(item, "asr") == 0) perms |= A7_APP_PERM_ASR;
            else if (strcmp(item, "net") == 0) perms |= A7_APP_PERM_NET;
            json_skip_ws(&p);
            if (*p == ',') {
                p++;
                continue;
            }
            if (*p == ']') {
                p++;
                break;
            }
            return false;
        }
    } else {
        p++;
    }
    *out_perms = perms;
    *pp = p;
    return true;
}

bool a7_parse_app_manifest(const char *json_text, a7_app_manifest_t *out) {
    if (!json_text || !out) {
        return false;
    }

    memset(out, 0, sizeof(*out));
    out->color_hex = 0x8B5CF6u;
    out->api_version = 1;

    const char *p = json_text;
    json_skip_ws(&p);
    if (*p != '{') {
        return false;
    }
    p++;

    json_skip_ws(&p);
    if (*p != '}') {
        while (true) {
            char key[64];
            json_skip_ws(&p);
            if (!json_parse_string(&p, key, sizeof(key))) {
                return false;
            }
            json_skip_ws(&p);
            if (*p != ':') {
                return false;
            }
            p++;
            json_skip_ws(&p);

            if (strcmp(key, "id") == 0) {
                if (!json_parse_string(&p, out->id, sizeof(out->id))) {
                    return false;
                }
            } else if (strcmp(key, "name") == 0) {
                if (!json_parse_string(&p, out->name, sizeof(out->name))) {
                    return false;
                }
            } else if (strcmp(key, "version") == 0) {
                if (!json_parse_string(&p, out->version, sizeof(out->version))) {
                    return false;
                }
            } else if (strcmp(key, "author") == 0) {
                if (!json_parse_string(&p, out->author, sizeof(out->author))) {
                    return false;
                }
            } else if (strcmp(key, "description") == 0) {
                if (!json_parse_string(&p, out->description, sizeof(out->description))) {
                    return false;
                }
            } else if (strcmp(key, "exec") == 0) {
                if (!json_parse_string(&p, out->exec_path, sizeof(out->exec_path))) {
                    return false;
                }
            } else if (strcmp(key, "cwd") == 0) {
                if (!json_parse_string(&p, out->cwd, sizeof(out->cwd))) {
                    return false;
                }
            } else if (strcmp(key, "icon") == 0) {
                if (!json_parse_string(&p, out->icon, sizeof(out->icon))) {
                    return false;
                }
            } else if (strcmp(key, "color") == 0) {
                char cstr[16];
                if (!json_parse_string(&p, cstr, sizeof(cstr))) {
                    return false;
                }
                uint32_t col = 0;
                if (parse_hex_color(cstr, &col)) {
                    out->color_hex = col;
                }
            } else if (strcmp(key, "permissions") == 0) {
                if (!parse_permissions_array(&p, &out->permissions)) {
                    return false;
                }
            } else if (strcmp(key, "api_version") == 0) {
                errno = 0;
                char *endp = NULL;
                long av = strtol(p, &endp, 10);
                if (!endp || endp == p || errno == ERANGE || av < 1 || av > INT_MAX) {
                    return false;
                }
                out->api_version = (int)av;
                p = endp;
            } else {
                if (!json_skip_value(&p, 1)) {
                    return false;
                }
            }

            json_skip_ws(&p);
            if (*p == ',') {
                p++;
                continue;
            }
            if (*p == '}') {
                p++;
                break;
            }
            return false;
        }
    }

    if (out->id[0] == '\0' || out->name[0] == '\0' || out->exec_path[0] == '\0') {
        return false;
    }
    if (out->exec_path[0] != '/' || path_has_dotdot(out->exec_path)) {
        return false;
    }

    if (out->cwd[0] != '\0') {
        if (out->cwd[0] != '/' || path_has_dotdot(out->cwd)) {
            return false;
        }
    } else {
        const char *slash = strrchr(out->exec_path, '/');
        if (!slash || slash == out->exec_path) {
            copy_str_bounded(out->cwd, sizeof(out->cwd), "/", 1);
        } else {
            copy_str_bounded(out->cwd, sizeof(out->cwd), out->exec_path,
                             (size_t)(slash - out->exec_path));
        }
    }

    return true;
}

uint32_t a7_avb_ab_crc32(const uint8_t *data, unsigned int len) {
    uint32_t crc = 0xFFFFFFFFu;
    if (!data) {
        return 0;
    }
    for (unsigned int i = 0; i < len; i++) {
        crc ^= (uint32_t)data[i];
        for (int b = 0; b < 8; b++) {
            uint32_t mask = (uint32_t)(-(int32_t)(crc & 1u));
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

static uint32_t read_be32(const uint8_t p[4]) {
    return ((uint32_t)p[0] << 24) |
           ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  |
           ((uint32_t)p[3]);
}

static void write_be32(uint8_t p[4], uint32_t v) {
    p[0] = (uint8_t)((v >> 24) & 0xFFu);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8)  & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

bool a7_avb_ab_verify(const uint8_t buf[A7_AVB_AB_DATA_SIZE]) {
    if (!buf) {
        return false;
    }
    if (buf[0] != 0x00u || buf[1] != 'A' || buf[2] != 'B' || buf[3] != '0') {
        return false;
    }
    if (buf[4] != 1u) {
        return false;
    }
    uint32_t calc = a7_avb_ab_crc32(buf, 28u);
    uint32_t stored = read_be32(buf + 28);
    return calc == stored;
}

bool a7_avb_ab_set_active(uint8_t buf[A7_AVB_AB_DATA_SIZE], char slot) {
    if (!buf || (slot != 'a' && slot != 'b')) {
        return false;
    }
    if (!a7_avb_ab_verify(buf)) {
        return false;
    }

    if (slot == 'a') {
        buf[8]  = 15u; /* slot[0].priority */
        buf[9]  = 3u;  /* slot[0].tries_remaining */
        buf[10] = 0u;  /* slot[0].successful_boot */
        buf[12] = 14u; /* slot[1].priority */
        buf[13] = 3u;  /* slot[1].tries_remaining */
        buf[14] = 0u;  /* slot[1].successful_boot */
    } else {
        buf[8]  = 14u; /* slot[0].priority (keep Stock A bootable fallback) */
        buf[9]  = 3u;  /* slot[0].tries_remaining */
        buf[10] = 0u;  /* slot[0].successful_boot */
        buf[12] = 15u; /* slot[1].priority */
        buf[13] = 3u;  /* slot[1].tries_remaining */
        buf[14] = 0u;  /* slot[1].successful_boot */
    }

    uint32_t crc = a7_avb_ab_crc32(buf, 28u);
    write_be32(buf + 28, crc);
    return true;
}
