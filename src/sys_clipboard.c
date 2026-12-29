/*
 * A7-PenOS System Clipboard with Atomic JSON Persistence
 *
 * Pure C11, zero external dependencies, NO <ctype.h> (uClibc-safe).
 * Heap-allocates buffers > 4 KB; uses mkstemp + fchmod(0600) + rename
 * for crash-safe persistence to /tmp/a7os_clipboard.json (or custom path).
 */
#if !defined(_POSIX_C_SOURCE) && !defined(_GNU_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "a7os/clipboard.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define CLIP_MAX_FILE_BYTES (64u * 1024u)
#define CLIP_JSON_MAX_DEPTH 16

/* ---------------- Pure-C Character & UTF-8 Helpers (NO <ctype.h>) ---------------- */

static inline bool clip_is_ws(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static inline bool clip_is_digit(char c) {
    return c >= '0' && c <= '9';
}

static int clip_hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

static const char *clip_resolve_path(const char *path) {
    return (path && path[0] != '\0') ? path : A7_CLIP_DEFAULT_PATH;
}

static int64_t clip_now_sec(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) == 0) {
        return (int64_t)ts.tv_sec;
    }
    return (int64_t)time(NULL);
}

/* Copy UTF-8 string into dst[dst_sz] without splitting a multi-byte sequence. */
static void clip_copy_utf8(char *dst, size_t dst_sz, const char *src) {
    if (!dst || dst_sz == 0) return;
    dst[0] = '\0';
    if (!src) return;

    size_t max_bytes = dst_sz - 1u;
    size_t out_len = 0;
    const unsigned char *p = (const unsigned char *)src;

    while (*p != '\0') {
        unsigned char b0 = *p;
        size_t clen = 1u;
        if ((b0 & 0x80u) == 0u) {
            clen = 1u;
        } else if ((b0 & 0xE0u) == 0xC0u) {
            clen = 2u;
        } else if ((b0 & 0xF0u) == 0xE0u) {
            clen = 3u;
        } else if ((b0 & 0xF8u) == 0xF0u) {
            clen = 4u;
        }

        for (size_t k = 1u; k < clen; k++) {
            if (p[k] == '\0') {
                clen = k;
                break;
            }
        }

        if (out_len + clen > max_bytes) {
            break;
        }
        memcpy(dst + out_len, p, clen);
        out_len += clen;
        p += clen;
    }
    dst[out_len] = '\0';
}

/* Append a Unicode codepoint as UTF-8 into dst[dst_sz], updating *pos. */
static void clip_append_utf8_cp(char *dst, size_t dst_sz, size_t *pos, uint32_t cp) {
    if (!dst || dst_sz == 0 || !pos) return;
    char tmp[4];
    size_t n = 0;

    if (cp <= 0x7Fu) {
        tmp[0] = (char)cp;
        n = 1u;
    } else if (cp <= 0x7FFu) {
        tmp[0] = (char)(0xC0u | (cp >> 6));
        tmp[1] = (char)(0x80u | (cp & 0x3Fu));
        n = 2u;
    } else if (cp <= 0xFFFFu) {
        tmp[0] = (char)(0xE0u | (cp >> 12));
        tmp[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        tmp[2] = (char)(0x80u | (cp & 0x3Fu));
        n = 3u;
    } else if (cp <= 0x10FFFFu) {
        tmp[0] = (char)(0xF0u | (cp >> 18));
        tmp[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
        tmp[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        tmp[3] = (char)(0x80u | (cp & 0x3Fu));
        n = 4u;
    } else {
        return;
    }

    if (*pos + n < dst_sz) {
        memcpy(dst + *pos, tmp, n);
        *pos += n;
    }
}

/* ---------------- JSON Escaping & File I/O ---------------- */

static bool clip_write_json_string(FILE *fp, const char *s) {
    if (fputc('"', fp) == EOF) return false;
    if (s) {
        for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; p++) {
            unsigned char c = *p;
            int rc = 0;
            switch (c) {
            case '"':  rc = fputs("\\\"", fp); break;
            case '\\': rc = fputs("\\\\", fp); break;
            case '\b': rc = fputs("\\b", fp);  break;
            case '\f': rc = fputs("\\f", fp);  break;
            case '\n': rc = fputs("\\n", fp);  break;
            case '\r': rc = fputs("\\r", fp);  break;
            case '\t': rc = fputs("\\t", fp);  break;
            default:
                if (c < 0x20u) {
                    rc = fprintf(fp, "\\u%04x", (unsigned int)c);
                } else {
                    rc = fputc((int)c, fp);
                }
                break;
            }
            if (rc == EOF || rc < 0) return false;
        }
    }
    return fputc('"', fp) != EOF;
}

static char *clip_read_file(const char *path) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;

    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) {
        close(fd);
        return NULL;
    }
    if ((size_t)st.st_size > CLIP_MAX_FILE_BYTES) {
        close(fd);
        return NULL;
    }

    size_t sz = (size_t)st.st_size;
    char *buf = (char *)malloc(sz + 1u);
    if (!buf) {
        close(fd);
        return NULL;
    }

    size_t total = 0;
    while (total < sz) {
        ssize_t n = read(fd, buf + total, sz - total);
        if (n < 0) {
            if (errno == EINTR) continue;
            free(buf);
            close(fd);
            return NULL;
        }
        if (n == 0) break;
        total += (size_t)n;
    }
    close(fd);
    buf[total] = '\0';
    return buf;
}

