#ifndef A7OS_NOTIFY_H
#define A7OS_NOTIFY_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define A7_NOTIFY_DEFAULT_PATH "/tmp/a7os_notify.json"
#define A7_NOTIFY_MAX_ITEMS    16

typedef enum {
    A7_NOTIFY_INFO = 0,
    A7_NOTIFY_WARN = 1,
    A7_NOTIFY_ERR  = 2,
} a7_notify_level_t;

typedef struct {
    uint32_t          id;
    int64_t           timestamp;
    a7_notify_level_t level;
    bool              read;
    char              app[32];
    char              title[64];
    char              body[160];
} a7_notify_item_t;

uint32_t a7_notify_push_at(const char *path, a7_notify_level_t level,
                           const char *app, const char *title, const char *body);
size_t   a7_notify_list_at(const char *path, a7_notify_item_t *out, size_t max_out);
size_t   a7_notify_unread_count_at(const char *path);
bool     a7_notify_mark_all_read_at(const char *path);
bool     a7_notify_clear_at(const char *path);

uint32_t a7_notify_push(a7_notify_level_t level, const char *app,
                        const char *title, const char *body);
size_t   a7_notify_list(a7_notify_item_t *out, size_t max_out);
size_t   a7_notify_unread_count(void);
bool     a7_notify_mark_all_read(void);
bool     a7_notify_clear(void);

#ifdef __cplusplus
}
#endif
#endif
