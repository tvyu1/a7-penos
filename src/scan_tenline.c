/*
 * A7-PenOS "一目十行" (Ten-Line Mode) Multi-Row Segmentation,
 * Cross-Sweep Fuzzy Deduplication & Layout Preservation Engine
 *
 * Pure C11, zero external dependencies, 100% host unit-testable.
 */
#include "a7os/scan_session.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- Horizontal Gradient Projection Multi-Row Segmentation ---------------- */

static int cmp_u32_asc(const void *a, const void *b) {
    uint32_t ua = *(const uint32_t *)a;
    uint32_t ub = *(const uint32_t *)b;
    return (ua < ub) ? -1 : ((ua > ub) ? 1 : 0);
}

/* Check if column x inside [y0, y1] is solid dark scanner bezel (mean < 65, <25% paper) */
static bool col_is_dark_bezel(const a7_gray_img_t *img, uint32_t x,
                              uint32_t y0, uint32_t y1, uint8_t bg) {
    if (bg < 120u) return false;
    uint32_t step = (y1 > y0 + 24u) ? 2u : 1u;
    uint32_t paper_px = 0, total = 0, sum = 0;
    for (uint32_t y = y0; y <= y1 && y < img->h; y += step) {
        uint8_t v = img->data[(size_t)y * img->w + x];
        sum += v;
        if (v >= 95u) paper_px++;
        total++;
    }
    if (total == 0) return false;
    return ((sum / total) < 70u) && (paper_px * 4u < total);
}

/* Detect left/right valid paper bounds skipping solid dark start/end bezel strips,
 * even when the stitched canvas has outer constant-color padding before the bezel. */
static void find_valid_x_bounds_band(const a7_gray_img_t *img, uint8_t bg,
                                     uint32_t y0, uint32_t y1,
                                     uint32_t *out_x0, uint32_t *out_x1) {
    uint32_t x0 = 0;
    uint32_t x1 = img->w;
    if (bg >= 120u && img->w > 48u) {
        /* Scan left margin (up to min(w/3, 240px)) for any >=6px solid dark bezel run */
        uint32_t left_lim = img->w / 3u;
        if (left_lim > 240u) left_lim = 240u;
        uint32_t run = 0, last_bezel_end = 0;
        for (uint32_t x = 0; x < left_lim; x++) {
            if (col_is_dark_bezel(img, x, y0, y1, bg)) {
                run++;
                if (run >= 6u) last_bezel_end = x + 1u;
            } else {
                run = 0;
            }
        }
        if (last_bezel_end > 0 && last_bezel_end + 20u < x1) {
            x0 = last_bezel_end;
        }

        /* Symmetrically scan right margin for any >=6px solid dark bezel run */
        uint32_t right_lim = img->w - left_lim;
        if (right_lim < x0 + 20u) right_lim = x0 + 20u;
        run = 0;
        uint32_t first_bezel_start = img->w;
        for (uint32_t x = img->w; x > right_lim; x--) {
            if (col_is_dark_bezel(img, x - 1u, y0, y1, bg)) {
                run++;
                if (run >= 6u) first_bezel_start = x - 1u;
            } else {
                run = 0;
            }
        }
        if (first_bezel_start < img->w && first_bezel_start > x0 + 20u) {
            x1 = first_bezel_start;
        }
    }
    *out_x0 = x0;
    *out_x1 = x1;
}

/* Detect true top/bottom FOV content rows, skipping constant-value stitched canvas padding */
static void find_valid_y_bounds(const a7_gray_img_t *img, uint32_t x0, uint32_t x1,
                                uint32_t *out_y0, uint32_t *out_y1) {
    uint32_t cy0 = 0, cy1 = img->h - 1u;
    for (uint32_t y = 0; y < img->h; y++) {
        const uint8_t *row = img->data + (size_t)y * img->w;
        uint8_t mn = 255, mx = 0;
        for (uint32_t x = x0; x < x1; x += 4u) {
            if (row[x] < mn) mn = row[x];
            if (row[x] > mx) mx = row[x];
        }
        if ((uint32_t)(mx - mn) > 8u) {
            cy0 = y;
            break;
        }
    }
    for (uint32_t y = img->h; y > cy0; y--) {
        const uint8_t *row = img->data + (size_t)(y - 1u) * img->w;
        uint8_t mn = 255, mx = 0;
        for (uint32_t x = x0; x < x1; x += 4u) {
            if (row[x] < mn) mn = row[x];
            if (row[x] > mx) mx = row[x];
        }
        if ((uint32_t)(mx - mn) > 8u) {
            cy1 = y - 1u;
            break;
        }
    }
    *out_y0 = cy0;
    *out_y1 = cy1;
}

