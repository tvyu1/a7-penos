/*
 * a7-ocr: Standalone CLI for A7-PenOS offline RV1106 NPU & pluggable OCR.
 */
#include "a7os/ocr.h"
#include "a7os/scanner.h"
#include "sys_ipc_parse.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t g_stop = 0;

static void on_sig(int sig) {
    (void)sig;
    g_stop = 1;
}

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static bool key_is_pressed(int fd, int keycode) {
    if (fd < 0) return false;
    unsigned char bits[(KEY_MAX + 7) / 8];
    memset(bits, 0, sizeof(bits));
    if (ioctl(fd, EVIOCGKEY(sizeof(bits)), bits) < 0) return false;
    return (bits[keycode / 8] & (1u << (keycode % 8))) != 0;
}

static void drain_key_events(int fd, bool *pressed, bool *got_press, bool *got_release) {
    if (fd < 0) return;
    struct input_event ev;
    while (read(fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
        if (ev.type == EV_KEY && ev.code == KEY_CAMERA) {
            if (ev.value == 1) {
                *pressed = true;
                if (got_press) *got_press = true;
            } else if (ev.value == 0) {
                *pressed = false;
                if (got_release) *got_release = true;
            }
        }
    }
}

static void print_usage(void) {
    fprintf(stderr,
            "Usage: a7-ocr <option>\n"
            "  --status                Probe NPU, models, and OCR config\n"
            "  --pgm <file.pgm>        Recognize a P5 grayscale PGM image\n"
            "  --capture [led_0_255]   Capture single frame from SC2356 scanner and recognize\n"
            "  --stream [wait_ms]      Wait for pen-tip press, stream 100fps frames & recognize\n");
}

static void print_result_json(const a7_ocr_result_t *res) {
    char esc_txt[4096];
    char esc_err[320];
    a7_json_escape(res->text, esc_txt, sizeof(esc_txt));
    a7_json_escape(res->error, esc_err, sizeof(esc_err));
    printf("{\"ok\":%s,\"provider\":\"%s\",\"frames\":%u,\"elapsed_ms\":%u,\"text\":\"%s\",\"error\":\"%s\"}\n",
           res->ok ? "true" : "false",
           res->provider_name[0] ? res->provider_name : "unknown",
           res->frame_count,
           res->elapsed_ms,
           esc_txt,
           esc_err);
}

static int run_stream_scan(const a7_ocr_config_t *cfg, int wait_ms) {
    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);

    int gpio_fd = open("/dev/input/event1", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    a7_scanner_t *sc = a7_scanner_open(NULL);
    if (!sc || !a7_scanner_start(sc)) {
        if (sc) a7_scanner_close(sc);
        if (gpio_fd >= 0) close(gpio_fd);
        (void)a7_scanner_set_led(0);
        printf("{\"ok\":false,\"error\":\"scanner open failed\"}\n");
        return 1;
    }

    a7_ocr_t *ocr = a7_ocr_init(cfg);
    if (!ocr) {
        a7_scanner_close(sc);
        if (gpio_fd >= 0) close(gpio_fd);
        (void)a7_scanner_set_led(0);
        printf("{\"ok\":false,\"error\":\"ocr init failed\"}\n");
        return 1;
    }

    bool pressed = key_is_pressed(gpio_fd, KEY_CAMERA);
    bool started = false;
    uint32_t frames = 0;
    uint64_t t_wait_start = now_ms();
    uint64_t t_scan_start = 0;

    /* Gentle ready glow so user knows scanner is waiting for pen tip */
    (void)a7_scanner_set_led(pressed ? 255 : 24);

    while (!g_stop) {
        bool got_press = false, got_release = false;
        drain_key_events(gpio_fd, &pressed, &got_press, &got_release);

        if (!started) {
            if (pressed || got_press) {
                started = true;
                t_scan_start = now_ms();
                (void)a7_scanner_set_led(255);
            } else {
                if ((int)(now_ms() - t_wait_start) >= wait_ms) {
                    break;
                }
                /* Keep V4L2 ring draining smoothly while waiting */
                a7_scanner_frame_t f;
                if (a7_scanner_grab(sc, &f, 30)) {
                    a7_scanner_release(sc, &f);
                }
                continue;
            }
        }

        a7_scanner_frame_t f;
        memset(&f, 0, sizeof(f));
        if (a7_scanner_grab(sc, &f, 40)) {
            if (frames == 0) {
                (void)a7_ocr_scan_begin(ocr, f.width, f.height, cfg->right_hand);
            }
            if (frames < 360) {
                (void)a7_ocr_scan_push_y8(ocr, f.data, f.stride);
                frames++;
            }
            a7_scanner_release(sc, &f);
        }

        drain_key_events(gpio_fd, &pressed, &got_press, &got_release);
        if ((!pressed || got_release) && frames >= 2) {
            break;
        }
        if (frames >= 360 || (now_ms() - t_scan_start) > 6500ULL) {
            break;
        }
    }

    (void)a7_scanner_set_led(0);
    a7_scanner_close(sc);
    if (gpio_fd >= 0) close(gpio_fd);

    if (g_stop) {
        a7_ocr_deinit(ocr);
        printf("{\"ok\":false,\"error\":\"cancelled\"}\n");
        return 1;
    }
    if (frames < 2) {
        a7_ocr_deinit(ocr);
        printf("{\"ok\":false,\"error\":\"timeout waiting for pen tip\"}\n");
        return 1;
    }

    a7_ocr_result_t res;
    memset(&res, 0, sizeof(res));
    bool ok = a7_ocr_scan_finish(ocr, &res);
    print_result_json(&res);
    a7_ocr_deinit(ocr);
    return ok ? 0 : 1;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        print_usage();
        return 2;
    }

    (void)a7_ocr_config_ensure_template(A7OS_OCR_CONF_PATH);
    a7_ocr_config_t cfg;
    (void)a7_ocr_config_load(A7OS_OCR_CONF_PATH, &cfg);

    if (strcmp(argv[1], "--status") == 0) {
        a7_ocr_t *ocr = a7_ocr_init(&cfg);
        bool npu_dev = (access("/dev/rknpu", R_OK | W_OK) == 0);
        bool npu_ok = ocr && a7_ocr_is_npu_ready(ocr);
        char esc_err[256];
        a7_json_escape(ocr ? a7_ocr_last_error(ocr) : "init failed", esc_err, sizeof(esc_err));
        printf("{\"ok\":true,\"provider\":\"%s\",\"npu_dev\":%s,\"npu_ready\":%s,"
               "\"model_dir\":\"%s\",\"lib_dir\":\"%s\",\"error\":\"%s\"}\n",
               a7_ocr_provider_name(cfg.provider),
               npu_dev ? "true" : "false",
               npu_ok ? "true" : "false",
               cfg.model_dir,
               cfg.lib_dir,
               esc_err);
        a7_ocr_deinit(ocr);
        return 0;
    }

    if (strcmp(argv[1], "--pgm") == 0 && argc >= 3) {
        a7_ocr_t *ocr = a7_ocr_init(&cfg);
        a7_ocr_result_t res;
        memset(&res, 0, sizeof(res));
        if (!ocr) {
            snprintf(res.error, sizeof(res.error), "ocr init failed");
            print_result_json(&res);
            return 1;
        }
        bool ok = a7_ocr_recognize_pgm(ocr, argv[2], &res);
        print_result_json(&res);
        a7_ocr_deinit(ocr);
        return ok ? 0 : 1;
    }

    if (strcmp(argv[1], "--capture") == 0) {
        int led = (argc >= 3) ? (int)strtol(argv[2], NULL, 10) : 255;
        const char *tmp = "/tmp/a7_ocr_cap.pgm";
        uint32_t w = 0, h = 0;
        if (!a7_scanner_capture_once(tmp, led, 1500, &w, &h)) {
            printf("{\"ok\":false,\"error\":\"scanner capture failed\"}\n");
            return 1;
        }
        a7_ocr_t *ocr = a7_ocr_init(&cfg);
        a7_ocr_result_t res;
        memset(&res, 0, sizeof(res));
        if (!ocr) {
            printf("{\"ok\":false,\"error\":\"ocr init failed\"}\n");
            return 1;
        }
        bool ok = a7_ocr_recognize_pgm(ocr, tmp, &res);
        print_result_json(&res);
        a7_ocr_deinit(ocr);
        return ok ? 0 : 1;
    }

    if (strcmp(argv[1], "--stream") == 0) {
        int wait_ms = (argc >= 3) ? (int)strtol(argv[2], NULL, 10) : 8000;
        if (wait_ms < 1000) wait_ms = 1000;
        if (wait_ms > 20000) wait_ms = 20000;
        return run_stream_scan(&cfg, wait_ms);
    }

    print_usage();
    return 2;
}
