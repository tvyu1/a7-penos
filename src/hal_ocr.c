#include "a7os/ocr.h"
#include "a7os/scan_session.h"
#include "ocr_parse.h"
#include "ocr_stitch_bridge.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define A7_CA_CERT_PATH "/etc/ssl/certs/ca-certificates.crt"

struct a7_ocr {
    a7_ocr_config_t      cfg;
    bool                 npu_ready;
    bool                 session_active;
    uint32_t             session_w;
    uint32_t             session_h;
    uint32_t             frame_count;
    uint64_t             session_start_ms;
    uint8_t             *pack_buf;
    size_t               pack_cap;
    a7_strip_stitcher_t *sw_stitcher;
    uint8_t             *last_stitched_y8;
    uint32_t             last_stitched_w;
    uint32_t             last_stitched_h;
    a7_ocr_row_box_t     last_row_boxes[A7_TENLINE_MAX_ROWS];
    size_t               last_row_box_count;
    char                 last_err[160];
    char                 last_frame_pgm[128];
};

static uint64_t ocr_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static bool write_pgm_file(const char *path, const uint8_t *y8,
                           uint32_t w, uint32_t h, uint32_t stride) {
    FILE *fp = fopen(path, "wb");
    if (!fp) return false;
    if (fprintf(fp, "P5\n%u %u\n255\n", w, h) < 0) {
        fclose(fp);
        return false;
    }
    if (stride < w) stride = w;
    for (uint32_t y = 0; y < h; y++) {
        if (fwrite(y8 + (size_t)y * stride, 1, w, fp) != w) {
            fclose(fp);
            return false;
        }
    }
    return fclose(fp) == 0;
}

static bool read_pgm_file(const char *path, uint8_t **out_buf,
                          uint32_t *out_w, uint32_t *out_h) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return false;

    char magic[4] = {0};
    if (fscanf(fp, "%3s", magic) != 1 || strcmp(magic, "P5") != 0) {
        fclose(fp);
        return false;
    }

    int c;
    int vals[3] = {0, 0, 0};
    for (int i = 0; i < 3; i++) {
        while ((c = fgetc(fp)) != EOF) {
            if (c == '#') {
                while ((c = fgetc(fp)) != EOF && c != '\n') {}
                continue;
            }
            if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
                ungetc(c, fp);
                break;
            }
        }
        unsigned int v = 0;
        int dcnt = 0;
        while ((c = fgetc(fp)) != EOF && c >= '0' && c <= '9') {
            if (v <= 65535u) {
                v = v * 10u + (unsigned int)(c - '0');
            }
            dcnt++;
        }
        if (dcnt == 0 || v > 65535u) {
            fclose(fp);
            return false;
        }
        if (c != EOF) {
            ungetc(c, fp);
        }
        vals[i] = (int)v;
    }
    c = fgetc(fp); /* consume single whitespace byte after maxval */
    (void)c;

    if (vals[0] <= 0 || vals[1] <= 0 || vals[0] > 4096 || vals[1] > 4096 || vals[2] <= 0 || vals[2] > 65535) {
        fclose(fp);
        return false;
    }

    size_t nbytes = (size_t)vals[0] * (size_t)vals[1];
    uint8_t *buf = (uint8_t *)malloc(nbytes);
    if (!buf) {
        fclose(fp);
        return false;
    }
    if (fread(buf, 1, nbytes, fp) != nbytes) {
        free(buf);
        fclose(fp);
        return false;
    }
    fclose(fp);
    *out_buf = buf;
    *out_w = (uint32_t)vals[0];
    *out_h = (uint32_t)vals[1];
    return true;
}

static bool run_cmd_capture(char *const argv[], char *out, size_t out_sz, int *exit_code) {
    if (out && out_sz > 0) out[0] = '\0';
    if (exit_code) *exit_code = -1;

    int pipefd[2];
    if (pipe(pipefd) != 0) {
        return false;
    }

    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return false;
    }

    if (pid == 0) {
        close(pipefd[0]);
        (void)dup2(pipefd[1], STDOUT_FILENO);
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            (void)dup2(dn, STDIN_FILENO);
            (void)dup2(dn, STDERR_FILENO);
            if (dn > STDERR_FILENO) close(dn);
        }
        if (pipefd[1] > STDERR_FILENO) close(pipefd[1]);
        execv(argv[0], argv);
        _exit(127);
    }

    close(pipefd[1]);
    size_t total = 0;
    if (out && out_sz > 1) {
        for (;;) {
            ssize_t n = read(pipefd[0], out + total, out_sz - 1 - total);
            if (n < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (n == 0) break;
            total += (size_t)n;
            if (total + 1 >= out_sz) break;
        }
        out[total] = '\0';
    }
    close(pipefd[0]);

    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    if (WIFEXITED(st)) {
        int code = WEXITSTATUS(st);
        if (exit_code) *exit_code = code;
        return code == 0;
    }
    return false;
}