typedef struct {
    uint32_t y0;
    uint32_t y1;
} band_t;

size_t a7_scan_segment_text_rows(const a7_gray_img_t *strip,
                                 a7_text_row_t *out_rows,
                                 size_t max_rows) {
    if (!strip || !strip->data || strip->w < 24u || strip->h < 24u || !out_rows || max_rows == 0) {
        return 0;
    }
    if (max_rows > A7_TENLINE_MAX_ROWS) max_rows = A7_TENLINE_MAX_ROWS;

    uint32_t w = strip->w;
    uint32_t h = strip->h;
    uint8_t bg = a7_scan_estimate_paper_bg(strip);

    uint32_t valid_x0 = 0, valid_x1 = w;
    find_valid_x_bounds_band(strip, bg, h / 8u, h - 1u - h / 8u, &valid_x0, &valid_x1);
    if (valid_x1 <= valid_x0 + 16u) {
        valid_x0 = 0;
        valid_x1 = w;
    }
    uint32_t content_y0 = 0, content_y1 = h - 1u;
    find_valid_y_bounds(strip, valid_x0, valid_x1, &content_y0, &content_y1);

    /* For vertical projection, step 4px inside bezel transitions so a vertical
     * bezel edge never creates a constant energy floor across blank row gaps. */
    uint32_t proj_x0 = (valid_x0 > 0 && valid_x0 + 8u < valid_x1) ? (valid_x0 + 4u) : valid_x0;
    uint32_t proj_x1 = (valid_x1 < w && valid_x1 > proj_x0 + 8u) ? (valid_x1 - 4u) : valid_x1;

    uint32_t *prof = (uint32_t *)calloc(h, sizeof(uint32_t));
    uint32_t *smooth = (uint32_t *)calloc(h, sizeof(uint32_t));
    uint32_t *psum = (uint32_t *)calloc((size_t)w + 1u, sizeof(uint32_t));
    uint16_t *col_hits = (uint16_t *)calloc(w, sizeof(uint16_t));
    if (!prof || !smooth || !psum || !col_hits) {
        free(prof);
        free(smooth);
        free(psum);
        free(col_hits);
        return 0;
    }

    /* Compute illumination-ramp-immune directional local contrast + edge gradient
     * per row using an O(1)-per-pixel 1D prefix-sum local background window.
     * Directional sign prevents bright paper next to dark text from firing a halo. */
    const bool dark_ink = (bg >= 120u);
    const uint32_t loc_rad = 28u;
    for (uint32_t y = 0; y < h; y++) {
        const uint8_t *row = strip->data + (size_t)y * w;
        psum[proj_x0] = 0;
        for (uint32_t x = proj_x0; x < proj_x1; x++) {
            psum[x + 1u] = psum[x] + (uint32_t)row[x];
        }
        uint32_t e = 0;
        for (uint32_t x = proj_x0 + 1u; x + 1u < proj_x1; x++) {
            uint32_t lo = (x > proj_x0 + loc_rad) ? (x - loc_rad) : proj_x0;
            uint32_t hi = (x + loc_rad + 1u < proj_x1) ? (x + loc_rad + 1u) : proj_x1;
            int loc_mean = (int)((psum[hi] - psum[lo]) / (hi - lo));
            int g = abs((int)row[x + 1u] - (int)row[x - 1u]);
            int lc = dark_ink ? (loc_mean - (int)row[x]) : ((int)row[x] - loc_mean);
            if (g >= 18 || lc >= 24) {
                e++;
            }
        }
        prof[y] = e;
    }

    /* 5-tap smoothing */
    uint32_t pmax = 0;
    for (uint32_t y = 0; y < h; y++) {
        uint32_t s = 0, cnt = 0;
        for (int k = -2; k <= 2; k++) {
            int yy = (int)y + k;
            if (yy >= 0 && yy < (int)h) {
                s += prof[yy];
                cnt++;
            }
        }
        smooth[y] = cnt ? (s / cnt) : 0u;
        if (smooth[y] > pmax) pmax = smooth[y];
    }

    if (pmax < 6u) {
        free(prof);
        free(smooth);
        free(psum);
        free(col_hits);
        return 0;
    }

    uint32_t thr = (uint32_t)((double)pmax * 0.16);
    if (thr < 5u) thr = 5u;

    /* Extract raw active vertical bands */
    band_t bands[32];
    size_t nb = 0;
    bool in_band = false;
    uint32_t b_start = 0;

    for (uint32_t y = 0; y < h; y++) {
        bool active = (smooth[y] >= thr);
        if (active && !in_band) {
            in_band = true;
            b_start = y;
        } else if (!active && in_band) {
            in_band = false;
            if (nb < 32u) {
                bands[nb].y0 = b_start;
                bands[nb].y1 = y - 1u;
                nb++;
            }
        }
    }
    if (in_band && nb < 32u) {
        bands[nb].y0 = b_start;
        bands[nb].y1 = h - 1u;
        nb++;
    }

    /* Merge tiny gaps (< 5px) caused by diacritics or split horizontal strokes */
    size_t mb = 0;
    for (size_t i = 0; i < nb; i++) {
        if (mb > 0 && bands[i].y0 <= bands[mb - 1].y1 + 5u) {
            bands[mb - 1].y1 = bands[i].y1;
        } else {
            bands[mb++] = bands[i];
        }
    }
    nb = mb;

    /* Split any tall merged band that has a deep internal valley (tightly-spaced small lines) */
    if (nb > 0) {
        uint32_t hs[32];
        for (size_t i = 0; i < nb; i++) hs[i] = bands[i].y1 - bands[i].y0 + 1u;
        qsort(hs, nb, sizeof(uint32_t), cmp_u32_asc);
        uint32_t med_h = hs[(nb - 1u) / 2u];

        band_t split_bands[32];
        size_t sb = 0;
        for (size_t i = 0; i < nb && sb < 32u; i++) {
            uint32_t bh = bands[i].y1 - bands[i].y0 + 1u;
            bool did_split = false;
            if (nb >= 2u && bh > (med_h * 15u) / 10u && bh >= 40u) {
                /* Search for deepest valley in the middle 60% of the band */
                uint32_t sy0 = bands[i].y0 + bh / 5u;
                uint32_t sy1 = bands[i].y1 - bh / 5u;
                uint32_t min_v = 0xFFFFFFFFu, min_y = sy0;
                uint32_t loc_max = 0;
                for (uint32_t y = bands[i].y0; y <= bands[i].y1; y++) {
                    if (smooth[y] > loc_max) loc_max = smooth[y];
                }
                for (uint32_t y = sy0; y <= sy1; y++) {
                    if (smooth[y] < min_v) {
                        min_v = smooth[y];
                        min_y = y;
                    }
                }
                if (loc_max > 0 && min_v * 100u <= loc_max * 35u && sb + 1u < 32u) {
                    split_bands[sb].y0 = bands[i].y0;
                    split_bands[sb].y1 = (min_y > bands[i].y0) ? (min_y - 1u) : min_y;
                    sb++;
                    split_bands[sb].y0 = (min_y < bands[i].y1) ? (min_y + 1u) : min_y;
                    split_bands[sb].y1 = bands[i].y1;
                    sb++;
                    did_split = true;
                }
            }
            if (!did_split) {
                split_bands[sb++] = bands[i];
            }
        }
        memcpy(bands, split_bands, sb * sizeof(band_t));
        nb = sb;
    }

    /* Filter noise & partial half-cut rows touching top/bottom FOV edges */
    uint32_t interior_hs[32];
    size_t ih_cnt = 0;
    uint32_t all_hs[32];
    size_t ah_cnt = 0;
    for (size_t i = 0; i < nb; i++) {
        uint32_t bh = bands[i].y1 - bands[i].y0 + 1u;
        if (bh < 12u) continue;
        all_hs[ah_cnt++] = bh;
        if (bands[i].y0 > content_y0 + 24u && bands[i].y1 + 24u < content_y1) {
            interior_hs[ih_cnt++] = bh;
        }
    }
    uint32_t ref_h = 0;
    if (ih_cnt > 0) {
        qsort(interior_hs, ih_cnt, sizeof(uint32_t), cmp_u32_asc);
        ref_h = interior_hs[ih_cnt / 2u];
    } else if (ah_cnt > 0) {
        qsort(all_hs, ah_cnt, sizeof(uint32_t), cmp_u32_asc);
        ref_h = all_hs[ah_cnt / 2u];
    }

    size_t out_n = 0;
    uint32_t min_x0 = w;

    for (size_t i = 0; i < nb && out_n < max_rows; i++) {
        uint32_t y0 = bands[i].y0;
        uint32_t y1 = bands[i].y1;
        uint32_t bh = y1 - y0 + 1u;
        if (bh < 12u) continue;

        /* Drop partial-cut edge rows (sliced by top/bottom FOV boundary).
         * Per-column deskew can shift the physical sensor cutoff up to ~28px inward
         * from the strip's top/bottom border, so check any band within 28px of edge. */
        bool touches_top = (y0 <= content_y0 + 4u);
        bool touches_bot = (y1 + 4u >= content_y1);
        bool near_top = (y0 <= content_y0 + 28u);
        bool near_bot = (y1 + 28u >= content_y1);
        if ((near_top || near_bot) && ah_cnt >= 2u && ref_h >= 20u && bh < (ref_h * 68u) / 100u) {
            continue;
        }
        if ((touches_top || touches_bot) && ih_cnt >= 1u && ref_h >= 20u) {
            if (bh < (ref_h * 78u) / 100u) {
                continue;
            }
            uint32_t row_peak = 0;
            for (uint32_t y = y0; y <= y1; y++) {
                if (prof[y] > row_peak) row_peak = prof[y];
            }
            uint32_t edge_e = 0;
            if (touches_top) {
                for (uint32_t y = content_y0; y <= content_y0 + 2u && y <= y1; y++) {
                    if (prof[y] > edge_e) edge_e = prof[y];
                }
            }
            if (touches_bot) {
                uint32_t ey0 = (content_y1 >= 2u) ? (content_y1 - 2u) : 0u;
                for (uint32_t y = ey0; y <= content_y1 && y >= y0; y++) {
                    if (prof[y] > edge_e) edge_e = prof[y];
                }
            }
            if (row_peak > 0 && edge_e * 100u >= row_peak * 32u) {
                continue;
            }
        }

        /* Refine per-row valid paper bounds (handles slightly tilted bezels)
         * and measure tight horizontal [rx0, rx1] using local high-pass contrast
         * so illumination vignetting on blank paper never bloats the crop width. */
        uint32_t row_x0 = valid_x0, row_x1 = valid_x1;
        find_valid_x_bounds_band(strip, bg, y0, y1, &row_x0, &row_x1);
        if (row_x1 <= row_x0 + 12u) {
            row_x0 = valid_x0;
            row_x1 = valid_x1;
        }
        /* Step 1px past a black bezel transition so the bezel edge itself is never counted */
        if (row_x0 > 0 && row_x0 + 4u < row_x1) row_x0 += 1u;
        if (row_x1 < w && row_x1 > row_x0 + 4u) row_x1 -= 1u;

        memset(col_hits + row_x0, 0, (size_t)(row_x1 - row_x0) * sizeof(uint16_t));
        for (uint32_t y = y0; y <= y1; y++) {
            const uint8_t *row = strip->data + (size_t)y * w;
            psum[row_x0] = 0;
            for (uint32_t x = row_x0; x < row_x1; x++) {
                psum[x + 1u] = psum[x] + (uint32_t)row[x];
            }
            for (uint32_t x = row_x0; x < row_x1; x++) {
                uint32_t lo = (x > row_x0 + loc_rad) ? (x - loc_rad) : row_x0;
                uint32_t hi = (x + loc_rad + 1u < row_x1) ? (x + loc_rad + 1u) : row_x1;
                int loc_mean = (int)((psum[hi] - psum[lo]) / (hi - lo));
                int g = (x > row_x0 && x + 1u < row_x1)
                            ? abs((int)row[x + 1u] - (int)row[x - 1u])
                            : 0;
                int lc = dark_ink ? (loc_mean - (int)row[x]) : ((int)row[x] - loc_mean);
                if (lc >= 24 || (g >= 24 && lc >= 10)) {
                    col_hits[x]++;
                }
            }
        }

        uint32_t rx0 = row_x1, rx1 = row_x0;
        for (uint32_t x = row_x0; x < row_x1; x++) {
            if (col_hits[x] < 2u) continue;
            uint32_t nb_sum = 0;
            uint32_t nlo = (x > row_x0 + 2u) ? (x - 2u) : row_x0;
            uint32_t nhi = (x + 2u < row_x1) ? (x + 2u) : (row_x1 - 1u);
            for (uint32_t k = nlo; k <= nhi; k++) nb_sum += col_hits[k];
            if (nb_sum >= 6u) {
                if (x < rx0) rx0 = x;
                if (x > rx1) rx1 = x;
            }
        }
        if (rx1 <= rx0 + 10u) continue;

        a7_text_row_t *r = &out_rows[out_n];
        memset(r, 0, sizeof(*r));
        r->x0 = rx0;
        r->y0 = y0;
        r->x1 = rx1;
        r->y1 = y1;
        r->row_h = bh;
        if (out_n > 0 && y0 > out_rows[out_n - 1].y1) {
            r->gap_above_px = y0 - out_rows[out_n - 1].y1;
        }
        if (rx0 < min_x0) min_x0 = rx0;
        out_n++;
    }

    /* Compute relative indentation & paragraph breaks */
    if (out_n > 0) {
        uint32_t gaps[A7_TENLINE_MAX_ROWS];
        size_t gcnt = 0;
        for (size_t i = 1; i < out_n; i++) {
            gaps[gcnt++] = out_rows[i].gap_above_px;
        }
        uint32_t med_gap = 0u;
        if (gcnt > 0) {
            qsort(gaps, gcnt, sizeof(uint32_t), cmp_u32_asc);
            /* Use lower median so a single paragraph break in a 3-row strip does not
             * inflate the baseline line spacing. */
            med_gap = gaps[(gcnt - 1u) / 2u];
        }

        for (size_t i = 0; i < out_n; i++) {
            out_rows[i].indent_px = (out_rows[i].x0 > min_x0) ? (out_rows[i].x0 - min_x0) : 0u;
            if (i > 0 && ref_h >= 14u) {
                /* Paragraph break when gap significantly exceeds both normal line spacing and row height */
                uint32_t thr_gap = (med_gap > 0) ? (med_gap * 2u + ref_h / 3u) : (ref_h * 9u / 10u);
                if (thr_gap < (ref_h * 75u) / 100u) thr_gap = (ref_h * 75u) / 100u;
                out_rows[i].para_break = (out_rows[i].gap_above_px > thr_gap);
            }
        }
    }

    free(prof);
    free(smooth);
    free(psum);
    free(col_hits);
    return out_n;
}

