/*
 * a7-ocr: Standalone CLI for A7-PenOS offline RV1106 NPU OCR,
 * multi-line 10s continuation scanning, math formatting, strip/composite
 * image stitching, and study bundle export.
 */
#include "a7os/ocr.h"
#include "a7os/scan_session.h"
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

static void drain_key_events(int fd, bool *scan_pressed, bool *got_press,
                             bool *got_release, bool *got_voice_finish) {
    if (fd < 0) return;
    struct input_event ev;
    while (read(fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
        if (ev.type == EV_KEY && ev.code == KEY_CAMERA) {
            if (ev.value == 1) {
                *scan_pressed = true;
                if (got_press) *got_press = true;
            } else if (ev.value == 0) {
                *scan_pressed = false;
                if (got_release) *got_release = true;
            }
        } else if (ev.type == EV_KEY && (ev.code == KEY_F1 || ev.code == KEY_RECORD) &&
                   ev.value == 0) {
            if (got_voice_finish) *got_voice_finish = true;
        }
    }
}

static void print_usage(void) {
    fprintf(stderr,
            "Usage: a7-ocr <command> [options]\n"
            "Commands:\n"
            "  --status                      Probe NPU, models, and OCR/multi-line/math config\n"
            "  --pgm <file.pgm>              Recognize a P5 grayscale PGM image\n"
            "  --capture [led_0_255]         Capture single frame from SC2356 scanner and recognize\n"
            "  --stream [wait_ms]            Wait for pen-tip press, stream 100fps frames & stitch\n"
            "  --set-config                  Persist flags below into /userdata/a7os/ocr.conf\n"
            "Options:\n"
            "  --multiline | --singleline    Toggle multi-line continuation mode\n"
            "  --tenline | --notenline       Toggle \"一目十行\" multi-row full-FOV OCR + dedup\n"
            "  --window-ms <2000..30000>     Multi-line continuation window (default 10000)\n"
            "  --math | --nomath             Toggle math normalization & formula formatting\n"
            "  --format <plain|latex|markdown>\n"
            "  --save-img <path.png>         Also export stitched strip/composite PNG to path\n"
            "  --bundle-dir <dir>            Directory for PNG + JSON study bundle\n"
            "  --no-save                     Do not auto-save stitched bundle files\n");
}

static void print_result_json(const a7_ocr_result_t *res) {
    char *esc_buf = (char *)malloc(2u * 4096u);
    if (!esc_buf) {
        printf("{\"ok\":false,\"error\":\"out of memory\"}\n");
        return;
    }
    char *esc_txt = esc_buf;
    char *esc_raw = esc_buf + 4096u;
    char esc_err[320];
    a7_json_escape(res->text, esc_txt, 4096u);
    a7_json_escape(res->raw_text, esc_raw, 4096u);
    a7_json_escape(res->error, esc_err, sizeof(esc_err));
    printf("{\"ok\":%s,\"provider\":\"%s\",\"format\":\"%s\",\"has_math\":%s,"
           "\"frames\":%u,\"elapsed_ms\":%u,\"text\":\"%s\",\"raw_text\":\"%s\",\"error\":\"%s\"}\n",
           res->ok ? "true" : "false",
           res->provider_name[0] ? res->provider_name : "unknown",
           a7_ocr_format_name(res->format),
           res->has_math ? "true" : "false",
           res->frame_count,
           res->elapsed_ms,
           esc_txt,
           esc_raw,
           esc_err);
    free(esc_buf);
}

static void print_payload_json(const a7_study_payload_t *pl, const char *provider) {
    char *esc_buf = (char *)malloc(3u * 8192u);
    if (!esc_buf) {
        printf("{\"ok\":false,\"error\":\"out of memory\"}\n");
        return;
    }
    char *esc_txt   = esc_buf;
    char *esc_plain = esc_buf + 8192u;
    char *esc_latex = esc_buf + 16384u;
    char esc_png[512];
    char esc_json[512];
    char esc_err[320];
    a7_json_escape(pl->formatted_text, esc_txt, 8192u);
    a7_json_escape(pl->plain_text, esc_plain, 8192u);
    a7_json_escape(pl->latex_text, esc_latex, 8192u);
    a7_json_escape(pl->image_png_path, esc_png, sizeof(esc_png));
    a7_json_escape(pl->bundle_json_path, esc_json, sizeof(esc_json));
    a7_json_escape(pl->error, esc_err, sizeof(esc_err));

    printf("{\"ok\":%s,\"provider\":\"%s\",\"session_id\":\"%s\","
           "\"multi_line\":%s,\"math_mode\":%s,\"has_math\":%s,\"format\":\"%s\","
           "\"strokes\":%u,\"text_lines\":%u,\"figures\":%u,"
           "\"frames\":%u,\"elapsed_ms\":%u,"
           "\"image_w\":%u,\"image_h\":%u,\"image_png\":\"%s\",\"bundle_json\":\"%s\","
           "\"text_bbox\":[%u,%u,%u,%u],\"figure_bbox\":[%u,%u,%u,%u],"
           "\"text\":\"%s\",\"plain_text\":\"%s\",\"latex_text\":\"%s\",\"error\":\"%s\"}\n",
           pl->ok ? "true" : "false",
           provider ? provider : "npu_local",
           pl->session_id,
           pl->multi_line ? "true" : "false",
           pl->math_mode ? "true" : "false",
           pl->has_math ? "true" : "false",
           a7_ocr_format_name(pl->format),
           pl->stroke_count,
           pl->text_line_count,
           pl->figure_count,
           pl->total_frames,
           pl->elapsed_ms,
           pl->stitched_img.w,
           pl->stitched_img.h,
           esc_png,
           esc_json,
           pl->text_bbox.x, pl->text_bbox.y, pl->text_bbox.w, pl->text_bbox.h,
           pl->figure_bbox.x, pl->figure_bbox.y, pl->figure_bbox.w, pl->figure_bbox.h,
           esc_txt,
           esc_plain,
           esc_latex,
           esc_err);
    free(esc_buf);
}

static int run_stream_scan(const a7_ocr_config_t *cfg,
                           int wait_ms,
                           const char *explicit_png_out) {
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

    a7_scan_options_t sopt;
    a7_scan_options_from_ocr_cfg(cfg, &sopt);
    a7_scan_session_t *sess = a7_scan_session_create(ocr, &sopt);
    if (!sess) {
        bool used_npu = a7_ocr_is_npu_ready(ocr);
        a7_ocr_deinit(ocr);
        a7_scanner_close(sc);
        if (gpio_fd >= 0) close(gpio_fd);
        (void)a7_scanner_set_led(0);
        printf("{\"ok\":false,\"error\":\"session create failed\"}\n");
        if (used_npu) {
            fflush(NULL);
            _exit(1);
        }
        return 1;
    }

    bool pressed = key_is_pressed(gpio_fd, KEY_CAMERA);
    bool stroke_active = false;
    uint32_t stroke_frames = 0;
    uint64_t t_wait_start = now_ms();
    uint64_t t_stroke_start = 0;

    (void)a7_scanner_set_led(pressed ? 255 : 24);

    while (!g_stop) {
        bool got_press = false, got_release = false, got_finish_key = false;
        drain_key_events(gpio_fd, &pressed, &got_press, &got_release, &got_finish_key);

        if (!stroke_active) {
            if (a7_scan_session_is_pending(sess) &&
                (got_finish_key || a7_scan_session_should_finalize(sess, now_ms()))) {
                break;
            }
            if (pressed || got_press) {
                stroke_active = true;
                stroke_frames = 0;
                t_stroke_start = now_ms();
                (void)a7_scanner_set_led(255);
            } else {
                if (!a7_scan_session_is_pending(sess) &&
                    (int)(now_ms() - t_wait_start) >= wait_ms) {
                    break;
                }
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
            if (stroke_frames == 0) {
                (void)a7_scan_session_begin_stroke(sess, f.width, f.height);
            }
            if (stroke_frames < 360u) {
                (void)a7_scan_session_push_y8(sess, f.data, f.stride);
                stroke_frames++;
            }
            a7_scanner_release(sc, &f);
        }

        drain_key_events(gpio_fd, &pressed, &got_press, &got_release, &got_finish_key);
        bool stroke_done = ((!pressed || got_release) && stroke_frames >= 2u) ||
                           (stroke_frames >= 360u) ||
                           ((now_ms() - t_stroke_start) > 6500ULL);
        if (stroke_done) {
            stroke_active = false;
            (void)a7_scanner_set_led(sopt.multi_line ? 24 : 0);
            a7_scan_stroke_t sum;
            (void)a7_scan_session_end_stroke(sess, now_ms(), &sum);
            if (!sopt.multi_line || a7_scan_session_stroke_count(sess) >= A7_SCAN_MAX_STROKES) {
                break;
            }
        }
    }

    (void)a7_scanner_set_led(0);
    a7_scanner_close(sc);
    if (gpio_fd >= 0) close(gpio_fd);

    if (a7_scan_session_stroke_count(sess) == 0) {
        bool used_npu = a7_ocr_is_npu_ready(ocr);
        a7_scan_session_destroy(sess);
        a7_ocr_deinit(ocr);
        printf("{\"ok\":false,\"error\":\"%s\"}\n",
               g_stop ? "cancelled" : "timeout waiting for pen tip");
        if (used_npu) {
            fflush(NULL);
            _exit(1);
        }
        return 1;
    }

    a7_study_payload_t *pl = (a7_study_payload_t *)calloc(1, sizeof(*pl));
    if (!pl) {
        bool used_npu = a7_ocr_is_npu_ready(ocr);
        a7_scan_session_destroy(sess);
        a7_ocr_deinit(ocr);
        printf("{\"ok\":false,\"error\":\"out of memory\"}\n");
        if (used_npu) {
            fflush(NULL);
            _exit(1);
        }
        return 1;
    }
    bool ok = a7_scan_session_finalize(sess, pl);
    if (ok && explicit_png_out && explicit_png_out[0] != '\0' &&
        pl->stitched_img.data && pl->stitched_img.w > 0 && pl->stitched_img.h > 0) {
        if (a7_scan_save_png_y8(explicit_png_out, pl->stitched_img.data,
                                pl->stitched_img.w, pl->stitched_img.h)) {
            snprintf(pl->image_png_path, sizeof(pl->image_png_path), "%s", explicit_png_out);
        }
    }

    print_payload_json(pl, a7_ocr_provider_name(cfg->provider));
    bool used_npu = a7_ocr_is_npu_ready(ocr);
    a7_study_payload_free(pl);
    free(pl);
    a7_scan_session_destroy(sess);
    a7_ocr_deinit(ocr);
    int rc = ok ? 0 : 1;
    if (used_npu) {
        fflush(NULL);
        _exit(rc);
    }
    return rc;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        print_usage();
        return 2;
    }

    (void)a7_ocr_config_ensure_template(A7OS_OCR_CONF_PATH);
    a7_ocr_config_t *cfg = (a7_ocr_config_t *)calloc(1, sizeof(*cfg));
    if (!cfg) {
        printf("{\"ok\":false,\"error\":\"out of memory\"}\n");
        return 1;
    }
    (void)a7_ocr_config_load(A7OS_OCR_CONF_PATH, cfg);

    const char *cmd = argv[1];
    const char *arg_val = (argc >= 3 && argv[2][0] != '-') ? argv[2] : NULL;
    const char *explicit_png = NULL;

    /* Parse optional flags from argv[2..argc-1] */
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--multiline") == 0) {
            cfg->multi_line = true;
        } else if (strcmp(argv[i], "--singleline") == 0) {
            cfg->multi_line = false;
        } else if (strcmp(argv[i], "--tenline") == 0) {
            cfg->ten_line_mode = true;
        } else if (strcmp(argv[i], "--notenline") == 0) {
            cfg->ten_line_mode = false;
        } else if (strcmp(argv[i], "--window-ms") == 0 && i + 1 < argc) {
            int wv = (int)strtol(argv[++i], NULL, 10);
            if (wv >= 2000 && wv <= 30000) cfg->multi_line_window_ms = wv;
        } else if (strcmp(argv[i], "--math") == 0) {
            cfg->math_mode = true;
        } else if (strcmp(argv[i], "--nomath") == 0) {
            cfg->math_mode = false;
        } else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) {
            a7_ocr_format_t f = cfg->format;
            if (a7_ocr_format_parse(argv[++i], &f)) cfg->format = f;
        } else if (strcmp(argv[i], "--save-img") == 0 && i + 1 < argc) {
            explicit_png = argv[++i];
        } else if (strcmp(argv[i], "--bundle-dir") == 0 && i + 1 < argc) {
            snprintf(cfg->save_dir, sizeof(cfg->save_dir), "%s", argv[++i]);
            cfg->save_stitched_img = true;
        } else if (strcmp(argv[i], "--no-save") == 0) {
            cfg->save_stitched_img = false;
        }
    }

    if (strcmp(cmd, "--set-config") == 0) {
        bool ok = a7_ocr_config_save(A7OS_OCR_CONF_PATH, cfg);
        char esc_save[320];
        a7_json_escape(cfg->save_dir, esc_save, sizeof(esc_save));
        printf("{\"ok\":%s,\"multi_line\":%s,\"ten_line\":%s,\"window_ms\":%d,\"math_mode\":%s,"
               "\"format\":\"%s\",\"save_stitched_img\":%s,\"save_dir\":\"%s\"}\n",
               ok ? "true" : "false",
               cfg->multi_line ? "true" : "false",
               cfg->ten_line_mode ? "true" : "false",
               cfg->multi_line_window_ms,
               cfg->math_mode ? "true" : "false",
               a7_ocr_format_name(cfg->format),
               cfg->save_stitched_img ? "true" : "false",
               esc_save);
        free(cfg);
        return ok ? 0 : 1;
    }

    if (strcmp(cmd, "--status") == 0) {
        a7_ocr_t *ocr = a7_ocr_init(cfg);
        bool npu_dev = (access("/dev/rknpu", R_OK | W_OK) == 0);
        bool npu_ok = ocr && a7_ocr_is_npu_ready(ocr);
        char esc_err[256], esc_save[320], esc_mdir[320], esc_ldir[320];
        a7_json_escape(ocr ? a7_ocr_last_error(ocr) : "init failed", esc_err, sizeof(esc_err));
        a7_json_escape(cfg->save_dir, esc_save, sizeof(esc_save));
        a7_json_escape(cfg->model_dir, esc_mdir, sizeof(esc_mdir));
        a7_json_escape(cfg->lib_dir, esc_ldir, sizeof(esc_ldir));
        printf("{\"ok\":true,\"provider\":\"%s\",\"npu_dev\":%s,\"npu_ready\":%s,"
               "\"multi_line\":%s,\"ten_line\":%s,\"window_ms\":%d,\"math_mode\":%s,\"format\":\"%s\","
               "\"save_stitched_img\":%s,\"save_dir\":\"%s\","
               "\"model_dir\":\"%s\",\"lib_dir\":\"%s\",\"error\":\"%s\"}\n",
               a7_ocr_provider_name(cfg->provider),
               npu_dev ? "true" : "false",
               npu_ok ? "true" : "false",
               cfg->multi_line ? "true" : "false",
               cfg->ten_line_mode ? "true" : "false",
               cfg->multi_line_window_ms,
               cfg->math_mode ? "true" : "false",
               a7_ocr_format_name(cfg->format),
               cfg->save_stitched_img ? "true" : "false",
               esc_save,
               esc_mdir,
               esc_ldir,
               esc_err);
        bool used_npu = ocr && a7_ocr_is_npu_ready(ocr);
        a7_ocr_deinit(ocr);
        free(cfg);
        if (used_npu) {
            fflush(NULL);
            _exit(0);
        }
        return 0;
    }

    if (strcmp(cmd, "--pgm") == 0 && arg_val) {
        a7_ocr_result_t *res = (a7_ocr_result_t *)calloc(1, sizeof(*res));
        if (!res) {
            free(cfg);
            printf("{\"ok\":false,\"error\":\"out of memory\"}\n");
            return 1;
        }
        a7_ocr_t *ocr = a7_ocr_init(cfg);
        if (!ocr) {
            snprintf(res->error, sizeof(res->error), "ocr init failed");
            print_result_json(res);
            free(res);
            free(cfg);
            return 1;
        }
        bool ok = a7_ocr_recognize_pgm(ocr, arg_val, res);
        if (explicit_png && explicit_png[0] != '\0') {
            uint8_t *g = NULL;
            uint32_t sw = 0, sh = 0;
            if (a7_ocr_take_last_stitched_y8(ocr, &g, &sw, &sh)) {
                (void)a7_scan_save_png_y8(explicit_png, g, sw, sh);
                free(g);
            }
        }
        print_result_json(res);
        free(res);
        bool used_npu = a7_ocr_is_npu_ready(ocr);
        a7_ocr_deinit(ocr);
        free(cfg);
        int rc = ok ? 0 : 1;
        if (used_npu) {
            fflush(NULL);
            _exit(rc);
        }
        return rc;
    }

    if (strcmp(cmd, "--capture") == 0) {
        int led = arg_val ? (int)strtol(arg_val, NULL, 10) : 255;
        const char *tmp = "/tmp/a7_ocr_cap.pgm";
        uint32_t w = 0, h = 0;
        if (!a7_scanner_capture_once(tmp, led, 1500, &w, &h)) {
            free(cfg);
            printf("{\"ok\":false,\"error\":\"scanner capture failed\"}\n");
            return 1;
        }
        a7_ocr_result_t *res = (a7_ocr_result_t *)calloc(1, sizeof(*res));
        if (!res) {
            (void)unlink(tmp);
            free(cfg);
            printf("{\"ok\":false,\"error\":\"out of memory\"}\n");
            return 1;
        }
        a7_ocr_t *ocr = a7_ocr_init(cfg);
        if (!ocr) {
            free(res);
            (void)unlink(tmp);
            free(cfg);
            printf("{\"ok\":false,\"error\":\"ocr init failed\"}\n");
            return 1;
        }
        bool ok = a7_ocr_recognize_pgm(ocr, tmp, res);
        (void)unlink(tmp);
        if (explicit_png && explicit_png[0] != '\0') {
            uint8_t *g = NULL;
            uint32_t sw = 0, sh = 0;
            if (a7_ocr_take_last_stitched_y8(ocr, &g, &sw, &sh)) {
                (void)a7_scan_save_png_y8(explicit_png, g, sw, sh);
                free(g);
            }
        }
        print_result_json(res);
        free(res);
        bool used_npu = a7_ocr_is_npu_ready(ocr);
        a7_ocr_deinit(ocr);
        free(cfg);
        int rc = ok ? 0 : 1;
        if (used_npu) {
            fflush(NULL);
            _exit(rc);
        }
        return rc;
    }

    if (strcmp(cmd, "--stream") == 0) {
        int wait_ms = arg_val ? (int)strtol(arg_val, NULL, 10) : 8000;
        if (wait_ms < 1000) wait_ms = 1000;
        if (wait_ms > 20000) wait_ms = 20000;
        int rc = run_stream_scan(cfg, wait_ms, explicit_png);
        free(cfg);
        return rc;
    }

    print_usage();
    free(cfg);
    return 2;
}
