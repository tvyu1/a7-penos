#ifndef A7OS_SCAN_SESSION_H
#define A7OS_SCAN_SESSION_H

/*
 * A7-PenOS Multi-Line Scan, Math Formatting, Image Stitching & Study SDK (v2)
 *
 * Designed as the foundational capture & composition layer for future
 * study / question-search (搜题), AI tutoring, mistake-book, and scan-IME apps:
 *  - Toggleable single-line / multi-line scanning with configurable 10s window
 *  - Toggleable math scanning & formatting (Plain Unicode / LaTeX / Markdown)
 *  - Per-stroke optical strip stitching (NPU libYoudaoStitch + C fallback)
 *  - Smart multi-line canvas composition:
 *      * Continuous question/text/math strokes stack vertically at the top-left
 *      * Discontinuous strokes (e.g. problem figures/diagrams) attach below the
 *        continuous text block and align flush to its RIGHT edge
 *  - Lossless PNG + PGM export and structured JSON study bundle output
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "a7os/ocr.h"

#ifdef __cplusplus
extern "C" {
#endif

#define A7_SCAN_DEFAULT_WINDOW_MS     10000u
#define A7_SCAN_DEFAULT_FIG_GAP_MS    3500u
#define A7_SCAN_DEFAULT_SAVE_DIR      "/userdisk/a7os/scans"
#define A7_SCAN_MAX_STROKES           24u
#define A7_TENLINE_MAX_ROWS           12u
#define A7_TENLINE_MAX_DOC_LINES      64u
#define A7_SCAN_MAX_STRIP_W           2400u
#define A7_SCAN_MAX_STRIP_H           420u
#define A7_SCAN_MAX_CANVAS_W          4800u
#define A7_SCAN_MAX_CANVAS_H          4096u
#define A7_STUDY_SCHEMA_VERSION       1

typedef enum {
    A7_STRIP_KIND_AUTO   = 0, /* Auto-classify from OCR density, ink metrics & pause gap */
    A7_STRIP_KIND_TEXT   = 1, /* Continuous prose / question stem line */
    A7_STRIP_KIND_MATH   = 2, /* Continuous math / formula line */
    A7_STRIP_KIND_FIGURE = 3, /* Discontinuous extra scan (diagram / geometry figure / chart) */
} a7_strip_kind_t;

typedef struct {
    uint32_t x;
    uint32_t y;
    uint32_t w;
    uint32_t h;
} a7_scan_rect_t;

typedef struct {
    uint8_t *data; /* Heap-allocated 8-bit grayscale buffer (w * h bytes) */
    uint32_t w;
    uint32_t h;
} a7_gray_img_t;

typedef struct {
    uint8_t  paper_bg;        /* Estimated paper background luminance [210..252] */
    float    ink_ratio;       /* Fraction of dark/ink pixels relative to paper_bg [0..1] */
    float    edge_ratio;      /* Fraction of strong gradient pixels [0..1] */
    uint32_t content_w;       /* Tight non-background bounding width */
    uint32_t content_h;       /* Tight non-background bounding height */
} a7_strip_ink_metrics_t;

typedef struct {
    uint32_t pad;             /* Outer canvas margin (default 12 px) */
    uint32_t line_gap;        /* Vertical gap between continuous text/math lines (default 10 px) */
    uint32_t section_gap;     /* Vertical gap between text block and figure block (default 18 px) */
    uint32_t fig_gap;         /* Vertical gap between stacked discontinuous figures (default 10 px) */
    uint32_t max_w;           /* Clamp canvas width (default A7_SCAN_MAX_CANVAS_W) */
    uint32_t max_h;           /* Clamp canvas height (default A7_SCAN_MAX_CANVAS_H) */
    bool     trim_strips;     /* Auto-trim dark/excess margins per strip before composing */
} a7_compose_params_t;

