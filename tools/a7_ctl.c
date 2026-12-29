/*
 * a7-ctl: Lightweight CLI client for A7-PenOS Unix socket IPC (/run/a7os/ipc.sock).
 * Zero dependencies beyond libc.so.0.
 */
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include "a7os/system.h"

static void escape_json(const char *src, char *dst, size_t dst_sz) {
    size_t out = 0;
    for (const char *p = src; p && *p != '\0' && out + 2 < dst_sz; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == '"' || c == '\\') {
            if (out + 3 >= dst_sz) break;
            dst[out++] = '\\';
            dst[out++] = (char)c;
        } else if (c == '\n') {
            if (out + 3 >= dst_sz) break;
            dst[out++] = '\\';
            dst[out++] = 'n';
        } else if (c == '\r') {
            if (out + 3 >= dst_sz) break;
            dst[out++] = '\\';
            dst[out++] = 'r';
        } else if (c == '\t') {
            if (out + 3 >= dst_sz) break;
            dst[out++] = '\\';
            dst[out++] = 't';
        } else if (c >= 0x20u) {
            dst[out++] = (char)c;
        }
    }
    dst[out] = '\0';
}

static int connect_ipc(const char *sock_path, bool streaming) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        perror("socket");
        return -1;
    }
    if (!streaming) {
        struct timeval tv;
        tv.tv_sec = 5;
        tv.tv_usec = 0;
        (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    }

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (strlen(sock_path) >= sizeof(addr.sun_path)) {
        fprintf(stderr, "a7-ctl: socket path too long: %s\n", sock_path);
        close(fd);
        return -1;
    }
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", sock_path);

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        fprintf(stderr, "a7-ctl: cannot connect to %s (%s)\n", sock_path, strerror(errno));
        close(fd);
        return -1;
    }
    return fd;
}

static int send_and_print(const char *sock_path, const char *json_line, bool watch) {
    int fd = connect_ipc(sock_path, watch);
    if (fd < 0) {
        return 1;
    }

    char out[896];
    int n = snprintf(out, sizeof(out), "%s\n", json_line);
    if (n <= 0 || (size_t)n >= sizeof(out)) {
        close(fd);
        return 1;
    }
    size_t sent = 0;
    while (sent < (size_t)n) {
        ssize_t w = write(fd, out + sent, (size_t)n - sent);
        if (w < 0) {
            if (errno == EINTR) continue;
            perror("write");
            close(fd);
            return 1;
        }
        if (w == 0) {
            close(fd);
            return 1;
        }
        sent += (size_t)w;
    }

    FILE *fp = fdopen(fd, "r");
    if (!fp) {
        close(fd);
        return 1;
    }

    char line[1024];
    int rc = 1;
    while (fgets(line, sizeof(line), fp) != NULL) {
        fputs(line, stdout);
        fflush(stdout);
        rc = (strstr(line, "\"ok\":false") != NULL) ? 1 : 0;
        if (!watch) {
            break;
        }
    }
    fclose(fp);
    return rc;
}

static void print_usage(void) {
    fprintf(stderr,
        "Usage: a7-ctl <command> [args...]\n"
        "  ping                          Check IPC service\n"
        "  info                          System telemetry & UI state\n"
        "  caps                          Probe hardware capabilities (V4L2/RGA/NPU/Audio)\n"
        "  led [on|off|0|1]              Get or toggle scanner white fill LED\n"
        "  brightness <10..255>          Set backlight brightness\n"
        "  power <0|1>                   Turn display off (0) or on (1)\n"
        "  volume <0..30>                Set speaker volume\n"
        "  beep [freq_hz] [ms]           Play ALSA PCM confirmation beep\n"
        "  toast <text> [ms]             Show MIUIX toast notification\n"
        "  screenshot [path]             Save screen PPM (default /tmp/a7_capture.ppm)\n"
        "  scan-status                   Query scanner calibration & active state\n"
        "  scan-capture [path] [led]     Grab one PGM frame (default /tmp/a7_scan.pgm)\n"
        "  page <home|settings|sysmon|wifi|files|lab|system>\n"
        "  shade <open|close>            Open or close pull-down control shade\n"
        "  overlay [on|off|toggle]       Toggle global performance overlay\n"
        "  storage                       Query /userdata and /userdisk free space\n"
        "  time-sync                     Trigger immediate NTP/HTTP clock sync\n"
        "  app list                      List installed external/system apps\n"
        "  app launch <id>               Launch an app by manifest id\n"
        "  app kill                      Force-terminate current foreground app\n"
        "  app reload                    Rescan apps and refresh Home cards\n"
        "  clip [get|set <text> [src]|clear]\n"
        "                                Read, write, or clear system clipboard\n"
        "  notify [list|push <title> [body] [info|warn|err]|clear]\n"
        "                                List, push, or clear notifications\n"
        "  watch-events                  Stream real-time scan/key/headphone events\n"
        "  raw <json>                    Send raw JSON request\n");
}