/* ---------------- UTF-8 Fuzzy Similarity & Cross-Sweep Deduplication ---------------- */

static size_t utf8_decode_norm(const char *s, uint32_t *cps, size_t max_cps) {
    if (!s || !cps || max_cps == 0) return 0;
    const unsigned char *u = (const unsigned char *)s;
    size_t n = 0;
    while (*u && n < max_cps) {
        uint32_t cp = 0;
        if (u[0] < 0x80u) {
            cp = u[0];
            u += 1;
        } else if ((u[0] & 0xE0u) == 0xC0u && (u[1] & 0xC0u) == 0x80u) {
            cp = ((uint32_t)(u[0] & 0x1Fu) << 6) | (u[1] & 0x3Fu);
            u += 2;
        } else if ((u[0] & 0xF0u) == 0xE0u && (u[1] & 0xC0u) == 0x80u && (u[2] & 0xC0u) == 0x80u) {
            cp = ((uint32_t)(u[0] & 0x0Fu) << 12) | ((uint32_t)(u[1] & 0x3Fu) << 6) | (u[2] & 0x3Fu);
            u += 3;
        } else if ((u[0] & 0xF8u) == 0xF0u && (u[1] & 0xC0u) == 0x80u &&
                   (u[2] & 0xC0u) == 0x80u && (u[3] & 0xC0u) == 0x80u) {
            cp = ((uint32_t)(u[0] & 0x07u) << 18) | ((uint32_t)(u[1] & 0x3Fu) << 12) |
                 ((uint32_t)(u[2] & 0x3Fu) << 6) | (u[3] & 0x3Fu);
            u += 4;
        } else {
            u += 1;
            continue;
        }

        /* Ignore whitespace and minor punctuation for robust OCR dedup */
        if (cp == ' ' || cp == '\t' || cp == '\r' || cp == '\n' ||
            cp == ',' || cp == '.' || cp == ';' || cp == ':' || cp == '!' || cp == '?' ||
            cp == 0xFF0Cu || cp == 0x3002u || cp == 0xFF1Bu || cp == 0xFF1Au ||
            cp == 0xFF01u || cp == 0xFF1Fu || cp == 0x3001u) {
            continue;
        }
        /* Case-fold ASCII letters */
        if (cp >= 'A' && cp <= 'Z') cp += ('a' - 'A');
        cps[n++] = cp;
    }
    return n;
}