const char *a7_ocr_provider_name(a7_ocr_provider_t provider) {
    switch (provider) {
    case A7_OCR_PROVIDER_NPU_LOCAL: return "npu_local";
    case A7_OCR_PROVIDER_HTTP_API:  return "http_api";
    case A7_OCR_PROVIDER_HOOK:      return "hook";
    default:                        return "unknown";
    }
}

bool a7_ocr_config_load(const char *path, a7_ocr_config_t *out) {
    if (!out) return false;
    a7_ocr_config_defaults(out);
    const char *p = (path && path[0]) ? path : A7OS_OCR_CONF_PATH;
    FILE *fp = fopen(p, "rb");
    if (!fp) return false;
    char buf[2048];
    size_t n = fread(buf, 1, sizeof(buf) - 1, fp);
    fclose(fp);
    buf[n] = '\0';
    return a7_ocr_config_parse(buf, out);
}

bool a7_ocr_config_save(const char *path, const a7_ocr_config_t *cfg) {
    if (!cfg) return false;
    const char *p = (path && path[0]) ? path : A7OS_OCR_CONF_PATH;
    (void)mkdir("/userdata/a7os", 0755);
    char tmp_path[288];
    int tn = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", p);
    if (tn <= 0 || (size_t)tn >= sizeof(tmp_path)) return false;
    int fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    FILE *fp = fdopen(fd, "wb");
    if (!fp) {
        close(fd);
        (void)unlink(tmp_path);
        return false;
    }
    fprintf(fp,
            "# A7-PenOS OCR & Multi-Line / Math Scan Configuration\n"
            "# provider: npu_local (default offline RV1106 NPU) | http_api | hook\n"
            "provider=%s\n"
            "model_dir=%s\n"
            "lib_dir=%s\n"
            "right_hand=%d\n"
            "# Toggleable multi-line scanning, ten-line (一目十行) & 10s continuation window\n"
            "multi_line=%d\n"
            "ten_line=%d\n"
            "multi_line_window_ms=%d\n"
            "figure_gap_ms=%d\n"
            "# Toggleable math recognition & output format: plain | latex | markdown\n"
            "math_mode=%d\n"
            "format=%s\n"
            "# Auto-save stitched strip/multi-line PNG & study bundle\n"
            "save_stitched_img=%d\n"
            "save_dir=%s\n"
            "# Optional HTTP OCR endpoint (multipart field: file)\n"
            "url=%s\n"
            "api_key=%s\n"
            "model=%s\n"
            "timeout_sec=%d\n"
            "insecure_tls=%d\n"
            "# Optional hook script receiving <image_path> and printing UTF-8 text\n"
            "hook_cmd=%s\n",
            a7_ocr_provider_name(cfg->provider),
            cfg->model_dir[0] ? cfg->model_dir : A7OS_OCR_DEFAULT_MODEL,
            cfg->lib_dir[0] ? cfg->lib_dir : A7OS_OCR_DEFAULT_LIB,
            cfg->right_hand ? 1 : 0,
            cfg->multi_line ? 1 : 0,
            cfg->ten_line_mode ? 1 : 0,
            cfg->multi_line_window_ms >= 2000 ? cfg->multi_line_window_ms : 10000,
            cfg->figure_gap_ms >= 500 ? cfg->figure_gap_ms : 3500,
            cfg->math_mode ? 1 : 0,
            a7_ocr_format_name(cfg->format),
            cfg->save_stitched_img ? 1 : 0,
            cfg->save_dir[0] ? cfg->save_dir : A7_SCAN_DEFAULT_SAVE_DIR,
            cfg->url,
            cfg->api_key,
            cfg->model,
            cfg->timeout_sec > 0 ? cfg->timeout_sec : 15,
            cfg->insecure_tls ? 1 : 0,
            cfg->hook_cmd[0] ? cfg->hook_cmd : "/userdisk/a7os/bin/ocr_hook.sh");
    bool ok = (fflush(fp) == 0);
    if (ok) (void)fsync(fileno(fp));
    if (fclose(fp) != 0) ok = false;
    if (!ok || rename(tmp_path, p) != 0) {
        (void)unlink(tmp_path);
        return false;
    }
    return true;
}

bool a7_ocr_config_ensure_template(const char *path) {
    const char *p = (path && path[0]) ? path : A7OS_OCR_CONF_PATH;
    if (access(p, F_OK) == 0) {
        return true;
    }
    a7_ocr_config_t def;
    a7_ocr_config_defaults(&def);
    return a7_ocr_config_save(p, &def);
}

void a7_ocr_set_options(a7_ocr_t *ocr, bool multi_line, bool math_mode, a7_ocr_format_t fmt) {
    if (!ocr) return;
    ocr->cfg.multi_line = multi_line;
    ocr->cfg.math_mode = math_mode;
    ocr->cfg.format = fmt;
}

void a7_ocr_set_ten_line(a7_ocr_t *ocr, bool enable) {
    if (!ocr) return;
    ocr->cfg.ten_line_mode = enable;
}

