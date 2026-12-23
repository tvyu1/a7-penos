#ifndef A7_SYS_WIFI_H
#define A7_SYS_WIFI_H

#include <stdbool.h>
#include <stddef.h>
#include "sys_wifi_parse.h"

typedef struct {
    a7_wifi_status_t status;
    a7_wifi_ap_t aps[A7_WIFI_MAX_APS];
    size_t ap_count;
    bool scanning;
    bool connecting;
    bool radio_enabled;
    char last_msg[96];
} a7_wifi_snapshot_t;

typedef struct a7_wifi a7_wifi_t;

a7_wifi_t *sys_wifi_init(void);
void       sys_wifi_deinit(a7_wifi_t *w);

void sys_wifi_get_snapshot(a7_wifi_t *w, a7_wifi_snapshot_t *out);
void sys_wifi_request_scan(a7_wifi_t *w);
void sys_wifi_request_connect(a7_wifi_t *w, const char *ssid, const char *psk);
void sys_wifi_request_disconnect(a7_wifi_t *w);
void sys_wifi_request_toggle(a7_wifi_t *w, bool enable);

#endif
