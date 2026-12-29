/*
 * A7-PenOS Notes & Mistake Book (错题与笔记) Persistence Store
 *
 * Pure C11, zero external dependencies, NO <ctype.h> (uClibc-safe).
 * Atomic JSON persistence with full RFC 8259 string escaping/unescaping.
 */
#include "a7os/notes.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define NOTES_MAX_FILE_BYTES (1024u * 1024u)
#define NOTES_JSON_MAX_DEPTH 32

/* ---------------- Pure-C Character & Path Helpers (NO <ctype.h>) ---------------- */

static inline bool is_ws_char(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static inline bool is_digit_char(char c) {
    return c >= '0' && c <= '9';
}

static int hex_digit_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

static const char *resolve_notes_dir(const char *dir) {
    return (dir && dir[0] != '\0') ? dir : A7OS_NOTES_DIR;
}

static bool is_valid_note_id(const char *id) {
    if (!id || id[0] == '\0') return false;
    size_t n = strlen(id);
    if (n >= 48u) return false;
    if (id[0] == '.') return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)id[i];
        if (c < 0x20u || c == '/' || c == '\\') return false;
        if (c == '.' && i + 1u < n && id[i + 1u] == '.') return false;
    }
    return true;
}

static bool ensure_dir_recursive(const char *path) {
    if (!path || path[0] == '\0') return false;
    char tmp[320];
    if (strlen(path) >= sizeof(tmp)) return false;
    snprintf(tmp, sizeof(tmp), "%s", path);

    size_t len = strlen(tmp);
    while (len > 1u && tmp[len - 1u] == '/') {
        tmp[--len] = '\0';
    }
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            (void)mkdir(tmp, 0755);
            *p = '/';
        }
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
        return false;
    }
    return true;
}

static uint64_t wall_clock_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) == 0) {
        return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
    }
    return (uint64_t)time(NULL) * 1000ULL;
}

/* UTF-8 safe single-line title derivation from front text */
static void derive_title_from_front(const char *front, const char *fallback_id,
                                    char *dst, size_t dst_sz) {
    if (!dst || dst_sz == 0) return;
    dst[0] = '\0';

    if (front) {
        const char *p = front;
        while (*p && is_ws_char(*p)) p++;

        /* Copy first non-empty line, clamping safely at UTF-8 char boundaries */
        size_t max_bytes = (dst_sz > 64u) ? 60u : (dst_sz - 1u);
        size_t out_len = 0;
        bool truncated = false;

        while (*p && *p != '\n' && *p != '\r') {
            unsigned char b0 = (unsigned char)*p;
            size_t clen = 1u;
            if ((b0 & 0x80u) == 0u) clen = 1u;
            else if ((b0 & 0xE0u) == 0xC0u) clen = 2u;
            else if ((b0 & 0xF0u) == 0xE0u) clen = 3u;
            else if ((b0 & 0xF8u) == 0xF0u) clen = 4u;

            /* Verify continuation bytes exist */
            for (size_t k = 1u; k < clen; k++) {
                if (p[k] == '\0') {
                    clen = k;
                    break;
                }
            }

            if (out_len + clen > max_bytes) {
                truncated = true;
                break;
            }
            if (b0 == '\t') {
                dst[out_len++] = ' ';
            } else {
                memcpy(dst + out_len, p, clen);
                out_len += clen;
            }
            p += clen;
        }
        /* Trim trailing spaces */
        while (out_len > 0 && dst[out_len - 1u] == ' ') {
            out_len--;
        }
        if (truncated && out_len + 4u < dst_sz) {
            /* UTF-8 ellipsis U+2026: E2 80 A6 */
            dst[out_len++] = (char)0xE2;
            dst[out_len++] = (char)0x80;
            dst[out_len++] = (char)0xA6;
        }
        dst[out_len] = '\0';
    }

    if (dst[0] == '\0') {
        snprintf(dst, dst_sz, "%s", (fallback_id && fallback_id[0]) ? fallback_id : "未命名笔记");
    }
}

/* ---------------- JSON Writer Helper ---------------- */