static bool crop_col_is_paper(const uint8_t *src, uint32_t sw, uint32_t sh,
                              uint32_t x, uint32_t sy0, uint32_t sy1, uint8_t bg) {
    if (bg < 120u) return true;
    uint32_t paper = 0, total = 0;
    for (uint32_t y = sy0; y <= sy1 && y < sh; y += 2u) {
        if (src[(size_t)y * sw + x] >= 95u) paper++;
        total++;
    }
    return (total > 0) && (paper * 4u >= total);
}

static uint8_t *extract_padded_row_y8(const uint8_t *src, uint32_t sw, uint32_t sh,
                                      const a7_text_row_t *r, uint8_t bg,
                                      uint32_t *out_w, uint32_t *out_h) {
    const uint32_t pad_x = 24u;
    const uint32_t pad_y = 12u;
    uint32_t sy0 = (r->y0 > 3u) ? (r->y0 - 3u) : 0u;
    uint32_t sy1 = (r->y1 + 3u < sh) ? (r->y1 + 3u) : (sh - 1u);

    /* Expand horizontally up to 4px inside paper only (never pull dark bezel into crop) */
    uint32_t sx0 = r->x0;
    for (uint32_t k = 0; k < 4u && sx0 > 0; k++) {
        if (!crop_col_is_paper(src, sw, sh, sx0 - 1u, sy0, sy1, bg)) break;
        sx0--;
    }
    uint32_t sx1 = r->x1;
    for (uint32_t k = 0; k < 4u && sx1 + 1u < sw; k++) {
        if (!crop_col_is_paper(src, sw, sh, sx1 + 1u, sy0, sy1, bg)) break;
        sx1++;
    }

    uint32_t cw = (sx1 >= sx0) ? (sx1 - sx0 + 1u) : 0u;
    uint32_t ch = (sy1 >= sy0) ? (sy1 - sy0 + 1u) : 0u;
    if (cw < 8u || ch < 8u) return NULL;

    /* Match padding shade to this row's local paper brightness (80th percentile)
     * so there is no artificial brightness step next to leading characters like '1.' */
    uint32_t hist[256] = {0};
    uint32_t htot = 0;
    for (uint32_t y = sy0; y <= sy1 && y < sh; y += 2u) {
        for (uint32_t x = sx0; x <= sx1 && x < sw; x += 4u) {
            hist[src[(size_t)y * sw + x]]++;
            htot++;
        }
    }
    uint8_t pad_bg = bg;
    if (htot > 0) {
        uint32_t target = (bg >= 120u) ? ((htot * 80u) / 100u) : ((htot * 20u) / 100u);
        uint32_t acc = 0;
        for (uint32_t v = 0; v < 256u; v++) {
            acc += hist[v];
            if (acc >= target) {
                pad_bg = (uint8_t)v;
                break;
            }
        }
    }

    uint32_t dw = cw + pad_x * 2u;
    uint32_t dh = ch + pad_y * 2u;
    uint8_t *buf = (uint8_t *)malloc((size_t)dw * (size_t)dh);
    if (!buf) return NULL;
    memset(buf, pad_bg, (size_t)dw * (size_t)dh);

    for (uint32_t y = 0; y < ch && (sy0 + y) < sh; y++) {
        uint32_t copy_w = cw;
        if (sx0 + copy_w > sw) copy_w = sw - sx0;
        memcpy(buf + (size_t)(pad_y + y) * dw + pad_x,
               src + (size_t)(sy0 + y) * sw + sx0,
               copy_w);
    }
    *out_w = dw;
    *out_h = dh;
    return buf;
}

