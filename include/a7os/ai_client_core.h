#ifndef A7OS_AI_CLIENT_CORE_H
#define A7OS_AI_CLIENT_CORE_H

/*
 * A7-PenOS AI Client Core Engine
 *
 * Modules:
 *  1. src/ai_math_render.c   (pure C11, zero LVGL):
 *       - Thread-safe libtexprintf wrapper for 2D Unicode block equations
 *       - Compact single-line Unicode renderer for inline math spans
 *       - Streaming Markdown sanitizer (auto-closes fences, math blocks & emphasis,
 *         normalizes \[...\] -> $$...$$ and \(...\) -> $...$)
 *  2. src/ai_session_store.c (pure C11, zero LVGL):
 *       - 4 study scene prompt templates (Solve / Translate / Vocab / Free QA)
 *       - Atomic multi-session JSON persistence with bounded RAM caps (64 KiB/msg)
 *  3. src/ai_md_lvgl.c       (LVGL 9.2, linked into liba7app.a):
 *       - Streaming Markdown + LaTeX math renderer via md4c + lv_spangroup + lv_table
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "a7os/ai.h"

#if defined(LV_CONF_INCLUDE_SIMPLE) || defined(LVGL_H)
#include "lvgl/lvgl.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* RAM discipline caps for RV1106G (90.6 MiB RAM) */
#define A7_AI_MSG_MAX_BYTES       (64u * 1024u)
#define A7_AI_MATH_DEFAULT_COLS   44
#define A7OS_AI_SESSIONS_DIR      "/userdisk/a7os/ai_sessions"
#define A7_AI_SESSION_MAX_MSGS    64u
#define A7_AI_SESSION_MAX_FILES   64u

/* =========================================================================
 * 1. Math Formula & Streaming Markdown Preprocessor (src/ai_math_render.c)
 * ========================================================================= */

/* Render a block LaTeX formula ($$...$$ / \[...\]) to 2D Unicode layout using
 * libtexprintf, with automatic graceful fallback to readable Unicode text.
 * Caller must free() the returned string. Returns NULL only on OOM. */
char *a7_ai_math_render_block(const char *latex, int max_cols);

/* Render an inline LaTeX formula ($...$ / \(...\)) to compact single-line
 * Unicode math text (superscripts/subscripts, √(...), Greek letters & operators).
 * Caller must free() the returned string. Returns NULL only on OOM. */
char *a7_ai_math_render_inline(const char *latex);

/* Math render LRU cache telemetry & cleanup (thread-safe, bounded 64 KiB) */
void  a7_ai_math_cache_stats(size_t *out_hits, size_t *out_misses, size_t *out_entries);
void  a7_ai_math_cache_clear(void);

/* Sanitize raw/streaming Markdown before feeding to md4c:
 *  - Auto-closes unclosed trailing ``` / ~~~ code fences and $$ math blocks
 *  - Auto-closes unclosed trailing inline **, `, and $ tokens
 *  - Normalizes \[...\] -> $$...$$ and \(...\) -> $...$ outside code spans/fences
 * Caller must free() the returned string. Returns NULL only on OOM. */
char *a7_ai_md_prepare_streaming(const char *raw_md);

/* =========================================================================
 * 2. Study Scene Templates & Multi-Session Store (src/ai_session_store.c)
 * ========================================================================= */

typedef enum {
    A7_AI_SCENE_SOLVE     = 0, /* 搜题 */
    A7_AI_SCENE_TRANSLATE = 1, /* 中英翻译 */
    A7_AI_SCENE_VOCAB     = 2, /* 词汇精讲 */
    A7_AI_SCENE_FREE      = 3, /* 自由问答 */
    A7_AI_SCENE_COUNT     = 4
} a7_ai_scene_t;

size_t        a7_ai_scene_count(void);
const char   *a7_ai_scene_name(a7_ai_scene_t scene);
const char   *a7_ai_scene_key(a7_ai_scene_t scene);
a7_ai_scene_t a7_ai_scene_from_key(const char *key);
const char   *a7_ai_scene_prompt(a7_ai_scene_t scene);

