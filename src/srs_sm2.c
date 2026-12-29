/*
 * A7-PenOS SuperMemo SM-2 Spaced-Repetition Core (Pure C11)
 *
 * Strictly zero <ctype.h> usage (inline ASCII helpers only for uClibc-ng).
 * Pure-C RFC 8259 JSON serializer/parser with atomic .tmp + rename persistence.
 */
#include "a7os/srs.h"
#include "a7os/dict.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define SRS_MAX_FILE_BYTES  (2u * 1024u * 1024u)
#define SRS_JSON_MAX_DEPTH  16
#define SRS_DEFAULT_EASE    2.5f
#define SRS_MIN_EASE        1.3f
#define SRS_MAX_EASE        5.0f
#define SRS_UTC8_OFFSET_SEC (8 * 3600)

/* ---------------- Pure-C ASCII Helpers (NO <ctype.h>) ---------------- */

static inline bool srs_is_ws(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static inline bool srs_is_digit(char c) {
    return c >= '0' && c <= '9';
}

static inline char srs_to_lower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static int srs_hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

static int srs_ascii_casecmp(const char *a, const char *b) {
    if (!a || !b) return (a == b) ? 0 : (a ? 1 : -1);
    while (*a && *b) {
        unsigned char ca = (unsigned char)srs_to_lower(*a);
        unsigned char cb = (unsigned char)srs_to_lower(*b);
        if (ca != cb) return (int)ca - (int)cb;
        a++;
        b++;
    }
    return (int)(unsigned char)srs_to_lower(*a) - (int)(unsigned char)srs_to_lower(*b);
}

static bool srs_normalize_word(const char *src, char *dst, size_t dst_sz) {
    if (!src || !dst || dst_sz < 2u) return false;
    size_t len = strlen(src);
    size_t s = 0;
    while (s < len && srs_is_ws(src[s])) s++;
    size_t e = len;
    while (e > s && srs_is_ws(src[e - 1u])) e--;
    if (e <= s) return false;

    size_t w = 0;
    for (size_t i = s; i < e && w + 1u < dst_sz; i++) {
        unsigned char uc = (unsigned char)src[i];
        if (uc < 0x20u) continue;
        dst[w++] = srs_to_lower(src[i]);
    }
    dst[w] = '\0';
    return w > 0u;
}

static const char *srs_resolve_path(const char *path) {
    return (path && path[0] != '\0') ? path : A7OS_SRS_STATE_PATH;
}

static bool srs_ensure_dir_recursive(const char *dir_path) {
    if (!dir_path || dir_path[0] == '\0') return false;
    char tmp[384];
    size_t len = strlen(dir_path);
    if (len >= sizeof(tmp)) return false;
    memcpy(tmp, dir_path, len + 1u);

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

static bool srs_ensure_parent_dir(const char *file_path) {
    const char *slash = strrchr(file_path, '/');
    if (!slash || slash == file_path) return true;
    size_t dir_len = (size_t)(slash - file_path);
    char dir[384];
    if (dir_len >= sizeof(dir)) return false;
    memcpy(dir, file_path, dir_len);
    dir[dir_len] = '\0';
    return srs_ensure_dir_recursive(dir);
}

/* ---------------- JSON Writer ---------------- */

static bool srs_write_json_string(FILE *fp, const char *s) {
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

/* ---------------- Pure-C RFC 8259 JSON Parser (NO <ctype.h>) ---------------- */

static const char *json_skip_ws(const char *p) {
    if (!p) return NULL;
    while (*p && srs_is_ws(*p)) p++;
    return p;
}

static void append_utf8_cp(uint32_t cp, char *out, size_t out_sz, size_t *pos) {
    if (!out || out_sz == 0u) return;
    char buf[4];
    size_t n = 0;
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

static const char *json_parse_string(const char *p, char *out, size_t out_sz) {
    p = json_skip_ws(p);
    if (!p || *p != '"') return NULL;
    p++;
    size_t pos = 0;
    if (out && out_sz > 0u) out[0] = '\0';

    while (*p) {
        char c = *p++;
        if (c == '"') {
            if (out && out_sz > 0u) out[pos] = '\0';
            return p;
        }
        if (c == '\\') {
            if (!*p) return NULL;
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
                uint32_t cp = 0;
                for (int k = 0; k < 4; k++) {
                    int hv = srs_hex_val(p[k]);
                    if (hv < 0) return NULL;
                    cp = (cp << 4) | (uint32_t)hv;
                }
                p += 4;
                if (cp >= 0xD800u && cp <= 0xDBFFu && p[0] == '\\' && p[1] == 'u') {
                    uint32_t lo = 0;
                    bool lo_ok = true;
                    for (int k = 0; k < 4; k++) {
                        int hv = srs_hex_val(p[2 + k]);
                        if (hv < 0) { lo_ok = false; break; }
                        lo = (lo << 4) | (uint32_t)hv;
                    }
                    if (lo_ok && lo >= 0xDC00u && lo <= 0xDFFFu) {
                        cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
                        p += 6;
                    } else {
                        return NULL;
                    }
                } else if (cp >= 0xD800u && cp <= 0xDFFFu) {
                    return NULL;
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

static const char *json_parse_u64(const char *p, uint64_t *out_val) {
    p = json_skip_ws(p);
    if (!p) return NULL;
    bool neg = false;
    if (*p == '-') {
        neg = true;
        p++;
    }
    if (!srs_is_digit(*p)) return NULL;
    uint64_t val = 0;
    while (srs_is_digit(*p)) {
        uint64_t d = (uint64_t)(*p - '0');
        if (val <= (UINT64_MAX - d) / 10u) {
            val = val * 10u + d;
        }
        p++;
    }
    /* Consume any fractional/exponent tail gracefully */
    if (*p == '.') {
        p++;
        while (srs_is_digit(*p)) p++;
    }
    if (*p == 'e' || *p == 'E') {
        p++;
        if (*p == '+' || *p == '-') p++;
        while (srs_is_digit(*p)) p++;
    }
    if (out_val) *out_val = neg ? 0u : val;
    return p;
}

static const char *json_parse_int(const char *p, int *out_val) {
    p = json_skip_ws(p);
    if (!p) return NULL;
    bool neg = false;
    if (*p == '-') {
        neg = true;
        p++;
    }
    if (!srs_is_digit(*p)) return NULL;
    int64_t val = 0;
    while (srs_is_digit(*p)) {
        int d = *p - '0';
        if (val < 1000000000LL) {
            val = val * 10LL + (int64_t)d;
        }
        p++;
    }
    if (*p == '.') {
        p++;
        while (srs_is_digit(*p)) p++;
    }
    if (*p == 'e' || *p == 'E') {
        p++;
        if (*p == '+' || *p == '-') p++;
        while (srs_is_digit(*p)) p++;
    }
    if (neg) val = -val;
    if (out_val) *out_val = (int)val;
    return p;
}

static const char *json_parse_float(const char *p, float *out_val) {
    p = json_skip_ws(p);
    if (!p) return NULL;
    bool neg = false;
    if (*p == '-') {
        neg = true;
        p++;
    }
    if (!srs_is_digit(*p)) return NULL;
    double val = 0.0;
    while (srs_is_digit(*p)) {
        val = val * 10.0 + (double)(*p - '0');
        p++;
    }
    if (*p == '.') {
        p++;
        double scale = 0.1;
        while (srs_is_digit(*p)) {
            val += (double)(*p - '0') * scale;
            scale *= 0.1;
            p++;
        }
    }
    if (*p == 'e' || *p == 'E') {
        p++;
        bool eneg = false;
        if (*p == '-') {
            eneg = true;
            p++;
        } else if (*p == '+') {
            p++;
        }
        int exp_v = 0;
        while (srs_is_digit(*p)) {
            if (exp_v < 300) exp_v = exp_v * 10 + (*p - '0');
            p++;
        }
        double mult = 1.0;
        for (int i = 0; i < exp_v; i++) mult *= 10.0;
        val = eneg ? (val / mult) : (val * mult);
    }
    if (neg) val = -val;
    if (out_val) *out_val = (float)val;
    return p;
}

static inline bool srs_is_delim(char c) {
    return c == '\0' || srs_is_ws(c) || c == ',' || c == '}' || c == ']';
}

static const char *json_skip_value(const char *p, int depth) {
    if (!p || depth > SRS_JSON_MAX_DEPTH) return NULL;
    p = json_skip_ws(p);
    if (!p || !*p) return NULL;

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
            if (*p == ',') {
                p++;
                continue;
            }
            if (*p == '}') return p + 1;
            return NULL;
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
            if (*p == ',') {
                p++;
                continue;
            }
            if (*p == ']') return p + 1;
            return NULL;
        }
    }
    if (strncmp(p, "true", 4u) == 0 && srs_is_delim(p[4]))   return p + 4;
    if (strncmp(p, "false", 5u) == 0 && srs_is_delim(p[5]))  return p + 5;
    if (strncmp(p, "null", 4u) == 0 && srs_is_delim(p[4]))   return p + 4;
    if (*p == '-' || srs_is_digit(*p)) {
        return json_parse_float(p, NULL);
    }
    return NULL;
}

static const char *json_parse_card(const char *p, a7_srs_card_t *card, bool *out_valid) {
    p = json_skip_ws(p);
    if (!p || *p != '{') return NULL;
    p++;

    memset(card, 0, sizeof(*card));
    card->ease = SRS_DEFAULT_EASE;
    *out_valid = false;

    p = json_skip_ws(p);
    if (*p == '}') return p + 1;

    for (;;) {
        char key[48];
        p = json_parse_string(p, key, sizeof(key));
        if (!p) return NULL;
        p = json_skip_ws(p);
        if (*p != ':') return NULL;
        p++;

        if (strcmp(key, "word") == 0) {
            char raw[64];
            p = json_parse_string(p, raw, sizeof(raw));
            if (!p) return NULL;
            if (srs_normalize_word(raw, card->word, sizeof(card->word))) {
                *out_valid = true;
            }
        } else if (strcmp(key, "ease") == 0) {
            p = json_parse_float(p, &card->ease);
            if (!p) return NULL;
        } else if (strcmp(key, "interval_days") == 0) {
            p = json_parse_int(p, &card->interval_days);
            if (!p) return NULL;
        } else if (strcmp(key, "reps") == 0) {
            p = json_parse_int(p, &card->reps);
            if (!p) return NULL;
        } else if (strcmp(key, "lapses") == 0) {
            p = json_parse_int(p, &card->lapses);
            if (!p) return NULL;
        } else if (strcmp(key, "due_day") == 0) {
            p = json_parse_u64(p, &card->due_day);
            if (!p) return NULL;
        } else if (strcmp(key, "last_review_day") == 0) {
            p = json_parse_u64(p, &card->last_review_day);
            if (!p) return NULL;
        } else {
            p = json_skip_value(p, 1);
            if (!p) return NULL;
        }

        p = json_skip_ws(p);
        if (*p == ',') {
            p++;
            continue;
        }
        if (*p == '}') {
            if (!(card->ease >= SRS_MIN_EASE)) card->ease = (card->ease < SRS_MIN_EASE) ? SRS_MIN_EASE : SRS_DEFAULT_EASE;
            if (card->ease > SRS_MAX_EASE) card->ease = SRS_MAX_EASE;
            if (card->interval_days < 0) card->interval_days = 0;
            if (card->interval_days > 3650) card->interval_days = 3650;
            if (card->reps < 0) card->reps = 0;
            if (card->lapses < 0) card->lapses = 0;
            if (card->due_day == 0u) card->due_day = 1u;
            return p + 1;
        }
        return NULL;
    }
}

/* ---------------- Public SM-2 Core API ---------------- */

void a7_srs_deck_init(a7_srs_deck_t *deck) {
    if (!deck) return;
    memset(deck, 0, sizeof(*deck));
}

uint64_t a7_srs_today_day(void) {
    time_t now = time(NULL);
    int64_t local_sec = (int64_t)now + (int64_t)SRS_UTC8_OFFSET_SEC;
    if (local_sec < 86400) return 1u;
    uint64_t day = (uint64_t)(local_sec / 86400);
    return (day >= 1u) ? day : 1u;
}

bool a7_srs_load(const char *path, a7_srs_deck_t *deck) {
    if (!deck) return false;
    a7_srs_deck_init(deck);

    const char *fpath = srs_resolve_path(path);
    FILE *fp = fopen(fpath, "rb");
    if (!fp) return false;

    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return false;
    }
    long fsz = ftell(fp);
    if (fsz <= 0 || (uint64_t)fsz > (uint64_t)SRS_MAX_FILE_BYTES) {
        fclose(fp);
        return false;
    }
    if (fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return false;
    }

    char *buf = (char *)malloc((size_t)fsz + 1u);
    if (!buf) {
        fclose(fp);
        return false;
    }
    size_t nread = fread(buf, 1u, (size_t)fsz, fp);
    fclose(fp);
    if (nread != (size_t)fsz) {
        free(buf);
        return false;
    }
    buf[nread] = '\0';

    const char *p = json_skip_ws(buf);
    if (!p || *p != '{') {
        free(buf);
        return false;
    }
    p++;
    p = json_skip_ws(p);

    bool ok = false;
    if (*p == '}') {
        ok = true;
    } else {
        for (;;) {
            char key[48];
            p = json_parse_string(p, key, sizeof(key));
            if (!p) break;
            p = json_skip_ws(p);
            if (*p != ':') break;
            p++;

            if (strcmp(key, "total_reviews") == 0) {
                uint64_t v = 0;
                p = json_parse_u64(p, &v);
                if (!p) break;
                deck->total_reviews = (v > UINT32_MAX) ? UINT32_MAX : (uint32_t)v;
            } else if (strcmp(key, "today_reviews") == 0) {
                uint64_t v = 0;
                p = json_parse_u64(p, &v);
                if (!p) break;
                deck->today_reviews = (v > UINT32_MAX) ? UINT32_MAX : (uint32_t)v;
            } else if (strcmp(key, "last_study_day") == 0) {
                p = json_parse_u64(p, &deck->last_study_day);
                if (!p) break;
            } else if (strcmp(key, "streak_days") == 0) {
                uint64_t v = 0;
                p = json_parse_u64(p, &v);
                if (!p) break;
                deck->streak_days = (v > UINT32_MAX) ? UINT32_MAX : (uint32_t)v;
            } else if (strcmp(key, "cards") == 0) {
                p = json_skip_ws(p);
                if (*p != '[') break;
                p++;
                p = json_skip_ws(p);
                if (*p == ']') {
                    p++;
                } else {
                    bool arr_ok = false;
                    for (;;) {
                        a7_srs_card_t tmp_card;
                        bool valid_card = false;
                        p = json_parse_card(p, &tmp_card, &valid_card);
                        if (!p) break;
                        if (valid_card && deck->count < A7_SRS_MAX_CARDS) {
                            bool dup = false;
                            for (size_t i = 0; i < deck->count; i++) {
                                if (srs_ascii_casecmp(deck->cards[i].word, tmp_card.word) == 0) {
                                    dup = true;
                                    break;
                                }
                            }
                            if (!dup) {
                                deck->cards[deck->count++] = tmp_card;
                            }
                        }
                        p = json_skip_ws(p);
                        if (*p == ',') {
                            p++;
                            continue;
                        }
                        if (*p == ']') {
                            p++;
                            arr_ok = true;
                            break;
                        }
                        break;
                    }
                    if (!arr_ok) break;
                }
            } else {
                p = json_skip_value(p, 1);
                if (!p) break;
            }

            p = json_skip_ws(p);
            if (*p == ',') {
                p++;
                continue;
            }
            if (*p == '}') {
                ok = true;
                break;
            }
            break;
        }
    }

    free(buf);
    if (!ok) {
        a7_srs_deck_init(deck);
    }
    return ok;
}

bool a7_srs_save(const char *path, const a7_srs_deck_t *deck) {
    if (!deck) return false;
    const char *fpath = srs_resolve_path(path);
    if (!srs_ensure_parent_dir(fpath)) return false;

    char tmp_path[400];
    int n = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", fpath);
    if (n <= 0 || (size_t)n >= sizeof(tmp_path)) return false;

    FILE *fp = fopen(tmp_path, "wb");
    if (!fp) return false;

    bool ok = true;
    if (fprintf(fp,
                "{\n"
                "  \"version\": 1,\n"
                "  \"total_reviews\": %u,\n"
                "  \"today_reviews\": %u,\n"
                "  \"last_study_day\": %llu,\n"
                "  \"streak_days\": %u,\n"
                "  \"cards\": [\n",
                (unsigned)deck->total_reviews,
                (unsigned)deck->today_reviews,
                (unsigned long long)deck->last_study_day,
                (unsigned)deck->streak_days) < 0) {
        ok = false;
    }

    size_t count = deck->count;
    if (count > A7_SRS_MAX_CARDS) count = A7_SRS_MAX_CARDS;

    for (size_t i = 0; ok && i < count; i++) {
        const a7_srs_card_t *c = &deck->cards[i];
        if (fputs("    {\"word\":", fp) == EOF ||
            !srs_write_json_string(fp, c->word) ||
            fprintf(fp,
                    ",\"ease\":%.4f,\"interval_days\":%d,\"reps\":%d,"
                    "\"lapses\":%d,\"due_day\":%llu,\"last_review_day\":%llu}%s\n",
                    (double)c->ease,
                    c->interval_days,
                    c->reps,
                    c->lapses,
                    (unsigned long long)c->due_day,
                    (unsigned long long)c->last_review_day,
                    (i + 1u < count) ? "," : "") < 0) {
            ok = false;
        }
    }

    if (ok && fputs("  ]\n}\n", fp) == EOF) {
        ok = false;
    }

    if (ok && fflush(fp) != 0) {
        ok = false;
    }
    if (ok) {
        (void)fsync(fileno(fp));
    }
    if (fclose(fp) != 0) {
        ok = false;
    }
    if (!ok) {
        (void)unlink(tmp_path);
        return false;
    }
    if (rename(tmp_path, fpath) != 0) {
        (void)unlink(tmp_path);
        return false;
    }
    return true;
}

a7_srs_card_t *a7_srs_find_or_add(a7_srs_deck_t *deck,
                                  const char *word,
                                  uint64_t today_day) {
    if (!deck || !word) return NULL;
    char norm[64];
    if (!srs_normalize_word(word, norm, sizeof(norm))) return NULL;

    for (size_t i = 0; i < deck->count && i < A7_SRS_MAX_CARDS; i++) {
        if (srs_ascii_casecmp(deck->cards[i].word, norm) == 0) {
            return &deck->cards[i];
        }
    }
    if (deck->count >= A7_SRS_MAX_CARDS) return NULL;

    a7_srs_card_t *card = &deck->cards[deck->count++];
    memset(card, 0, sizeof(*card));
    memcpy(card->word, norm, strlen(norm) + 1u);
    card->ease = SRS_DEFAULT_EASE;
    card->interval_days = 0;
    card->reps = 0;
    card->lapses = 0;
    card->due_day = (today_day >= 1u) ? today_day : 1u;
    card->last_review_day = 0u;
    return card;
}

static int srs_round_pos_float(float x) {
    if (x < 1.0f) return 1;
    return (int)(x + 0.5f);
}

void a7_srs_review(a7_srs_deck_t *deck,
                   a7_srs_card_t *card,
                   a7_srs_grade_t grade,
                   uint64_t today_day) {
    if (!card) return;
    if (today_day < 1u) today_day = 1u;

    if (card->ease <= 0.0f) {
        card->ease = SRS_DEFAULT_EASE;
    } else if (card->ease < SRS_MIN_EASE) {
        card->ease = SRS_MIN_EASE;
    }

    int q = (int)grade;
    if (q < 1) q = 1;
    if (q > 5) q = 5;

    /* Standard SuperMemo SM-2 ease factor update */
    float diff = (float)(5 - q);
    float next_ease = card->ease + (0.1f - diff * (0.08f + diff * 0.02f));
    if (next_ease < SRS_MIN_EASE) next_ease = SRS_MIN_EASE;
    if (next_ease > SRS_MAX_EASE) next_ease = SRS_MAX_EASE;

    if (grade == A7_SRS_AGAIN || q < 3) {
        card->reps = 0;
        card->interval_days = 1;
        card->lapses++;
    } else {
        card->reps++;
        float base_days;
        if (card->reps == 1) {
            base_days = 1.0f;
        } else if (card->reps == 2) {
            base_days = 6.0f;
        } else {
            int prev = (card->interval_days > 0) ? card->interval_days : 1;
            base_days = (float)prev * card->ease;
        }

        if (grade == A7_SRS_HARD) {
            base_days *= 0.8f;
        } else if (grade == A7_SRS_EASY) {
            base_days *= 1.3f;
        }

        int iv = srs_round_pos_float(base_days);
        if (grade == A7_SRS_EASY && card->reps == 1 && iv < 2) {
            iv = 2; /* Distinct easy jump on first exposure */
        }
        if (iv < 1) iv = 1;
        if (iv > 3650) iv = 3650;
        card->interval_days = iv;
    }

    card->ease = next_ease;
    card->last_review_day = today_day;
    card->due_day = today_day + (uint64_t)card->interval_days;

    if (deck) {
        deck->total_reviews++;
        if (deck->last_study_day == 0u) {
            deck->streak_days = 1u;
            deck->today_reviews = 1u;
            deck->last_study_day = today_day;
        } else if (today_day == deck->last_study_day) {
            deck->today_reviews++;
            if (deck->streak_days == 0u) deck->streak_days = 1u;
        } else if (today_day == deck->last_study_day + 1u) {
            deck->streak_days++;
            deck->today_reviews = 1u;
            deck->last_study_day = today_day;
        } else if (today_day > deck->last_study_day + 1u) {
            deck->streak_days = 1u;
            deck->today_reviews = 1u;
            deck->last_study_day = today_day;
        } else {
            /* Clock moved backwards: count review without breaking streak */
            deck->today_reviews++;
        }
    }
}

size_t a7_srs_get_due_indices(const a7_srs_deck_t *deck,
                              uint64_t today_day,
                              size_t *out_idx,
                              size_t cap) {
    if (!deck || !out_idx || cap == 0u) return 0u;
    if (today_day < 1u) today_day = 1u;

    size_t count = deck->count;
    if (count > A7_SRS_MAX_CARDS) count = A7_SRS_MAX_CARDS;

    size_t due_list[A7_SRS_MAX_CARDS];
    size_t n = 0;
    for (size_t i = 0; i < count; i++) {
        if (deck->cards[i].due_day <= today_day) {
            due_list[n++] = i;
        }
    }

    /* Stable insertion sort: most overdue first, then highest lapses first */
    for (size_t i = 1u; i < n; i++) {
        size_t cur = due_list[i];
        const a7_srs_card_t *cc = &deck->cards[cur];
        size_t j = i;
        while (j > 0u) {
            const a7_srs_card_t *pc = &deck->cards[due_list[j - 1u]];
            bool cur_before = false;
            if (cc->due_day < pc->due_day) {
                cur_before = true;
            } else if (cc->due_day == pc->due_day && cc->lapses > pc->lapses) {
                cur_before = true;
            }
            if (!cur_before) break;
            due_list[j] = due_list[j - 1u];
            j--;
        }
        due_list[j] = cur;
    }

    size_t written = (n < cap) ? n : cap;
    for (size_t i = 0; i < written; i++) {
        out_idx[i] = due_list[i];
    }
    return written;
}

void a7_srs_stats(const a7_srs_deck_t *deck,
                  uint64_t today_day,
                  size_t *out_total,
                  size_t *out_due,
                  size_t *out_mastered) {
    if (out_total)    *out_total = 0u;
    if (out_due)      *out_due = 0u;
    if (out_mastered) *out_mastered = 0u;
    if (!deck) return;
    if (today_day < 1u) today_day = 1u;

    size_t count = deck->count;
    if (count > A7_SRS_MAX_CARDS) count = A7_SRS_MAX_CARDS;

    size_t due = 0u;
    size_t mastered = 0u;
    for (size_t i = 0; i < count; i++) {
        const a7_srs_card_t *c = &deck->cards[i];
        if (c->due_day <= today_day) due++;
        if (c->reps >= 3 && c->interval_days >= 14) mastered++;
    }

    if (out_total)    *out_total = count;
    if (out_due)      *out_due = due;
    if (out_mastered) *out_mastered = mastered;
}

static size_t srs_gcd(size_t a, size_t b) {
    while (b != 0u) {
        size_t t = a % b;
        a = b;
        b = t;
    }
    return a;
}

size_t a7_srs_seed_from_dict(a7_srs_deck_t *deck,
                             size_t target_new,
                             uint64_t today_day) {
    if (!deck || target_new == 0u) return 0u;
    size_t dict_n = a7_dict_builtin_count();
    if (dict_n == 0u) return 0u;
    if (today_day < 1u) today_day = 1u;

    /* Pick a deterministic coprime stride across the sorted A-Z lexicon so each
     * batch covers diverse letters while visiting every dictionary entry once. */
    size_t stride = dict_n / 17u;
    if (stride < 1u) stride = 1u;
    while (stride < dict_n && srs_gcd(stride, dict_n) != 1u) {
        stride++;
    }
    if (stride >= dict_n) stride = 1u;

    size_t added = 0u;
    for (size_t k = 0; k < dict_n && added < target_new && deck->count < A7_SRS_MAX_CARDS; k++) {
        size_t idx = (k * stride) % dict_n;
        a7_dict_entry_t entry;
        if (!a7_dict_builtin_get(idx, &entry) || entry.word[0] == '\0') {
            continue;
        }
        size_t before = deck->count;
        if (a7_srs_find_or_add(deck, entry.word, today_day) != NULL &&
            deck->count > before) {
            added++;
        }
    }
    return added;
}
