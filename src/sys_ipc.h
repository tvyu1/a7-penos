#ifndef A7_SYS_IPC_H
#define A7_SYS_IPC_H

#include <stdbool.h>
#include <stddef.h>
#include "sys_ipc_parse.h"

typedef struct a7_ipc a7_ipc_t;

/* Handler fills resp_buf with a single-line JSON string (without trailing '\n').
 * Returns true if request succeeded; sets *out_keep_subscribed = true for events.subscribe. */
typedef void (*a7_ipc_dispatch_fn)(const a7_ipc_req_t *req,
                                   char *resp_buf,
                                   size_t resp_sz,
                                   bool *out_subscribe,
                                   void *ud);

a7_ipc_t *sys_ipc_init(const char *sock_path, a7_ipc_dispatch_fn fn, void *ud);
void      sys_ipc_deinit(a7_ipc_t *ipc);
void      sys_ipc_poll(a7_ipc_t *ipc);
void      sys_ipc_broadcast_event(a7_ipc_t *ipc, const char *event_name);
int       sys_ipc_subscriber_count(const a7_ipc_t *ipc);

#endif /* A7_SYS_IPC_H */