static bool write_json_escaped(FILE *fp, const char *s) {
    if (fputc('"', fp) == EOF) return false;
    if (s) {
        for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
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
                    rc = fprintf(fp, "\\u%04x", (unsigned)c);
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

/* ---------------- Minimal RFC 8259 JSON Parser (NO <ctype.h>) ---------------- */

static const char *json_skip_ws(const char *p) {
    if (!p) return NULL;
    while (*p && is_ws_char(*p)) p++;
    return p;
}

static void append_utf8_cp(uint32_t cp, char *out, size_t out_sz, size_t *pos) {
    if (!out || out_sz == 0) return;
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
    if (*pos + n < out_sz) {
        memcpy(out + *pos, tmp, n);
        *pos += n;
    }
}

static bool parse_hex4(const char *p, uint32_t *out) {
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        int h = hex_digit_val(p[i]);
        if (h < 0) return false;
        v = (v << 4) | (uint32_t)h;
    }
    *out = v;
    return true;
}

/* Parses a JSON string starting at `"`. If out != NULL, writes unescaped UTF-8. */
static bool json_parse_string(const char *p, char *out, size_t out_sz, const char **next) {
    p = json_skip_ws(p);
    if (!p || *p != '"') return false;
    p++;

    size_t pos = 0;
    while (*p && *p != '"') {
        if (*p == '\\') {
            p++;
            if (!*p) return false;
            char ch = *p++;
            switch (ch) {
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
                if (!parse_hex4(p, &cp)) return false;
                p += 4;
                if (cp >= 0xD800u && cp <= 0xDBFFu && p[0] == '\\' && p[1] == 'u') {
                    uint32_t lo = 0;
                    if (parse_hex4(p + 2, &lo) && lo >= 0xDC00u && lo <= 0xDFFFu) {
                        cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
                        p += 6;
                    }
                }
                if (out) append_utf8_cp(cp, out, out_sz, &pos);
                break;
            }
            default:
                if (out && pos + 1u < out_sz) out[pos++] = ch;
                break;
            }
        } else {
            unsigned char b0 = (unsigned char)*p;
            size_t clen = 1u;
            if ((b0 & 0x80u) == 0u) clen = 1u;
            else if ((b0 & 0xE0u) == 0xC0u) clen = 2u;
            else if ((b0 & 0xF0u) == 0xE0u) clen = 3u;
            else if ((b0 & 0xF8u) == 0xF0u) clen = 4u;
            for (size_t k = 1u; k < clen; k++) {
                unsigned char ck = (unsigned char)p[k];
                if (ck == 0u || ck == '"' || ck == '\\' || (ck & 0xC0u) != 0x80u) {
                    clen = k;
                    break;
                }
            }
            if (out && pos + clen < out_sz) {
                memcpy(out + pos, p, clen);
                pos += clen;
            }
            p += clen;
        }
    }

    if (*p != '"') return false;
    p++;
    if (out && out_sz > 0) out[pos] = '\0';
    if (next) *next = p;
    return true;
}

static bool is_json_delim(char c) {
    return c == '\0' || is_ws_char(c) || c == ',' || c == '}' || c == ']';
}

