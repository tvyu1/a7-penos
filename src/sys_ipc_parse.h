#ifndef A7_SYS_IPC_PARSE_H
#define A7_SYS_IPC_PARSE_H

#include <stdbool.h>
#include <stddef.h>

typedef struct {
    char cmd[48];
    bool has_val;
    int  val;
    bool has_ms;
    int  ms;
    bool has_freq;
    int  freq;
    bool has_led;
    int  led;
    bool has_open;
    bool open_flag;
    bool has_level;
    int  level;
    char text[192];
    char path[192];
    char page[32];
    char id[48];
    char title[64];
    char body[160];
    char source[32];
} a7_ipc_req_t;

bool a7_ipc_parse_request(const char *line, a7_ipc_req_t *out);
bool a7_ipc_is_safe_output_path(const char *path);
void a7_json_escape(const char *src, char *dst, size_t dst_sz);

#endif /* A7_SYS_IPC_PARSE_H */