typedef struct {
    a7_strip_kind_t kind;
    a7_gray_img_t   img;          /* Borrowed input image for compose API */
    char            raw_text[512];
    char            fmt_text[768];
    uint64_t        timestamp_ms;
    uint32_t        gap_from_prev_ms;
    uint32_t        frame_count;
    bool            explicit_kind; /* True when user/caller explicitly selected TEXT/MATH/FIGURE */
    a7_strip_ink_metrics_t metrics;
    a7_scan_rect_t  placed_bbox;  /* Filled by a7_scan_compose_canvas() */
    /* Per-row boxes & seamless multi-stroke overlap crop / alignment / dedup hints */
    a7_ocr_row_box_t row_boxes[12];
    uint32_t         row_box_count;
    uint32_t         crop_x0;
    uint32_t         crop_y0;
    uint32_t         crop_y1;     /* 0 means full img.h */
    uint32_t         align_x0;    /* Reference left text X relative to crop_x0 */
    bool             dup_skipped; /* True if entire stroke was filtered as a duplicate scan */
} a7_scan_stroke_t;

typedef struct {
    a7_gray_img_t  canvas;        /* Composed output grayscale image (caller frees) */
    uint8_t        bg_luma;
    uint32_t       text_count;    /* Number of continuous text/math strokes */
    uint32_t       figure_count;  /* Number of discontinuous figure strokes */
    a7_scan_rect_t text_bbox;     /* Bounding box of continuous content block */
    a7_scan_rect_t figure_bbox;   /* Bounding box of right-aligned lower figure block */
    a7_scan_rect_t placed[A7_SCAN_MAX_STROKES];
} a7_compose_result_t;

/* ---------------- Math & Format Pure-Logic API (Host Testable) ---------------- */

bool a7_scan_text_has_math(const char *utf8);
bool a7_scan_math_normalize(const char *src, char *dst, size_t dst_sz);
bool a7_scan_math_to_latex(const char *src, char *dst, size_t dst_sz, bool wrap_delimiters);
bool a7_scan_format_line(const char *raw_text,
                         bool math_mode,
                         a7_ocr_format_t format,
                         char *out_text,
                         size_t out_sz,
                         bool *out_has_math);

/* ---------------- Pure-C Strip Stitcher & Image Utilities (Host Testable) ---------------- */

typedef struct a7_strip_stitcher a7_strip_stitcher_t;

a7_strip_stitcher_t *a7_strip_stitcher_create(uint32_t frame_w, uint32_t frame_h, bool right_hand);
bool                 a7_strip_stitcher_push_y8(a7_strip_stitcher_t *st,
                                               const uint8_t *y8,
                                               uint32_t stride);
bool                 a7_strip_stitcher_finish(a7_strip_stitcher_t *st, a7_gray_img_t *out);
void                 a7_strip_stitcher_destroy(a7_strip_stitcher_t *st);

void    a7_gray_img_free(a7_gray_img_t *img);
uint8_t a7_scan_estimate_paper_bg(const a7_gray_img_t *img);
void    a7_scan_measure_ink_metrics(const a7_gray_img_t *img, a7_strip_ink_metrics_t *out);
bool    a7_scan_auto_trim_y8(const a7_gray_img_t *src, uint32_t margin, a7_gray_img_t *dst);

/* Heuristic classifier distinguishing continuous text/math vs discontinuous figure */
a7_strip_kind_t a7_scan_classify_stroke(const char *raw_text,
                                        const a7_strip_ink_metrics_t *metrics,
                                        uint32_t gap_from_prev_ms,
                                        uint32_t figure_gap_ms,
                                        bool has_prev_text,
                                        bool math_mode);

/* Compose continuous text/math lines (top, left-aligned) and discontinuous figures
 * (below text block, aligned flush to the RIGHT edge of continuous content). */
void a7_compose_params_defaults(a7_compose_params_t *out);
bool a7_scan_compose_canvas(const a7_scan_stroke_t *strokes,
                            size_t count,
                            const a7_compose_params_t *params,
                            a7_compose_result_t *out);
void a7_compose_result_free(a7_compose_result_t *res);

