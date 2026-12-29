/*
 * A7-PenOS Multi-Line Scan & Study Session Orchestrator
 *
 * Implements:
 *  - Toggleable single-line vs 10s multi-line continuation state machine
 *  - Per-stroke OCR + optical strip stitching + math/format normalization
 *  - Automatic & explicit classification of continuous text/math vs discontinuous figures
 *  - Canvas composition with figures aligned flush to the right edge below continuous text
 *  - Study payload persistence: lossless PNG + optional stroke PNGs + JSON bundle schema v1
 */
#include "a7os/scan_session.h"
#include "sys_ipc_parse.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

struct a7_scan_session {
    a7_ocr_t          *ocr;
    a7_scan_options_t  opt;
    a7_strip_kind_t    next_kind;

    bool               stroke_active;
    uint32_t           cur_frames;
    uint64_t           session_start_ms;
    uint64_t           last_stroke_end_ms;
    uint32_t           total_ocr_ms;

    a7_scan_stroke_t   strokes[A7_SCAN_MAX_STROKES];
    uint32_t           count;
    uint32_t           seq_counter;
};

static uint64_t sess_mono_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static bool ensure_dir_recursive(const char *path) {
    if (!path || path[0] == '\0') return false;
    char tmp[256];
    snprintf(tmp, sizeof(tmp), "%s", path);
    size_t len = strlen(tmp);
    while (len > 1 && tmp[len - 1] == '/') {
        tmp[--len] = '\0';
    }
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            (void)mkdir(tmp, 0755);
            *p = '/';
        }
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
        return false;
    }
    return true;
}

void a7_scan_options_defaults(a7_scan_options_t *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->multi_line = false;
    out->ten_line_mode = false;
    out->window_ms = A7_SCAN_DEFAULT_WINDOW_MS;
    out->figure_gap_ms = A7_SCAN_DEFAULT_FIG_GAP_MS;
    out->math_mode = false;
    out->format = A7_OCR_FORMAT_PLAIN;
    out->right_hand = true;
    out->save_images = true;
    out->save_stroke_strips = false;
    snprintf(out->save_dir, sizeof(out->save_dir), "%s", A7_SCAN_DEFAULT_SAVE_DIR);
}

void a7_scan_options_from_ocr_cfg(const a7_ocr_config_t *cfg, a7_scan_options_t *out) {
    a7_scan_options_defaults(out);
    if (!cfg || !out) return;
    out->multi_line = cfg->multi_line;
    out->ten_line_mode = cfg->ten_line_mode;
    out->window_ms = (cfg->multi_line_window_ms >= 2000 && cfg->multi_line_window_ms <= 30000)
                         ? (uint32_t)cfg->multi_line_window_ms
                         : A7_SCAN_DEFAULT_WINDOW_MS;
    out->figure_gap_ms = (cfg->figure_gap_ms >= 500 && cfg->figure_gap_ms <= 15000)
                             ? (uint32_t)cfg->figure_gap_ms
                             : A7_SCAN_DEFAULT_FIG_GAP_MS;
    out->math_mode = cfg->math_mode;
    out->format = cfg->format;
    out->right_hand = cfg->right_hand;
    out->save_images = cfg->save_stitched_img;
    if (cfg->save_dir[0] != '\0') {
        snprintf(out->save_dir, sizeof(out->save_dir), "%s", cfg->save_dir);
    }
}

void a7_study_payload_free(a7_study_payload_t *payload) {
    if (!payload) return;
    a7_gray_img_free(&payload->stitched_img);
}

a7_scan_session_t *a7_scan_session_create(a7_ocr_t *ocr, const a7_scan_options_t *opt) {
    a7_scan_session_t *s = (a7_scan_session_t *)calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->ocr = ocr;
    if (opt) {
        a7_scan_session_set_options(s, opt);
    } else {
        a7_scan_options_defaults(&s->opt);
    }
    s->next_kind = A7_STRIP_KIND_AUTO;
    return s;
}

void a7_scan_session_reset(a7_scan_session_t *sess) {
    if (!sess) return;
    for (uint32_t i = 0; i < sess->count; i++) {
        a7_gray_img_free(&sess->strokes[i].img);
    }
    memset(sess->strokes, 0, sizeof(sess->strokes));
    sess->count = 0;
    sess->stroke_active = false;
    sess->cur_frames = 0;
    sess->session_start_ms = 0;
    sess->last_stroke_end_ms = 0;
    sess->total_ocr_ms = 0;
    sess->next_kind = A7_STRIP_KIND_AUTO;
}

void a7_scan_session_destroy(a7_scan_session_t *sess) {
    if (!sess) return;
    a7_scan_session_reset(sess);
    free(sess);
}

