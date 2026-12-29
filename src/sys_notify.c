/*
 * A7-PenOS System Notification Bus (Pure C11)
 *
 * Strictly zero <ctype.h> usage (uClibc-ng safe).
 * Heap-allocates store and JSON I/O buffers (no >4KB stack buffers).
 * Atomic 0600 JSON persistence via mkstemp + fchmod(0600) + fsync + rename.
 */
#if !defined(_POSIX_C_SOURCE) && !defined(_GNU_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "a7os/notify.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define NOTIFY_MAX_FILE_BYTES (128u * 1024u)
#define NOTIFY_JSON_MAX_DEPTH 16

typedef struct {
    uint32_t         next_id;
    size_t           count;
    a7_notify_item_t items[A7_NOTIFY_MAX_ITEMS];
} notify_store_t;

typedef struct {
    char  *data;
    size_t len;
    size_t cap;
} notify_strbuf_t;

/* ---------------- Pure-C ASCII / UTF-8 Helpers (NO <ctype.h>) ---------------- */

static inline bool notify_is_ws(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static inline bool notify_is_digit(char c) {
    return c >= '0' && c <= '9';
}

static int notify_hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

static const char *notify_resolve_path(const char *path) {
    return (path && path[0] != '\0') ? path : A7_NOTIFY_DEFAULT_PATH;
}

/* Copy UTF-8 string safely, truncating on a valid UTF-8 codepoint boundary. */
static void notify_copy_utf8(char *dst, size_t dst_sz, const char *src) {
    if (!dst || dst_sz == 0u) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t n = strlen(src);
    if (n < dst_sz) {
        memcpy(dst, src, n + 1u);
        return;
    }
    size_t cut = dst_sz - 1u;
    /* Back up past any UTF-8 continuation bytes (10xxxxxx) */
    while (cut > 0u && (((unsigned char)src[cut] & 0xC0u) == 0x80u)) {
        cut--;
    }
    /* Verify whether the leading byte at `cut` would be incomplete */
    if (cut > 0u) {
        /* Nothing left to check after cut; `cut` itself is the start of the
         * codepoint that crossed dst_sz - 1, so cutting at `cut` drops only
         * that incomplete codepoint. */
    }
    memcpy(dst, src, cut);
    dst[cut] = '\0';
}

static a7_notify_level_t notify_clamp_level(int v) {
    if (v == (int)A7_NOTIFY_WARN) return A7_NOTIFY_WARN;
    if (v == (int)A7_NOTIFY_ERR)  return A7_NOTIFY_ERR;
    return A7_NOTIFY_INFO;
}

static bool notify_ensure_dir_recursive(const char *dir_path) {
    if (!dir_path || dir_path[0] == '\0') return false;
    size_t len = strlen(dir_path);
    char *tmp = (char *)malloc(len + 1u);
    if (!tmp) return false;
    memcpy(tmp, dir_path, len + 1u);

    while (len > 1u && tmp[len - 1u] == '/') {
        tmp[--len] = '\0';
    }
    for (char *p = tmp + 1; *p != '\0'; p++) {
        if (*p == '/') {
            *p = '\0';
            (void)mkdir(tmp, 0755);
            *p = '/';
        }
    }
    bool ok = (mkdir(tmp, 0755) == 0 || errno == EEXIST);
    free(tmp);
    return ok;
}

static bool notify_ensure_parent_dir(const char *file_path) {
    const char *slash = strrchr(file_path, '/');
    if (!slash || slash == file_path) return true;
    size_t dir_len = (size_t)(slash - file_path);
    char *dir = (char *)malloc(dir_len + 1u);
    if (!dir) return false;
    memcpy(dir, file_path, dir_len);
    dir[dir_len] = '\0';
    bool ok = notify_ensure_dir_recursive(dir);
    free(dir);
    return ok;
}

/* ---------------- Dynamic Heap String Buffer ---------------- */

static bool sb_reserve(notify_strbuf_t *sb, size_t extra) {
    if (extra > SIZE_MAX - sb->len - 1u) return false;
    size_t need = sb->len + extra + 1u;
    if (need <= sb->cap) return true;
    size_t new_cap = (sb->cap == 0u) ? 2048u : sb->cap;
    while (new_cap < need) {
        if (new_cap > SIZE_MAX / 2u) {
            new_cap = need;
            break;
        }
        new_cap *= 2u;
    }
    char *nb = (char *)realloc(sb->data, new_cap);
    if (!nb) return false;
    sb->data = nb;
    sb->cap = new_cap;
    return true;
}

static bool sb_append_mem(notify_strbuf_t *sb, const char *s, size_t n) {
    if (!sb_reserve(sb, n)) return false;
    if (n > 0u) memcpy(sb->data + sb->len, s, n);
    sb->len += n;
    sb->data[sb->len] = '\0';
    return true;
}

static bool sb_append_str(notify_strbuf_t *sb, const char *s) {
    return sb_append_mem(sb, s, strlen(s));
}

static bool sb_append_char(notify_strbuf_t *sb, char c) {
    return sb_append_mem(sb, &c, 1u);
}

static bool sb_append_json_string(notify_strbuf_t *sb, const char *s) {
    if (!sb_append_char(sb, '"')) return false;
    if (s) {
        for (const unsigned char *p = (const unsigned char *)s; *p != 0u; p++) {
            unsigned char c = *p;
            bool ok = true;
            switch (c) {
            case '"':  ok = sb_append_mem(sb, "\\\"", 2u); break;
            case '\\': ok = sb_append_mem(sb, "\\\\", 2u); break;
            case '\b': ok = sb_append_mem(sb, "\\b",  2u); break;
            case '\f': ok = sb_append_mem(sb, "\\f",  2u); break;
            case '\n': ok = sb_append_mem(sb, "\\n",  2u); break;
            case '\r': ok = sb_append_mem(sb, "\\r",  2u); break;
            case '\t': ok = sb_append_mem(sb, "\\t",  2u); break;
            default:
                if (c < 0x20u) {
                    char esc[8];
                    int n = snprintf(esc, sizeof(esc), "\\u%04x", (unsigned)c);
                    if (n < 0) return false;
                    ok = sb_append_mem(sb, esc, (size_t)n);
                } else {
                    ok = sb_append_char(sb, (char)c);
                }
                break;
            }
            if (!ok) return false;
        }
    }
    return sb_append_char(sb, '"');
}

/* ---------------- Pure-C RFC 8259 JSON Parser (NO <ctype.h>) ---------------- */

static const char *json_skip_ws(const char *p) {
    if (!p) return NULL;
    while (*p != '\0' && notify_is_ws(*p)) p++;
    return p;
}

static void append_utf8_cp(uint32_t cp, char *out, size_t out_sz, size_t *pos) {
    if (!out || out_sz == 0u) return;
    char buf[4];
    size_t n = 0u;
    if (cp <= 0x7Fu) {
        buf[0] = (char)cp;
        n = 1u;
    } else if (cp <= 0x7FFu) {
        buf[0] = (char)(0xC0u | (cp >> 6));
        buf[1] = (char)(0x80u | (cp & 0x3Fu));
        n = 2u;
    } else if (cp <= 0xFFFFu) {
        buf[0] = (char)(0xE0u | (cp >> 12));
        buf[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        buf[2] = (char)(0x80u | (cp & 0x3Fu));
        n = 3u;
    } else if (cp <= 0x10FFFFu) {
        buf[0] = (char)(0xF0u | (cp >> 18));
        buf[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
        buf[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        buf[3] = (char)(0x80u | (cp & 0x3Fu));
        n = 4u;
    }
    if (*pos + n < out_sz) {
        memcpy(out + *pos, buf, n);
        *pos += n;
    }
}

static const char *json_parse_hex4(const char *p, uint32_t *out_val) {
    uint32_t v = 0u;
    for (int k = 0; k < 4; k++) {
        int hv = notify_hex_val(p[k]);
        if (hv < 0) return NULL;
        v = (v << 4) | (uint32_t)hv;
    }
    *out_val = v;
    return p + 4;
}

static const char *json_parse_string(const char *p, char *out, size_t out_sz) {
    p = json_skip_ws(p);
    if (!p || *p != '"') return NULL;
    p++;
    size_t pos = 0u;
    if (out && out_sz > 0u) out[0] = '\0';

    while (*p != '\0') {
        char c = *p++;
        if (c == '"') {
            if (out && out_sz > 0u) out[pos] = '\0';
            return p;
        }
        if (c == '\\') {
            if (*p == '\0') return NULL;
            char esc = *p++;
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
                uint32_t cp = 0u;
                p = json_parse_hex4(p, &cp);
                if (!p) return NULL;
                /* Handle UTF-16 surrogate pair */
                if (cp >= 0xD800u && cp <= 0xDBFFu && p[0] == '\\' && p[1] == 'u') {
                    uint32_t low = 0u;
                    const char *p2 = json_parse_hex4(p + 2, &low);
                    if (p2 && low >= 0xDC00u && low <= 0xDFFFu) {
                        cp = 0x10000u + (((cp - 0xD800u) << 10) | (low - 0xDC00u));
                        p = p2;
                    }
                }
                append_utf8_cp(cp, out, out_sz, &pos);
                break;
            }
            default:
                return NULL;
            }
        } else {
            if ((unsigned char)c < 0x20u) return NULL;
            if (out && pos + 1u < out_sz) out[pos++] = c;
        }
    }
    return NULL;
}

static const char *json_parse_i64(const char *p, int64_t *out_val) {
    p = json_skip_ws(p);
    if (!p) return NULL;
    bool neg = false;
    if (*p == '-') {
        neg = true;
        p++;
    }
    if (!notify_is_digit(*p)) return NULL;
    uint64_t mag = 0u;
    while (notify_is_digit(*p)) {
        uint64_t d = (uint64_t)(*p - '0');
        if (mag <= (UINT64_MAX - d) / 10u) {
            mag = mag * 10u + d;
        }
        p++;
    }
    if (*p == '.') {
        p++;
        if (!notify_is_digit(*p)) return NULL;
        while (notify_is_digit(*p)) p++;
    }
    if (*p == 'e' || *p == 'E') {
        p++;
        if (*p == '+' || *p == '-') p++;
        if (!notify_is_digit(*p)) return NULL;
        while (notify_is_digit(*p)) p++;
    }
    if (out_val) {
        if (neg) {
            if (mag >= (uint64_t)INT64_MAX + 1u) {
                *out_val = INT64_MIN;
            } else {
                *out_val = -(int64_t)mag;
            }
        } else {
            *out_val = (mag > (uint64_t)INT64_MAX) ? INT64_MAX : (int64_t)mag;
        }
    }
    return p;
}

static const char *json_parse_u32(const char *p, uint32_t *out_val) {
    int64_t v = 0;
    p = json_parse_i64(p, &v);
    if (!p) return NULL;
    if (out_val) {
        if (v < 0) *out_val = 0u;
        else if (v > (int64_t)UINT32_MAX) *out_val = UINT32_MAX;
        else *out_val = (uint32_t)v;
    }
    return p;
}

static const char *json_parse_bool(const char *p, bool *out_val) {
    p = json_skip_ws(p);
    if (!p) return NULL;
    if (strncmp(p, "true", 4u) == 0) {
        if (out_val) *out_val = true;
        return p + 4;
    }
    if (strncmp(p, "false", 5u) == 0) {
        if (out_val) *out_val = false;
        return p + 5;
    }
    int64_t v = 0;
    const char *np = json_parse_i64(p, &v);
    if (np) {
        if (out_val) *out_val = (v != 0);
        return np;
    }
    return NULL;
}

static const char *json_skip_value(const char *p, int depth) {
    if (!p || depth > NOTIFY_JSON_MAX_DEPTH) return NULL;
    p = json_skip_ws(p);
    if (!p || *p == '\0') return NULL;

    if (*p == '"') {
        return json_parse_string(p, NULL, 0u);
    }
    if (*p == '{') {
        p++;
        p = json_skip_ws(p);
        if (*p == '}') return p + 1;
        for (;;) {
            p = json_parse_string(p, NULL, 0u);
            if (!p) return NULL;
            p = json_skip_ws(p);
            if (*p != ':') return NULL;
            p = json_skip_value(p + 1, depth + 1);
            if (!p) return NULL;
            p = json_skip_ws(p);
            if (*p == '}') return p + 1;
            if (*p != ',') return NULL;
            p++;
        }
    }
    if (*p == '[') {
        p++;
        p = json_skip_ws(p);
        if (*p == ']') return p + 1;
        for (;;) {
            p = json_skip_value(p, depth + 1);
            if (!p) return NULL;
            p = json_skip_ws(p);
            if (*p == ']') return p + 1;
            if (*p != ',') return NULL;
            p++;
        }
    }
    if (strncmp(p, "true", 4u) == 0)  return p + 4;
    if (strncmp(p, "false", 5u) == 0) return p + 5;
    if (strncmp(p, "null", 4u) == 0)  return p + 4;
    return json_parse_i64(p, NULL);
}

static const char *json_parse_item(const char *p, a7_notify_item_t *item) {
    p = json_skip_ws(p);
    if (!p || *p != '{') return NULL;
    p++;
    memset(item, 0, sizeof(*item));

    p = json_skip_ws(p);
    if (*p == '}') return p + 1;

    for (;;) {
        char key[32];
        p = json_parse_string(p, key, sizeof(key));
        if (!p) return NULL;
        p = json_skip_ws(p);
        if (*p != ':') return NULL;
        p = json_skip_ws(p + 1);

        if (strcmp(key, "id") == 0) {
            p = json_parse_u32(p, &item->id);
        } else if (strcmp(key, "timestamp") == 0) {
            p = json_parse_i64(p, &item->timestamp);
        } else if (strcmp(key, "level") == 0) {
            if (*p == '"') {
                char lstr[16];
                p = json_parse_string(p, lstr, sizeof(lstr));
                if (!p) return NULL;
                if (strcmp(lstr, "warn") == 0 || strcmp(lstr, "WARN") == 0) {
                    item->level = A7_NOTIFY_WARN;
                } else if (strcmp(lstr, "err") == 0 || strcmp(lstr, "error") == 0 ||
                           strcmp(lstr, "ERR") == 0 || strcmp(lstr, "ERROR") == 0) {
                    item->level = A7_NOTIFY_ERR;
                } else {
                    item->level = A7_NOTIFY_INFO;
                }
            } else {
                int64_t lv = 0;
                p = json_parse_i64(p, &lv);
                if (!p) return NULL;
                item->level = notify_clamp_level((int)lv);
            }
        } else if (strcmp(key, "read") == 0) {
            bool is_read = false;
            p = json_parse_bool(p, &is_read);
            if (!p) return NULL;
            item->read = is_read;
        } else if (strcmp(key, "app") == 0) {
            p = json_parse_string(p, item->app, sizeof(item->app));
        } else if (strcmp(key, "title") == 0) {
            p = json_parse_string(p, item->title, sizeof(item->title));
        } else if (strcmp(key, "body") == 0) {
            p = json_parse_string(p, item->body, sizeof(item->body));
        } else {
            p = json_skip_value(p, 1);
        }
        if (!p) return NULL;

        p = json_skip_ws(p);
        if (*p == '}') return p + 1;
        if (*p != ',') return NULL;
        p++;
    }
}

static bool notify_parse_store_json(const char *json, notify_store_t *store) {
    memset(store, 0, sizeof(*store));
    store->next_id = 1u;

    const char *p = json_skip_ws(json);
    if (!p || *p != '{') return false;
    p++;
    p = json_skip_ws(p);

    if (*p != '}') {
        for (;;) {
            char key[32];
            p = json_parse_string(p, key, sizeof(key));
            if (!p) goto fail;
            p = json_skip_ws(p);
            if (*p != ':') goto fail;
            p = json_skip_ws(p + 1);

            if (strcmp(key, "next_id") == 0) {
                uint32_t nid = 1u;
                p = json_parse_u32(p, &nid);
                if (!p) goto fail;
                if (nid > 0u) store->next_id = nid;
            } else if (strcmp(key, "items") == 0) {
                if (*p != '[') goto fail;
                p = json_skip_ws(p + 1);
                if (*p == ']') {
                    p++;
                } else {
                    for (;;) {
                        a7_notify_item_t tmp_item;
                        p = json_parse_item(p, &tmp_item);
                        if (!p) goto fail;
                        if (store->count < A7_NOTIFY_MAX_ITEMS) {
                            store->items[store->count++] = tmp_item;
                        }
                        p = json_skip_ws(p);
                        if (*p == ']') {
                            p++;
                            break;
                        }
                        if (*p != ',') goto fail;
                        p++;
                    }
                }
            } else {
                p = json_skip_value(p, 1);
                if (!p) goto fail;
            }

            p = json_skip_ws(p);
            if (*p == '}') {
                p++;
                break;
            }
            if (*p != ',') goto fail;
            p++;
        }
    } else {
        p++;
    }

    p = json_skip_ws(p);
    if (!p || *p != '\0') goto fail;

    uint32_t max_id = 0u;
    for (size_t i = 0u; i < store->count; i++) {
        if (store->items[i].id > max_id) {
            max_id = store->items[i].id;
        }
    }
    if (store->next_id <= max_id) {
        store->next_id = (max_id == UINT32_MAX) ? 1u : (max_id + 1u);
    }
    if (store->next_id == 0u) {
        store->next_id = 1u;
    }
    return true;

fail:
    memset(store, 0, sizeof(*store));
    store->next_id = 1u;
    return false;
}

/* ---------------- Store File Load / Atomic 0600 Save ---------------- */

static bool notify_load_store(const char *path, notify_store_t *store) {
    memset(store, 0, sizeof(*store));
    store->next_id = 1u;

    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;

    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
        (uint64_t)st.st_size > NOTIFY_MAX_FILE_BYTES) {
        close(fd);
        return false;
    }

    size_t sz = (size_t)st.st_size;
    char *buf = (char *)malloc(sz + 1u);
    if (!buf) {
        close(fd);
        return false;
    }

    size_t total = 0u;
    while (total < sz) {
        ssize_t r = read(fd, buf + total, sz - total);
        if (r < 0) {
            if (errno == EINTR) continue;
            free(buf);
            close(fd);
            return false;
        }
        if (r == 0) break;
        total += (size_t)r;
    }
    close(fd);
    buf[total] = '\0';

    bool ok = notify_parse_store_json(buf, store);
    free(buf);
    return ok;
}

static bool notify_serialize_store(const notify_store_t *store, notify_strbuf_t *sb) {
    memset(sb, 0, sizeof(*sb));
    char hdr[64];
    int hn = snprintf(hdr, sizeof(hdr),
                      "{\n  \"next_id\": %" PRIu32 ",\n  \"items\": [",
                      store->next_id);
    if (hn < 0 || !sb_append_mem(sb, hdr, (size_t)hn)) goto oom;

    for (size_t i = 0u; i < store->count; i++) {
        const a7_notify_item_t *it = &store->items[i];
        if (!sb_append_str(sb, (i == 0u) ? "\n" : ",\n")) goto oom;

        char meta[160];
        int mn = snprintf(meta, sizeof(meta),
                          "    {\"id\": %" PRIu32
                          ", \"timestamp\": %" PRId64
                          ", \"level\": %d"
                          ", \"read\": %s"
                          ", \"app\": ",
                          it->id,
                          it->timestamp,
                          (int)notify_clamp_level((int)it->level),
                          it->read ? "true" : "false");
        if (mn < 0 || !sb_append_mem(sb, meta, (size_t)mn)) goto oom;
        if (!sb_append_json_string(sb, it->app)) goto oom;
        if (!sb_append_str(sb, ", \"title\": ")) goto oom;
        if (!sb_append_json_string(sb, it->title)) goto oom;
        if (!sb_append_str(sb, ", \"body\": ")) goto oom;
        if (!sb_append_json_string(sb, it->body)) goto oom;
        if (!sb_append_char(sb, '}')) goto oom;
    }

    if (store->count > 0u) {
        if (!sb_append_str(sb, "\n  ]\n}\n")) goto oom;
    } else {
        if (!sb_append_str(sb, "]\n}\n")) goto oom;
    }
    return true;

oom:
    free(sb->data);
    sb->data = NULL;
    sb->len = 0u;
    sb->cap = 0u;
    return false;
}

static bool notify_save_store(const char *path, const notify_store_t *store) {
    if (!notify_ensure_parent_dir(path)) return false;

    notify_strbuf_t sb;
    if (!notify_serialize_store(store, &sb)) return false;

    size_t plen = strlen(path);
    char *tmp_path = (char *)malloc(plen + 16u);
    if (!tmp_path) {
        free(sb.data);
        return false;
    }
    memcpy(tmp_path, path, plen);
    memcpy(tmp_path + plen, ".tmp.XXXXXX", 12u);

    int fd = mkstemp(tmp_path);
    if (fd < 0) {
        free(tmp_path);
        free(sb.data);
        return false;
    }

    if (fchmod(fd, 0600) != 0) {
        close(fd);
        (void)unlink(tmp_path);
        free(tmp_path);
        free(sb.data);
        return false;
    }

    size_t written = 0u;
    while (written < sb.len) {
        ssize_t w = write(fd, sb.data + written, sb.len - written);
        if (w < 0) {
            if (errno == EINTR) continue;
            close(fd);
            (void)unlink(tmp_path);
            free(tmp_path);
            free(sb.data);
            return false;
        }
        written += (size_t)w;
    }
    free(sb.data);

    (void)fsync(fd);
    if (close(fd) != 0) {
        (void)unlink(tmp_path);
        free(tmp_path);
        return false;
    }

    bool ok = (rename(tmp_path, path) == 0);
    if (!ok) {
        (void)unlink(tmp_path);
    }
    free(tmp_path);
    return ok;
}

/* ---------------- Public API ---------------- */

uint32_t a7_notify_push_at(const char *path, a7_notify_level_t level,
                           const char *app, const char *title, const char *body) {
    const char *p = notify_resolve_path(path);
    notify_store_t *store = (notify_store_t *)calloc(1u, sizeof(notify_store_t));
    if (!store) return 0u;

    (void)notify_load_store(p, store);

    uint32_t assigned_id = store->next_id;
    if (assigned_id == 0u) assigned_id = 1u;
    store->next_id = (assigned_id == UINT32_MAX) ? 1u : (assigned_id + 1u);

    size_t keep = (store->count < A7_NOTIFY_MAX_ITEMS)
                  ? store->count
                  : (size_t)(A7_NOTIFY_MAX_ITEMS - 1u);
    if (keep > 0u) {
        memmove(&store->items[1], &store->items[0], keep * sizeof(a7_notify_item_t));
    }
    store->count = keep + 1u;

    a7_notify_item_t *it = &store->items[0];
    memset(it, 0, sizeof(*it));
    it->id = assigned_id;
    it->timestamp = (int64_t)time(NULL);
    it->level = notify_clamp_level((int)level);
    it->read = false;
    notify_copy_utf8(it->app, sizeof(it->app), app);
    notify_copy_utf8(it->title, sizeof(it->title), title);
    notify_copy_utf8(it->body, sizeof(it->body), body);

    bool ok = notify_save_store(p, store);
    free(store);
    return ok ? assigned_id : 0u;
}

size_t a7_notify_list_at(const char *path, a7_notify_item_t *out, size_t max_out) {
    if (!out || max_out == 0u) return 0u;
    const char *p = notify_resolve_path(path);
    notify_store_t *store = (notify_store_t *)calloc(1u, sizeof(notify_store_t));
    if (!store) return 0u;

    size_t n = 0u;
    if (notify_load_store(p, store) && store->count > 0u) {
        n = (store->count < max_out) ? store->count : max_out;
        memcpy(out, store->items, n * sizeof(a7_notify_item_t));
    }
    free(store);
    return n;
}

size_t a7_notify_unread_count_at(const char *path) {
    const char *p = notify_resolve_path(path);
    notify_store_t *store = (notify_store_t *)calloc(1u, sizeof(notify_store_t));
    if (!store) return 0u;

    size_t unread = 0u;
    if (notify_load_store(p, store)) {
        for (size_t i = 0u; i < store->count; i++) {
            if (!store->items[i].read) unread++;
        }
    }
    free(store);
    return unread;
}

bool a7_notify_mark_all_read_at(const char *path) {
    const char *p = notify_resolve_path(path);
    notify_store_t *store = (notify_store_t *)calloc(1u, sizeof(notify_store_t));
    if (!store) return false;

    (void)notify_load_store(p, store);
    for (size_t i = 0u; i < store->count; i++) {
        store->items[i].read = true;
    }
    bool ok = notify_save_store(p, store);
    free(store);
    return ok;
}

bool a7_notify_clear_at(const char *path) {
    const char *p = notify_resolve_path(path);
    notify_store_t *store = (notify_store_t *)calloc(1u, sizeof(notify_store_t));
    if (!store) return false;

    (void)notify_load_store(p, store);
    store->count = 0u;
    bool ok = notify_save_store(p, store);
    free(store);
    return ok;
}

uint32_t a7_notify_push(a7_notify_level_t level, const char *app,
                        const char *title, const char *body) {
    return a7_notify_push_at(A7_NOTIFY_DEFAULT_PATH, level, app, title, body);
}

size_t a7_notify_list(a7_notify_item_t *out, size_t max_out) {
    return a7_notify_list_at(A7_NOTIFY_DEFAULT_PATH, out, max_out);
}

size_t a7_notify_unread_count(void) {
    return a7_notify_unread_count_at(A7_NOTIFY_DEFAULT_PATH);
}

bool a7_notify_mark_all_read(void) {
    return a7_notify_mark_all_read_at(A7_NOTIFY_DEFAULT_PATH);
}

bool a7_notify_clear(void) {
    return a7_notify_clear_at(A7_NOTIFY_DEFAULT_PATH);
}
