#include "sys_wifi_parse.h"

#include <stdlib.h>
#include <string.h>

static int wifi_hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void copy_slice(char *dst, size_t dst_sz, const char *src, size_t len) {
    if (!dst || dst_sz == 0) {
        return;
    }
    if (len >= dst_sz) {
        len = dst_sz - 1;
    }
    if (len > 0) {
        memcpy(dst, src, len);
    }
    dst[len] = '\0';
}

void a7_wifi_unescape_ssid(const char *in, char *out, size_t out_sz) {
    if (!out || out_sz == 0) {
        return;
    }
    if (!in) {
        out[0] = '\0';
        return;
    }

    size_t pos = 0;
    const char *p = in;

    while (*p != '\0' && pos + 1 < out_sz) {
        if (*p == '\\' && p[1] != '\0') {
            char next = p[1];
            if (next == 'x') {
                int hi = wifi_hex_digit(p[2]);
                int lo = (hi >= 0) ? wifi_hex_digit(p[3]) : -1;
                if (hi >= 0 && lo >= 0) {
                    unsigned char byte = (unsigned char)((hi << 4) | lo);
                    if (byte != 0) {
                        out[pos++] = (char)byte;
                    }
                    p += 4;
                    continue;
                }
            } else if (next == '\\') {
                out[pos++] = '\\';
                p += 2;
                continue;
            } else if (next == '"') {
                out[pos++] = '"';
                p += 2;
                continue;
            } else if (next == 't') {
                out[pos++] = '\t';
                p += 2;
                continue;
            } else if (next == 'n') {
                out[pos++] = '\n';
                p += 2;
                continue;
            } else if (next == 'r') {
                out[pos++] = '\r';
                p += 2;
                continue;
            } else if (next == 'e') {
                out[pos++] = '\x1b';
                p += 2;
                continue;
            } else {
                out[pos++] = next;
                p += 2;
                continue;
            }
        }
        out[pos++] = *p++;
    }

    out[pos] = '\0';
}

static bool flags_indicate_secured(const char *flags, size_t len) {
    char buf[128];
    copy_slice(buf, sizeof(buf), flags, len);
    return (strstr(buf, "WPA") != NULL ||
            strstr(buf, "WEP") != NULL ||
            strstr(buf, "RSN") != NULL ||
            strstr(buf, "SAE") != NULL ||
            strstr(buf, "EAP") != NULL);
}

static int compare_aps_desc(const void *a, const void *b) {
    const a7_wifi_ap_t *pa = (const a7_wifi_ap_t *)a;
    const a7_wifi_ap_t *pb = (const a7_wifi_ap_t *)b;
    if (pa->rssi != pb->rssi) {
        return (pb->rssi > pa->rssi) ? 1 : -1;
    }
    return strcmp(pa->ssid, pb->ssid);
}