bool a7_ocr_recognize_tenline_y8(a7_ocr_t *ocr,
                                 const uint8_t *gray_y8,
                                 uint32_t w,
                                 uint32_t h,
                                 a7_ocr_result_t *out) {
    if (!ocr || !gray_y8 || w < 24u || h < 24u || !out) return false;
    memset(out, 0, sizeof(*out));
    snprintf(out->provider_name, sizeof(out->provider_name), "%s",
             a7_ocr_provider_name(ocr->cfg.provider));
    out->format = ocr->cfg.format;

    if (ocr->cfg.provider != A7_OCR_PROVIDER_NPU_LOCAL) {
        return a7_ocr_recognize_y8(ocr, gray_y8, w, h, w, out);
    }

    if (!ocr->npu_ready) {
        ocr->npu_ready = a7_npu_ocr_load(ocr->cfg.lib_dir, ocr->cfg.model_dir,
                                         ocr->last_err, sizeof(ocr->last_err));
    }
    if (!ocr->npu_ready) {
        snprintf(out->error, sizeof(out->error), "%s",
                 ocr->last_err[0] ? ocr->last_err : "NPU not ready");
        return false;
    }

    uint64_t t0 = ocr_now_ms();
    a7_gray_img_t strip = { (uint8_t *)gray_y8, w, h };
    uint8_t bg = a7_scan_estimate_paper_bg(&strip);

    a7_text_row_t *rows = (a7_text_row_t *)calloc(A7_TENLINE_MAX_ROWS, sizeof(*rows));
    a7_doc_line_t *doc = (a7_doc_line_t *)calloc(A7_TENLINE_MAX_ROWS, sizeof(*doc));
    a7_ocr_row_box_t *kept_boxes = (a7_ocr_row_box_t *)calloc(A7_TENLINE_MAX_ROWS, sizeof(*kept_boxes));
    if (!rows || !doc || !kept_boxes) {
        free(rows);
        free(doc);
        free(kept_boxes);
        snprintf(out->error, sizeof(out->error), "out of memory");
        return false;
    }

    size_t nrows = a7_scan_segment_text_rows(&strip, rows, A7_TENLINE_MAX_ROWS);
    if (nrows == 0) {
        free(rows);
        free(doc);
        free(kept_boxes);
        out->elapsed_ms = (uint32_t)(ocr_now_ms() - t0);
        snprintf(out->error, sizeof(out->error), "未检测到完整文字行");
        return false;
    }

    /* Reference character width ~= median row height for indent quantization */
    uint32_t sum_h = 0;
    for (size_t i = 0; i < nrows; i++) sum_h += rows[i].row_h;
    uint32_t avg_h = (uint32_t)(sum_h / nrows);
    if (avg_h < 16u) avg_h = 16u;

    size_t dcnt = 0;
    ocr->last_row_box_count = 0;

    for (size_t i = 0; i < nrows; i++) {
        uint32_t rw = 0, rh = 0;
        uint8_t *crop = extract_padded_row_y8(gray_y8, w, h, &rows[i], bg, &rw, &rh);
        if (!crop) continue;

        char line_txt[384] = {0};
        bool ok = a7_npu_ocr_recognize_line_y8(crop, rw, rh, line_txt, sizeof(line_txt));
        free(crop);

        if (!ok) continue;
        a7_ocr_clean_text(line_txt);
        if (line_txt[0] == '\0') continue;

        a7_doc_line_t dl;
        memset(&dl, 0, sizeof(dl));
        snprintf(dl.text, sizeof(dl.text), "%s", line_txt);
        if (rows[i].indent_px >= (avg_h * 9u) / 10u) {
            uint32_t sp = (rows[i].indent_px + avg_h / 4u) / ((avg_h * 55u) / 100u);
            if (sp > 8u) sp = 8u;
            dl.indent_spaces = (uint8_t)sp;
        }
        dl.para_break = rows[i].para_break;

        /* Deduplicate even within a single sweep in case of spurious split */
        size_t prev_cnt = dcnt;
        dcnt = a7_scan_tenline_merge_lines(doc, dcnt, A7_TENLINE_MAX_ROWS, &dl, 1u);
        if (dcnt > prev_cnt && prev_cnt < A7_TENLINE_MAX_ROWS) {
            kept_boxes[prev_cnt].x0 = rows[i].x0;
            kept_boxes[prev_cnt].y0 = rows[i].y0;
            kept_boxes[prev_cnt].x1 = rows[i].x1;
            kept_boxes[prev_cnt].y1 = rows[i].y1;
            kept_boxes[prev_cnt].indent_px = rows[i].indent_px;
            kept_boxes[prev_cnt].para_break = rows[i].para_break;
        }
    }

    if (dcnt == 0) {
        free(rows);
        free(doc);
        free(kept_boxes);
        out->elapsed_ms = (uint32_t)(ocr_now_ms() - t0);
        snprintf(out->error, sizeof(out->error), "一目十行未识别到有效文字");
        return false;
    }

    memcpy(ocr->last_row_boxes, kept_boxes, dcnt * sizeof(a7_ocr_row_box_t));
    ocr->last_row_box_count = dcnt;

    /* Render layout-preserved raw_text (plain with indents & paragraph breaks)
     * and formatted text (with math_mode / format applied per line). */
    bool hm_unused = false;
    a7_scan_tenline_render_doc(doc, dcnt, false, A7_OCR_FORMAT_PLAIN,
                               out->raw_text, sizeof(out->raw_text), &hm_unused);
    a7_scan_tenline_render_doc(doc, dcnt, ocr->cfg.math_mode, ocr->cfg.format,
                               out->text, sizeof(out->text), &out->has_math);

    free(rows);
    free(doc);
    free(kept_boxes);
    out->elapsed_ms = (uint32_t)(ocr_now_ms() - t0);
    out->ok = (out->text[0] != '\0');
    return out->ok;
}

size_t a7_ocr_get_last_row_boxes(const a7_ocr_t *ocr,
                                 a7_ocr_row_box_t *out_boxes,
                                 size_t max_boxes) {
    if (!ocr || !out_boxes || max_boxes == 0 || ocr->last_row_box_count == 0) return 0;
    size_t n = (ocr->last_row_box_count < max_boxes) ? ocr->last_row_box_count : max_boxes;
    memcpy(out_boxes, ocr->last_row_boxes, n * sizeof(a7_ocr_row_box_t));
    return n;
}

