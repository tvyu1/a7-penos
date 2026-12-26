/*
 * a7-ocr: Standalone CLI for A7-PenOS offline RV1106 NPU & pluggable OCR.
 */
#include "a7os/ocr.h"
#include "a7os/scanner.h"
#include "sys_ipc_parse.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void print_usage(void) {
    fprintf(stderr,
            "Usage: a7-ocr <option>\n"
            "  --status                Probe NPU, models, and OCR config\n"
            "  --pgm <file.pgm>        Recognize a P5 grayscale PGM image\n"
            "  --capture [led_0_255]   Capture from SC2356 scanner and recognize\n");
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

    print_usage();
    return 2;
}
