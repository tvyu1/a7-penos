#ifndef A7OS_CLIPBOARD_H
#define A7OS_CLIPBOARD_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define A7_CLIP_DEFAULT_PATH "/tmp/a7os_clipboard.json"
#define A7_CLIP_MAX_ITEMS    12
#define A7_CLIP_MAX_TEXT     512

typedef struct {
    char     text[A7_CLIP_MAX_TEXT];
    char     source[32];
    int64_t  timestamp;
} a7_clip_item_t;

bool   a7_clip_set_at(const char *path, const char *text, const char *source);
bool   a7_clip_get_at(const char *path, char *out_text, size_t out_sz);
size_t a7_clip_history_at(const char *path, a7_clip_item_t *out, size_t max_out);
bool   a7_clip_clear_at(const char *path);

bool   a7_clip_set(const char *text, const char *source);
bool   a7_clip_get(char *out_text, size_t out_sz);
size_t a7_clip_history(a7_clip_item_t *out, size_t max_out);
bool   a7_clip_clear(void);

#ifdef __cplusplus
}
#endif
#endif