void a7_scan_session_set_options(a7_scan_session_t *sess, const a7_scan_options_t *opt) {
    if (!sess || !opt) return;
    sess->opt = *opt;
    if (sess->opt.window_ms < 2000u) sess->opt.window_ms = 2000u;
    if (sess->opt.window_ms > 30000u) sess->opt.window_ms = 30000u;
    if (sess->opt.figure_gap_ms < 500u) sess->opt.figure_gap_ms = 500u;
    if (sess->opt.figure_gap_ms > 15000u) sess->opt.figure_gap_ms = 15000u;
    if (sess->opt.save_dir[0] == '\0') {
        snprintf(sess->opt.save_dir, sizeof(sess->opt.save_dir), "%s", A7_SCAN_DEFAULT_SAVE_DIR);
    }
    if (sess->ocr) {
        a7_ocr_set_options(sess->ocr, sess->opt.multi_line, sess->opt.math_mode, sess->opt.format);
        a7_ocr_set_ten_line(sess->ocr, sess->opt.ten_line_mode);
    }
}

void a7_scan_session_get_options(const a7_scan_session_t *sess, a7_scan_options_t *out) {
    if (!sess || !out) return;
    *out = sess->opt;
}

void a7_scan_session_set_next_kind(a7_scan_session_t *sess, a7_strip_kind_t kind) {
    if (!sess) return;
    sess->next_kind = kind;
}

a7_strip_kind_t a7_scan_session_get_next_kind(const a7_scan_session_t *sess) {
    return sess ? sess->next_kind : A7_STRIP_KIND_AUTO;
}

bool a7_scan_session_begin_stroke(a7_scan_session_t *sess, uint32_t width, uint32_t height) {
    if (!sess || !sess->ocr || width == 0 || height == 0) return false;
    if (sess->count >= A7_SCAN_MAX_STROKES) return false;

    /* Keep OCR engine options in sync before each stroke */
    a7_ocr_set_options(sess->ocr, sess->opt.multi_line, sess->opt.math_mode, sess->opt.format);
    a7_ocr_set_ten_line(sess->ocr, sess->opt.ten_line_mode);
    if (!a7_ocr_scan_begin(sess->ocr, width, height, sess->opt.right_hand)) {
        return false;
    }
    sess->stroke_active = true;
    sess->cur_frames = 0;
    if (sess->count == 0) {
        sess->session_start_ms = sess_mono_ms();
    }
    return true;
}

int a7_scan_session_push_y8(a7_scan_session_t *sess, const uint8_t *y8, uint32_t stride) {
    if (!sess || !sess->ocr || !sess->stroke_active || !y8) return -1;
    sess->cur_frames++;
    return a7_ocr_scan_push_y8(sess->ocr, y8, stride);
}

static bool has_any_text_stroke(const a7_scan_session_t *sess) {
    for (uint32_t i = 0; i < sess->count; i++) {
        if (sess->strokes[i].kind != A7_STRIP_KIND_FIGURE) return true;
    }
    return false;
}

bool a7_scan_session_add_strip(a7_scan_session_t *sess,
                               const uint8_t *gray_y8,
                               uint32_t w,
                               uint32_t h,
                               const char *raw_text,
                               a7_strip_kind_t kind,
                               uint64_t now_ms) {
    if (!sess || sess->count >= A7_SCAN_MAX_STROKES) return false;
    if (now_ms == 0) now_ms = sess_mono_ms();
    if (sess->count == 0) sess->session_start_ms = now_ms;

    a7_scan_stroke_t *st = &sess->strokes[sess->count];
    memset(st, 0, sizeof(*st));

    if (gray_y8 && w > 0 && h > 0) {
        size_t nb = (size_t)w * (size_t)h;
        st->img.data = (uint8_t *)malloc(nb);
        if (!st->img.data) return false;
        memcpy(st->img.data, gray_y8, nb);
        st->img.w = w;
        st->img.h = h;
        a7_scan_measure_ink_metrics(&st->img, &st->metrics);
    }

    if (raw_text) {
        snprintf(st->raw_text, sizeof(st->raw_text), "%s", raw_text);
    }
    st->timestamp_ms = now_ms;
    st->gap_from_prev_ms = (sess->count > 0 && now_ms >= sess->last_stroke_end_ms)
                               ? (uint32_t)(now_ms - sess->last_stroke_end_ms)
                               : 0u;
    st->frame_count = 1u;

    if (kind == A7_STRIP_KIND_AUTO) {
        st->explicit_kind = false;
        st->kind = a7_scan_classify_stroke(st->raw_text, &st->metrics,
                                           st->gap_from_prev_ms, sess->opt.figure_gap_ms,
                                           has_any_text_stroke(sess), sess->opt.math_mode);
    } else {
        st->explicit_kind = true;
        st->kind = kind;
    }

    if (st->kind != A7_STRIP_KIND_FIGURE && st->raw_text[0] != '\0') {
        bool hm = false;
        (void)a7_scan_format_line(st->raw_text, sess->opt.math_mode, sess->opt.format,
                                  st->fmt_text, sizeof(st->fmt_text), &hm);
    }

    sess->count++;
    sess->last_stroke_end_ms = now_ms;
    return true;
}