size_t a7_parse_wpa_scan_results(const char *text, a7_wifi_ap_t *aps, size_t max_aps) {
    if (!text || !aps || max_aps == 0) {
        return 0;
    }

    size_t count = 0;
    const char *p = text;

    while (*p != '\0') {
        const char *line_end = strchr(p, '\n');
        size_t line_len = line_end ? (size_t)(line_end - p) : strlen(p);
        if (line_len > 0 && p[line_len - 1] == '\r') {
            line_len--;
        }

        const char *end = p + line_len;
        const char *t1 = (const char *)memchr(p, '\t', line_len);
        const char *t2 = t1 ? (const char *)memchr(t1 + 1, '\t', (size_t)(end - (t1 + 1))) : NULL;
        const char *t3 = t2 ? (const char *)memchr(t2 + 1, '\t', (size_t)(end - (t2 + 1))) : NULL;
        const char *t4 = t3 ? (const char *)memchr(t3 + 1, '\t', (size_t)(end - (t3 + 1))) : NULL;

        if (t1 && t2 && t3 && t4) {
            char freq_buf[24];
            char rssi_buf[24];
            char raw_ssid[256];
            char ssid[96];

            copy_slice(freq_buf, sizeof(freq_buf), t1 + 1, (size_t)(t2 - (t1 + 1)));
            copy_slice(rssi_buf, sizeof(rssi_buf), t2 + 1, (size_t)(t3 - (t2 + 1)));
            copy_slice(raw_ssid, sizeof(raw_ssid), t4 + 1, (size_t)(end - (t4 + 1)));

            char *freq_end = NULL;
            char *rssi_end = NULL;
            long freq = strtol(freq_buf, &freq_end, 10);
            long rssi = strtol(rssi_buf, &rssi_end, 10);

            if (freq_end && freq_end != freq_buf && *freq_end == '\0' &&
                rssi_end && rssi_end != rssi_buf && *rssi_end == '\0') {
                a7_wifi_unescape_ssid(raw_ssid, ssid, sizeof(ssid));

                if (ssid[0] != '\0') {
                    bool secured = flags_indicate_secured(t3 + 1, (size_t)(t4 - (t3 + 1)));

                    size_t existing = count;
                    for (size_t i = 0; i < count; i++) {
                        if (strcmp(aps[i].ssid, ssid) == 0) {
                            existing = i;
                            break;
                        }
                    }

                    if (existing < count) {
                        if ((int)rssi > aps[existing].rssi) {
                            aps[existing].rssi = (int)rssi;
                            aps[existing].freq_mhz = (int)freq;
                            aps[existing].secured = secured;
                        }
                    } else if (count < max_aps) {
                        copy_slice(aps[count].ssid, sizeof(aps[count].ssid), ssid, strlen(ssid));
                        aps[count].rssi = (int)rssi;
                        aps[count].freq_mhz = (int)freq;
                        aps[count].secured = secured;
                        count++;
                    } else {
                        size_t min_idx = 0;
                        for (size_t i = 1; i < max_aps; i++) {
                            if (aps[i].rssi < aps[min_idx].rssi) {
                                min_idx = i;
                            }
                        }
                        if ((int)rssi > aps[min_idx].rssi) {
                            copy_slice(aps[min_idx].ssid, sizeof(aps[min_idx].ssid), ssid, strlen(ssid));
                            aps[min_idx].rssi = (int)rssi;
                            aps[min_idx].freq_mhz = (int)freq;
                            aps[min_idx].secured = secured;
                        }
                    }
                }
            }
        }

        if (!line_end) {
            break;
        }
        p = line_end + 1;
    }

    if (count > 1) {
        qsort(aps, count, sizeof(aps[0]), compare_aps_desc);
    }
    return count;
}

bool a7_parse_wpa_status(const char *text, a7_wifi_status_t *out) {
    if (!text || !out) {
        return false;
    }

    memset(out, 0, sizeof(*out));
    bool has_state = false;
    const char *p = text;

    while (*p != '\0') {
        const char *line_end = strchr(p, '\n');
        size_t line_len = line_end ? (size_t)(line_end - p) : strlen(p);
        if (line_len > 0 && p[line_len - 1] == '\r') {
            line_len--;
        }

        const char *eq = (const char *)memchr(p, '=', line_len);
        if (eq) {
            size_t klen = (size_t)(eq - p);
            const char *val = eq + 1;
            size_t vlen = line_len - klen - 1;

            if (klen == 9 && memcmp(p, "wpa_state", 9) == 0) {
                copy_slice(out->state, sizeof(out->state), val, vlen);
                has_state = true;
            } else if (klen == 4 && memcmp(p, "ssid", 4) == 0) {
                char raw[256];
                copy_slice(raw, sizeof(raw), val, vlen);
                a7_wifi_unescape_ssid(raw, out->ssid, sizeof(out->ssid));
            } else if (klen == 10 && memcmp(p, "ip_address", 10) == 0) {
                copy_slice(out->ip, sizeof(out->ip), val, vlen);
            }
        }

        if (!line_end) {
            break;
        }
        p = line_end + 1;
    }

    out->connected = (strcmp(out->state, "COMPLETED") == 0);
    return has_state;
}