float a7_scan_line_similarity(const char *a, const char *b) {
    uint32_t ca[160], cb[160];
    size_t la = utf8_decode_norm(a, ca, 160);
    size_t lb = utf8_decode_norm(b, cb, 160);
    if (la == 0 && lb == 0) return 1.0f;
    if (la == 0 || lb == 0) return 0.0f;

    uint16_t prev[161], cur[161];
    for (size_t j = 0; j <= lb; j++) prev[j] = (uint16_t)j;
    for (size_t i = 1; i <= la; i++) {
        cur[0] = (uint16_t)i;
        for (size_t j = 1; j <= lb; j++) {
            uint16_t cost = (ca[i - 1] == cb[j - 1]) ? 0u : 1u;
            uint16_t del = (uint16_t)(prev[j] + 1u);
            uint16_t ins = (uint16_t)(cur[j - 1] + 1u);
            uint16_t sub = (uint16_t)(prev[j - 1] + cost);
            uint16_t m = (del < ins) ? del : ins;
            if (sub < m) m = sub;
            cur[j] = m;
        }
        memcpy(prev, cur, (lb + 1u) * sizeof(uint16_t));
    }

    size_t maxl = (la > lb) ? la : lb;
    float best_sim = 1.0f - (float)prev[lb] / (float)maxl;

    /* Compute LCS (Longest Common Subsequence) to catch duplicate lines even when
     * one fast sweep dropped a few internal characters (e.g. "无救援人员的水域游" vs "无援员水游"). */
    size_t minl = (la < lb) ? la : lb;
    if (minl >= 4u) {
        uint16_t lprev[161], lcur[161];
        memset(lprev, 0, (lb + 1u) * sizeof(uint16_t));
        for (size_t i = 1; i <= la; i++) {
            lcur[0] = 0;
            for (size_t j = 1; j <= lb; j++) {
                if (ca[i - 1] == cb[j - 1]) {
                    lcur[j] = (uint16_t)(lprev[j - 1] + 1u);
                } else {
                    lcur[j] = (lprev[j] >= lcur[j - 1]) ? lprev[j] : lcur[j - 1];
                }
            }
            memcpy(lprev, lcur, (lb + 1u) * sizeof(uint16_t));
        }
        uint16_t lcs = lprev[lb];
        float dice_lcs = (2.0f * (float)lcs) / (float)(la + lb);
        float cont_lcs = (float)lcs / (float)minl;
        if (dice_lcs > best_sim) best_sim = dice_lcs;
        /* Only promote containment LCS when lengths are reasonably comparable (avoid matching
         * a short generic phrase into an unrelated long sentence). */
        if (minl >= 5u && cont_lcs >= 0.85f && (minl * 2u >= maxl)) {
            float boosted = 0.5f * cont_lcs + 0.5f * dice_lcs;
            if (boosted > best_sim) best_sim = boosted;
        }
    }
    return best_sim;
}

