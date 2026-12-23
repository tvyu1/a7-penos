#ifndef A7_SYS_LOG_H
#define A7_SYS_LOG_H

#include <stdbool.h>

#define A7_LOG_FILE_PATH "/userdisk/a7os/logs/a7-shell.log"

void a7_log_init(bool is_stage2);
bool a7_log_is_enabled(void);
bool a7_log_set_enabled(bool enabled);

#if defined(__GNUC__)
void a7_logf(const char *tag, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));
#else
void a7_logf(const char *tag, const char *fmt, ...);
#endif

#endif /* A7_SYS_LOG_H */
