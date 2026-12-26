#ifndef A7OS_IPC_CLIENT_H
#define A7OS_IPC_CLIENT_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Sends one single-line JSON request to /run/a7os/ipc.sock (or $A7OS_IPC_SOCK)
 * and reads the single-line JSON response. Returns true on transport success. */
bool a7_ipc_call(const char *req_json,
                 char *resp_buf,
                 size_t resp_sz,
                 int timeout_ms);

#ifdef __cplusplus
}
#endif

#endif /* A7OS_IPC_CLIENT_H */