static size_t split_raw_text_lines(const char *raw_text, a7_doc_line_t *out, size_t max_out) {
    if (!raw_text || !out || max_out == 0) return 0;
    size_t cnt = 0;
    const char *p = raw_text;
    bool next_para = false;
    while (*p && cnt < max_out) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        size_t sp = 0;
        while (sp < len && p[sp] == ' ') sp++;
        if (sp == len) {
            next_para = true;
        } else {
            a7_doc_line_t *dl = &out[cnt];
            memset(dl, 0, sizeof(*dl));
            dl->indent_spaces = (uint8_t)(sp > 8u ? 8u : sp);
            dl->para_break = next_para;
            next_para = false;
            size_t clen = len - sp;
            if (clen >= sizeof(dl->text)) clen = sizeof(dl->text) - 1u;
            memcpy(dl->text, p + sp, clen);
            dl->text[clen] = '\0';
            cnt++;
        }
        if (!nl) break;
        p = nl + 1;
    }
    return cnt;
}

static size_t utf8_visible_len(const char *s) {
    if (!s) return 0;
    size_t n = 0;
    for (const unsigned char *u = (const unsigned char *)s; *u; u++) {
        if (*u == ' ' || *u == '\t' || *u == '\r' || *u == '\n') continue;
        if ((*u & 0xC0u) != 0x80u) n++;
    }
    return n;
}

/* Check whether all lines in `raw_text` are already covered by previous non-figure strokes
 * in the active session (with no meaningfully fuller text). */
static bool is_duplicate_stroke_text(const a7_scan_session_t *sess, const char *raw_text) {
    if (!sess || sess->count == 0 || !raw_text || raw_text[0] == '\0') return false;

    a7_doc_line_t *inc = (a7_doc_line_t *)calloc(A7_TENLINE_MAX_ROWS, sizeof(*inc));
    a7_doc_line_t *existing = (a7_doc_line_t *)calloc(A7_TENLINE_MAX_DOC_LINES, sizeof(*existing));
    a7_doc_line_t *sl = (a7_doc_line_t *)calloc(A7_TENLINE_MAX_ROWS, sizeof(*sl));
    if (!inc || !existing || !sl) {
        free(inc);
        free(existing);
        free(sl);
        return false;
    }

    bool all_covered = false;
    size_t icnt = split_raw_text_lines(raw_text, inc, A7_TENLINE_MAX_ROWS);
    if (icnt == 0) goto done;

    size_t ecnt = 0;
    for (uint32_t i = 0; i < sess->count; i++) {
        if (sess->strokes[i].kind == A7_STRIP_KIND_FIGURE || sess->strokes[i].dup_skipped) continue;
        size_t sc = split_raw_text_lines(sess->strokes[i].raw_text, sl, A7_TENLINE_MAX_ROWS);
        ecnt = a7_scan_tenline_merge_lines(existing, ecnt, A7_TENLINE_MAX_DOC_LINES, sl, sc);
    }
    if (ecnt == 0) goto done;

    all_covered = true;
    for (size_t k = 0; k < icnt; k++) {
        bool covered = false;
        size_t in_len = utf8_visible_len(inc[k].text);
        for (size_t j = 0; j < ecnt; j++) {
            float s = a7_scan_line_similarity(existing[j].text, inc[k].text);
            if (s >= 0.72f) {
                /* If incoming version is noticeably fuller (+2 chars), allow it to upgrade */
                if (in_len <= utf8_visible_len(existing[j].text) + 1u) {
                    covered = true;
                }
                break;
            }
        }
        if (!covered) {
            all_covered = false;
            break;
        }
    }

done:
    free(inc);
    free(existing);
    free(sl);
    return all_covered;
}