static bool clip_save_atomic(const char *path, const a7_clip_item_t *items, size_t count) {
    size_t plen = strlen(path);
    char *tmp_path = (char *)malloc(plen + 16u);
    if (!tmp_path) return false;
    snprintf(tmp_path, plen + 16u, "%s.tmp.XXXXXX", path);

    int fd = mkstemp(tmp_path);
    if (fd < 0) {
        free(tmp_path);
        return false;
    }

    if (fchmod(fd, 0600) != 0) {
        close(fd);
        (void)unlink(tmp_path);
        free(tmp_path);
        return false;
    }

    FILE *fp = fdopen(fd, "wb");
    if (!fp) {
        close(fd);
        (void)unlink(tmp_path);
        free(tmp_path);
        return false;
    }

    bool ok = (fputs("{\n  \"version\": 1,\n  \"items\": [\n", fp) != EOF);
    for (size_t i = 0; ok && i < count; i++) {
        ok = ok && (fputs("    {\"text\": ", fp) != EOF);
        ok = ok && clip_write_json_string(fp, items[i].text);
        ok = ok && (fputs(", \"source\": ", fp) != EOF);
        ok = ok && clip_write_json_string(fp, items[i].source);
        ok = ok && (fprintf(fp, ", \"timestamp\": %lld}%s\n",
                            (long long)items[i].timestamp,
                            (i + 1u < count) ? "," : "") > 0);
    }
    ok = ok && (fputs("  ]\n}\n", fp) != EOF);

    if (ok && fflush(fp) != 0) {
        ok = false;
    }
    if (ok) {
        int out_fd = fileno(fp);
        if (out_fd >= 0) {
            (void)fsync(out_fd);
        }
    }
    if (fclose(fp) != 0) {
        ok = false;
    }

    if (!ok) {
        (void)unlink(tmp_path);
        free(tmp_path);
        return false;
    }

    if (rename(tmp_path, path) != 0) {
        (void)unlink(tmp_path);
        free(tmp_path);
        return false;
    }

    free(tmp_path);
    return true;
}

/* ---------------- Minimal RFC 8259 JSON Reader ---------------- */

static const char *json_skip_ws(const char *p) {
    while (p && *p != '\0' && clip_is_ws(*p)) {
        p++;
    }
    return p;
}

static bool json_parse_hex4(const char *p, uint32_t *out) {
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        int d = clip_hex_val(p[i]);
        if (d < 0) return false;
        v = (v << 4) | (uint32_t)d;
    }
    *out = v;
    return true;
}

