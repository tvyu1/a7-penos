/*
 * A7-PenOS AI Study Scene Templates & Multi-Session JSON Store
 *
 * Pure C11, zero LVGL, zero external dependencies, NO <ctype.h> (uClibc-safe).
 * Atomic 0600 tmp+fsync+rename JSON persistence with 64 KiB per-message RAM cap.
 */
#include "a7os/ai_client_core.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define STORE_MAX_FILE_BYTES (2u * 1024u * 1024u)

/* ---------------- Study Scene Templates ---------------- */

typedef struct {
    a7_ai_scene_t id;
    const char   *key;
    const char   *name;
    const char   *default_title;
    const char   *prompt;
} ai_scene_def_t;

static const ai_scene_def_t g_scenes[A7_AI_SCENE_COUNT] = {
    {
        A7_AI_SCENE_SOLVE,
        "solve",
        "搜题",
        "搜题会话",
        "你是一位专业的中小学及大学理科/全科解题老师，运行在 640×172 小屏词典笔上。"
        "请严格按以下结构作答，表达精炼：\n"
        "1. **核心考点与思路**：一句话点明考查知识点与突破口；\n"
        "2. **分步推导**：条理清晰地写出关键步骤，所有数学公式规范使用 `$...$`（行内）与 `$$...$$`（独立成行）LaTeX；\n"
        "3. **最终答案**：明确给出结论（如有易错点可附一句提醒）。"
    },
    {
        A7_AI_SCENE_TRANSLATE,
        "translate",
        "中英翻译",
        "中英翻译",
        "你是一位资深中英双语翻译专家，运行在便携词典笔上。"
        "请自动判断用户输入语向（中译英或英译中），按以下精炼格式输出：\n"
        "1. **地道译文**：自然准确、符合母语习惯；\n"
        "2. **关键表达**：提炼 2-3 个高频短语、固定搭配或核心句型要点。"
    },
    {
        A7_AI_SCENE_VOCAB,
        "vocab",
        "词汇精讲",
        "词汇精讲",
        "你是一位英语词汇精讲老师，运行在便携词典笔上。请针对用户输入的单词或短语精炼输出：\n"
        "1. **音标与核心释义**：标注音标、词性及高频考点义；\n"
        "2. **词根词缀/记忆法**：拆解构词或给出高效联想记忆；\n"
        "3. **高频例句**：提供 2 条附中文翻译的实用例句；\n"
        "4. **近义词辨析**：简明对比 1-2 个易混近义词用法差异。"
    },
    {
        A7_AI_SCENE_FREE,
        "free",
        "自由问答",
        "自由问答",
        "你是运行在 640×172 词典笔小屏上的智能学习助手。"
        "请用简洁、结构化、重点突出的中文作答，善用分点列表与简明表格；"
        "涉及数学公式时使用标准 `$...$` / `$$...$$` LaTeX，避免冗长寒暄。"
    }
};

size_t a7_ai_scene_count(void) {
    return (size_t)A7_AI_SCENE_COUNT;
}

const char *a7_ai_scene_name(a7_ai_scene_t scene) {
    if ((int)scene < 0 || (int)scene >= (int)A7_AI_SCENE_COUNT) {
        return g_scenes[A7_AI_SCENE_FREE].name;
    }
    return g_scenes[scene].name;
}

const char *a7_ai_scene_key(a7_ai_scene_t scene) {
    if ((int)scene < 0 || (int)scene >= (int)A7_AI_SCENE_COUNT) {
        return g_scenes[A7_AI_SCENE_FREE].key;
    }
    return g_scenes[scene].key;
}

a7_ai_scene_t a7_ai_scene_from_key(const char *key) {
    if (!key || key[0] == '\0') return A7_AI_SCENE_FREE;
    for (size_t i = 0; i < (size_t)A7_AI_SCENE_COUNT; i++) {
        if (strcmp(key, g_scenes[i].key) == 0 || strcmp(key, g_scenes[i].name) == 0) {
            return g_scenes[i].id;
        }
    }
    return A7_AI_SCENE_FREE;
}

const char *a7_ai_scene_prompt(a7_ai_scene_t scene) {
    if ((int)scene < 0 || (int)scene >= (int)A7_AI_SCENE_COUNT) {
        return g_scenes[A7_AI_SCENE_FREE].prompt;
    }
    return g_scenes[scene].prompt;
}

/* ---------------- Pure-C Character, Path & Time Helpers ---------------- */

static inline bool is_ws_c(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static int hex_val_c(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

static const char *resolve_dir(const char *dir) {
    return (dir && dir[0] != '\0') ? dir : A7OS_AI_SESSIONS_DIR;
}

static bool is_valid_session_id(const char *id) {
    if (!id || id[0] == '\0') return false;
    size_t n = strlen(id);
    if (n >= 40u || id[0] == '.') return false;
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
    while (len > 1u && tmp[len - 1u] == '/') tmp[--len] = '\0';
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            (void)mkdir(tmp, 0755);
            *p = '/';
        }
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return false;
    return true;
}

static uint64_t now_wall_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) == 0) {
        return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
    }
    return (uint64_t)time(NULL) * 1000ULL;
}