static const char *json_skip_value(const char *p, int depth) {
    if (!p || depth > NOTES_JSON_MAX_DEPTH) return NULL;
    p = json_skip_ws(p);
    if (!p || !*p) return NULL;

    if (*p == '"') {
        const char *nx = NULL;
        return json_parse_string(p, NULL, 0, &nx) ? nx : NULL;
    }
    if (*p == '{') {
        p = json_skip_ws(p + 1);
        if (*p == '}') return p + 1;
        while (*p) {
            const char *nx = NULL;
            if (!json_parse_string(p, NULL, 0, &nx)) return NULL;
            p = json_skip_ws(nx);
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
        return NULL;
    }
    if (*p == '[') {
        p = json_skip_ws(p + 1);
        if (*p == ']') return p + 1;
        while (*p) {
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
        return NULL;
    }
    if (strncmp(p, "true", 4) == 0 && is_json_delim(p[4]))   return p + 4;
    if (strncmp(p, "false", 5) == 0 && is_json_delim(p[5]))  return p + 5;
    if (strncmp(p, "null", 4) == 0 && is_json_delim(p[4]))   return p + 4;

    /* Number */
    if (*p == '-' || is_digit_char(*p)) {
        if (*p == '-') p++;
        if (!is_digit_char(*p)) return NULL;
        while (is_digit_char(*p)) p++;
        if (*p == '.') {
            p++;
            while (is_digit_char(*p)) p++;
        }
        if (*p == 'e' || *p == 'E') {
            p++;
            if (*p == '+' || *p == '-') p++;
            while (is_digit_char(*p)) p++;
        }
        return p;
    }
    return NULL;
}

/* Locate top-level field value inside a JSON object starting at `{`. */
static const char *json_find_field(const char *obj_json, const char *target_key) {
    const char *p = json_skip_ws(obj_json);
    if (!p || *p != '{') return NULL;
    p = json_skip_ws(p + 1);
    if (*p == '}') return NULL;

    char key[96];
    while (*p) {
        const char *nx = NULL;
        if (!json_parse_string(p, key, sizeof(key), &nx)) return NULL;
        p = json_skip_ws(nx);
        if (*p != ':') return NULL;
        p = json_skip_ws(p + 1);
        if (strcmp(key, target_key) == 0) {
            return p;
        }
        p = json_skip_value(p, 0);
        if (!p) return NULL;
        p = json_skip_ws(p);
        if (*p == ',') {
            p = json_skip_ws(p + 1);
            continue;
        }
        break;
    }
    return NULL;
}

static bool json_get_string(const char *obj, const char *key, char *out, size_t out_sz) {
    const char *val = json_find_field(obj, key);
    if (!val || *val != '"') return false;
    return json_parse_string(val, out, out_sz, NULL);
}

static bool json_get_u64(const char *obj, const char *key, uint64_t *out) {
    const char *val = json_find_field(obj, key);
    if (!val || !is_digit_char(*val)) return false;
    uint64_t acc = 0;
    while (is_digit_char(*val)) {
        uint64_t d = (uint64_t)(*val - '0');
        if (acc > (UINT64_MAX - d) / 10ULL) {
            acc = UINT64_MAX;
        } else {
            acc = acc * 10ULL + d;
        }
        val++;
    }
    if (!is_json_delim(*val)) return false;
    *out = acc;
    return true;
}

static bool json_get_bool(const char *obj, const char *key, bool *out) {
    const char *val = json_find_field(obj, key);
    if (!val) return false;
    if (strncmp(val, "true", 4) == 0 && is_json_delim(val[4])) {
        *out = true;
        return true;
    }
    if (strncmp(val, "false", 5) == 0 && is_json_delim(val[5])) {
        *out = false;
        return true;
    }
    return false;
}

static char *read_entire_file(const char *path) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return NULL;
    }
    long sz = ftell(fp);
    if (sz <= 0 || (size_t)sz > NOTES_MAX_FILE_BYTES) {
        fclose(fp);
        return NULL;
    }
    rewind(fp);
    char *buf = (char *)malloc((size_t)sz + 1u);
    if (!buf) {
        fclose(fp);
        return NULL;
    }
    size_t got = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    if (got != (size_t)sz) {
        free(buf);
        return NULL;
    }
    buf[got] = '\0';
    return buf;
}

static bool generate_unique_note_id(const char *dir, char *out_id, size_t out_sz) {
    static uint32_t s_seq = 0;
    time_t now_sec = time(NULL);
    struct tm tmv;
    memset(&tmv, 0, sizeof(tmv));
    bool has_tm = (localtime_r(&now_sec, &tmv) != NULL);

    for (uint32_t attempt = 0; attempt < 1000u; attempt++) {
        uint32_t seq = __atomic_add_fetch(&s_seq, 1u, __ATOMIC_RELAXED) % 1000u;
        if (has_tm) {
            snprintf(out_id, out_sz, "note_%04d%02d%02d_%02d%02d%02d_%03u",
                     tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
                     tmv.tm_hour, tmv.tm_min, tmv.tm_sec, seq);
        } else {
            snprintf(out_id, out_sz, "note_00000000_000000_%03u", seq);
        }
        char probe[384];
        snprintf(probe, sizeof(probe), "%s/%s.json", dir, out_id);
        if (access(probe, F_OK) != 0) {
            return true;
        }
    }
    return false;
}

/* ---------------- Public API ---------------- */