/* Parse a JSON string starting at '"'. Writes unescaped UTF-8 to out (if non-NULL).
 * Returns pointer to character immediately after closing '"', or NULL on error.
 */
static const char *json_parse_string(const char *p, char *out, size_t out_sz) {
    if (!p || *p != '"') return NULL;
    p++;

    size_t pos = 0;
    if (out && out_sz > 0) out[0] = '\0';

    while (*p != '\0') {
        unsigned char c = (unsigned char)*p++;
        if (c == '"') {
            if (out && out_sz > 0) out[pos] = '\0';
            return p;
        }
        if (c == '\\') {
            char esc = *p++;
            if (esc == '\0') return NULL;
            switch (esc) {
            case '"':  if (out && pos + 1u < out_sz) out[pos++] = '"';  break;
            case '\\': if (out && pos + 1u < out_sz) out[pos++] = '\\'; break;
            case '/':  if (out && pos + 1u < out_sz) out[pos++] = '/';  break;
            case 'b':  if (out && pos + 1u < out_sz) out[pos++] = '\b'; break;
            case 'f':  if (out && pos + 1u < out_sz) out[pos++] = '\f'; break;
            case 'n':  if (out && pos + 1u < out_sz) out[pos++] = '\n'; break;
            case 'r':  if (out && pos + 1u < out_sz) out[pos++] = '\r'; break;
            case 't':  if (out && pos + 1u < out_sz) out[pos++] = '\t'; break;
            case 'u': {
                uint32_t cp = 0;
                if (!json_parse_hex4(p, &cp)) return NULL;
                p += 4;
                if (cp >= 0xD800u && cp <= 0xDBFFu && p[0] == '\\' && p[1] == 'u') {
                    uint32_t lo = 0;
                    if (json_parse_hex4(p + 2, &lo) && lo >= 0xDC00u && lo <= 0xDFFFu) {
                        cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
                        p += 6;
                    }
                }
                if (out && out_sz > 0) {
                    clip_append_utf8_cp(out, out_sz, &pos, cp);
                }
                break;
            }
            default:
                return NULL;
            }
        } else if (c < 0x20u) {
            return NULL;
        } else {
            if (out && out_sz > 0) {
                /* Preserve UTF-8 integrity when approaching buffer end */
                size_t clen = 1u;
                if ((c & 0x80u) == 0u) clen = 1u;
                else if ((c & 0xE0u) == 0xC0u) clen = 2u;
                else if ((c & 0xF0u) == 0xE0u) clen = 3u;
                else if ((c & 0xF8u) == 0xF0u) clen = 4u;

                if (clen == 1u) {
                    if (pos + 1u < out_sz) out[pos++] = (char)c;
                } else {
                    size_t avail = 1u;
                    while (avail < clen && ((unsigned char)p[avail - 1u] & 0xC0u) == 0x80u) {
                        avail++;
                    }
                    if (pos + avail < out_sz) {
                        out[pos++] = (char)c;
                        for (size_t k = 1u; k < avail; k++) {
                            out[pos++] = *p++;
                        }
                    } else {
                        p += (avail - 1u);
                    }
                }
            }
        }
    }
    return NULL;
}

static const char *json_parse_int64(const char *p, int64_t *out) {
    if (!p) return NULL;
    bool neg = false;
    if (*p == '-') {
        neg = true;
        p++;
    }
    if (!clip_is_digit(*p)) return NULL;

    uint64_t acc = 0;
    while (clip_is_digit(*p)) {
        acc = acc * 10ULL + (uint64_t)(*p - '0');
        p++;
    }
    if (out) {
        *out = neg ? -(int64_t)acc : (int64_t)acc;
    }
    return p;
}