a7_ocr_t *a7_ocr_init(const a7_ocr_config_t *cfg) {
    a7_ocr_t *ocr = (a7_ocr_t *)calloc(1, sizeof(*ocr));
    if (!ocr) return NULL;

    if (cfg) {
        ocr->cfg = *cfg;
    } else {
        a7_ocr_config_defaults(&ocr->cfg);
        (void)a7_ocr_config_load(A7OS_OCR_CONF_PATH, &ocr->cfg);
    }

    if (ocr->cfg.provider == A7_OCR_PROVIDER_NPU_LOCAL) {
        ocr->npu_ready = a7_npu_ocr_load(ocr->cfg.lib_dir, ocr->cfg.model_dir,
                                         ocr->last_err, sizeof(ocr->last_err));
    }
    return ocr;
}

void a7_ocr_deinit(a7_ocr_t *ocr) {
    if (!ocr) return;
    if (ocr->npu_ready) {
        a7_npu_ocr_unload();
        ocr->npu_ready = false;
    }
    if (ocr->sw_stitcher) {
        a7_strip_stitcher_destroy(ocr->sw_stitcher);
        ocr->sw_stitcher = NULL;
    }
    free(ocr->last_stitched_y8);
    free(ocr->pack_buf);
    free(ocr);
}

bool a7_ocr_is_npu_ready(const a7_ocr_t *ocr) {
    return ocr && ocr->npu_ready && a7_npu_ocr_is_loaded();
}

const char *a7_ocr_last_error(const a7_ocr_t *ocr) {
    return (ocr && ocr->last_err[0]) ? ocr->last_err : "";
}

bool a7_ocr_scan_begin(a7_ocr_t *ocr, uint32_t width, uint32_t height, bool right_hand) {
    if (!ocr || width == 0 || height == 0) {
        return false;
    }

    size_t need = (size_t)width * (size_t)height;
    if (ocr->pack_cap < need) {
        uint8_t *nb = (uint8_t *)realloc(ocr->pack_buf, need);
        if (!nb) {
            snprintf(ocr->last_err, sizeof(ocr->last_err), "out of memory");
            return false;
        }
        ocr->pack_buf = nb;
        ocr->pack_cap = need;
    }

    ocr->session_w = width;
    ocr->session_h = height;
    ocr->frame_count = 0;
    ocr->session_start_ms = ocr_now_ms();
    ocr->last_frame_pgm[0] = '\0';

    free(ocr->last_stitched_y8);
    ocr->last_stitched_y8 = NULL;
    ocr->last_stitched_w = 0;
    ocr->last_stitched_h = 0;
    if (ocr->sw_stitcher) {
        a7_strip_stitcher_destroy(ocr->sw_stitcher);
        ocr->sw_stitcher = NULL;
    }

    if (ocr->cfg.provider == A7_OCR_PROVIDER_NPU_LOCAL) {
        if (!ocr->npu_ready) {
            ocr->npu_ready = a7_npu_ocr_load(ocr->cfg.lib_dir, ocr->cfg.model_dir,
                                             ocr->last_err, sizeof(ocr->last_err));
        }
        if (!ocr->npu_ready) {
            return false;
        }
        if (!a7_npu_ocr_start((int)width, (int)height, right_hand)) {
            snprintf(ocr->last_err, sizeof(ocr->last_err), "ydstitch_start failed");
            return false;
        }
    }

    /* Always run our open-source pure-C 2D phase-correlation strip stitcher so every
     * scan produces a clean fixed-height, dynamically-elongated strip PNG regardless
     * of closed-source library internals. */
    ocr->sw_stitcher = a7_strip_stitcher_create(width, height, right_hand);

    ocr->session_active = true;
    return true;
}

int a7_ocr_scan_push_y8(a7_ocr_t *ocr, const uint8_t *y8, uint32_t stride) {
    if (!ocr || !ocr->session_active || !y8) {
        return -1;
    }
    uint32_t w = ocr->session_w;
    uint32_t h = ocr->session_h;
    if (stride < w) stride = w;

    if (stride == w) {
        memcpy(ocr->pack_buf, y8, (size_t)w * (size_t)h);
    } else {
        for (uint32_t y = 0; y < h; y++) {
            memcpy(ocr->pack_buf + (size_t)y * w, y8 + (size_t)y * stride, w);
        }
    }

    ocr->frame_count++;
    /* Feed every frame at full 100fps into our pyramid ZNCC center-slit stitcher
     * so adjacent overlap stays 85-95% even during fast sweeps (~2ms/frame on RV1106G). */
    if (ocr->sw_stitcher) {
        (void)a7_strip_stitcher_push_y8(ocr->sw_stitcher, ocr->pack_buf, w);
    }

    if (ocr->cfg.provider == A7_OCR_PROVIDER_NPU_LOCAL) {
        return a7_npu_ocr_push_y8(ocr->pack_buf);
    }
    return 0;
}