bool a7_notes_save(const char *dir, a7_note_t *note) {
    if (!note) return false;
    const char *base = resolve_notes_dir(dir);
    if (!ensure_dir_recursive(base)) return false;

    if (note->id[0] == '\0') {
        if (!generate_unique_note_id(base, note->id, sizeof(note->id))) {
            return false;
        }
    } else if (!is_valid_note_id(note->id)) {
        return false;
    }

    if (note->tag[0] == '\0') {
        snprintf(note->tag, sizeof(note->tag), "%s", "笔记");
    }
    if (note->created_ms == 0) {
        note->created_ms = wall_clock_ms();
    }
    if (note->title[0] == '\0') {
        derive_title_from_front(note->front, note->id, note->title, sizeof(note->title));
    }

    char final_path[384];
    char tmp_path[400];
    int n1 = snprintf(final_path, sizeof(final_path), "%s/%s.json", base, note->id);
    int n2 = snprintf(tmp_path, sizeof(tmp_path), "%s/%s.json.tmp", base, note->id);
    if (n1 < 0 || (size_t)n1 >= sizeof(final_path) ||
        n2 < 0 || (size_t)n2 >= sizeof(tmp_path)) {
        return false;
    }

    FILE *fp = fopen(tmp_path, "wb");
    if (!fp) return false;

    bool ok = true;
    ok = ok && (fputs("{\n  \"id\": ", fp) != EOF) && write_json_escaped(fp, note->id);
    ok = ok && (fputs(",\n  \"tag\": ", fp) != EOF) && write_json_escaped(fp, note->tag);
    ok = ok && (fputs(",\n  \"title\": ", fp) != EOF) && write_json_escaped(fp, note->title);
    ok = ok && (fputs(",\n  \"front\": ", fp) != EOF) && write_json_escaped(fp, note->front);
    ok = ok && (fputs(",\n  \"back\": ", fp) != EOF) && write_json_escaped(fp, note->back);
    ok = ok && (fputs(",\n  \"image_path\": ", fp) != EOF) && write_json_escaped(fp, note->image_path);
    ok = ok && (fprintf(fp, ",\n  \"created_ms\": %llu,\n  \"mastered\": %s\n}\n",
                        (unsigned long long)note->created_ms,
                        note->mastered ? "true" : "false") > 0);

    if (ok && fflush(fp) != 0) ok = false;
    if (ok) (void)fsync(fileno(fp));
    if (fclose(fp) != 0) ok = false;
    if (!ok) {
        (void)unlink(tmp_path);
        return false;
    }
    if (rename(tmp_path, final_path) != 0) {
        (void)unlink(tmp_path);
        return false;
    }
    return true;
}

bool a7_notes_load(const char *dir, const char *id, a7_note_t *out) {
    if (!id || !out || !is_valid_note_id(id)) return false;
    const char *base = resolve_notes_dir(dir);

    char path[384];
    int n = snprintf(path, sizeof(path), "%s/%s.json", base, id);
    if (n < 0 || (size_t)n >= sizeof(path)) return false;

    char *buf = read_entire_file(path);
    if (!buf) return false;

    const char *root = json_skip_ws(buf);
    if (!root || *root != '{') {
        free(buf);
        return false;
    }

    memset(out, 0, sizeof(*out));
    if (!json_get_string(root, "id", out->id, sizeof(out->id)) || out->id[0] == '\0') {
        snprintf(out->id, sizeof(out->id), "%s", id);
    }
    (void)json_get_string(root, "tag", out->tag, sizeof(out->tag));
    (void)json_get_string(root, "title", out->title, sizeof(out->title));
    (void)json_get_string(root, "front", out->front, sizeof(out->front));
    (void)json_get_string(root, "back", out->back, sizeof(out->back));
    (void)json_get_string(root, "image_path", out->image_path, sizeof(out->image_path));
    (void)json_get_u64(root, "created_ms", &out->created_ms);
    (void)json_get_bool(root, "mastered", &out->mastered);

    if (out->tag[0] == '\0') {
        snprintf(out->tag, sizeof(out->tag), "%s", "笔记");
    }
    if (out->title[0] == '\0') {
        derive_title_from_front(out->front, out->id, out->title, sizeof(out->title));
    }

    free(buf);
    return true;
}

static bool note_matches_filter(const a7_note_t *note, const char *tag_filter) {
    if (!tag_filter || tag_filter[0] == '\0' || strcmp(tag_filter, "全部") == 0) {
        return true;
    }
    if (strcmp(tag_filter, "未掌握") == 0) {
        return !note->mastered;
    }
    return strcmp(note->tag, tag_filter) == 0;
}

static int cmp_notes_newest_first(const void *pa, const void *pb) {
    const a7_note_t *a = (const a7_note_t *)pa;
    const a7_note_t *b = (const a7_note_t *)pb;
    if (a->created_ms < b->created_ms) return 1;
    if (a->created_ms > b->created_ms) return -1;
    return strcmp(b->id, a->id);
}