static const char *json_skip_value(const char *p, int depth) {
    if (!p || depth > CLIP_JSON_MAX_DEPTH) return NULL;
    p = json_skip_ws(p);
    if (*p == '"') {
        return json_parse_string(p, NULL, 0);
    }
    if (*p == '{') {
        p = json_skip_ws(p + 1);
        if (*p == '}') return p + 1;
        for (;;) {
            p = json_parse_string(p, NULL, 0);
            if (!p) return NULL;
            p = json_skip_ws(p);
            if (*p != ':') return NULL;
            p = json_skip_value(p + 1, depth + 1);
            if (!p) return NULL;
            p = json_skip_ws(p);
            if (*p == ',') {
                p = json_skip_ws(p + 1);
                continue;
            }
            if (*p == '}') return p + 1;
            return NULL;
        }
    }
    if (*p == '[') {
        p = json_skip_ws(p + 1);
        if (*p == ']') return p + 1;
        for (;;) {
            p = json_skip_value(p, depth + 1);
            if (!p) return NULL;
            p = json_skip_ws(p);
            if (*p == ',') {
                p = json_skip_ws(p + 1);
                continue;
            }
            if (*p == ']') return p + 1;
            return NULL;
        }
    }
    if (strncmp(p, "true", 4) == 0)  return p + 4;
    if (strncmp(p, "false", 5) == 0) return p + 5;
    if (strncmp(p, "null", 4) == 0)  return p + 4;
    if (*p == '-' || clip_is_digit(*p)) {
        if (*p == '-') p++;
        if (!clip_is_digit(*p)) return NULL;
        while (clip_is_digit(*p)) p++;
        if (*p == '.') {
            p++;
            if (!clip_is_digit(*p)) return NULL;
            while (clip_is_digit(*p)) p++;
        }
        if (*p == 'e' || *p == 'E') {
            p++;
            if (*p == '+' || *p == '-') p++;
            if (!clip_is_digit(*p)) return NULL;
            while (clip_is_digit(*p)) p++;
        }
        return p;
    }
    return NULL;
}

static const char *json_parse_item(const char *p, a7_clip_item_t *item, bool *valid) {
    memset(item, 0, sizeof(*item));
    *valid = false;

    p = json_skip_ws(p);
    if (*p != '{') return NULL;
    p = json_skip_ws(p + 1);
    if (*p == '}') return p + 1;

    for (;;) {
        char key[32];
        p = json_parse_string(p, key, sizeof(key));
        if (!p) return NULL;
        p = json_skip_ws(p);
        if (*p != ':') return NULL;
        p = json_skip_ws(p + 1);

        if (strcmp(key, "text") == 0) {
            p = json_parse_string(p, item->text, sizeof(item->text));
            if (!p) return NULL;
        } else if (strcmp(key, "source") == 0) {
            p = json_parse_string(p, item->source, sizeof(item->source));
            if (!p) return NULL;
        } else if (strcmp(key, "timestamp") == 0) {
            p = json_parse_int64(p, &item->timestamp);
            if (!p) return NULL;
        } else {
            p = json_skip_value(p, 1);
            if (!p) return NULL;
        }

        p = json_skip_ws(p);
        if (*p == ',') {
            p = json_skip_ws(p + 1);
            continue;
        }
        if (*p == '}') {
            *valid = (item->text[0] != '\0');
            return p + 1;
        }
        return NULL;
    }
}

static size_t clip_load_items(const char *path, a7_clip_item_t *items, size_t max_items) {
    char *buf = clip_read_file(path);
    if (!buf) return 0;

    size_t count = 0;
    const char *p = json_skip_ws(buf);
    if (*p != '{') {
        free(buf);
        return 0;
    }
    p = json_skip_ws(p + 1);

    while (*p != '\0' && *p != '}') {
        char key[32];
        p = json_parse_string(p, key, sizeof(key));
        if (!p) break;
        p = json_skip_ws(p);
        if (*p != ':') break;
        p = json_skip_ws(p + 1);

        if (strcmp(key, "items") == 0 && *p == '[') {
            p = json_skip_ws(p + 1);
            while (*p != '\0' && *p != ']') {
                a7_clip_item_t tmp;
                bool valid = false;
                p = json_parse_item(p, &tmp, &valid);
                if (!p) {
                    free(buf);
                    return count;
                }
                if (valid && count < max_items) {
                    items[count++] = tmp;
                }
                p = json_skip_ws(p);
                if (*p == ',') {
                    p = json_skip_ws(p + 1);
                    continue;
                }
                if (*p == ']') {
                    p++;
                    break;
                }
                free(buf);
                return count;
            }
        } else {
            p = json_skip_value(p, 1);
            if (!p) break;
        }

        p = json_skip_ws(p);
        if (*p == ',') {
            p = json_skip_ws(p + 1);
            continue;
        }
        break;
    }

    free(buf);
    return count;
}