/* Standard 8-bit grayscale PNG & PGM export + aspect-preserving RGB565 preview */
bool a7_scan_save_png_y8(const char *path, const uint8_t *y8, uint32_t w, uint32_t h);
bool a7_scan_save_pgm_y8(const char *path, const uint8_t *y8, uint32_t w, uint32_t h);
void a7_scan_gray_to_rgb565_fit(const uint8_t *y8,
                                uint32_t src_w, uint32_t src_h,
                                uint16_t *dst_rgb565,
                                int dst_w, int dst_h,
                                uint16_t bg_rgb565);

/* ---------------- Ten-Line (一目十行) Row Segmentation, Dedup & Layout API ---------------- */

typedef struct {
    uint32_t x0;
    uint32_t y0;
    uint32_t x1;
    uint32_t y1;
    uint32_t row_h;
    uint32_t indent_px;     /* Left offset relative to the leftmost row in this strip */
    uint32_t gap_above_px;  /* Vertical gap from previous detected row */
    bool     para_break;    /* True if gap_above_px indicates a paragraph blank line */
} a7_text_row_t;

typedef struct {
    char     text[384];     /* Recognized text (without synthetic leading indent spaces) */
    uint8_t  indent_spaces; /* Preserved relative indentation spaces (0..8) */
    bool     para_break;    /* Emit an empty line before this row */
} a7_doc_line_t;

/* Segment all complete horizontal text rows in a stitched strip (auto-skips dark borders
 * and filters half-cut partial rows touching top/bottom edges). Returns row count [0..max_rows]. */
size_t a7_scan_segment_text_rows(const a7_gray_img_t *strip,
                                 a7_text_row_t *out_rows,
                                 size_t max_rows);

/* Normalized UTF-8 character similarity [0.0..1.0] ignoring spaces/minor punctuation */
float a7_scan_line_similarity(const char *a, const char *b);

/* Merge newly recognized rows from a ten-line sweep into an accumulating document buffer,
 * automatically deduplicating overlapping rows across sweeps (keeping the fuller text)
 * while preserving line breaks, indentation, and paragraph spacing. */
size_t a7_scan_tenline_merge_lines(a7_doc_line_t *doc,
                                   size_t doc_count,
                                   size_t doc_cap,
                                   const a7_doc_line_t *incoming,
                                   size_t incoming_count);

/* Format deduplicated document lines into output text (preserving indent & paragraph breaks) */
void a7_scan_tenline_render_doc(const a7_doc_line_t *doc,
                                size_t doc_count,
                                bool math_mode,
                                a7_ocr_format_t format,
                                char *out_text,
                                size_t out_sz,
                                bool *out_has_math);

/* ---------------- High-Level Multi-Line Scan & Study Session SDK ---------------- */

typedef struct {
    bool            multi_line;         /* False: single-line immediate finish; True: 10s continuation */
    bool            ten_line_mode;      /* True: "一目十行" full-FOV multi-row OCR + cross-sweep dedup */
    uint32_t        window_ms;          /* Default 10000 ms (clamped 2000..30000) */
    uint32_t        figure_gap_ms;      /* Pause threshold hint (default 3500 ms) */
    bool            math_mode;          /* Enable math normalization & formula conversion */
    a7_ocr_format_t format;             /* PLAIN | LATEX | MARKDOWN */
    bool            right_hand;
    bool            save_images;        /* Save stitched PNG/PGM + study bundle JSON */
    bool            save_stroke_strips; /* Also save each individual stroke strip PNG */
    char            save_dir[160];      /* Default /userdisk/a7os/scans */
} a7_scan_options_t;