typedef struct {
    a7_ai_role_t    role;
    char           *content;        /* Heap-allocated UTF-8 text (<= 64 KiB) */
    char           *reasoning;      /* Heap-allocated reasoning/think trace (may be NULL) */
    char            image_path[256];
    uint64_t        timestamp_ms;
    uint32_t        think_ms;
    int             tokens;
    int             prompt_tokens;
    int             cache_hit_tokens;
    a7_ai_source_t *sources;        /* Optional heap-allocated web search sources */
    size_t          source_count;
} a7_ai_chat_msg_t;

typedef struct {
    char              id[40];
    char              title[96];
    a7_ai_scene_t     scene;
    uint64_t          updated_ms;
    a7_ai_chat_msg_t *msgs;
    size_t            msg_count;
    size_t            msg_cap;
} a7_ai_session_t;

typedef struct {
    char          id[40];
    char          title[96];
    a7_ai_scene_t scene;
    size_t        msg_count;
    uint64_t      updated_ms;
} a7_ai_session_meta_t;

/* List saved sessions in `dir` (NULL -> A7OS_AI_SESSIONS_DIR), newest first. */
size_t a7_ai_store_list(const char *dir, a7_ai_session_meta_t *out, size_t max_count);

/* Create a new session, initialize `out`, and persist atomically to `dir`. */
bool   a7_ai_store_create(const char *dir, a7_ai_scene_t scene, const char *title,
                          a7_ai_session_t *out);

/* Load an existing session by `id` from `dir` into `out` (caller frees with a7_ai_session_free). */
bool   a7_ai_store_load(const char *dir, const char *id, a7_ai_session_t *out);

/* Atomically save `sess` to `dir/<id>.json` (0600 tmp + fsync + rename). */
bool   a7_ai_store_save(const char *dir, const a7_ai_session_t *sess);

/* Delete a saved session JSON file by `id` from `dir`. */
bool   a7_ai_store_delete(const char *dir, const char *id);

/* Append a message to `sess`. Automatically derives a readable title from the
 * first user message if the session still holds a default/empty title. */
bool   a7_ai_session_append_msg(a7_ai_session_t *sess,
                                a7_ai_role_t role,
                                const char *content,
                                const char *reasoning,
                                const char *image_path,
                                uint32_t think_ms,
                                int tokens);

/* Attach web search reference sources to a message in `sess`. */
bool   a7_ai_session_set_msg_sources(a7_ai_session_t *sess,
                                     size_t idx,
                                     const a7_ai_source_t *sources,
                                     size_t count);

/* Record prompt & KV-cache hit token counts on a message in `sess`. */
bool   a7_ai_session_set_msg_cache_stats(a7_ai_session_t *sess,
                                         size_t idx,
                                         int prompt_tokens,
                                         int cache_hit_tokens);

/* Remove the last message in `sess` (returns false if empty). */
bool   a7_ai_session_pop_last(a7_ai_session_t *sess);

/* Remove all messages in `sess` while keeping id/scene. */
void   a7_ai_session_clear(a7_ai_session_t *sess);

/* Release all heap memory owned by `sess` and zero the struct. */
void   a7_ai_session_free(a7_ai_session_t *sess);

/* =========================================================================
 * 3. LVGL 9.2 Streaming Markdown + Math Renderer (src/ai_md_lvgl.c)
 * ========================================================================= */

#if defined(LV_CONF_INCLUDE_SIMPLE) || defined(LVGL_H)
/* Render UTF-8 Markdown (with inline/block LaTeX math, tables, code blocks,
 * quotes, lists, and emphasis) into `container` using LVGL 9.2 widgets. */
void a7_ai_md_render_into(lv_obj_t *container, const char *markdown_utf8, bool dark_mode);
#endif

#ifdef __cplusplus
}
#endif

#endif /* A7OS_AI_CLIENT_CORE_H */