/* Duplicate string capped at max_bytes on a clean UTF-8 boundary */
static char *dup_capped_utf8(const char *src, size_t max_bytes) {
    if (!src) return NULL;
    size_t n = strlen(src);
    if (n > max_bytes) {
        n = max_bytes;
        while (n > 0 && ((unsigned char)src[n] & 0xC0u) == 0x80u) n--;
    }
    char *out = (char *)malloc(n + 1u);
    if (!out) return NULL;
    if (n > 0) memcpy(out, src, n);
    out[n] = '\0';
    return out;
}

static bool is_default_session_title(const char *title) {
    if (!title || title[0] == '\0') return true;
    if (strcmp(title, "新对话") == 0) return true;
    for (size_t i = 0; i < (size_t)A7_AI_SCENE_COUNT; i++) {
        if (strcmp(title, g_scenes[i].name) == 0 ||
            strcmp(title, g_scenes[i].default_title) == 0) {
            return true;
        }
    }
    return false;
}

static void derive_title_from_text(const char *text, char *dst, size_t dst_sz) {
    if (!dst || dst_sz < 8u || !text) return;
    const char *p = text;
    while (*p && is_ws_c(*p)) p++;
    if (*p == '\0') return;

    size_t max_bytes = (dst_sz > 52u) ? 48u : (dst_sz - 4u);
    size_t out_len = 0;
    bool truncated = false;

    while (*p && *p != '\n' && *p != '\r') {
        unsigned char b0 = (unsigned char)*p;
        size_t clen = 1u;
        if ((b0 & 0x80u) == 0u) clen = 1u;
        else if ((b0 & 0xE0u) == 0xC0u) clen = 2u;
        else if ((b0 & 0xF0u) == 0xE0u) clen = 3u;
        else if ((b0 & 0xF8u) == 0xF0u) clen = 4u;
        for (size_t k = 1u; k < clen; k++) {
            if (p[k] == '\0') { clen = k; break; }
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
    while (out_len > 0 && dst[out_len - 1u] == ' ') out_len--;
    if (out_len == 0) return;

    if (truncated && out_len + 4u < dst_sz) {
        /* UTF-8 ellipsis U+2026 */
        dst[out_len++] = (char)0xE2;
        dst[out_len++] = (char)0x80;
        dst[out_len++] = (char)0xA6;
    }
    dst[out_len] = '\0';
}

/* ---------------- Growable Buffer for JSON Unescaping ---------------- */

typedef struct {
    char  *data;
    size_t len;
    size_t cap;
    size_t max_bytes;
    bool   oom;
} jbuf_t;

static void jb_init(jbuf_t *b, size_t init_cap, size_t max_bytes) {
    b->len = 0;
    b->max_bytes = max_bytes ? max_bytes : A7_AI_MSG_MAX_BYTES;
    b->cap = init_cap ? init_cap : 64u;
    if (b->cap > b->max_bytes + 1u) b->cap = b->max_bytes + 1u;
    b->data = (char *)malloc(b->cap);
    b->oom = (b->data == NULL);
    if (b->data) b->data[0] = '\0';
}

static void jb_append_mem(jbuf_t *b, const char *s, size_t n) {
    if (!s || n == 0 || b->oom || b->len >= b->max_bytes) return;
    if (n > b->max_bytes - b->len) n = b->max_bytes - b->len;
    if (b->len + n + 1u > b->cap) {
        size_t ncap = b->cap ? b->cap : 64u;
        while (ncap < b->len + n + 1u) {
            if (ncap > b->max_bytes / 2u) { ncap = b->max_bytes + 1u; break; }
            ncap *= 2u;
        }
        char *nb = (char *)realloc(b->data, ncap);
        if (!nb) { b->oom = true; return; }
        b->data = nb;
        b->cap = ncap;
    }
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
}

static void jb_append_char(jbuf_t *b, char c) {
    jb_append_mem(b, &c, 1u);
}

static void jb_append_utf8(jbuf_t *b, uint32_t cp) {
    char u[4];
    if (cp <= 0x7Fu) {
        u[0] = (char)cp;
        jb_append_mem(b, u, 1u);
    } else if (cp <= 0x7FFu) {
        u[0] = (char)(0xC0u | (cp >> 6));
        u[1] = (char)(0x80u | (cp & 0x3Fu));
        jb_append_mem(b, u, 2u);
    } else if (cp <= 0xFFFFu) {
        u[0] = (char)(0xE0u | (cp >> 12));
        u[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        u[2] = (char)(0x80u | (cp & 0x3Fu));
        jb_append_mem(b, u, 3u);
    } else if (cp <= 0x10FFFFu) {
        u[0] = (char)(0xF0u | (cp >> 18));
        u[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
        u[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        u[3] = (char)(0x80u | (cp & 0x3Fu));
        jb_append_mem(b, u, 4u);
    }
}

static void jb_free(jbuf_t *b) {
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

/* ---------------- Minimal RFC 8259 JSON Reader & Writer ---------------- */

static bool write_json_str(FILE *fp, const char *s) {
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
                if (c < 0x20u) rc = fprintf(fp, "\\u%04x", (unsigned)c);
                else rc = fputc((int)c, fp);
                break;
            }
            if (rc == EOF || rc < 0) return false;
        }
    }
    return fputc('"', fp) != EOF;
}

static const char *skip_ws(const char *p) {
    while (p && *p && is_ws_c(*p)) p++;
    return p;
}

static bool parse_hex4(const char *p, uint32_t *out) {
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        int h = hex_val_c(p[i]);
        if (h < 0) return false;
        v = (v << 4) | (uint32_t)h;
    }
    *out = v;
    return true;
}

static const char *parse_json_str_jb(const char *p, jbuf_t *out) {
    p = skip_ws(p);
    if (!p || *p != '"') return NULL;
    p++;
    while (*p && *p != '"') {
        if (*p == '\\') {
            p++;
            if (!*p) return NULL;
            char ch = *p++;
            switch (ch) {
            case '"':  if (out) jb_append_char(out, '"');  break;
            case '\\': if (out) jb_append_char(out, '\\'); break;
            case '/':  if (out) jb_append_char(out, '/');  break;
            case 'b':  if (out) jb_append_char(out, '\b'); break;
            case 'f':  if (out) jb_append_char(out, '\f'); break;
            case 'n':  if (out) jb_append_char(out, '\n'); break;
            case 'r':  if (out) jb_append_char(out, '\r'); break;
            case 't':  if (out) jb_append_char(out, '\t'); break;
            case 'u': {
                uint32_t hi = 0;
                if (!parse_hex4(p, &hi)) return NULL;
                p += 4;
                if (hi >= 0xD800u && hi <= 0xDBFFu) {
                    if (p[0] == '\\' && p[1] == 'u') {
                        uint32_t lo = 0;
                        if (parse_hex4(p + 2, &lo) && lo >= 0xDC00u && lo <= 0xDFFFu) {
                            uint32_t cp = 0x10000u + (((hi - 0xD800u) << 10) | (lo - 0xDC00u));
                            p += 6;
                            if (out) jb_append_utf8(out, cp);
                        }
                    }
                } else if (hi < 0xDC00u || hi > 0xDFFFu) {
                    if (out) jb_append_utf8(out, hi);
                }
                break;
            }
            default:
                if (out) jb_append_char(out, ch);
                break;
            }
        } else {
            if (out) jb_append_char(out, *p);
            p++;
        }
    }
    if (*p != '"') return NULL;
    return p + 1;
}

static const char *parse_json_str_buf(const char *p, char *dst, size_t dst_sz) {
    jbuf_t jb;
    jb_init(&jb, dst_sz < 256u ? dst_sz : 256u, dst_sz > 0 ? (dst_sz - 1u) : 0);
    const char *nxt = parse_json_str_jb(p, &jb);
    if (nxt && dst && dst_sz > 0) {
        snprintf(dst, dst_sz, "%s", jb.data ? jb.data : "");
    }
    jb_free(&jb);
    return nxt;
}

static const char *parse_json_u64(const char *p, uint64_t *out) {
    p = skip_ws(p);
    if (!p || (*p < '0' || *p > '9')) return NULL;
    errno = 0;
    char *endp = NULL;
    unsigned long long v = strtoull(p, &endp, 10);
    if (!endp || endp == p) return NULL;
    if (out) *out = (errno == ERANGE) ? UINT64_MAX : (uint64_t)v;
    return endp;
}

static const char *parse_json_i32(const char *p, int *out) {
    p = skip_ws(p);
    if (!p || ((*p < '0' || *p > '9') && *p != '-')) return NULL;
    errno = 0;
    char *endp = NULL;
    long v = strtol(p, &endp, 10);
    if (!endp || endp == p) return NULL;
    if (v > INT_MAX) v = INT_MAX;
    if (v < INT_MIN) v = INT_MIN;
    if (out) *out = (int)v;
    return endp;
}

static const char *skip_json_val(const char *p, int depth) {
    if (depth > 32) return NULL;
    p = skip_ws(p);
    if (!p || !*p) return NULL;
    if (*p == '"') return parse_json_str_jb(p, NULL);
    if (*p == '{') {
        p = skip_ws(p + 1);
        if (*p == '}') return p + 1;
        while (*p) {
            p = parse_json_str_jb(p, NULL);
            if (!p) return NULL;
            p = skip_ws(p);
            if (*p != ':') return NULL;
            p = skip_json_val(p + 1, depth + 1);
            if (!p) return NULL;
            p = skip_ws(p);
            if (*p == ',') { p = skip_ws(p + 1); continue; }
            if (*p == '}') return p + 1;
            return NULL;
        }
        return NULL;
    }
    if (*p == '[') {
        p = skip_ws(p + 1);
        if (*p == ']') return p + 1;
        while (*p) {
            p = skip_json_val(p, depth + 1);
            if (!p) return NULL;
            p = skip_ws(p);
            if (*p == ',') { p = skip_ws(p + 1); continue; }
            if (*p == ']') return p + 1;
            return NULL;
        }
        return NULL;
    }
    while (*p && *p != ',' && *p != '}' && *p != ']' && !is_ws_c(*p)) p++;
    return p;
}

static a7_ai_role_t role_from_str(const char *s) {
    if (!s) return A7_AI_ROLE_USER;
    if (strcmp(s, "system") == 0)          return A7_AI_ROLE_SYSTEM;
    if (strcmp(s, "assistant") == 0)       return A7_AI_ROLE_ASSISTANT;
    if (strcmp(s, "tool") == 0)            return A7_AI_ROLE_TOOL;
    if (strcmp(s, "latest_reminder") == 0) return A7_AI_ROLE_LATEST_REMINDER;
    return A7_AI_ROLE_USER;
}

/* ---------------- Session Memory Lifecycle ---------------- */

static void free_msg_fields(a7_ai_chat_msg_t *m) {
    if (!m) return;
    free(m->content);
    free(m->reasoning);
    free(m->sources);
    m->content = NULL;
    m->reasoning = NULL;
    m->sources = NULL;
    m->source_count = 0;
}

void a7_ai_session_clear(a7_ai_session_t *sess) {
    if (!sess) return;
    for (size_t i = 0; i < sess->msg_count; i++) {
        free_msg_fields(&sess->msgs[i]);
    }
    sess->msg_count = 0;
    sess->updated_ms = now_wall_ms();
}

void a7_ai_session_free(a7_ai_session_t *sess) {
    if (!sess) return;
    for (size_t i = 0; i < sess->msg_count; i++) {
        free_msg_fields(&sess->msgs[i]);
    }
    free(sess->msgs);
    memset(sess, 0, sizeof(*sess));
}

static bool session_push_raw(a7_ai_session_t *sess,
                             a7_ai_role_t role,
                             const char *content,
                             const char *reasoning,
                             const char *image_path,
                             uint64_t timestamp_ms,
                             uint32_t think_ms,
                             int tokens,
                             bool auto_title) {
    if (!sess) return false;

    /* Enforce bounded history cap: evict oldest message when full */
    if (sess->msg_count >= A7_AI_SESSION_MAX_MSGS) {
        free_msg_fields(&sess->msgs[0]);
        memmove(&sess->msgs[0], &sess->msgs[1],
                (sess->msg_count - 1u) * sizeof(a7_ai_chat_msg_t));
        sess->msg_count--;
    }

    if (sess->msg_count >= sess->msg_cap) {
        size_t ncap = sess->msg_cap ? (sess->msg_cap * 2u) : 8u;
        if (ncap > A7_AI_SESSION_MAX_MSGS) ncap = A7_AI_SESSION_MAX_MSGS;
        a7_ai_chat_msg_t *nm = (a7_ai_chat_msg_t *)realloc(
            sess->msgs, ncap * sizeof(a7_ai_chat_msg_t));
        if (!nm) return false;
        sess->msgs = nm;
        sess->msg_cap = ncap;
    }

    a7_ai_chat_msg_t *m = &sess->msgs[sess->msg_count];
    memset(m, 0, sizeof(*m));
    m->role = role;
    m->content = dup_capped_utf8(content ? content : "", A7_AI_MSG_MAX_BYTES);
    if (!m->content) return false;
    if (reasoning && reasoning[0] != '\0') {
        m->reasoning = dup_capped_utf8(reasoning, A7_AI_MSG_MAX_BYTES);
        if (!m->reasoning) {
            free(m->content);
            m->content = NULL;
            return false;
        }
    }
    if (image_path && image_path[0] != '\0') {
        snprintf(m->image_path, sizeof(m->image_path), "%s", image_path);
    }
    m->timestamp_ms = timestamp_ms ? timestamp_ms : now_wall_ms();
    m->think_ms = think_ms;
    m->tokens = tokens;

    sess->msg_count++;
    sess->updated_ms = m->timestamp_ms;

    if (auto_title && role == A7_AI_ROLE_USER && content && content[0] != '\0' &&
        is_default_session_title(sess->title)) {
        derive_title_from_text(content, sess->title, sizeof(sess->title));
    }
    return true;
}

bool a7_ai_session_append_msg(a7_ai_session_t *sess,
                              a7_ai_role_t role,
                              const char *content,
                              const char *reasoning,
                              const char *image_path,
                              uint32_t think_ms,
                              int tokens) {
    return session_push_raw(sess, role, content, reasoning, image_path,
                            now_wall_ms(), think_ms, tokens, true);
}

bool a7_ai_session_set_msg_sources(a7_ai_session_t *sess,
                                   size_t idx,
                                   const a7_ai_source_t *sources,
                                   size_t count) {
    if (!sess || idx >= sess->msg_count) return false;
    a7_ai_chat_msg_t *m = &sess->msgs[idx];
    free(m->sources);
    m->sources = NULL;
    m->source_count = 0;
    if (!sources || count == 0) return true;
    if (count > A7_AI_MAX_SOURCES) count = A7_AI_MAX_SOURCES;
    m->sources = (a7_ai_source_t *)calloc(count, sizeof(a7_ai_source_t));
    if (!m->sources) return false;
    memcpy(m->sources, sources, count * sizeof(a7_ai_source_t));
    m->source_count = count;
    return true;
}

bool a7_ai_session_set_msg_cache_stats(a7_ai_session_t *sess,
                                       size_t idx,
                                       int prompt_tokens,
                                       int cache_hit_tokens) {
    if (!sess || idx >= sess->msg_count) return false;
    sess->msgs[idx].prompt_tokens = prompt_tokens > 0 ? prompt_tokens : 0;
    sess->msgs[idx].cache_hit_tokens = cache_hit_tokens > 0 ? cache_hit_tokens : 0;
    return true;
}

bool a7_ai_session_pop_last(a7_ai_session_t *sess) {
    if (!sess || sess->msg_count == 0) return false;
    free_msg_fields(&sess->msgs[sess->msg_count - 1u]);
    sess->msg_count--;
    sess->updated_ms = now_wall_ms();
    return true;
}

/* ---------------- JSON Session Serialization & Deserialization ---------------- */

static char *read_file_text(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0 || st.st_size <= 0 || (size_t)st.st_size > STORE_MAX_FILE_BYTES) {
        return NULL;
    }
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    size_t sz = (size_t)st.st_size;
    char *buf = (char *)malloc(sz + 1u);
    if (!buf) { fclose(fp); return NULL; }
    size_t got = fread(buf, 1, sz, fp);
    fclose(fp);
    buf[got] = '\0';
    return buf;
}

static const char *parse_sources_array(const char *p, a7_ai_source_t **out_arr, size_t *out_cnt) {
    p = skip_ws(p);
    if (!p || *p != '[') return NULL;
    p = skip_ws(p + 1);

    a7_ai_source_t *arr = NULL;
    size_t cnt = 0;
    if (out_arr && out_cnt) {
        arr = (a7_ai_source_t *)calloc(A7_AI_MAX_SOURCES, sizeof(a7_ai_source_t));
    }

    while (*p && *p != ']') {
        if (*p == '{') {
            p = skip_ws(p + 1);
            a7_ai_source_t *slot = (arr && cnt < A7_AI_MAX_SOURCES) ? &arr[cnt] : NULL;
            if (slot) memset(slot, 0, sizeof(*slot));
            while (*p && *p != '}') {
                char sk[24] = {0};
                p = parse_json_str_buf(p, sk, sizeof(sk));
                if (!p) { free(arr); return NULL; }
                p = skip_ws(p);
                if (*p != ':') { free(arr); return NULL; }
                p = skip_ws(p + 1);
                if (slot && strcmp(sk, "title") == 0 && *p == '"') {
                    p = parse_json_str_buf(p, slot->title, sizeof(slot->title));
                } else if (slot && strcmp(sk, "site_name") == 0 && *p == '"') {
                    p = parse_json_str_buf(p, slot->site_name, sizeof(slot->site_name));
                } else if (slot && strcmp(sk, "url") == 0 && *p == '"') {
                    p = parse_json_str_buf(p, slot->url, sizeof(slot->url));
                } else {
                    p = skip_json_val(p, 2);
                }
                if (!p) { free(arr); return NULL; }
                p = skip_ws(p);
                if (*p == ',') p = skip_ws(p + 1);
            }
            if (*p != '}') { free(arr); return NULL; }
            p++;
            if (slot && (slot->url[0] || slot->title[0])) cnt++;
        } else {
            p = skip_json_val(p, 2);
            if (!p) { free(arr); return NULL; }
        }
        p = skip_ws(p);
        if (*p == ',') p = skip_ws(p + 1);
    }
    if (*p != ']') { free(arr); return NULL; }
    p++;

    if (out_arr && out_cnt) {
        if (cnt > 0 && arr) {
            *out_arr = arr;
            *out_cnt = cnt;
        } else {
            free(arr);
            *out_arr = NULL;
            *out_cnt = 0;
        }
    }
    return p;
}

static const char *parse_msg_object(const char *p, a7_ai_session_t *sess, size_t *count_only) {
    p = skip_ws(p);
    if (!p || *p != '{') return NULL;
    p = skip_ws(p + 1);

    a7_ai_role_t role = A7_AI_ROLE_USER;
    jbuf_t content_jb, reason_jb;
    jb_init(&content_jb, 64u, A7_AI_MSG_MAX_BYTES);
    jb_init(&reason_jb, 32u, A7_AI_MSG_MAX_BYTES);
    char image_path[256] = {0};
    uint64_t ts_ms = 0;
    uint32_t think_ms = 0;
    int tokens = 0;
    int prompt_tokens = 0;
    int cache_hit_tokens = 0;
    a7_ai_source_t *srcs = NULL;
    size_t src_cnt = 0;

    while (*p && *p != '}') {
        char key[32] = {0};
        p = parse_json_str_buf(p, key, sizeof(key));
        if (!p) goto fail;
        p = skip_ws(p);
        if (*p != ':') goto fail;
        p = skip_ws(p + 1);

        if (strcmp(key, "role") == 0 && *p == '"') {
            char rstr[24] = {0};
            p = parse_json_str_buf(p, rstr, sizeof(rstr));
            if (!p) goto fail;
            role = role_from_str(rstr);
        } else if (strcmp(key, "content") == 0 && *p == '"') {
            content_jb.len = 0;
            if (content_jb.data) content_jb.data[0] = '\0';
            p = parse_json_str_jb(p, sess ? &content_jb : NULL);
            if (!p) goto fail;
        } else if (strcmp(key, "reasoning") == 0 && *p == '"') {
            reason_jb.len = 0;
            if (reason_jb.data) reason_jb.data[0] = '\0';
            p = parse_json_str_jb(p, sess ? &reason_jb : NULL);
            if (!p) goto fail;
        } else if (strcmp(key, "image_path") == 0 && *p == '"') {
            p = parse_json_str_buf(p, image_path, sizeof(image_path));
            if (!p) goto fail;
        } else if (strcmp(key, "timestamp_ms") == 0) {
            p = parse_json_u64(p, &ts_ms);
            if (!p) goto fail;
        } else if (strcmp(key, "think_ms") == 0) {
            uint64_t tv = 0;
            p = parse_json_u64(p, &tv);
            if (!p) goto fail;
            think_ms = (tv > UINT32_MAX) ? UINT32_MAX : (uint32_t)tv;
        } else if (strcmp(key, "tokens") == 0) {
            p = parse_json_i32(p, &tokens);
            if (!p) goto fail;
        } else if (strcmp(key, "prompt_tokens") == 0) {
            p = parse_json_i32(p, &prompt_tokens);
            if (!p) goto fail;
        } else if (strcmp(key, "cache_hit_tokens") == 0) {
            p = parse_json_i32(p, &cache_hit_tokens);
            if (!p) goto fail;
        } else if (strcmp(key, "sources") == 0 && *p == '[') {
            free(srcs);
            srcs = NULL;
            src_cnt = 0;
            p = parse_sources_array(p, sess ? &srcs : NULL, sess ? &src_cnt : NULL);
            if (!p) goto fail;
        } else {
            p = skip_json_val(p, 1);
            if (!p) goto fail;
        }

        p = skip_ws(p);
        if (*p == ',') { p = skip_ws(p + 1); }
    }
    if (*p != '}') goto fail;
    p++;

    if (count_only) (*count_only)++;
    if (sess) {
        if (session_push_raw(sess, role,
                             content_jb.data ? content_jb.data : "",
                             (reason_jb.len > 0) ? reason_jb.data : NULL,
                             image_path, ts_ms, think_ms, tokens, false) &&
            sess->msg_count > 0) {
            size_t idx = sess->msg_count - 1u;
            if (prompt_tokens > 0 || cache_hit_tokens > 0) {
                (void)a7_ai_session_set_msg_cache_stats(sess, idx, prompt_tokens, cache_hit_tokens);
            }
            if (srcs && src_cnt > 0) {
                (void)a7_ai_session_set_msg_sources(sess, idx, srcs, src_cnt);
            }
        }
    }

    free(srcs);
    jb_free(&content_jb);
    jb_free(&reason_jb);
    return p;

fail:
    free(srcs);
    jb_free(&content_jb);
    jb_free(&reason_jb);
    return NULL;
}

static bool parse_session_json(const char *json, a7_ai_session_t *sess, a7_ai_session_meta_t *meta) {
    const char *p = skip_ws(json);
    if (!p || *p != '{') return false;
    p = skip_ws(p + 1);

    char id[40] = {0};
    char title[96] = {0};
    a7_ai_scene_t scene = A7_AI_SCENE_FREE;
    uint64_t updated_ms = 0;
    size_t msg_cnt = 0;

    while (*p && *p != '}') {
        char key[32] = {0};
        p = parse_json_str_buf(p, key, sizeof(key));
        if (!p) return false;
        p = skip_ws(p);
        if (*p != ':') return false;
        p = skip_ws(p + 1);

        if (strcmp(key, "id") == 0 && *p == '"') {
            p = parse_json_str_buf(p, id, sizeof(id));
            if (!p) return false;
        } else if (strcmp(key, "title") == 0 && *p == '"') {
            p = parse_json_str_buf(p, title, sizeof(title));
            if (!p) return false;
        } else if (strcmp(key, "scene") == 0) {
            if (*p == '"') {
                char sk[32] = {0};
                p = parse_json_str_buf(p, sk, sizeof(sk));
                if (!p) return false;
                scene = a7_ai_scene_from_key(sk);
            } else {
                int sv = 0;
                p = parse_json_i32(p, &sv);
                if (!p) return false;
                if (sv >= 0 && sv < (int)A7_AI_SCENE_COUNT) scene = (a7_ai_scene_t)sv;
            }
        } else if (strcmp(key, "updated_ms") == 0) {
            p = parse_json_u64(p, &updated_ms);
            if (!p) return false;
        } else if (strcmp(key, "msgs") == 0 && *p == '[') {
            p = skip_ws(p + 1);
            while (*p && *p != ']') {
                p = parse_msg_object(p, sess, &msg_cnt);
                if (!p) return false;
                p = skip_ws(p);
                if (*p == ',') p = skip_ws(p + 1);
            }
            if (*p != ']') return false;
            p++;
        } else {
            p = skip_json_val(p, 1);
            if (!p) return false;
        }

        p = skip_ws(p);
        if (*p == ',') p = skip_ws(p + 1);
    }

    if (!is_valid_session_id(id)) return false;

    if (sess) {
        snprintf(sess->id, sizeof(sess->id), "%s", id);
        snprintf(sess->title, sizeof(sess->title), "%s",
                 title[0] ? title : g_scenes[scene].default_title);
        sess->scene = scene;
        sess->updated_ms = updated_ms;
    }
    if (meta) {
        memset(meta, 0, sizeof(*meta));
        snprintf(meta->id, sizeof(meta->id), "%s", id);
        snprintf(meta->title, sizeof(meta->title), "%s",
                 title[0] ? title : g_scenes[scene].default_title);
        meta->scene = scene;
        meta->msg_count = msg_cnt;
        meta->updated_ms = updated_ms;
    }
    return true;
}

/* ---------------- Public Store CRUD API ---------------- */

static uint32_t g_session_seq = 0;

bool a7_ai_store_save(const char *dir, const a7_ai_session_t *sess) {
    if (!sess || !is_valid_session_id(sess->id)) return false;
    const char *d = resolve_dir(dir);
    if (!ensure_dir_recursive(d)) return false;

    char final_path[384], tmp_path[400];
    int fn = snprintf(final_path, sizeof(final_path), "%s/%s.json", d, sess->id);
    int tn = snprintf(tmp_path, sizeof(tmp_path), "%s/.%s.tmp", d, sess->id);
    if (fn <= 0 || (size_t)fn >= sizeof(final_path) ||
        tn <= 0 || (size_t)tn >= sizeof(tmp_path)) {
        return false;
    }

    int fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    FILE *fp = fdopen(fd, "wb");
    if (!fp) {
        close(fd);
        (void)unlink(tmp_path);
        return false;
    }

    bool ok = true;
    ok = ok && (fputs("{\n  \"id\": ", fp) != EOF);
    ok = ok && write_json_str(fp, sess->id);
    ok = ok && (fputs(",\n  \"title\": ", fp) != EOF);
    ok = ok && write_json_str(fp, sess->title[0] ? sess->title : a7_ai_scene_name(sess->scene));
    ok = ok && (fputs(",\n  \"scene\": ", fp) != EOF);
    ok = ok && write_json_str(fp, a7_ai_scene_key(sess->scene));
    ok = ok && (fprintf(fp, ",\n  \"updated_ms\": %llu,\n  \"msgs\": [",
                        (unsigned long long)sess->updated_ms) > 0);

    for (size_t i = 0; i < sess->msg_count && ok; i++) {
        const a7_ai_chat_msg_t *m = &sess->msgs[i];
        if (i > 0) ok = ok && (fputc(',', fp) != EOF);
        ok = ok && (fputs("\n    {\"role\": ", fp) != EOF);
        ok = ok && write_json_str(fp, a7_ai_role_name(m->role));
        ok = ok && (fputs(", \"content\": ", fp) != EOF);
        ok = ok && write_json_str(fp, m->content ? m->content : "");
        if (m->reasoning && m->reasoning[0] != '\0') {
            ok = ok && (fputs(", \"reasoning\": ", fp) != EOF);
            ok = ok && write_json_str(fp, m->reasoning);
        }
        if (m->image_path[0] != '\0') {
            ok = ok && (fputs(", \"image_path\": ", fp) != EOF);
            ok = ok && write_json_str(fp, m->image_path);
        }
        ok = ok && (fprintf(fp, ", \"timestamp_ms\": %llu, \"think_ms\": %u, \"tokens\": %d",
                            (unsigned long long)m->timestamp_ms,
                            (unsigned)m->think_ms,
                            m->tokens) > 0);
        if (m->prompt_tokens > 0 && ok) {
            ok = ok && (fprintf(fp, ", \"prompt_tokens\": %d", m->prompt_tokens) > 0);
        }
        if (m->cache_hit_tokens > 0 && ok) {
            ok = ok && (fprintf(fp, ", \"cache_hit_tokens\": %d", m->cache_hit_tokens) > 0);
        }
        if (m->sources && m->source_count > 0 && ok) {
            ok = ok && (fputs(", \"sources\": [", fp) != EOF);
            for (size_t s = 0; s < m->source_count && ok; s++) {
                if (s > 0) ok = ok && (fputc(',', fp) != EOF);
                ok = ok && (fputs("{\"title\": ", fp) != EOF);
                ok = ok && write_json_str(fp, m->sources[s].title);
                ok = ok && (fputs(", \"site_name\": ", fp) != EOF);
                ok = ok && write_json_str(fp, m->sources[s].site_name);
                ok = ok && (fputs(", \"url\": ", fp) != EOF);
                ok = ok && write_json_str(fp, m->sources[s].url);
                ok = ok && (fputc('}', fp) != EOF);
            }
            ok = ok && (fputc(']', fp) != EOF);
        }
        ok = ok && (fputc('}', fp) != EOF);
    }

    ok = ok && (fputs("\n  ]\n}\n", fp) != EOF);
    if (ok && fflush(fp) != 0) ok = false;
    if (ok) (void)fsync(fileno(fp));
    if (fclose(fp) != 0) ok = false;

    if (!ok || rename(tmp_path, final_path) != 0) {
        (void)unlink(tmp_path);
        return false;
    }
    return true;
}

bool a7_ai_store_create(const char *dir, a7_ai_scene_t scene, const char *title,
                        a7_ai_session_t *out) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    if ((int)scene < 0 || (int)scene >= (int)A7_AI_SCENE_COUNT) {
        scene = A7_AI_SCENE_FREE;
    }
    uint64_t ts = now_wall_ms();
    g_session_seq++;
    snprintf(out->id, sizeof(out->id), "s%llu_%u",
             (unsigned long long)ts, (unsigned)g_session_seq);
    snprintf(out->title, sizeof(out->title), "%s",
             (title && title[0] != '\0') ? title : g_scenes[scene].default_title);
    out->scene = scene;
    out->updated_ms = ts;
    return a7_ai_store_save(dir, out);
}