static size_t norm_char_len(const char *s) {
    uint32_t tmp[160];
    return utf8_decode_norm(s, tmp, 160);
}

size_t a7_scan_tenline_merge_lines(a7_doc_line_t *doc,
                                   size_t doc_count,
                                   size_t doc_cap,
                                   const a7_doc_line_t *incoming,
                                   size_t incoming_count) {
    if (!doc || doc_cap == 0 || !incoming || incoming_count == 0) {
        return doc_count;
    }

    /* Step 1: Detect contiguous tail-to-head block overlap (e.g. sweep1=[1,2,3], sweep2=[2,3,4,5]) */
    size_t best_ov = 0;
    size_t max_ov = (doc_count < incoming_count) ? doc_count : incoming_count;
    for (size_t L = max_ov; L >= 1u; L--) {
        bool all_ok = true;
        float sim_sum = 0.0f;
        for (size_t k = 0; k < L; k++) {
            float s = a7_scan_line_similarity(doc[doc_count - L + k].text, incoming[k].text);
            if (s < 0.62f) {
                all_ok = false;
                break;
            }
            sim_sum += s;
        }
        if (all_ok && (sim_sum / (float)L) >= 0.72f) {
            best_ov = L;
            break;
        }
    }

    /* For overlapped pairs, keep whichever version has more complete text */
    for (size_t k = 0; k < best_ov; k++) {
        a7_doc_line_t *dst = &doc[doc_count - best_ov + k];
        if (norm_char_len(incoming[k].text) > norm_char_len(dst->text)) {
            snprintf(dst->text, sizeof(dst->text), "%s", incoming[k].text);
            if (dst->indent_spaces == 0 && incoming[k].indent_spaces > 0) {
                dst->indent_spaces = incoming[k].indent_spaces;
            }
        }
    }

    /* Step 2: Append remaining incoming lines while guarding against near-duplicate lines
     * already present in the recent window (last 8 lines of doc). */
    for (size_t i = best_ov; i < incoming_count; i++) {
        if (incoming[i].text[0] == '\0') continue;

        size_t dup_idx = (size_t)-1;
        float best_dup = 0.0f;
        size_t win_start = (doc_count > 8u) ? (doc_count - 8u) : 0u;
        for (size_t j = win_start; j < doc_count; j++) {
            float s = a7_scan_line_similarity(doc[j].text, incoming[i].text);
            if (s >= 0.72f && s > best_dup) {
                best_dup = s;
                dup_idx = j;
            }
        }

        if (dup_idx != (size_t)-1) {
            if (norm_char_len(incoming[i].text) > norm_char_len(doc[dup_idx].text)) {
                snprintf(doc[dup_idx].text, sizeof(doc[dup_idx].text), "%s", incoming[i].text);
            }
            continue;
        }

        if (doc_count < doc_cap) {
            doc[doc_count++] = incoming[i];
        }
    }

    return doc_count;
}