int main(int argc, char **argv) {
    if (argc < 2) {
        print_usage();
        return 2;
    }

    const char *sock = getenv("A7OS_IPC_SOCK");
    if (!sock || sock[0] == '\0') {
        sock = A7OS_IPC_SOCK_PATH;
    }

    const char *cmd = argv[1];
    char req[768];
    bool watch = false;

    if (strcmp(cmd, "ping") == 0) {
        snprintf(req, sizeof(req), "{\"cmd\":\"ping\"}");
    } else if (strcmp(cmd, "info") == 0) {
        snprintf(req, sizeof(req), "{\"cmd\":\"sys.info\"}");
    } else if (strcmp(cmd, "caps") == 0) {
        snprintf(req, sizeof(req), "{\"cmd\":\"sys.caps\"}");
    } else if (strcmp(cmd, "led") == 0) {
        if (argc >= 3) {
            int v;
            if (strcmp(argv[2], "on") == 0) v = 255;
            else if (strcmp(argv[2], "off") == 0) v = 0;
            else v = (int)strtol(argv[2], NULL, 10);
            snprintf(req, sizeof(req), "{\"cmd\":\"led.set\",\"val\":%d}", v);
        } else {
            snprintf(req, sizeof(req), "{\"cmd\":\"led.get\"}");
        }
    } else if (strcmp(cmd, "brightness") == 0 && argc >= 3) {
        snprintf(req, sizeof(req), "{\"cmd\":\"display.brightness\",\"val\":%d}", (int)strtol(argv[2], NULL, 10));
    } else if (strcmp(cmd, "power") == 0 && argc >= 3) {
        snprintf(req, sizeof(req), "{\"cmd\":\"display.power\",\"val\":%d}", (int)strtol(argv[2], NULL, 10));
    } else if (strcmp(cmd, "volume") == 0 && argc >= 3) {
        snprintf(req, sizeof(req), "{\"cmd\":\"audio.volume\",\"val\":%d}", (int)strtol(argv[2], NULL, 10));
    } else if (strcmp(cmd, "beep") == 0) {
        int freq = (argc >= 3) ? (int)strtol(argv[2], NULL, 10) : 880;
        int ms   = (argc >= 4) ? (int)strtol(argv[3], NULL, 10) : 120;
        snprintf(req, sizeof(req), "{\"cmd\":\"audio.beep\",\"freq\":%d,\"ms\":%d}", freq, ms);
    } else if (strcmp(cmd, "toast") == 0 && argc >= 3) {
        char esc[256];
        escape_json(argv[2], esc, sizeof(esc));
        int ms = (argc >= 4) ? (int)strtol(argv[3], NULL, 10) : 2200;
        snprintf(req, sizeof(req), "{\"cmd\":\"ui.toast\",\"text\":\"%s\",\"ms\":%d}", esc, ms);
    } else if (strcmp(cmd, "screenshot") == 0) {
        const char *p = (argc >= 3) ? argv[2] : "/tmp/a7_capture.ppm";
        char esc[256];
        escape_json(p, esc, sizeof(esc));
        snprintf(req, sizeof(req), "{\"cmd\":\"display.screenshot\",\"path\":\"%s\"}", esc);
    } else if (strcmp(cmd, "scan-status") == 0) {
        snprintf(req, sizeof(req), "{\"cmd\":\"scanner.status\"}");
    } else if (strcmp(cmd, "scan-capture") == 0) {
        const char *p = (argc >= 3) ? argv[2] : "/tmp/a7_scan.pgm";
        int led = (argc >= 4) ? (int)strtol(argv[3], NULL, 10) : -1;
        char esc[256];
        escape_json(p, esc, sizeof(esc));
        if (led >= 0) {
            snprintf(req, sizeof(req), "{\"cmd\":\"scanner.capture\",\"path\":\"%s\",\"led\":%d}", esc, led);
        } else {
            snprintf(req, sizeof(req), "{\"cmd\":\"scanner.capture\",\"path\":\"%s\"}", esc);
        }
    } else if (strcmp(cmd, "page") == 0 && argc >= 3) {
        char esc[64];
        escape_json(argv[2], esc, sizeof(esc));
        snprintf(req, sizeof(req), "{\"cmd\":\"ui.page\",\"page\":\"%s\"}", esc);
    } else if (strcmp(cmd, "shade") == 0 && argc >= 3) {
        int op = (strcmp(argv[2], "open") == 0 || strcmp(argv[2], "1") == 0) ? 1 : 0;
        snprintf(req, sizeof(req), "{\"cmd\":\"ui.shade\",\"open\":%d}", op);
    } else if (strcmp(cmd, "overlay") == 0) {
        if (argc >= 3 && (strcmp(argv[2], "on") == 0 || strcmp(argv[2], "1") == 0)) {
            snprintf(req, sizeof(req), "{\"cmd\":\"ui.overlay\",\"val\":1}");
        } else if (argc >= 3 && (strcmp(argv[2], "off") == 0 || strcmp(argv[2], "0") == 0)) {
            snprintf(req, sizeof(req), "{\"cmd\":\"ui.overlay\",\"val\":0}");
        } else {
            snprintf(req, sizeof(req), "{\"cmd\":\"ui.overlay\"}");
        }
    } else if (strcmp(cmd, "app") == 0 && argc >= 3) {
        if (strcmp(argv[2], "list") == 0) {
            snprintf(req, sizeof(req), "{\"cmd\":\"app.list\"}");
        } else if (strcmp(argv[2], "reload") == 0) {
            snprintf(req, sizeof(req), "{\"cmd\":\"app.reload\"}");
        } else if (strcmp(argv[2], "kill") == 0) {
            snprintf(req, sizeof(req), "{\"cmd\":\"app.kill\"}");
        } else if (strcmp(argv[2], "launch") == 0 && argc >= 4) {
            char esc[96];
            escape_json(argv[3], esc, sizeof(esc));
            snprintf(req, sizeof(req), "{\"cmd\":\"app.launch\",\"id\":\"%s\"}", esc);
        } else {
            print_usage();
            return 2;
        }
    } else if (strcmp(cmd, "storage") == 0) {
        snprintf(req, sizeof(req), "{\"cmd\":\"sys.storage\"}");
    } else if (strcmp(cmd, "time-sync") == 0) {
        snprintf(req, sizeof(req), "{\"cmd\":\"sys.timesync\"}");
    } else if (strcmp(cmd, "clip") == 0) {
        if (argc < 3 || strcmp(argv[2], "get") == 0) {
            snprintf(req, sizeof(req), "{\"cmd\":\"clip.get\"}");
        } else if (strcmp(argv[2], "clear") == 0) {
            snprintf(req, sizeof(req), "{\"cmd\":\"clip.clear\"}");
        } else if (strcmp(argv[2], "set") == 0 && argc >= 4) {
            char esc_txt[384];
            escape_json(argv[3], esc_txt, sizeof(esc_txt));
            if (argc >= 5) {
                char esc_src[64];
                escape_json(argv[4], esc_src, sizeof(esc_src));
                snprintf(req, sizeof(req),
                         "{\"cmd\":\"clip.set\",\"text\":\"%s\",\"source\":\"%s\"}",
                         esc_txt, esc_src);
            } else {
                snprintf(req, sizeof(req), "{\"cmd\":\"clip.set\",\"text\":\"%s\"}", esc_txt);
            }
        } else {
            print_usage();
            return 2;
        }
    } else if (strcmp(cmd, "notify") == 0) {
        if (argc < 3 || strcmp(argv[2], "list") == 0) {
            snprintf(req, sizeof(req), "{\"cmd\":\"notify.list\"}");
        } else if (strcmp(argv[2], "clear") == 0) {
            snprintf(req, sizeof(req), "{\"cmd\":\"notify.clear\"}");
        } else if (strcmp(argv[2], "push") == 0 && argc >= 4) {
            char esc_title[128];
            char esc_body[320];
            escape_json(argv[3], esc_title, sizeof(esc_title));
            escape_json((argc >= 5) ? argv[4] : "", esc_body, sizeof(esc_body));
            int level = 0;
            if (argc >= 6) {
                if (strcmp(argv[5], "warn") == 0 || strcmp(argv[5], "WARN") == 0 || strcmp(argv[5], "1") == 0) {
                    level = 1;
                } else if (strcmp(argv[5], "err") == 0 || strcmp(argv[5], "error") == 0 ||
                           strcmp(argv[5], "ERR") == 0 || strcmp(argv[5], "ERROR") == 0 ||
                           strcmp(argv[5], "2") == 0) {
                    level = 2;
                } else {
                    level = 0;
                }
            }
            snprintf(req, sizeof(req),
                     "{\"cmd\":\"notify.push\",\"title\":\"%s\",\"body\":\"%s\",\"app\":\"cli\",\"level\":%d}",
                     esc_title, esc_body, level);
        } else {
            print_usage();
            return 2;
        }
    } else if (strcmp(cmd, "watch-events") == 0) {
        snprintf(req, sizeof(req), "{\"cmd\":\"events.subscribe\"}");
        watch = true;
    } else if (strcmp(cmd, "raw") == 0 && argc >= 3) {
        if (strlen(argv[2]) >= sizeof(req)) {
            fprintf(stderr, "a7-ctl: raw JSON request too long (max %zu bytes)\n", sizeof(req) - 1u);
            return 2;
        }
        snprintf(req, sizeof(req), "%s", argv[2]);
    } else {
        print_usage();
        return 2;
    }

    return send_and_print(sock, req, watch);
}