static void write_ocr_curl_escaped(FILE *fp, const char *s) {
    fputc('"', fp);
    for (const char *p = s; p && *p; p++) {
        if (*p == '\r' || *p == '\n') continue;
        if (*p == '\\' || *p == '"') fputc('\\', fp);
        fputc(*p, fp);
    }
    fputc('"', fp);
}

static bool recognize_file_external(a7_ocr_t *ocr, const char *pgm_path,
                                    a7_ocr_result_t *out) {
    size_t resp_sz = 4096u;
    char *resp = (char *)malloc(resp_sz);
    if (!resp) {
        snprintf(out->error, sizeof(out->error), "oom");
        return false;
    }
    resp[0] = '\0';
    int exit_code = -1;

    if (ocr->cfg.provider == A7_OCR_PROVIDER_HOOK) {
        if (access(ocr->cfg.hook_cmd, X_OK) != 0) {
            snprintf(out->error, sizeof(out->error), "hook missing: %.140s", ocr->cfg.hook_cmd);
            free(resp);
            return false;
        }
        char *argv[] = { (char *)ocr->cfg.hook_cmd, (char *)pgm_path, NULL };
        if (!run_cmd_capture(argv, resp, resp_sz, &exit_code)) {
            snprintf(out->error, sizeof(out->error), "hook failed rc=%d", exit_code);
            free(resp);
            return false;
        }
        a7_ocr_clean_text(resp);
        snprintf(out->text, sizeof(out->text), "%.*s", (int)(sizeof(out->text) - 1u), resp);
        free(resp);
        out->ok = out->text[0] != '\0';
        if (!out->ok) {
            snprintf(out->error, sizeof(out->error), "hook returned empty text");
        }
        return out->ok;
    }

    if (ocr->cfg.provider == A7_OCR_PROVIDER_HTTP_API) {
        if (ocr->cfg.url[0] == '\0') {
            snprintf(out->error, sizeof(out->error), "ocr.conf url is empty");
            free(resp);
            return false;
        }
        if (access("/usr/bin/curl", X_OK) != 0) {
            snprintf(out->error, sizeof(out->error), "/usr/bin/curl not installed");
            free(resp);
            return false;
        }

        if (ocr->cfg.api_key[0] != '\0') {
            for (const char *p = ocr->cfg.api_key; *p; p++) {
                if (*p == '\r' || *p == '\n') {
                    snprintf(out->error, sizeof(out->error), "invalid api_key (CR/LF forbidden)");
                    free(resp);
                    return false;
                }
            }
        }

        char cfg_path[] = "/tmp/.a7ocr_cfg_XXXXXX";
        int cfd = mkstemp(cfg_path);
        if (cfd < 0) {
            snprintf(out->error, sizeof(out->error), "curl config temp file failed");
            free(resp);
            return false;
        }
        if (fchmod(cfd, 0600) != 0) {
            close(cfd);
            (void)unlink(cfg_path);
            snprintf(out->error, sizeof(out->error), "curl config fchmod failed");
            free(resp);
            return false;
        }
        FILE *cfp = fdopen(cfd, "wb");
        if (!cfp) {
            close(cfd);
            (void)unlink(cfg_path);
            snprintf(out->error, sizeof(out->error), "curl config fdopen failed");
            free(resp);
            return false;
        }

        fprintf(cfp, "silent\nshow-error\nmax-time = %d\n",
                ocr->cfg.timeout_sec > 0 ? ocr->cfg.timeout_sec : 15);
        if (ocr->cfg.insecure_tls) {
            fprintf(cfp, "insecure\n");
        } else if (strncmp(ocr->cfg.url, "https://", 8) == 0 &&
                   access(A7_CA_CERT_PATH, R_OK) == 0) {
            fprintf(cfp, "cacert = \"%s\"\n", A7_CA_CERT_PATH);
        }
        if (ocr->cfg.api_key[0] != '\0') {
            char auth_hdr[220];
            snprintf(auth_hdr, sizeof(auth_hdr), "Authorization: Bearer %s", ocr->cfg.api_key);
            fprintf(cfp, "header = ");
            write_ocr_curl_escaped(cfp, auth_hdr);
            fputc('\n', cfp);
        }
        char file_arg[300];
        snprintf(file_arg, sizeof(file_arg), "file=@%s", pgm_path);
        fprintf(cfp, "form = ");
        write_ocr_curl_escaped(cfp, file_arg);
        fputc('\n', cfp);
        if (ocr->cfg.model[0] != '\0') {
            char model_arg[96];
            snprintf(model_arg, sizeof(model_arg), "model=%s", ocr->cfg.model);
            fprintf(cfp, "form = ");
            write_ocr_curl_escaped(cfp, model_arg);
            fputc('\n', cfp);
        }
        fprintf(cfp, "url = ");
        write_ocr_curl_escaped(cfp, ocr->cfg.url);
        fputc('\n', cfp);
        if (fclose(cfp) != 0) {
            (void)unlink(cfg_path);
            snprintf(out->error, sizeof(out->error), "curl config write failed");
            free(resp);
            return false;
        }

        char *argv[] = { (char *)"/usr/bin/curl", (char *)"-K", cfg_path, NULL };
        bool ran = run_cmd_capture(argv, resp, resp_sz, &exit_code);
        (void)unlink(cfg_path);
        if (!ran) {
            snprintf(out->error, sizeof(out->error), "curl failed rc=%d", exit_code);
            free(resp);
            return false;
        }
        bool parsed = a7_ocr_parse_json_response(resp, out->text, sizeof(out->text),
                                                 out->error, sizeof(out->error));
        free(resp);
        if (!parsed) {
            return false;
        }
        out->ok = out->text[0] != '\0';
        return out->ok;
    }

    free(resp);
    snprintf(out->error, sizeof(out->error), "unsupported provider");
    return false;
}