bool a7_scan_session_end_stroke(a7_scan_session_t *sess,
                                uint64_t now_ms,
                                a7_scan_stroke_t *out_summary) {
    if (!sess || !sess->ocr || !sess->stroke_active) return false;
    sess->stroke_active = false;
    if (now_ms == 0) now_ms = sess_mono_ms();

    a7_ocr_result_t *ores = (a7_ocr_result_t *)calloc(1, sizeof(*ores));
    if (!ores) return false;
    (void)a7_ocr_scan_finish(sess->ocr, ores);
    sess->total_ocr_ms += ores->elapsed_ms;

    uint8_t *gray = NULL;
    uint32_t sw = 0, sh = 0;
    (void)a7_ocr_take_last_stitched_y8(sess->ocr, &gray, &sw, &sh);

    a7_strip_kind_t requested = sess->next_kind;
    sess->next_kind = A7_STRIP_KIND_AUTO;

    a7_strip_ink_metrics_t metrics;
    memset(&metrics, 0, sizeof(metrics));
    a7_gray_img_t tmp_img = { gray, sw, sh };
    if (gray && sw > 0 && sh > 0) {
        a7_scan_measure_ink_metrics(&tmp_img, &metrics);
    }

    /* Reject completely blank stroke or accidental micro-touch (<25 frames & <280px wide
     * with <=1 char) unless caller explicitly marked FIGURE. */
    bool has_text = (ores->raw_text[0] != '\0');
    bool has_visual = (gray != NULL && (metrics.ink_ratio >= 0.010f || metrics.edge_ratio >= 0.015f));
    uint32_t fcnt = ores->frame_count > 0 ? ores->frame_count : sess->cur_frames;
    bool micro_tap = (requested == A7_STRIP_KIND_AUTO && sess->count > 0 &&
                      fcnt > 0 && fcnt < 25u && sw < 280u &&
                      utf8_visible_len(ores->raw_text) <= 1u);
    if ((!has_text && !has_visual && requested != A7_STRIP_KIND_FIGURE) || micro_tap) {
        free(gray);
        free(ores);
        return false;
    }

    /* Immediate duplicate-scan filter in multi-line mode: if all recognized lines of
     * this non-figure sweep are already covered by previous strokes, drop it cleanly. */
    if (sess->opt.multi_line && sess->count > 0 && has_text && requested != A7_STRIP_KIND_FIGURE &&
        is_duplicate_stroke_text(sess, ores->raw_text)) {
        free(gray);
        sess->last_stroke_end_ms = now_ms;
        if (out_summary) {
            memset(out_summary, 0, sizeof(*out_summary));
            snprintf(out_summary->raw_text, sizeof(out_summary->raw_text), "%.511s", ores->raw_text);
            out_summary->dup_skipped = true;
        }
        free(ores);
        return true;
    }

    if (sess->count >= A7_SCAN_MAX_STROKES) {
        free(gray);
        free(ores);
        return false;
    }

    a7_scan_stroke_t *st = &sess->strokes[sess->count];
    memset(st, 0, sizeof(*st));
    st->img.data = gray;
    st->img.w = sw;
    st->img.h = sh;
    st->metrics = metrics;
    snprintf(st->raw_text, sizeof(st->raw_text), "%.511s", ores->raw_text);
    st->row_box_count = (uint32_t)a7_ocr_get_last_row_boxes(sess->ocr, st->row_boxes, 12u);
    st->timestamp_ms = now_ms;
    st->gap_from_prev_ms = (sess->count > 0 && now_ms >= sess->last_stroke_end_ms)
                               ? (uint32_t)(now_ms - sess->last_stroke_end_ms)
                               : 0u;
    st->frame_count = ores->frame_count > 0 ? ores->frame_count : sess->cur_frames;
    free(ores);

    if (requested != A7_STRIP_KIND_AUTO) {
        st->explicit_kind = true;
        st->kind = requested;
    } else {
        st->explicit_kind = false;
        st->kind = a7_scan_classify_stroke(st->raw_text, &st->metrics,
                                           st->gap_from_prev_ms, sess->opt.figure_gap_ms,
                                           has_any_text_stroke(sess), sess->opt.math_mode);
    }

    if (st->kind != A7_STRIP_KIND_FIGURE && st->raw_text[0] != '\0') {
        bool hm = false;
        (void)a7_scan_format_line(st->raw_text, sess->opt.math_mode, sess->opt.format,
                                  st->fmt_text, sizeof(st->fmt_text), &hm);
    }

    sess->count++;
    sess->last_stroke_end_ms = now_ms;

    if (out_summary) {
        *out_summary = *st;
        out_summary->img.data = NULL; /* Borrowed ownership stays inside session */
    }
    return true;
}

bool a7_scan_session_undo_last(a7_scan_session_t *sess) {
    if (!sess || sess->count == 0) return false;
    sess->count--;
    a7_gray_img_free(&sess->strokes[sess->count].img);
    memset(&sess->strokes[sess->count], 0, sizeof(sess->strokes[sess->count]));
    if (sess->count > 0) {
        sess->last_stroke_end_ms = sess->strokes[sess->count - 1].timestamp_ms;
    } else {
        sess->last_stroke_end_ms = 0;
    }
    return true;
}

uint32_t a7_scan_session_stroke_count(const a7_scan_session_t *sess) {
    return sess ? sess->count : 0u;
}

bool a7_scan_session_is_pending(const a7_scan_session_t *sess) {
    return sess && sess->count > 0;
}

