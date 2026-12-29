#include "sys_ipc_parse.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

static bool is_ipc_ws(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static bool is_ipc_delim(unsigned char c) {
    return c == '\0' || is_ipc_ws(c) || c == ',' || c == '}' || c == ']';
}

static int ipc_hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

static bool ipc_parse_hex4(const char *p, unsigned int *out) {
    unsigned int v = 0;
    for (int i = 0; i < 4; i++) {
        int h = ipc_hex_val(p[i]);
        if (h < 0) return false;
        v = (v << 4) | (unsigned int)h;
    }
    *out = v;
    return true;
}

static void ipc_append_utf8(unsigned int cp, char *out, size_t out_sz, size_t *pos) {
    if (!out || out_sz == 0) return;
    char u[4];
    size_t n = 0;
    if (cp <= 0x7Fu) {
        u[0] = (char)cp;
        n = 1;
    } else if (cp <= 0x7FFu) {
        u[0] = (char)(0xC0u | (cp >> 6));
        u[1] = (char)(0x80u | (cp & 0x3Fu));
        n = 2;
    } else if (cp <= 0xFFFFu) {
        u[0] = (char)(0xE0u | (cp >> 12));
        u[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        u[2] = (char)(0x80u | (cp & 0x3Fu));
        n = 3;
    } else if (cp <= 0x10FFFFu) {
        u[0] = (char)(0xF0u | (cp >> 18));
        u[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
        u[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        u[3] = (char)(0x80u | (cp & 0x3Fu));
        n = 4;
    } else {
        return;
    }
    if (*pos + n < out_sz) {
        memcpy(out + *pos, u, n);
        *pos += n;
    }
}

static bool ascii_isdigit(unsigned char c) {
    return c >= '0' && c <= '9';
}

static void skip_ws(const char **pp) {
    const char *p = *pp;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
        p++;
    }
    *pp = p;
}

static bool parse_jstr(const char **pp, char *out, size_t out_sz) {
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
        char ch = *p++;
        if (ch == '\\') {
            char esc = *p;
            if (esc == '\0') {
                return false;
            }
            p++;
            switch (esc) {
            case '"':  ch = '"';  break;
            case '\\': ch = '\\'; break;
            case '/':  ch = '/';  break;
            case 'n':  ch = '\n'; break;
            case 'r':  ch = '\r'; break;
            case 't':  ch = '\t'; break;
            case 'b':  ch = '\b'; break;
            case 'f':  ch = '\f'; break;
            case 'u': {
                unsigned int cp = 0;
                if (!ipc_parse_hex4(p, &cp)) {
                    return false;
                }
                p += 4;
                if (cp >= 0xD800u && cp <= 0xDBFFu) {
                    if (p[0] == '\\' && p[1] == 'u') {
                        unsigned int lo = 0;
                        if (ipc_parse_hex4(p + 2, &lo) && lo >= 0xDC00u && lo <= 0xDFFFu) {
                            cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
                            p += 6;
                            ipc_append_utf8(cp, out, out_sz, &pos);
                        }
                    }
                    /* Ignore lone high surrogate */
                } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                    /* Ignore lone low surrogate */
                } else {
                    ipc_append_utf8(cp, out, out_sz, &pos);
                }
                continue;
            }
            default:   ch = esc;  break;
            }
        }
        if (out && pos + 1 < out_sz) {
            out[pos++] = ch;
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

static bool parse_jint(const char **pp, int *out_val) {
    const char *p = *pp;
    if (strncmp(p, "true", 4) == 0 && is_ipc_delim((unsigned char)p[4])) {
        *out_val = 1;
        *pp = p + 4;
        return true;
    }
    if (strncmp(p, "false", 5) == 0 && is_ipc_delim((unsigned char)p[5])) {
        *out_val = 0;
        *pp = p + 5;
        return true;
    }
    if (*p != '-' && !ascii_isdigit((unsigned char)*p)) {
        return false;
    }
    errno = 0;
    char *endp = NULL;
    long v = strtol(p, &endp, 10);
    if (!endp || endp == p) {
        return false;
    }
    if (errno == ERANGE || v > INT_MAX) {
        v = (p[0] == '-') ? INT_MIN : INT_MAX;
    } else if (v < INT_MIN) {
        v = INT_MIN;
    }
    *out_val = (int)v;
    *pp = endp;
    return true;
}

static bool skip_jval_depth(const char **pp, int depth) {
    if (depth > 12) {
        return false;
    }
    skip_ws(pp);
    const char *p = *pp;
    if (*p == '"') {
        return parse_jstr(pp, NULL, 0);
    }
    if (*p == '{') {
        p++;
        *pp = p;
        skip_ws(pp);
        if (**pp == '}') { (*pp)++; return true; }
        for (;;) {
            skip_ws(pp);
            if (!parse_jstr(pp, NULL, 0)) return false;
            skip_ws(pp);
            if (**pp != ':') return false;
            (*pp)++;
            if (!skip_jval_depth(pp, depth + 1)) return false;
            skip_ws(pp);
            if (**pp == ',') { (*pp)++; continue; }
            if (**pp == '}') { (*pp)++; return true; }
            return false;
        }
    }
    if (*p == '[') {
        p++;
        *pp = p;
        skip_ws(pp);
        if (**pp == ']') { (*pp)++; return true; }
        for (;;) {
            if (!skip_jval_depth(pp, depth + 1)) return false;
            skip_ws(pp);
            if (**pp == ',') { (*pp)++; continue; }
            if (**pp == ']') { (*pp)++; return true; }
            return false;
        }
    }
    if (*p == '-' || ascii_isdigit((unsigned char)*p)) {
        int dummy = 0;
        return parse_jint(pp, &dummy);
    }
    if (strncmp(p, "true", 4) == 0 && is_ipc_delim((unsigned char)p[4])) { *pp = p + 4; return true; }
    if (strncmp(p, "false", 5) == 0 && is_ipc_delim((unsigned char)p[5])) { *pp = p + 5; return true; }
    if (strncmp(p, "null", 4) == 0 && is_ipc_delim((unsigned char)p[4])) { *pp = p + 4; return true; }
    return false;
}

static bool skip_jval(const char **pp) {
    return skip_jval_depth(pp, 0);
}

bool a7_ipc_parse_request(const char *line, a7_ipc_req_t *out) {
    if (!line || !out) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    const char *p = line;
    skip_ws(&p);
    if (*p != '{') {
        return false;
    }
    p++;
    skip_ws(&p);
    if (*p == '}') {
        return false;
    }

    for (;;) {
        char key[32];
        skip_ws(&p);
        if (!parse_jstr(&p, key, sizeof(key))) {
            return false;
        }
        skip_ws(&p);
        if (*p != ':') {
            return false;
        }
        p++;
        skip_ws(&p);

        if (strcmp(key, "cmd") == 0) {
            if (!parse_jstr(&p, out->cmd, sizeof(out->cmd))) return false;
        } else if (strcmp(key, "text") == 0) {
            if (!parse_jstr(&p, out->text, sizeof(out->text))) return false;
        } else if (strcmp(key, "path") == 0) {
            if (!parse_jstr(&p, out->path, sizeof(out->path))) return false;
        } else if (strcmp(key, "page") == 0) {
            if (!parse_jstr(&p, out->page, sizeof(out->page))) return false;
        } else if (strcmp(key, "id") == 0) {
            if (!parse_jstr(&p, out->id, sizeof(out->id))) return false;
        } else if (strcmp(key, "title") == 0) {
            if (!parse_jstr(&p, out->title, sizeof(out->title))) return false;
        } else if (strcmp(key, "body") == 0) {
            if (!parse_jstr(&p, out->body, sizeof(out->body))) return false;
        } else if (strcmp(key, "source") == 0 || strcmp(key, "app") == 0) {
            if (!parse_jstr(&p, out->source, sizeof(out->source))) return false;
        } else if (strcmp(key, "level") == 0) {
            if (*p == '"') {
                char lbuf[16];
                if (!parse_jstr(&p, lbuf, sizeof(lbuf))) return false;
                if (strcmp(lbuf, "warn") == 0 || strcmp(lbuf, "WARN") == 0) {
                    out->level = 1;
                } else if (strcmp(lbuf, "err") == 0 || strcmp(lbuf, "error") == 0 ||
                           strcmp(lbuf, "ERR") == 0 || strcmp(lbuf, "ERROR") == 0) {
                    out->level = 2;
                } else {
                    out->level = 0;
                }
                out->has_level = true;
            } else {
                if (!parse_jint(&p, &out->level)) return false;
                out->has_level = true;
            }
        } else if (strcmp(key, "val") == 0) {
            if (!parse_jint(&p, &out->val)) return false;
            out->has_val = true;
        } else if (strcmp(key, "ms") == 0) {
            if (!parse_jint(&p, &out->ms)) return false;
            out->has_ms = true;
        } else if (strcmp(key, "freq") == 0) {
            if (!parse_jint(&p, &out->freq)) return false;
            out->has_freq = true;
        } else if (strcmp(key, "led") == 0) {
            if (!parse_jint(&p, &out->led)) return false;
            out->has_led = true;
        } else if (strcmp(key, "open") == 0) {
            int bv = 0;
            if (!parse_jint(&p, &bv)) return false;
            out->has_open = true;
            out->open_flag = (bv != 0);
        } else {
            if (!skip_jval(&p)) return false;
        }

        skip_ws(&p);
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

    skip_ws(&p);
    if (*p != '\0') {
        return false;
    }
    return out->cmd[0] != '\0';
}

bool a7_ipc_is_safe_output_path(const char *path) {
    if (!path || path[0] != '/') {
        return false;
    }
    bool allowed_prefix = (strncmp(path, "/tmp/", 5) == 0) ||
                          (strncmp(path, "/userdisk/", 10) == 0);
    if (!allowed_prefix) {
        return false;
    }
    const char *p = path;
    while (*p != '\0') {
        while (*p == '/') p++;
        const char *seg = p;
        while (*p != '\0' && *p != '/') p++;
        if ((size_t)(p - seg) == 2 && seg[0] == '.' && seg[1] == '.') {
            return false;
        }
    }
    return true;
}

void a7_json_escape(const char *src, char *dst, size_t dst_sz) {
    if (!dst || dst_sz == 0) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t out = 0;
    for (const char *p = src; *p != '\0' && out + 2 < dst_sz; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == '"' || c == '\\') {
            if (out + 3 >= dst_sz) break;
            dst[out++] = '\\';
            dst[out++] = (char)c;
        } else if (c == '\n') {
            if (out + 3 >= dst_sz) break;
            dst[out++] = '\\';
            dst[out++] = 'n';
        } else if (c == '\r') {
            if (out + 3 >= dst_sz) break;
            dst[out++] = '\\';
            dst[out++] = 'r';
        } else if (c == '\t') {
            if (out + 3 >= dst_sz) break;
            dst[out++] = '\\';
            dst[out++] = 't';
        } else if (c >= 0x20u) {
            dst[out++] = (char)c;
        }
    }
    dst[out] = '\0';
}