size_t a7_notes_list(const char *dir,
                     const char *tag_filter,
                     a7_note_t *out,
                     size_t max_notes) {
    const char *base = resolve_notes_dir(dir);
    DIR *dp = opendir(base);
    if (!dp) return 0;

    a7_note_t *all = NULL;
    size_t count = 0;
    size_t cap = 0;

    a7_note_t *item = (a7_note_t *)calloc(1, sizeof(*item));
    if (!item) {
        closedir(dp);
        return 0;
    }

    struct dirent *ent;
    while ((ent = readdir(dp)) != NULL) {
        const char *name = ent->d_name;
        if (name[0] == '.') continue;
        size_t len = strlen(name);
        if (len <= 5u || strcmp(name + len - 5u, ".json") != 0) continue;

        size_t id_len = len - 5u;
        if (id_len >= 48u) continue;
        char id[48];
        memcpy(id, name, id_len);
        id[id_len] = '\0';

        if (!a7_notes_load(base, id, item)) continue;
        if (!note_matches_filter(item, tag_filter)) continue;

        if (out && max_notes > 0) {
            if (count == cap) {
                size_t ncap = (cap == 0) ? 16u : (cap * 2u);
                if (ncap > 4096u) ncap = 4096u;
                if (count >= ncap) continue;
                a7_note_t *nb = (a7_note_t *)realloc(all, ncap * sizeof(*all));
                if (!nb) break;
                all = nb;
                cap = ncap;
            }
            all[count++] = *item;
        } else {
            count++;
        }
    }
    free(item);
    closedir(dp);

    if (!out || max_notes == 0) {
        free(all);
        return count;
    }

    if (count > 1u) {
        qsort(all, count, sizeof(*all), cmp_notes_newest_first);
    }

    size_t copy_n = (count < max_notes) ? count : max_notes;
    if (copy_n > 0) {
        memcpy(out, all, copy_n * sizeof(*out));
    }
    free(all);
    return copy_n;
}

bool a7_notes_delete(const char *dir, const char *id) {
    if (!id || !is_valid_note_id(id)) return false;
    const char *base = resolve_notes_dir(dir);
    char path[384];
    int n = snprintf(path, sizeof(path), "%s/%s.json", base, id);
    if (n < 0 || (size_t)n >= sizeof(path)) return false;
    return unlink(path) == 0;
}

bool a7_notes_set_mastered(const char *dir, const char *id, bool mastered) {
    a7_note_t *note = (a7_note_t *)calloc(1, sizeof(*note));
    if (!note) return false;
    bool ok = a7_notes_load(dir, id, note);
    if (ok) {
        note->mastered = mastered;
        ok = a7_notes_save(dir, note);
    }
    free(note);
    return ok;
}

bool a7_notes_import_study_bundle(const char *dir,
                                  const char *bundle_json_path,
                                  const char *tag,
                                  const char *ai_answer,
                                  a7_note_t *out) {
    if (!bundle_json_path || bundle_json_path[0] == '\0') return false;

    char *buf = read_entire_file(bundle_json_path);
    if (!buf) return false;

    const char *root = json_skip_ws(buf);
    if (!root || *root != '{') {
        free(buf);
        return false;
    }

    a7_note_t *note = (a7_note_t *)calloc(1, sizeof(*note));
    if (!note) {
        free(buf);
        return false;
    }

    /* Prefer formatted_text, fallback to plain_text, then latex_text */
    if (!json_get_string(root, "formatted_text", note->front, sizeof(note->front)) ||
        note->front[0] == '\0') {
        if (!json_get_string(root, "plain_text", note->front, sizeof(note->front)) ||
            note->front[0] == '\0') {
            (void)json_get_string(root, "latex_text", note->front, sizeof(note->front));
        }
    }

    /* Extract image.png_path (schema v1) or top-level image_png_path / png_path fallback */
    const char *img_obj = json_find_field(root, "image");
    if (img_obj && *img_obj == '{') {
        (void)json_get_string(img_obj, "png_path", note->image_path, sizeof(note->image_path));
    }
    if (note->image_path[0] == '\0') {
        (void)json_get_string(root, "image_png_path", note->image_path, sizeof(note->image_path));
    }
    if (note->image_path[0] == '\0') {
        (void)json_get_string(root, "png_path", note->image_path, sizeof(note->image_path));
    }

    char session_id[48] = {0};
    (void)json_get_string(root, "session_id", session_id, sizeof(session_id));

    uint64_t created = 0;
    if (json_get_u64(root, "created_ms", &created) && created > 0) {
        note->created_ms = created;
    }

    free(buf);

    if (note->front[0] == '\0' && note->image_path[0] == '\0') {
        free(note);
        return false;
    }

    snprintf(note->tag, sizeof(note->tag), "%s", (tag && tag[0]) ? tag : "错题");
    if (ai_answer && ai_answer[0] != '\0') {
        snprintf(note->back, sizeof(note->back), "%s", ai_answer);
    }
    if (note->front[0] == '\0') {
        snprintf(note->front, sizeof(note->front), "%s", "[扫描题目配图]");
    }
    derive_title_from_front(note->front,
                            session_id[0] ? session_id : "扫题错题",
                            note->title, sizeof(note->title));
    note->mastered = false;

    bool saved = a7_notes_save(dir, note);
    if (saved && out) *out = *note;
    free(note);
    return saved;
}