uint32_t a7_scan_session_remaining_ms(const a7_scan_session_t *sess, uint64_t now_ms) {
    if (!sess || sess->count == 0 || !sess->opt.multi_line) return 0u;
    if (now_ms == 0) now_ms = sess_mono_ms();
    if (now_ms <= sess->last_stroke_end_ms) return sess->opt.window_ms;
    uint64_t elapsed = now_ms - sess->last_stroke_end_ms;
    if (elapsed >= sess->opt.window_ms) return 0u;
    return (uint32_t)(sess->opt.window_ms - elapsed);
}

bool a7_scan_session_should_finalize(const a7_scan_session_t *sess, uint64_t now_ms) {
    if (!sess || sess->count == 0 || sess->stroke_active) return false;
    if (!sess->opt.multi_line) return true;
    if (sess->count >= A7_SCAN_MAX_STROKES) return true;
    return a7_scan_session_remaining_ms(sess, now_ms) == 0u;
}

static void generate_session_id(uint32_t seq, char *out, size_t sz) {
    time_t t = time(NULL);
    struct tm tmv;
    memset(&tmv, 0, sizeof(tmv));
    if (localtime_r(&t, &tmv)) {
        unsigned yr = (unsigned)(tmv.tm_year + 1900) % 10000u;
        unsigned mo = (unsigned)(tmv.tm_mon + 1) % 100u;
        unsigned dy = (unsigned)tmv.tm_mday % 100u;
        unsigned hr = (unsigned)tmv.tm_hour % 100u;
        unsigned mi = (unsigned)tmv.tm_min % 100u;
        unsigned sc = (unsigned)tmv.tm_sec % 100u;
        snprintf(out, sz, "scan_%04u%02u%02u_%02u%02u%02u_%03u",
                 yr, mo, dy, hr, mi, sc, seq % 1000u);
    } else {
        snprintf(out, sz, "scan_%06u", seq % 1000000u);
    }
}