bool a7_ocr_scan_finish(a7_ocr_t *ocr, a7_ocr_result_t *out) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    if (!ocr || !ocr->session_active) {
        snprintf(out->error, sizeof(out->error), "no active scan session");
        return false;
    }

    ocr->session_active = false;
    ocr->last_row_box_count = 0;
    snprintf(out->provider_name, sizeof(out->provider_name), "%s",
             a7_ocr_provider_name(ocr->cfg.provider));
    out->frame_count = ocr->frame_count;

    uint64_t t0 = ocr_now_ms();
    if (ocr->frame_count == 0) {
        snprintf(out->error, sizeof(out->error), "no frames captured");
        return false;
    }

    /* Always finalize our pure-C 2D phase-correlation long strip first */
    if (ocr->sw_stitcher) {
        a7_gray_img_t sw_img = {0};
        if (a7_strip_stitcher_finish(ocr->sw_stitcher, &sw_img)) {
            ocr->last_stitched_y8 = sw_img.data;
            ocr->last_stitched_w = sw_img.w;
            ocr->last_stitched_h = sw_img.h;
        }
        a7_strip_stitcher_destroy(ocr->sw_stitcher);
        ocr->sw_stitcher = NULL;
    }

    if (ocr->cfg.provider == A7_OCR_PROVIDER_NPU_LOCAL) {
        a7_npu_ocr_end();

        /* In "一目十行" (ten_line_mode), recognize all visible complete rows inside the
         * freshly stitched long strip via direct yocr_recognize, preserving layout! */
        if (ocr->cfg.ten_line_mode && ocr->last_stitched_y8 &&
            ocr->last_stitched_w >= 48u && ocr->last_stitched_h >= 48u) {
            a7_ocr_result_t *tl = (a7_ocr_result_t *)calloc(1, sizeof(*tl));
            if (tl && a7_ocr_recognize_tenline_y8(ocr, ocr->last_stitched_y8,
                                                    ocr->last_stitched_w, ocr->last_stitched_h, tl)) {
                *out = *tl;
                free(tl);
                out->frame_count = ocr->frame_count;
                out->elapsed_ms = (uint32_t)(ocr_now_ms() - t0);
                return true;
            }
            free(tl);
        }

        int err_code = 0;
        bool ok = a7_npu_ocr_get_result(ocr->cfg.multi_line, out->raw_text, sizeof(out->raw_text), &err_code);
        a7_ocr_clean_text(out->raw_text);

        /* Only fall back to stock ydstitch_get_img or raw frame if pure-C stitcher produced nothing */
        if (!ocr->last_stitched_y8) {
            uint8_t *sg = NULL;
            uint32_t sw = 0, sh = 0;
            if (a7_npu_ocr_get_stitched_img(&sg, &sw, &sh)) {
                ocr->last_stitched_y8 = sg;
                ocr->last_stitched_w = sw;
                ocr->last_stitched_h = sh;
            }
        }
        if (!ocr->last_stitched_y8 && ocr->pack_buf && ocr->session_w > 0 && ocr->session_h > 0) {
            size_t nb = (size_t)ocr->session_w * (size_t)ocr->session_h;
            ocr->last_stitched_y8 = (uint8_t *)malloc(nb);
            if (ocr->last_stitched_y8) {
                memcpy(ocr->last_stitched_y8, ocr->pack_buf, nb);
                ocr->last_stitched_w = ocr->session_w;
                ocr->last_stitched_h = ocr->session_h;
            }
        }

        out->format = ocr->cfg.format;
        if (out->raw_text[0] != '\0') {
            (void)a7_scan_format_line(out->raw_text, ocr->cfg.math_mode, ocr->cfg.format,
                                      out->text, sizeof(out->text), &out->has_math);
        }
        out->elapsed_ms = (uint32_t)(ocr_now_ms() - t0);
        out->ok = ok && (out->text[0] != '\0');
        if (!out->ok) {
            snprintf(out->error, sizeof(out->error),
                     "未识别到文字 (code=%d, 帧数=%u)", err_code, ocr->frame_count);
        }
        return out->ok;
    }

    /* External provider uses stitched strip PNG/PGM when available, else latest frame */
    if (!ocr->last_stitched_y8 && ocr->pack_buf && ocr->session_w > 0 && ocr->session_h > 0) {
        size_t nb = (size_t)ocr->session_w * (size_t)ocr->session_h;
        ocr->last_stitched_y8 = (uint8_t *)malloc(nb);
        if (ocr->last_stitched_y8) {
            memcpy(ocr->last_stitched_y8, ocr->pack_buf, nb);
            ocr->last_stitched_w = ocr->session_w;
            ocr->last_stitched_h = ocr->session_h;
        }
    }

    const char *tmp_img = "/tmp/a7_ocr_last.png";
    bool saved = false;
    if (ocr->last_stitched_y8 && ocr->last_stitched_w > 0 && ocr->last_stitched_h > 0) {
        saved = a7_scan_save_png_y8(tmp_img, ocr->last_stitched_y8,
                                    ocr->last_stitched_w, ocr->last_stitched_h);
    }
    if (!saved) {
        tmp_img = "/tmp/a7_ocr_last.pgm";
        if (!write_pgm_file(tmp_img, ocr->pack_buf, ocr->session_w, ocr->session_h, ocr->session_w)) {
            snprintf(out->error, sizeof(out->error), "failed to save temp image");
            return false;
        }
    }

    bool ok = recognize_file_external(ocr, tmp_img, out);
    if (ok && out->text[0] != '\0') {
        snprintf(out->raw_text, sizeof(out->raw_text), "%s", out->text);
        out->format = ocr->cfg.format;
        (void)a7_scan_format_line(out->raw_text, ocr->cfg.math_mode, ocr->cfg.format,
                                  out->text, sizeof(out->text), &out->has_math);
    }
    out->elapsed_ms = (uint32_t)(ocr_now_ms() - t0);
    return ok;
}