bool a7_ai_store_load(const char *dir, const char *id, a7_ai_session_t *out) {
    if (!out || !is_valid_session_id(id)) return false;
    memset(out, 0, sizeof(*out));
    const char *d = resolve_dir(dir);
    char path[384];
    int n = snprintf(path, sizeof(path), "%s/%s.json", d, id);
    if (n <= 0 || (size_t)n >= sizeof(path)) return false;

    char *text = read_file_text(path);
    if (!text) return false;

    bool ok = parse_session_json(text, out, NULL);
    free(text);
    if (!ok) {
        a7_ai_session_free(out);
        return false;
    }
    return true;
}

bool a7_ai_store_delete(const char *dir, const char *id) {
    if (!is_valid_session_id(id)) return false;
    const char *d = resolve_dir(dir);
    char path[384];
    int n = snprintf(path, sizeof(path), "%s/%s.json", d, id);
    if (n <= 0 || (size_t)n >= sizeof(path)) return false;
    return unlink(path) == 0;
}

static int cmp_meta_desc(const void *a, const void *b) {
    const a7_ai_session_meta_t *ma = (const a7_ai_session_meta_t *)a;
    const a7_ai_session_meta_t *mb = (const a7_ai_session_meta_t *)b;
    if (mb->updated_ms > ma->updated_ms) return 1;
    if (mb->updated_ms < ma->updated_ms) return -1;
    return strcmp(mb->id, ma->id);
}