bool a7_study_payload_export(a7_study_payload_t *payload, const char *dir) {
    if (!payload || !dir || dir[0] == '\0') return false;
    if (!ensure_dir_recursive(dir)) return false;

    if (payload->session_id[0] == '\0') {
        generate_session_id(1u, payload->session_id, sizeof(payload->session_id));
    }

    bool img_ok = true;
    if (payload->stitched_img.data && payload->stitched_img.w > 0 && payload->stitched_img.h > 0) {
        snprintf(payload->image_png_path, sizeof(payload->image_png_path),
                 "%s/%s.png", dir, payload->session_id);
        img_ok = a7_scan_save_png_y8(payload->image_png_path,
                                     payload->stitched_img.data,
                                     payload->stitched_img.w,
                                     payload->stitched_img.h);
        if (!img_ok) {
            payload->image_png_path[0] = '\0';
        }
    }

    /* Update Markdown image footer if format is MARKDOWN and image saved */
    if (payload->format == A7_OCR_FORMAT_MARKDOWN && payload->image_png_path[0] != '\0') {
        char md_img[320];
        snprintf(md_img, sizeof(md_img), "\n![scan](%s)", payload->image_png_path);
        if (!strstr(payload->formatted_text, "![scan](")) {
            size_t cur = strlen(payload->formatted_text);
            if (cur + strlen(md_img) + 1 < sizeof(payload->formatted_text)) {
                strcat(payload->formatted_text, md_img);
            }
        }
    }

    snprintf(payload->bundle_json_path, sizeof(payload->bundle_json_path),
             "%s/%s.json", dir, payload->session_id);
    char tmp_json_path[320];
    int tjn = snprintf(tmp_json_path, sizeof(tmp_json_path), "%s.tmp", payload->bundle_json_path);
    if (tjn <= 0 || (size_t)tjn >= sizeof(tmp_json_path)) {
        payload->bundle_json_path[0] = '\0';
        return false;
    }
    FILE *fp = fopen(tmp_json_path, "wb");
    if (!fp) {
        payload->bundle_json_path[0] = '\0';
        return img_ok;
    }

    struct export_esc_buf {
        char sid[160];
        char plain[8192];
        char latex[8192];
        char fmt[8192];
        char png[512];
    };
    struct export_esc_buf *esc = (struct export_esc_buf *)calloc(1, sizeof(*esc));
    if (!esc) {
        fclose(fp);
        (void)unlink(tmp_json_path);
        payload->bundle_json_path[0] = '\0';
        return false;
    }
    a7_json_escape(payload->session_id, esc->sid, sizeof(esc->sid));
    a7_json_escape(payload->plain_text, esc->plain, sizeof(esc->plain));
    a7_json_escape(payload->latex_text, esc->latex, sizeof(esc->latex));
    a7_json_escape(payload->formatted_text, esc->fmt, sizeof(esc->fmt));
    a7_json_escape(payload->image_png_path, esc->png, sizeof(esc->png));

    fprintf(fp,
            "{\n"
            "  \"schema_version\": %d,\n"
            "  \"session_id\": \"%s\",\n"
            "  \"created_ms\": %llu,\n"
            "  \"multi_line\": %s,\n"
            "  \"math_mode\": %s,\n"
            "  \"has_math\": %s,\n"
            "  \"format\": \"%s\",\n"
            "  \"stroke_count\": %u,\n"
            "  \"text_line_count\": %u,\n"
            "  \"figure_count\": %u,\n"
            "  \"total_frames\": %u,\n"
            "  \"elapsed_ms\": %u,\n"
            "  \"plain_text\": \"%s\",\n"
            "  \"latex_text\": \"%s\",\n"
            "  \"formatted_text\": \"%s\",\n"
            "  \"image\": {\n"
            "    \"png_path\": \"%s\",\n"
            "    \"width\": %u,\n"
            "    \"height\": %u,\n"
            "    \"text_bbox\": {\"x\": %u, \"y\": %u, \"w\": %u, \"h\": %u},\n"
            "    \"figure_bbox\": {\"x\": %u, \"y\": %u, \"w\": %u, \"h\": %u}\n"
            "  },\n"
            "  \"strokes\": [\n",
            payload->schema_version > 0 ? payload->schema_version : A7_STUDY_SCHEMA_VERSION,
            esc->sid,
            (unsigned long long)payload->created_ms,
            payload->multi_line ? "true" : "false",
            payload->math_mode ? "true" : "false",
            payload->has_math ? "true" : "false",
            a7_ocr_format_name(payload->format),
            payload->stroke_count,
            payload->text_line_count,
            payload->figure_count,
            payload->total_frames,
            payload->elapsed_ms,
            esc->plain,
            esc->latex,
            esc->fmt,
            esc->png,
            payload->stitched_img.w,
            payload->stitched_img.h,
            payload->text_bbox.x, payload->text_bbox.y, payload->text_bbox.w, payload->text_bbox.h,
            payload->figure_bbox.x, payload->figure_bbox.y, payload->figure_bbox.w, payload->figure_bbox.h);
    free(esc);

    for (uint32_t i = 0; i < payload->stroke_count && i < A7_SCAN_MAX_STROKES; i++) {
        char eraw[512], efmt[768], estrip[512];
        a7_json_escape(payload->strokes[i].raw_text, eraw, sizeof(eraw));
        a7_json_escape(payload->strokes[i].fmt_text, efmt, sizeof(efmt));
        a7_json_escape(payload->strokes[i].strip_png_path, estrip, sizeof(estrip));
        fprintf(fp,
                "    {\"index\": %u, \"kind\": \"%s\", \"frames\": %u, \"gap_ms\": %u, "
                "\"bbox\": {\"x\": %u, \"y\": %u, \"w\": %u, \"h\": %u}, "
                "\"raw_text\": \"%s\", \"fmt_text\": \"%s\", \"strip_png\": \"%s\"}%s\n",
                i,
                a7_strip_kind_name(payload->strokes[i].kind),
                payload->strokes[i].frames,
                payload->strokes[i].gap_ms,
                payload->strokes[i].bbox.x, payload->strokes[i].bbox.y,
                payload->strokes[i].bbox.w, payload->strokes[i].bbox.h,
                eraw, efmt, estrip,
                (i + 1u < payload->stroke_count) ? "," : "");
    }
    fprintf(fp, "  ]\n}\n");
    bool write_ok = (fflush(fp) == 0);
    if (write_ok) (void)fsync(fileno(fp));
    if (fclose(fp) != 0) write_ok = false;
    if (!write_ok || rename(tmp_json_path, payload->bundle_json_path) != 0) {
        (void)unlink(tmp_json_path);
        payload->bundle_json_path[0] = '\0';
        return false;
    }
    return img_ok;
}