typedef struct {
    bool            ok;
    int             schema_version;
    char            session_id[40];     /* e.g. scan_20261229_011502_001 */
    uint64_t        created_ms;
    bool            multi_line;
    bool            math_mode;
    bool            has_math;
    a7_ocr_format_t format;

    uint32_t        stroke_count;
    uint32_t        text_line_count;
    uint32_t        figure_count;
    uint32_t        total_frames;
    uint32_t        elapsed_ms;

    char            plain_text[4096];   /* Merged plain/normalized text */
    char            latex_text[4096];   /* Merged LaTeX formatted text */
    char            formatted_text[4096]; /* Output according to selected format */
    char            error[160];

    a7_gray_img_t   stitched_img;       /* Final composite grayscale image (owned by payload) */
    a7_scan_rect_t  text_bbox;
    a7_scan_rect_t  figure_bbox;

    char            image_png_path[256];
    char            image_pgm_path[256];
    char            bundle_json_path[256];

    /* Per-stroke summary for downstream question-search /错题本 apps */
    struct {
        a7_strip_kind_t kind;
        a7_scan_rect_t  bbox;
        uint32_t        w;
        uint32_t        h;
        uint32_t        frames;
        uint32_t        gap_ms;
        char            raw_text[256];
        char            fmt_text[384];
        char            strip_png_path[256];
    } strokes[A7_SCAN_MAX_STROKES];
} a7_study_payload_t;

typedef struct a7_scan_session a7_scan_session_t;

void a7_scan_options_defaults(a7_scan_options_t *out);
void a7_scan_options_from_ocr_cfg(const a7_ocr_config_t *cfg, a7_scan_options_t *out);
void a7_study_payload_free(a7_study_payload_t *payload);

a7_scan_session_t *a7_scan_session_create(a7_ocr_t *ocr, const a7_scan_options_t *opt);
void               a7_scan_session_destroy(a7_scan_session_t *sess);
void               a7_scan_session_reset(a7_scan_session_t *sess);

void a7_scan_session_set_options(a7_scan_session_t *sess, const a7_scan_options_t *opt);
void a7_scan_session_get_options(const a7_scan_session_t *sess, a7_scan_options_t *out);

/* Override classification for the next stroke (resets to AUTO after stroke ends) */
void            a7_scan_session_set_next_kind(a7_scan_session_t *sess, a7_strip_kind_t kind);
a7_strip_kind_t a7_scan_session_get_next_kind(const a7_scan_session_t *sess);

/* Stroke capture lifecycle (works with hardware scanner or synthetic test frames) */
bool a7_scan_session_begin_stroke(a7_scan_session_t *sess, uint32_t width, uint32_t height);
int  a7_scan_session_push_y8(a7_scan_session_t *sess, const uint8_t *y8, uint32_t stride);
bool a7_scan_session_end_stroke(a7_scan_session_t *sess,
                                uint64_t now_ms,
                                a7_scan_stroke_t *out_summary);

/* Add an already-stitched strip + text directly (useful for testing & custom pipelines) */
bool a7_scan_session_add_strip(a7_scan_session_t *sess,
                               const uint8_t *gray_y8,
                               uint32_t w,
                               uint32_t h,
                               const char *raw_text,
                               a7_strip_kind_t kind,
                               uint64_t now_ms);

bool     a7_scan_session_undo_last(a7_scan_session_t *sess);
uint32_t a7_scan_session_stroke_count(const a7_scan_session_t *sess);
bool     a7_scan_session_is_pending(const a7_scan_session_t *sess);
uint32_t a7_scan_session_remaining_ms(const a7_scan_session_t *sess, uint64_t now_ms);
bool     a7_scan_session_should_finalize(const a7_scan_session_t *sess, uint64_t now_ms);

/* Compose image + merge formatted text + optionally persist PNG/PGM/JSON bundle, then reset */
bool a7_scan_session_finalize(a7_scan_session_t *sess, a7_study_payload_t *out);

/* Persist a finalized study payload to <dir>/<session_id>.{png,json} */
bool a7_study_payload_export(a7_study_payload_t *payload, const char *dir);

const char *a7_strip_kind_name(a7_strip_kind_t kind);

#ifdef __cplusplus
}
#endif

#endif /* A7OS_SCAN_SESSION_H */