bool a7_ocr_take_last_stitched_y8(a7_ocr_t *ocr,
                                  uint8_t **out_gray,
                                  uint32_t *out_w,
                                  uint32_t *out_h) {
    if (out_gray) *out_gray = NULL;
    if (out_w) *out_w = 0;
    if (out_h) *out_h = 0;
    if (!ocr || !ocr->last_stitched_y8 || ocr->last_stitched_w == 0 || ocr->last_stitched_h == 0 ||
        !out_gray || !out_w || !out_h) {
        return false;
    }
    *out_gray = ocr->last_stitched_y8;
    *out_w = ocr->last_stitched_w;
    *out_h = ocr->last_stitched_h;
    ocr->last_stitched_y8 = NULL;
    ocr->last_stitched_w = 0;
    ocr->last_stitched_h = 0;
    return true;
}

bool a7_ocr_recognize_y8(a7_ocr_t *ocr,
                         const uint8_t *y8,
                         uint32_t width,
                         uint32_t height,
                         uint32_t stride,
                         a7_ocr_result_t *out) {
    if (!ocr || !y8 || !out) return false;
    if (!a7_ocr_scan_begin(ocr, width, height, ocr->cfg.right_hand)) {
        memset(out, 0, sizeof(*out));
        snprintf(out->provider_name, sizeof(out->provider_name), "%s",
                 a7_ocr_provider_name(ocr->cfg.provider));
        snprintf(out->error, sizeof(out->error), "%s",
                 ocr->last_err[0] ? ocr->last_err : "ocr begin failed");
        return false;
    }
    /* Push 2 frames for single-shot so stitcher initializes its output canvas */
    (void)a7_ocr_scan_push_y8(ocr, y8, stride);
    if (ocr->cfg.provider == A7_OCR_PROVIDER_NPU_LOCAL) {
        (void)a7_ocr_scan_push_y8(ocr, y8, stride);
    }
    return a7_ocr_scan_finish(ocr, out);
}

bool a7_ocr_recognize_pgm(a7_ocr_t *ocr, const char *pgm_path, a7_ocr_result_t *out) {
    if (!ocr || !pgm_path || !out) return false;
    memset(out, 0, sizeof(*out));
    snprintf(out->provider_name, sizeof(out->provider_name), "%s",
             a7_ocr_provider_name(ocr->cfg.provider));

    if (ocr->cfg.provider != A7_OCR_PROVIDER_NPU_LOCAL) {
        uint64_t t0 = ocr_now_ms();
        bool ok = recognize_file_external(ocr, pgm_path, out);
        out->frame_count = 1;
        out->elapsed_ms = (uint32_t)(ocr_now_ms() - t0);
        return ok;
    }

    uint8_t *buf = NULL;
    uint32_t w = 0, h = 0;
    if (!read_pgm_file(pgm_path, &buf, &w, &h)) {
        snprintf(out->error, sizeof(out->error), "failed to read P5 PGM: %s", pgm_path);
        return false;
    }
    bool ok = false;
    if (ocr->cfg.ten_line_mode) {
        ok = a7_ocr_recognize_tenline_y8(ocr, buf, w, h, out);
        out->frame_count = 1;
    } else {
        ok = a7_ocr_recognize_y8(ocr, buf, w, h, w, out);
    }
    free(buf);
    return ok;
}