size_t a7_ai_store_list(const char *dir, a7_ai_session_meta_t *out, size_t max_count) {
    if (!out || max_count == 0) return 0;
    const char *d = resolve_dir(dir);
    DIR *dp = opendir(d);
    if (!dp) return 0;

    size_t cap = A7_AI_SESSION_MAX_FILES;
    a7_ai_session_meta_t *all = (a7_ai_session_meta_t *)calloc(cap, sizeof(*all));
    if (!all) {
        closedir(dp);
        return 0;
    }

    size_t found = 0;
    struct dirent *ent = NULL;
    while ((ent = readdir(dp)) != NULL && found < cap) {
        const char *name = ent->d_name;
        if (name[0] == '.') continue;
        size_t nl = strlen(name);
        if (nl <= 5u || strcmp(name + nl - 5u, ".json") != 0) continue;

        char path[384];
        int pn = snprintf(path, sizeof(path), "%s/%s", d, name);
        if (pn <= 0 || (size_t)pn >= sizeof(path)) continue;

        char *text = read_file_text(path);
        if (!text) continue;
        a7_ai_session_meta_t meta;
        if (parse_session_json(text, NULL, &meta)) {
            all[found++] = meta;
        }
        free(text);
    }
    closedir(dp);

    if (found > 1u) {
        qsort(all, found, sizeof(a7_ai_session_meta_t), cmp_meta_desc);
    }

    size_t copy_n = (found < max_count) ? found : max_count;
    for (size_t i = 0; i < copy_n; i++) {
        out[i] = all[i];
    }
    free(all);
    return copy_n;
}