bool a7_scan_session_finalize(a7_scan_session_t *sess, a7_study_payload_t *out) {
    if (!sess || !out) return false;
    memset(out, 0, sizeof(*out));
    out->schema_version = A7_STUDY_SCHEMA_VERSION;
    out->multi_line = sess->opt.multi_line;
    out->math_mode = sess->opt.math_mode;
    out->format = sess->opt.format;
    out->created_ms = (uint64_t)time(NULL) * 1000ULL;

    if (sess->count == 0) {
        snprintf(out->error, sizeof(out->error), "empty scan session");
        return false;
    }

    sess->seq_counter++;
    generate_session_id(sess->seq_counter, out->session_id, sizeof(out->session_id));

    /* Pass 1: Deduplicate lines across all continuous text/math strokes (works for BOTH
     * ten-line mode AND regular multi-line mode!) and compute tight row-aligned vertical
     * crops (crop_y0..crop_y1) + left text alignment (align_x0) so overlapped rows and
     * sliced edge rows are cleanly removed from the stitched page image too! */
    a7_doc_line_t *doc_lines = (a7_doc_line_t *)calloc(A7_TENLINE_MAX_DOC_LINES, sizeof(*doc_lines));
    a7_doc_line_t *inc = (a7_doc_line_t *)calloc(A7_TENLINE_MAX_ROWS, sizeof(*inc));
    if (!doc_lines || !inc) {
        free(doc_lines);
        free(inc);
        snprintf(out->error, sizeof(out->error), "out of memory");
        return false;
    }
    size_t doc_cnt = 0;

    for (uint32_t i = 0; i < sess->count; i++) {
        a7_scan_stroke_t *st = &sess->strokes[i];
        if (st->kind == A7_STRIP_KIND_FIGURE) continue;

        /* Populate row boxes on-the-fly if caller used add_strip() without live OCR */
        if (st->row_box_count == 0 && st->img.data && st->img.h >= 96u &&
            (sess->opt.ten_line_mode || strchr(st->raw_text, '\n') != NULL)) {
            a7_text_row_t seg[A7_TENLINE_MAX_ROWS];
            size_t sn = a7_scan_segment_text_rows(&st->img, seg, A7_TENLINE_MAX_ROWS);
            for (size_t k = 0; k < sn && k < 12u; k++) {
                st->row_boxes[k].x0 = seg[k].x0;
                st->row_boxes[k].y0 = seg[k].y0;
                st->row_boxes[k].x1 = seg[k].x1;
                st->row_boxes[k].y1 = seg[k].y1;
                st->row_boxes[k].indent_px = seg[k].indent_px;
                st->row_boxes[k].para_break = seg[k].para_break;
            }
            st->row_box_count = (uint32_t)(sn < 12u ? sn : 12u);
        }

        if (st->raw_text[0] == '\0') continue;

        size_t icnt = split_raw_text_lines(st->raw_text, inc, A7_TENLINE_MAX_ROWS);
        if (icnt == 0) continue;

        /* Identify which lines of this stroke are genuinely new vs already in doc_lines */
        bool line_new[A7_TENLINE_MAX_ROWS];
        memset(line_new, 0, sizeof(line_new));
        size_t new_cnt = 0;
        size_t first_new = icnt;
        size_t last_new = 0;

        for (size_t k = 0; k < icnt; k++) {
            bool is_dup = false;
            size_t win_start = (doc_cnt > 8u) ? (doc_cnt - 8u) : 0u;
            for (size_t j = win_start; j < doc_cnt; j++) {
                float s = a7_scan_line_similarity(doc_lines[j].text, inc[k].text);
                if (s >= 0.72f) {
                    is_dup = true;
                    break;
                }
            }
            if (!is_dup) {
                line_new[k] = true;
                new_cnt++;
                if (k < first_new) first_new = k;
                last_new = k;
            }
        }

        size_t prev_doc_cnt = doc_cnt;
        doc_cnt = a7_scan_tenline_merge_lines(doc_lines, doc_cnt,
                                              A7_TENLINE_MAX_DOC_LINES, inc, icnt);

        /* If every line in this stroke was already covered (no new rows added), filter
         * the duplicate stroke out of the stitched image too! */
        if (prev_doc_cnt > 0 && new_cnt == 0 && doc_cnt == prev_doc_cnt) {
            st->dup_skipped = true;
            continue;
        }

        /* Compute seamless vertical crop [crop_y0, crop_y1) keeping ONLY the new intact
         * rows (stripping both top duplicate rows and top/bottom sliced edge rows!). */
        if (st->img.data && st->img.h >= 96u && st->row_box_count > 0 && new_cnt > 0) {
            size_t r_first = (st->row_box_count == icnt) ? first_new : 0u;
            size_t r_last  = (st->row_box_count == icnt) ? last_new : (st->row_box_count - 1u);
            uint32_t y0 = st->row_boxes[r_first].y0;
            uint32_t y1 = st->row_boxes[r_last].y1;
            uint32_t top_pad = 10u;
            if (r_first > 0 && y0 > st->row_boxes[r_first - 1u].y1) {
                uint32_t gap = y0 - st->row_boxes[r_first - 1u].y1;
                if (top_pad > gap / 2u) top_pad = gap / 2u;
            }
            uint32_t bot_pad = 10u;
            if (r_last + 1u < st->row_box_count && st->row_boxes[r_last + 1u].y0 > y1) {
                uint32_t gap = st->row_boxes[r_last + 1u].y0 - y1;
                if (bot_pad > gap / 2u) bot_pad = gap / 2u;
            }
            st->crop_y0 = (y0 > top_pad) ? (y0 - top_pad) : 0u;
            st->crop_y1 = (y1 + bot_pad + 1u <= st->img.h) ? (y1 + bot_pad + 1u) : st->img.h;

            /* Compute leftmost text margin across intact rows so strokes align vertically */
            uint32_t min_rx = st->img.w;
            for (size_t k = 0; k < st->row_box_count; k++) {
                if (st->row_boxes[k].x0 < min_rx) min_rx = st->row_boxes[k].x0;
            }
            if (min_rx < st->img.w) {
                st->align_x0 = min_rx;
            }
        }
    }

    free(inc);

    /* Pass 2: Compose seamlessly deduplicated & aligned canvas:
     * continuous text/math stacked cleanly on top-left, figures right-aligned below */
    a7_compose_params_t cp;
    a7_compose_params_defaults(&cp);
    a7_compose_result_t comp;
    memset(&comp, 0, sizeof(comp));
    bool has_canvas = a7_scan_compose_canvas(sess->strokes, sess->count, &cp, &comp);

    if (has_canvas) {
        out->stitched_img = comp.canvas;
        comp.canvas.data = NULL;
        out->text_bbox = comp.text_bbox;
        out->figure_bbox = comp.figure_bbox;
    }

    uint32_t text_lines = 0;
    uint32_t fig_cnt = 0;
    uint32_t frames = 0;
    bool any_math = false;

    for (uint32_t i = 0; i < sess->count; i++) {
        const a7_scan_stroke_t *st = &sess->strokes[i];
        frames += st->frame_count;

        out->strokes[i].kind = st->kind;
        out->strokes[i].bbox = has_canvas ? comp.placed[i] : st->placed_bbox;
        out->strokes[i].w = st->img.w;
        out->strokes[i].h = st->img.h;
        out->strokes[i].frames = st->frame_count;
        out->strokes[i].gap_ms = st->gap_from_prev_ms;
        snprintf(out->strokes[i].raw_text, sizeof(out->strokes[i].raw_text), "%.255s", st->raw_text);

        if (st->kind == A7_STRIP_KIND_FIGURE) {
            fig_cnt++;
        } else if (!st->dup_skipped) {
            text_lines++;
            snprintf(out->strokes[i].fmt_text, sizeof(out->strokes[i].fmt_text),
                     "%.383s", st->fmt_text[0] ? st->fmt_text : st->raw_text);
        }

        if (!st->dup_skipped && sess->opt.save_images && sess->opt.save_stroke_strips &&
            st->img.data && st->img.w > 0 && st->img.h > 0 &&
            ensure_dir_recursive(sess->opt.save_dir)) {
            snprintf(out->strokes[i].strip_png_path, sizeof(out->strokes[i].strip_png_path),
                     "%s/%s_s%02u_%s.png",
                     sess->opt.save_dir, out->session_id, i + 1u, a7_strip_kind_name(st->kind));
            if (!a7_scan_save_png_y8(out->strokes[i].strip_png_path,
                                     st->img.data, st->img.w, st->img.h)) {
                out->strokes[i].strip_png_path[0] = '\0';
            }
        }
    }

    if (doc_cnt > 0) {
        bool hm1 = false, hm2 = false, hm3 = false;
        a7_scan_tenline_render_doc(doc_lines, doc_cnt, sess->opt.math_mode, A7_OCR_FORMAT_PLAIN,
                                   out->plain_text, sizeof(out->plain_text), &hm1);
        a7_scan_tenline_render_doc(doc_lines, doc_cnt, true, A7_OCR_FORMAT_LATEX,
                                   out->latex_text, sizeof(out->latex_text), &hm2);
        a7_scan_tenline_render_doc(doc_lines, doc_cnt, sess->opt.math_mode, sess->opt.format,
                                   out->formatted_text, sizeof(out->formatted_text), &hm3);
        if (hm1 || hm3) any_math = true;
        text_lines = (uint32_t)doc_cnt;
    }
    free(doc_lines);

    if (out->formatted_text[0] == '\0' && fig_cnt > 0) {
        snprintf(out->formatted_text, sizeof(out->formatted_text),
                 "[已拼接 %u 张配图，共 %ux%u]",
                 fig_cnt, out->stitched_img.w, out->stitched_img.h);
    }

    out->stroke_count = sess->count;
    out->text_line_count = text_lines;
    out->figure_count = fig_cnt;
    out->total_frames = frames;
    out->elapsed_ms = sess->total_ocr_ms;
    out->has_math = any_math;
    out->ok = (out->formatted_text[0] != '\0') || (out->stitched_img.data != NULL);

    if (sess->opt.save_images && out->ok) {
        (void)a7_study_payload_export(out, sess->opt.save_dir);
    }

    a7_scan_session_reset(sess);
    return out->ok;
}