/* ---------------- Public API ---------------- */

bool a7_clip_set_at(const char *path, const char *text, const char *source) {
    if (!text || text[0] == '\0') return false;
    const char *target = clip_resolve_path(path);

    a7_clip_item_t *items = (a7_clip_item_t *)calloc(A7_CLIP_MAX_ITEMS, sizeof(*items));
    if (!items) return false;

    size_t count = clip_load_items(target, items, A7_CLIP_MAX_ITEMS);

    a7_clip_item_t entry;
    memset(&entry, 0, sizeof(entry));
    clip_copy_utf8(entry.text, sizeof(entry.text), text);
    if (entry.text[0] == '\0') {
        free(items);
        return false;
    }
    clip_copy_utf8(entry.source, sizeof(entry.source), source ? source : "");
    entry.timestamp = clip_now_sec();

    /* Deduplicate: if text already exists, remove old slot before promoting to index 0. */
    size_t existing = count;
    for (size_t i = 0; i < count; i++) {
        if (strcmp(items[i].text, entry.text) == 0) {
            existing = i;
            break;
        }
    }

    if (existing < count) {
        if (existing > 0) {
            memmove(&items[1], &items[0], existing * sizeof(items[0]));
        }
        items[0] = entry;
    } else {
        size_t keep = (count < A7_CLIP_MAX_ITEMS) ? count : (A7_CLIP_MAX_ITEMS - 1u);
        if (keep > 0) {
            memmove(&items[1], &items[0], keep * sizeof(items[0]));
        }
        items[0] = entry;
        count = keep + 1u;
    }

    bool ok = clip_save_atomic(target, items, count);
    free(items);
    return ok;
}

bool a7_clip_get_at(const char *path, char *out_text, size_t out_sz) {
    if (!out_text || out_sz == 0) return false;
    out_text[0] = '\0';

    a7_clip_item_t first;
    if (a7_clip_history_at(path, &first, 1u) == 0 || first.text[0] == '\0') {
        return false;
    }
    clip_copy_utf8(out_text, out_sz, first.text);
    return out_text[0] != '\0';
}

size_t a7_clip_history_at(const char *path, a7_clip_item_t *out, size_t max_out) {
    if (!out || max_out == 0) return 0;
    const char *target = clip_resolve_path(path);

    size_t cap = (max_out < A7_CLIP_MAX_ITEMS) ? max_out : A7_CLIP_MAX_ITEMS;
    a7_clip_item_t *items = (a7_clip_item_t *)calloc(cap, sizeof(*items));
    if (!items) return 0;

    size_t count = clip_load_items(target, items, cap);
    if (count > 0) {
        memcpy(out, items, count * sizeof(*items));
    }
    free(items);
    return count;
}

bool a7_clip_clear_at(const char *path) {
    const char *target = clip_resolve_path(path);
    struct stat st;
    if (stat(target, &st) != 0 && errno == ENOENT) {
        return true;
    }
    return clip_save_atomic(target, NULL, 0);
}

bool a7_clip_set(const char *text, const char *source) {
    return a7_clip_set_at(A7_CLIP_DEFAULT_PATH, text, source);
}

bool a7_clip_get(char *out_text, size_t out_sz) {
    return a7_clip_get_at(A7_CLIP_DEFAULT_PATH, out_text, out_sz);
}

size_t a7_clip_history(a7_clip_item_t *out, size_t max_out) {
    return a7_clip_history_at(A7_CLIP_DEFAULT_PATH, out, max_out);
}

bool a7_clip_clear(void) {
    return a7_clip_clear_at(A7_CLIP_DEFAULT_PATH);
}
