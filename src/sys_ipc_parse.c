#include "sys_ipc_parse.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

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
    if (strncmp(p, "true", 4) == 0) {
        *out_val = 1;
        *pp = p + 4;
        return true;
    }
    if (strncmp(p, "false", 5) == 0) {
        *out_val = 0;
        *pp = p + 5;
        return true;
    }
    if (*p != '-' && !ascii_isdigit((unsigned char)*p)) {
        return false;
    }
    char *endp = NULL;
    long v = strtol(p, &endp, 10);
    if (!endp || endp == p) {
        return false;
    }
    if (v > (long)INT_MAX) v = (long)INT_MAX;
    if (v < (long)INT_MIN) v = (long)INT_MIN;
    *out_val = (int)v;
    *pp = endp;
    return true;
}

static bool skip_jval(const char **pp) {
    skip_ws(pp);
    const char *p = *pp;
    if (*p == '"') {
        return parse_jstr(pp, NULL, 0);
    }
    if (*p == '-' || ascii_isdigit((unsigned char)*p)) {
        int dummy = 0;
        return parse_jint(pp, &dummy);
    }
    if (strncmp(p, "true", 4) == 0) { *pp = p + 4; return true; }
    if (strncmp(p, "false", 5) == 0) { *pp = p + 5; return true; }
    if (strncmp(p, "null", 4) == 0) { *pp = p + 4; return true; }
    return false;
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