void a7_scan_tenline_render_doc(const a7_doc_line_t *doc,
                                size_t doc_count,
                                bool math_mode,
                                a7_ocr_format_t format,
                                char *out_text,
                                size_t out_sz,
                                bool *out_has_math) {
    if (out_text && out_sz > 0) out_text[0] = '\0';
    if (out_has_math) *out_has_math = false;
    if (!doc || doc_count == 0 || !out_text || out_sz == 0) return;

    size_t pos = 0;
    bool any_math = false;

    for (size_t i = 0; i < doc_count; i++) {
        if (doc[i].text[0] == '\0') continue;

        if (pos > 0) {
            if (pos + 1 < out_sz) out_text[pos++] = '\n';
            if (doc[i].para_break && pos + 1 < out_sz) out_text[pos++] = '\n';
        }

        uint8_t ind = doc[i].indent_spaces;
        if (ind > 8u) ind = 8u;
        for (uint8_t s = 0; s < ind && pos + 1 < out_sz; s++) {
            out_text[pos++] = ' ';
        }

        char fbuf[512];
        bool hm = false;
        (void)a7_scan_format_line(doc[i].text, math_mode, format, fbuf, sizeof(fbuf), &hm);
        if (hm) any_math = true;

        size_t fl = strlen(fbuf);
        if (pos + fl >= out_sz) fl = (out_sz > pos + 1) ? (out_sz - 1 - pos) : 0u;
        if (fl > 0) {
            memcpy(out_text + pos, fbuf, fl);
            pos += fl;
        }
        out_text[pos] = '\0';
    }

    if (out_has_math) *out_has_math = any_math;
}
