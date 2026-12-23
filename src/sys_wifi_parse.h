#ifndef A7_SYS_WIFI_PARSE_H
#define A7_SYS_WIFI_PARSE_H
#include <stdbool.h>
#include <stddef.h>

#define A7_WIFI_MAX_APS 32

typedef struct {
    char ssid[96];
    int rssi;
    int freq_mhz;
    bool secured;
} a7_wifi_ap_t;

typedef struct {
    bool connected;
    char state[32];
    char ssid[96];
    char ip[32];
} a7_wifi_status_t;

/* Decodes wpa_supplicant \xHH, \\, \", \t, \n escapes into UTF-8 */
void   a7_wifi_unescape_ssid(const char *in, char *out, size_t out_sz);
/* Parses `wpa_cli scan_results`, skips hidden empty SSIDs, deduplicates keeping strongest RSSI, sorts descending by RSSI */
size_t a7_parse_wpa_scan_results(const char *text, a7_wifi_ap_t *aps, size_t max_aps);
/* Parses `wpa_cli status` (wpa_state, ssid, ip_address); unescapes ssid */
bool   a7_parse_wpa_status(const char *text, a7_wifi_status_t *out);
#endif
