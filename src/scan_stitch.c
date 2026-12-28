/*
 * A7-PenOS Open-Source Pure-C Scan-Pen Strip Stitcher & Multi-Line Composer
 *
 * Zero external dependencies (no OpenCV / libpng / zlib / closed-source blobs).
 *
 * Core Strip Stitching Pipeline (inspired by Kuglin-Hines 2D Phase Correlation):
 *  1. Glare-Masked ROI Extraction:
 *     Excludes the right-hand LED specular hotspot (~24% on SC2356 close-range optics)
 *     and extracts a clean central strip into a 64x64 gradient-enhanced float patch
 *     with 2D Hann windowing (illumination-invariant for both dark-on-light & light-on-dark).
 *  2. 2D Radix-2 FFT Phase Correlation:
 *     Computes normalized cross-power spectrum -> 2D IFFT -> correlation peak +
 *     parabolic sub-pixel interpolation + Peak-to-Sidelobe Ratio (PSR) confidence.
 *  3. Spatial Gradient Refinement & Velocity Fallback:
 *     Refines (dx, dy) around the phase-correlation peak on the original grayscale ROI
 *     to +-0.5px accuracy; falls back smoothly on blank paper gaps without breaking the strip.
 *  4. Fixed-Height, Dynamically-Growing Strip Canvas:
 *     Maintains fixed strip height (H = frame_h) while growing length dynamically via
 *     realloc() as the user sweeps (up to A7_SCAN_MAX_STRIP_LEN = 4800 px).
 *     Composites only the glare-free central slit with smooth linear feather blending
 *     and damped vertical jitter (dy) stabilization.
 *  5. Multi-Line + Right-Aligned Lower Figure Composer + Standard 8-bit PNG/PGM Export.
 */
#include "a7os/scan_session.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define PC_N                  64u    /* 64x64 2D FFT phase correlation grid */
#define PC_LOG2N              6
#define A7_STRIP_INIT_CAP_W   1024u
#define A7_STRIP_MAX_CAP_W    4800u  /* ~35cm continuous scan at 360px height (~1.7 MB) */

/* ---------------- Gray Image Lifecycle & Background/Ink Metrics ---------------- */

void a7_gray_img_free(a7_gray_img_t *img) {
    if (!img) return;
    free(img->data);
    img->data = NULL;
    img->w = 0;
    img->h = 0;
}

/* Estimate dominant background luminance (supports both light paper and dark-background prints) */
uint8_t a7_scan_estimate_paper_bg(const a7_gray_img_t *img) {
    if (!img || !img->data || img->w == 0 || img->h == 0) {
        return 244u;
    }
    uint32_t hist[256];
    memset(hist, 0, sizeof(hist));

    uint32_t sx = (img->w > 240u) ? (img->w / 240u) : 1u;
    uint32_t sy = (img->h > 80u) ? (img->h / 80u) : 1u;
    uint32_t total = 0;

    for (uint32_t y = 0; y < img->h; y += sy) {
        const uint8_t *row = img->data + (size_t)y * img->w;
        for (uint32_t x = 0; x < img->w; x += sx) {
            hist[row[x]]++;
            total++;
        }
    }
    if (total == 0) return 244u;

    /* Find smoothed histogram mode (dominant background tone) */
    uint32_t best_sum = 0;
    uint32_t mode_val = 240u;
    for (uint32_t v = 8u; v <= 247u; v++) {
        uint32_t s = 0;
        for (int k = -6; k <= 6; k++) s += hist[(uint32_t)((int)v + k)];
        if (s > best_sum) {
            best_sum = s;
            mode_val = v;
        }
    }

    /* For bright paper (mode >= 150), use 80th percentile so text ink doesn't pull bg down */
    if (mode_val >= 150u) {
        uint32_t target = (total * 80u) / 100u;
        uint32_t acc = 0;
        uint32_t p80 = mode_val;
        for (uint32_t v = 0; v < 256u; v++) {
            acc += hist[v];
            if (acc >= target) {
                p80 = v;
                break;
            }
        }
        if (p80 < 200u) p80 = mode_val;
        if (p80 > 252u) p80 = 252u;
        return (uint8_t)p80;
    }

    /* Dark-background print (e.g. light text on dark paper/card): return dominant dark tone */
    return (uint8_t)mode_val;
}

void a7_scan_measure_ink_metrics(const a7_gray_img_t *img, a7_strip_ink_metrics_t *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!img || !img->data || img->w < 2u || img->h < 2u) {
        out->paper_bg = 244u;
        return;
    }

    uint8_t bg = a7_scan_estimate_paper_bg(img);
    out->paper_bg = bg;
    int contrast_thr = 34;

    uint32_t min_x = img->w, max_x = 0;
    uint32_t min_y = img->h, max_y = 0;
    uint64_t ink_cnt = 0;
    uint64_t edge_cnt = 0;
    uint64_t total = (uint64_t)img->w * (uint64_t)img->h;

    for (uint32_t y = 0; y < img->h; y++) {
        const uint8_t *row = img->data + (size_t)y * img->w;
        const uint8_t *nxt = (y + 1u < img->h) ? (row + img->w) : row;
        for (uint32_t x = 0; x < img->w; x++) {
            int v = row[x];
            int diff = abs(v - (int)bg);
            if (diff >= contrast_thr) {
                ink_cnt++;
                if (x < min_x) min_x = x;
                if (x > max_x) max_x = x;
                if (y < min_y) min_y = y;
                if (y > max_y) max_y = y;
            }
            if (x + 1u < img->w) {
                int gx = abs((int)row[x + 1u] - v);
                int gy = abs((int)nxt[x] - v);
                if (gx + gy > 42) {
                    edge_cnt++;
                }
            }
        }
    }

    out->ink_ratio = (total > 0) ? (float)((double)ink_cnt / (double)total) : 0.0f;
    out->edge_ratio = (total > 0) ? (float)((double)edge_cnt / (double)total) : 0.0f;
    if (min_x <= max_x && min_y <= max_y) {
        out->content_w = max_x - min_x + 1u;
        out->content_h = max_y - min_y + 1u;
    }
}

bool a7_scan_auto_trim_y8(const a7_gray_img_t *src, uint32_t margin, a7_gray_img_t *dst) {
    if (!src || !src->data || src->w == 0 || src->h == 0 || !dst) {
        return false;
    }
    memset(dst, 0, sizeof(*dst));

    uint8_t bg = a7_scan_estimate_paper_bg(src);
    int contrast_thr = 34;

    uint32_t bx0 = (src->w > 8u) ? 2u : 0u;
    uint32_t bx1 = (src->w > 8u) ? (src->w - 2u) : src->w;
    uint32_t by0 = (src->h > 8u) ? 2u : 0u;
    uint32_t by1 = (src->h > 8u) ? (src->h - 2u) : src->h;

    uint32_t min_x = src->w, max_x = 0;
    uint32_t min_y = src->h, max_y = 0;
    bool found = false;

    for (uint32_t y = by0; y < by1; y++) {
        const uint8_t *row = src->data + (size_t)y * src->w;
        uint32_t row_ink = 0;
        uint32_t rx0 = src->w, rx1 = 0;
        for (uint32_t x = bx0; x < bx1; x++) {
            if (abs((int)row[x] - (int)bg) >= contrast_thr) {
                row_ink++;
                if (x < rx0) rx0 = x;
                if (x > rx1) rx1 = x;
            }
        }
        if (row_ink >= 2u) {
            if (rx0 < min_x) min_x = rx0;
            if (rx1 > max_x) max_x = rx1;
            if (y < min_y) min_y = y;
            if (y > max_y) max_y = y;
            found = true;
        }
    }

    uint32_t cx0 = 0, cy0 = 0, cw = src->w, ch = src->h;
    if (found && max_x >= min_x && max_y >= min_y) {
        cx0 = (min_x > margin) ? (min_x - margin) : 0u;
        cy0 = (min_y > margin) ? (min_y - margin) : 0u;
        uint32_t cx1 = (max_x + 1u + margin < src->w) ? (max_x + 1u + margin) : src->w;
        uint32_t cy1 = (max_y + 1u + margin < src->h) ? (max_y + 1u + margin) : src->h;
        cw = cx1 - cx0;
        ch = cy1 - cy0;
        if (cw < 8u || ch < 8u) {
            cx0 = 0; cy0 = 0; cw = src->w; ch = src->h;
        }
    }

    uint8_t *out = (uint8_t *)malloc((size_t)cw * (size_t)ch);
    if (!out) return false;
    for (uint32_t y = 0; y < ch; y++) {
        memcpy(out + (size_t)y * cw,
               src->data + (size_t)(cy0 + y) * src->w + cx0,
               cw);
    }
    dst->data = out;
    dst->w = cw;
    dst->h = ch;
    return true;
}

/* ---------------- Compact Radix-2 2D FFT & Phase Correlation ---------------- */

static void fft1d_inplace(float *re, float *im, uint32_t n, int dir) {
    /* Bit-reversal permutation */
    uint32_t j = 0;
    for (uint32_t i = 1; i < n; i++) {
        uint32_t bit = n >> 1;
        while (j & bit) {
            j ^= bit;
            bit >>= 1;
        }
        j ^= bit;
        if (i < j) {
            float tr = re[i]; re[i] = re[j]; re[j] = tr;
            float ti = im[i]; im[i] = im[j]; im[j] = ti;
        }
    }

    for (uint32_t len = 2; len <= n; len <<= 1) {
        float ang = (float)(dir * 2.0 * M_PI / (double)len);
        float wlen_r = cosf(ang);
        float wlen_i = sinf(ang);
        uint32_t half = len >> 1;
        for (uint32_t i = 0; i < n; i += len) {
            float wr = 1.0f;
            float wi = 0.0f;
            for (uint32_t k = 0; k < half; k++) {
                uint32_t u = i + k;
                uint32_t v = u + half;
                float vr = re[v] * wr - im[v] * wi;
                float vi = re[v] * wi + im[v] * wr;
                re[v] = re[u] - vr;
                im[v] = im[u] - vi;
                re[u] += vr;
                im[u] += vi;
                float nwr = wr * wlen_r - wi * wlen_i;
                wi = wr * wlen_i + wi * wlen_r;
                wr = nwr;
            }
        }
    }

    if (dir < 0) {
        float inv = 1.0f / (float)n;
        for (uint32_t i = 0; i < n; i++) {
            re[i] *= inv;
            im[i] *= inv;
        }
    }
}

static void fft2d_inplace(float *re, float *im, uint32_t n, int dir) {
    /* Transform rows */
    for (uint32_t y = 0; y < n; y++) {
        fft1d_inplace(re + (size_t)y * n, im + (size_t)y * n, n, dir);
    }
    /* Transform columns */
    float col_r[PC_N], col_i[PC_N];
    for (uint32_t x = 0; x < n; x++) {
        for (uint32_t y = 0; y < n; y++) {
            col_r[y] = re[(size_t)y * n + x];
            col_i[y] = im[(size_t)y * n + x];
        }
        fft1d_inplace(col_r, col_i, n, dir);
        for (uint32_t y = 0; y < n; y++) {
            re[(size_t)y * n + x] = col_r[y];
            im[(size_t)y * n + x] = col_i[y];
        }
    }
}

/* Precompute 1D Hann window of length PC_N */
static void build_hann_window(float win[PC_N]) {
    for (uint32_t i = 0; i < PC_N; i++) {
        win[i] = 0.5f * (1.0f - cosf((float)(2.0 * M_PI * (double)i / (double)(PC_N - 1u))));
    }
}

/* Sample a glare-free ROI [rx0..rx1, ry0..ry1] into a PC_N x PC_N gradient-boosted,
 * zero-mean, Hann-windowed complex patch ready for 2D FFT phase correlation. */
static void extract_pc_patch(const uint8_t *gray, uint32_t w, uint32_t h,
                             uint32_t rx0, uint32_t ry0, uint32_t rw, uint32_t rh,
                             const float hann[PC_N],
                             float *out_re, float *out_im) {
    float tmp[PC_N * PC_N];
    double sum = 0.0;

    for (uint32_t py = 0; py < PC_N; py++) {
        float fy = (float)ry0 + ((float)py + 0.5f) * ((float)rh / (float)PC_N);
        uint32_t sy = (uint32_t)fy;
        if (sy >= h) sy = h - 1u;
        const uint8_t *row = gray + (size_t)sy * w;
        const uint8_t *row_u = gray + (size_t)(sy > 0 ? sy - 1u : 0u) * w;
        const uint8_t *row_d = gray + (size_t)(sy + 1u < h ? sy + 1u : h - 1u) * w;

        for (uint32_t px = 0; px < PC_N; px++) {
            float fx = (float)rx0 + ((float)px + 0.5f) * ((float)rw / (float)PC_N);
            uint32_t sx = (uint32_t)fx;
            if (sx >= w) sx = w - 1u;
            uint32_t sx_l = (sx > 0) ? (sx - 1u) : 0u;
            uint32_t sx_r = (sx + 1u < w) ? (sx + 1u) : (w - 1u);

            /* Combine high-pass local contrast & gradient magnitude so uneven LED
             * lighting or specular gradients never create false zero-shift peaks. */
            float gx = (float)row[sx_r] - (float)row[sx_l];
            float gy = (float)row_d[sx] - (float)row_u[sx];
            float lap = (float)row[sx] * 4.0f -
                        (float)row[sx_l] - (float)row[sx_r] -
                        (float)row_u[sx] - (float)row_d[sx];
            float val = fabsf(gx) + fabsf(gy) + 0.35f * lap;
            tmp[(size_t)py * PC_N + px] = val;
            sum += (double)val;
        }
    }

    float mean = (float)(sum / (double)(PC_N * PC_N));
    for (uint32_t py = 0; py < PC_N; py++) {
        float wy = hann[py];
        for (uint32_t px = 0; px < PC_N; px++) {
            size_t idx = (size_t)py * PC_N + px;
            out_re[idx] = (tmp[idx] - mean) * wy * hann[px];
            out_im[idx] = 0.0f;
        }
    }
}

/* Compute sub-pixel translation (dx, dy) of cur relative to prev in ROI pixel units.
 * Positive dx means camera moved RIGHT over the paper (new content appears on right edge).
 * Returns PSR confidence (>= 4.5 indicates crisp, reliable lock). */
static float phase_correlate_shift(const float *prev_re, const float *prev_im,
                                   const float *cur_re, const float *cur_im,
                                   uint32_t roi_w, uint32_t roi_h,
                                   float *out_dx, float *out_dy) {
    float cr[PC_N * PC_N];
    float ci[PC_N * PC_N];

    /* Cross-power spectrum: F_prev * conj(F_cur) / (|F_prev * conj(F_cur)| + eps) */
    for (size_t i = 0; i < PC_N * PC_N; i++) {
        float ar = prev_re[i], ai = prev_im[i];
        float br = cur_re[i],  bi = cur_im[i];
        float re = ar * br + ai * bi;
        float im = ai * br - ar * bi;
        float mag = sqrtf(re * re + im * im) + 1e-4f;
        cr[i] = re / mag;
        ci[i] = im / mag;
    }

    fft2d_inplace(cr, ci, PC_N, -1);

    /* Find correlation peak */
    uint32_t best_x = 0, best_y = 0;
    float best_v = -1e30f;
    for (uint32_t y = 0; y < PC_N; y++) {
        for (uint32_t x = 0; x < PC_N; x++) {
            float v = cr[(size_t)y * PC_N + x];
            if (v > best_v) {
                best_v = v;
                best_x = x;
                best_y = y;
            }
        }
    }

    /* Compute PSR (Peak-to-Sidelobe Ratio) excluding 5x5 neighborhood around peak */
    double s_sum = 0.0, s_sq = 0.0;
    uint32_t s_cnt = 0;
    for (uint32_t y = 0; y < PC_N; y++) {
        int dy_p = (int)y - (int)best_y;
        if (dy_p > (int)(PC_N / 2u)) dy_p -= (int)PC_N;
        if (dy_p < -(int)(PC_N / 2u)) dy_p += (int)PC_N;
        for (uint32_t x = 0; x < PC_N; x++) {
            int dx_p = (int)x - (int)best_x;
            if (dx_p > (int)(PC_N / 2u)) dx_p -= (int)PC_N;
            if (dx_p < -(int)(PC_N / 2u)) dx_p += (int)PC_N;
            if (abs(dx_p) <= 2 && abs(dy_p) <= 2) continue;
            float v = cr[(size_t)y * PC_N + x];
            s_sum += (double)v;
            s_sq += (double)v * (double)v;
            s_cnt++;
        }
    }
    double mean = (s_cnt > 0) ? (s_sum / (double)s_cnt) : 0.0;
    double var = (s_cnt > 0) ? (s_sq / (double)s_cnt - mean * mean) : 1.0;
    double std = (var > 1e-12) ? sqrt(var) : 1e-6;
    float psr = (float)(((double)best_v - mean) / std);

    /* Parabolic sub-pixel interpolation around peak (circular wrap) */
    uint32_t xm = (best_x + PC_N - 1u) & (PC_N - 1u);
    uint32_t xp = (best_x + 1u) & (PC_N - 1u);
    uint32_t ym = (best_y + PC_N - 1u) & (PC_N - 1u);
    uint32_t yp = (best_y + 1u) & (PC_N - 1u);

    float vx_l = cr[(size_t)best_y * PC_N + xm];
    float vx_r = cr[(size_t)best_y * PC_N + xp];
    float vy_u = cr[(size_t)ym * PC_N + best_x];
    float vy_d = cr[(size_t)yp * PC_N + best_x];

    float denom_x = vx_l - 2.0f * best_v + vx_r;
    float denom_y = vy_u - 2.0f * best_v + vy_d;
    float sub_x = (fabsf(denom_x) > 1e-6f) ? (0.5f * (vx_l - vx_r) / denom_x) : 0.0f;
    float sub_y = (fabsf(denom_y) > 1e-6f) ? (0.5f * (vy_u - vy_d) / denom_y) : 0.0f;
    if (sub_x < -0.5f) sub_x = -0.5f;
    if (sub_x > 0.5f)  sub_x = 0.5f;
    if (sub_y < -0.5f) sub_y = -0.5f;
    if (sub_y > 0.5f)  sub_y = 0.5f;

    float sx = (float)best_x + sub_x;
    float sy = (float)best_y + sub_y;
    if (sx > (float)(PC_N / 2u)) sx -= (float)PC_N;
    if (sy > (float)(PC_N / 2u)) sy -= (float)PC_N;

    /* With F_prev * conj(F_cur), a camera shift right (+dx) shifts content left (-dx) in cur,
     * which yields a peak at +sx in circular correlation => dx = +sx * (roi_w / PC_N). */
    *out_dx = sx * ((float)roi_w / (float)PC_N);
    *out_dy = sy * ((float)roi_h / (float)PC_N);
    return psr;
}

/* Local spatial gradient SAD refinement in a +-radius window around (init_dx, init_dy) */
static void refine_shift_local(const uint8_t *prev, const uint8_t *cur,
                               uint32_t w, uint32_t h,
                               uint32_t rx0, uint32_t ry0, uint32_t rw, uint32_t rh,
                               int init_dx, int init_dy, int radius,
                               int *out_dx, int *out_dy) {
    int best_dx = init_dx;
    int best_dy = init_dy;
    int best_cost = 1000000000;

    int min_ov_w = (int)(rw / 3u);
    int min_ov_h = (int)(rh / 2u);

    for (int dy = init_dy - radius; dy <= init_dy + radius; dy++) {
        for (int dx = init_dx - radius; dx <= init_dx + radius; dx++) {
            int px0 = (int)rx0 + (dx > 0 ? dx : 0);
            int cx0 = (int)rx0 + (dx < 0 ? -dx : 0);
            int ov_w = (int)rw - abs(dx);
            int py0 = (int)ry0 + (dy > 0 ? dy : 0);
            int cy0 = (int)ry0 + (dy < 0 ? -dy : 0);
            int ov_h = (int)rh - abs(dy);
            if (ov_w < min_ov_w || ov_h < min_ov_h) continue;

            uint64_t sad = 0;
            uint32_t cnt = 0;
            for (int y = 0; y < ov_h; y += 3) {
                const uint8_t *pr = prev + (size_t)(py0 + y) * w + px0;
                const uint8_t *cr = cur + (size_t)(cy0 + y) * w + cx0;
                for (int x = 1; x + 1 < ov_w; x += 3) {
                    /* Compare horizontal local derivative to stay invariant to lighting shift */
                    int gp = (int)pr[x + 1] - (int)pr[x - 1];
                    int gc = (int)cr[x + 1] - (int)cr[x - 1];
                    int d = gp - gc;
                    sad += (uint64_t)(d < 0 ? -d : d);
                    cnt++;
                }
            }
            if (cnt == 0) continue;
            int cost = (int)((sad * 32u) / cnt);
            if (cost < best_cost) {
                best_cost = cost;
                best_dx = dx;
                best_dy = dy;
            }
        }
    }

    *out_dx = best_dx;
    *out_dy = best_dy;
}

/* ---------------- Pure-C Dynamically-Growing Strip Stitcher ---------------- */

struct a7_strip_stitcher {
    uint32_t fw;
    uint32_t fh;
    bool     right_hand;
    uint32_t frame_count;

    /* Glare-free ROI & slit window inside each frame */
    uint32_t roi_x0;
    uint32_t roi_y0;
    uint32_t roi_w;
    uint32_t roi_h;
    uint32_t slit_l;
    uint32_t slit_r;
    uint32_t slit_w;

    float    hann[PC_N];
    float    prev_fft_re[PC_N * PC_N];
    float    prev_fft_im[PC_N * PC_N];
    uint8_t *prev_frame;

    /* Fixed-height, dynamically-growing horizontal strip canvas */
    uint8_t *canvas;
    uint32_t canvas_cap_w;
    uint32_t canvas_h;
    uint8_t  fill_bg;

    float    pos_x;        /* Current placement X of slit_l on canvas */
    float    pos_y;        /* Damped vertical jitter offset on canvas */
    float    vel_x;        /* Smoothed velocity for blank-gap bridging */
    int      min_x_used;
    int      max_x_used;
};

static bool ensure_canvas_capacity(a7_strip_stitcher_t *st, int need_left, int need_right) {
    if (need_left >= 0 && need_right <= (int)st->canvas_cap_w) {
        return true;
    }

    uint32_t shift_right = 0;
    uint32_t new_cap = st->canvas_cap_w;

    if (need_left < 0) {
        shift_right = (uint32_t)(-need_left) + 256u;
        new_cap = st->canvas_cap_w + shift_right;
    }
    if (need_right + (int)shift_right > (int)new_cap) {
        uint32_t target = (uint32_t)(need_right + (int)shift_right) + 512u;
        while (new_cap < target) {
            new_cap = (new_cap < 2048u) ? (new_cap * 2u) : (new_cap + 1024u);
        }
    }
    if (new_cap > A7_STRIP_MAX_CAP_W) {
        if (st->canvas_cap_w >= A7_STRIP_MAX_CAP_W) {
            return false;
        }
        new_cap = A7_STRIP_MAX_CAP_W;
        if (need_left < 0) {
            uint32_t avail = new_cap - st->canvas_cap_w;
            shift_right = ((uint32_t)(-need_left) <= avail) ? (uint32_t)(-need_left) : avail;
        }
    }

    uint8_t *nb = (uint8_t *)malloc((size_t)new_cap * (size_t)st->canvas_h);
    if (!nb) return false;
    memset(nb, st->fill_bg, (size_t)new_cap * (size_t)st->canvas_h);

    for (uint32_t y = 0; y < st->canvas_h; y++) {
        memcpy(nb + (size_t)y * new_cap + shift_right,
               st->canvas + (size_t)y * st->canvas_cap_w,
               st->canvas_cap_w);
    }

    free(st->canvas);
    st->canvas = nb;
    st->canvas_cap_w = new_cap;
    if (shift_right > 0) {
        st->pos_x += (float)shift_right;
        st->min_x_used += (int)shift_right;
        st->max_x_used += (int)shift_right;
    }
    return true;
}

static void copy_frame_packed(const uint8_t *src, uint32_t stride,
                              uint8_t *dst, uint32_t w, uint32_t h) {
    if (stride < w) stride = w;
    for (uint32_t y = 0; y < h; y++) {
        memcpy(dst + (size_t)y * w, src + (size_t)y * stride, w);
    }
}

a7_strip_stitcher_t *a7_strip_stitcher_create(uint32_t frame_w, uint32_t frame_h, bool right_hand) {
    if (frame_w < 16u || frame_h < 16u || frame_w > 1024u || frame_h > 1024u) {
        return NULL;
    }
    a7_strip_stitcher_t *st = (a7_strip_stitcher_t *)calloc(1, sizeof(*st));
    if (!st) return NULL;
    st->fw = frame_w;
    st->fh = frame_h;
    st->right_hand = right_hand;
    st->canvas_h = (frame_h > A7_SCAN_MAX_STRIP_H) ? A7_SCAN_MAX_STRIP_H : frame_h;
    st->canvas_cap_w = A7_STRIP_INIT_CAP_W;
    st->fill_bg = 240u;

    /* For A7 SC2356 (288x360), mask right-edge LED specular reflection (x > 76%)
     * and slight left edge bezel (x < 4%). For small synthetic test frames (<120px),
     * keep nearly full frame so unit tests cover exact bounds. */
    if (frame_w >= 160u) {
        st->slit_l = (frame_w * 4u) / 100u;
        st->slit_r = (frame_w * 76u) / 100u;
    } else {
        st->slit_l = 0u;
        st->slit_r = frame_w;
    }
    st->slit_w = st->slit_r - st->slit_l;
    st->roi_x0 = st->slit_l;
    st->roi_w = st->slit_w;
    st->roi_y0 = (st->canvas_h >= 64u) ? (st->canvas_h / 16u) : 0u;
    st->roi_h = st->canvas_h - st->roi_y0 * 2u;

    build_hann_window(st->hann);

    st->prev_frame = (uint8_t *)malloc((size_t)frame_w * (size_t)st->canvas_h);
    st->canvas = (uint8_t *)malloc((size_t)st->canvas_cap_w * (size_t)st->canvas_h);
    if (!st->prev_frame || !st->canvas) {
        free(st->prev_frame);
        free(st->canvas);
        free(st);
        return NULL;
    }
    memset(st->canvas, st->fill_bg, (size_t)st->canvas_cap_w * (size_t)st->canvas_h);

    /* Place initial slit with headroom on both sides */
    int start_x = right_hand ? 128 : (int)(st->canvas_cap_w - st->slit_w - 128u);
    if (start_x < 0) start_x = 0;
    st->pos_x = (float)start_x;
    st->pos_y = 0.0f;
    st->min_x_used = start_x;
    st->max_x_used = start_x + (int)st->slit_w;
    return st;
}

bool a7_strip_stitcher_push_y8(a7_strip_stitcher_t *st,
                               const uint8_t *y8,
                               uint32_t stride) {
    if (!st || !y8) return false;
    uint32_t w = st->fw;
    uint32_t h = st->canvas_h;

    if (st->frame_count == 0) {
        copy_frame_packed(y8, stride, st->prev_frame, w, h);
        a7_gray_img_t first = { st->prev_frame, w, h };
        st->fill_bg = a7_scan_estimate_paper_bg(&first);
        memset(st->canvas, st->fill_bg, (size_t)st->canvas_cap_w * (size_t)h);

        int ix = (int)lroundf(st->pos_x);
        for (uint32_t y = 0; y < h; y++) {
            memcpy(st->canvas + (size_t)y * st->canvas_cap_w + ix,
                   st->prev_frame + (size_t)y * w + st->slit_l,
                   st->slit_w);
        }
        st->min_x_used = ix;
        st->max_x_used = ix + (int)st->slit_w;

        extract_pc_patch(st->prev_frame, w, h,
                         st->roi_x0, st->roi_y0, st->roi_w, st->roi_h,
                         st->hann, st->prev_fft_re, st->prev_fft_im);
        fft2d_inplace(st->prev_fft_re, st->prev_fft_im, PC_N, +1);
        st->frame_count = 1;
        return true;
    }

    uint8_t *cur = (uint8_t *)malloc((size_t)w * (size_t)h);
    if (!cur) return false;
    copy_frame_packed(y8, stride, cur, w, h);

    float cur_re[PC_N * PC_N];
    float cur_im[PC_N * PC_N];
    extract_pc_patch(cur, w, h,
                     st->roi_x0, st->roi_y0, st->roi_w, st->roi_h,
                     st->hann, cur_re, cur_im);
    fft2d_inplace(cur_re, cur_im, PC_N, +1);

    float pc_dx = 0.0f, pc_dy = 0.0f;
    float psr = phase_correlate_shift(st->prev_fft_re, st->prev_fft_im,
                                      cur_re, cur_im,
                                      st->roi_w, st->roi_h,
                                      &pc_dx, &pc_dy);
    st->frame_count++;

    float max_step_x = (float)st->slit_w * 0.48f;
    float max_step_y = (float)h * 0.14f;
    int dx_i = 0, dy_i = 0;

    if (psr >= 4.2f && fabsf(pc_dx) <= max_step_x && fabsf(pc_dy) <= max_step_y) {
        /* Refine phase-correlation estimate in original grayscale gradient space */
        refine_shift_local(st->prev_frame, cur, w, h,
                           st->roi_x0, st->roi_y0, st->roi_w, st->roi_h,
                           (int)lroundf(pc_dx), (int)lroundf(pc_dy), 3,
                           &dx_i, &dy_i);
        st->vel_x = st->vel_x * 0.65f + (float)dx_i * 0.35f;
    } else if (fabsf(st->vel_x) >= 2.0f) {
        /* Low-texture gap (blank space between words/diagrams): coast gently with decay */
        dx_i = (int)lroundf(st->vel_x * 0.6f);
        dy_i = 0;
        st->vel_x *= 0.80f;
    } else {
        /* Stationary / noise frame: skip without advancing reference */
        free(cur);
        return true;
    }

    /* Require >= 2px motion to commit new slit (prevents jitter accumulation when paused) */
    if (abs(dx_i) < 2) {
        free(cur);
        return true;
    }

    int prev_x = (int)lroundf(st->pos_x);
    int next_x = prev_x + dx_i;

    /* Damp vertical jitter smoothly back toward y=0 so long strips never drift off-axis */
    float next_y_f = st->pos_y * 0.85f + (float)dy_i;
    float y_lim = (float)h * 0.12f;
    if (next_y_f > y_lim) next_y_f = y_lim;
    if (next_y_f < -y_lim) next_y_f = -y_lim;
    int next_y = (int)lroundf(next_y_f);

    if (!ensure_canvas_capacity(st, next_x, next_x + (int)st->slit_w)) {
        free(cur);
        return true;
    }

    /* Re-read coordinates in case canvas shifted right during expansion */
    prev_x = (int)lroundf(st->pos_x);
    next_x = prev_x + dx_i;
    if (next_x < 0 || next_x + (int)st->slit_w > (int)st->canvas_cap_w) {
        free(cur);
        return true;
    }

    /* Composite glare-free slit with smooth feather blending across seam */
    int feather = abs(dx_i);
    if (feather > 18) feather = 18;
    if (feather < 4) feather = 4;

    if (dx_i > 0) {
        int seam_end = prev_x + (int)st->slit_w;
        int blend_start = seam_end - feather;
        if (blend_start < next_x) blend_start = next_x;
        int paint_end = next_x + (int)st->slit_w;

        for (uint32_t y = 0; y < h; y++) {
            int sy = (int)y - next_y;
            if (sy < 0) sy = 0;
            if (sy >= (int)h) sy = (int)h - 1;
            uint8_t *crow = st->canvas + (size_t)y * st->canvas_cap_w;
            const uint8_t *frow = cur + (size_t)sy * w + st->slit_l;

            int span = seam_end - blend_start;
            for (int x = blend_start; x < seam_end && x < paint_end; x++) {
                int alpha = ((x - blend_start + 1) * 256) / (span + 1);
                int fx = x - next_x;
                crow[x] = (uint8_t)((crow[x] * (256 - alpha) + frow[fx] * alpha) >> 8);
            }
            if (paint_end > seam_end) {
                memcpy(crow + seam_end, frow + (seam_end - next_x),
                       (size_t)(paint_end - seam_end));
            }
        }
        if (paint_end > st->max_x_used) st->max_x_used = paint_end;
    } else {
        int seam_start = prev_x;
        int blend_end = seam_start + feather;
        if (blend_end > next_x + (int)st->slit_w) blend_end = next_x + (int)st->slit_w;

        for (uint32_t y = 0; y < h; y++) {
            int sy = (int)y - next_y;
            if (sy < 0) sy = 0;
            if (sy >= (int)h) sy = (int)h - 1;
            uint8_t *crow = st->canvas + (size_t)y * st->canvas_cap_w;
            const uint8_t *frow = cur + (size_t)sy * w + st->slit_l;

            if (seam_start > next_x) {
                memcpy(crow + next_x, frow, (size_t)(seam_start - next_x));
            }
            int span = blend_end - seam_start;
            for (int x = seam_start; x < blend_end; x++) {
                int alpha = ((blend_end - x) * 256) / (span + 1);
                int fx = x - next_x;
                crow[x] = (uint8_t)((crow[x] * (256 - alpha) + frow[fx] * alpha) >> 8);
            }
        }
        if (next_x < st->min_x_used) st->min_x_used = next_x;
    }

    st->pos_x = (float)next_x;
    st->pos_y = next_y_f;
    memcpy(st->prev_frame, cur, (size_t)w * (size_t)h);
    memcpy(st->prev_fft_re, cur_re, sizeof(st->prev_fft_re));
    memcpy(st->prev_fft_im, cur_im, sizeof(st->prev_fft_im));
    free(cur);
    return true;
}

bool a7_strip_stitcher_finish(a7_strip_stitcher_t *st, a7_gray_img_t *out) {
    if (!st || !out || st->frame_count == 0 || st->max_x_used <= st->min_x_used) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    uint32_t w = (uint32_t)(st->max_x_used - st->min_x_used);
    uint32_t h = st->canvas_h;
    uint8_t *buf = (uint8_t *)malloc((size_t)w * (size_t)h);
    if (!buf) return false;
    for (uint32_t y = 0; y < h; y++) {
        memcpy(buf + (size_t)y * w,
               st->canvas + (size_t)y * st->canvas_cap_w + st->min_x_used,
               w);
    }
    out->data = buf;
    out->w = w;
    out->h = h;
    return true;
}

void a7_strip_stitcher_destroy(a7_strip_stitcher_t *st) {
    if (!st) return;
    free(st->prev_frame);
    free(st->canvas);
    free(st);
}

/* ---------------- Continuous vs Discontinuous Classifier ---------------- */

static size_t count_non_ws_utf8(const char *s) {
    if (!s) return 0;
    size_t n = 0;
    const unsigned char *u = (const unsigned char *)s;
    while (*u) {
        if (*u == ' ' || *u == '\t' || *u == '\r' || *u == '\n') {
            u++;
            continue;
        }
        if ((*u & 0xC0u) != 0x80u) n++;
        u++;
    }
    return n;
}

a7_strip_kind_t a7_scan_classify_stroke(const char *raw_text,
                                        const a7_strip_ink_metrics_t *metrics,
                                        uint32_t gap_from_prev_ms,
                                        uint32_t figure_gap_ms,
                                        bool has_prev_text,
                                        bool math_mode) {
    size_t nchars = count_non_ws_utf8(raw_text);
    bool has_math = a7_scan_text_has_math(raw_text);
    float ink = metrics ? metrics->ink_ratio : 0.0f;
    float edge = metrics ? metrics->edge_ratio : 0.0f;

    if (nchars == 0 && (ink >= 0.012f || edge >= 0.015f)) {
        return A7_STRIP_KIND_FIGURE;
    }
    if (nchars <= 2 && !has_math && has_prev_text &&
        (ink >= 0.025f || edge >= 0.030f)) {
        return A7_STRIP_KIND_FIGURE;
    }
    if (has_prev_text && figure_gap_ms > 0 && gap_from_prev_ms >= figure_gap_ms &&
        nchars <= 4 && !has_math && (ink >= 0.035f || edge >= 0.045f)) {
        return A7_STRIP_KIND_FIGURE;
    }
    if (math_mode && has_math) {
        return A7_STRIP_KIND_MATH;
    }
    if (has_math) {
        return A7_STRIP_KIND_MATH;
    }
    return A7_STRIP_KIND_TEXT;
}

/* ---------------- Multi-Line + Right-Aligned Lower Figure Composer ---------------- */

void a7_compose_params_defaults(a7_compose_params_t *out) {
    if (!out) return;
    out->pad = 12u;
    out->line_gap = 10u;
    out->section_gap = 18u;
    out->fig_gap = 10u;
    out->max_w = A7_STRIP_MAX_CAP_W;
    out->max_h = A7_SCAN_MAX_CANVAS_H;
    /* Keep fixed strip height intact by default so continuous strips look uniform */
    out->trim_strips = false;
}

static void blit_gray(uint8_t *dst, uint32_t dst_w, uint32_t dst_h,
                      const uint8_t *src, uint32_t src_w, uint32_t src_h,
                      uint32_t dx, uint32_t dy) {
    for (uint32_t y = 0; y < src_h && (dy + y) < dst_h; y++) {
        uint32_t copy_w = src_w;
        if (dx >= dst_w) break;
        if (dx + copy_w > dst_w) copy_w = dst_w - dx;
        memcpy(dst + (size_t)(dy + y) * dst_w + dx,
               src + (size_t)y * src_w,
               copy_w);
    }
}

bool a7_scan_compose_canvas(const a7_scan_stroke_t *strokes,
                            size_t count,
                            const a7_compose_params_t *params,
                            a7_compose_result_t *out) {
    if (!strokes || count == 0 || !out) return false;
    memset(out, 0, sizeof(*out));
    if (count > A7_SCAN_MAX_STROKES) count = A7_SCAN_MAX_STROKES;

    a7_compose_params_t p;
    if (params) {
        p = *params;
    } else {
        a7_compose_params_defaults(&p);
    }
    if (p.max_w == 0) p.max_w = A7_STRIP_MAX_CAP_W;
    if (p.max_h == 0) p.max_h = A7_SCAN_MAX_CANVAS_H;

    a7_gray_img_t prepared[A7_SCAN_MAX_STROKES];
    memset(prepared, 0, sizeof(prepared));
    bool owned[A7_SCAN_MAX_STROKES];
    memset(owned, 0, sizeof(owned));

    uint32_t bg_sum = 0;
    uint32_t valid_cnt = 0;

    uint32_t text_max_w = 0, text_total_h = 0, text_cnt = 0;
    uint32_t fig_max_w = 0, fig_total_h = 0, fig_cnt = 0;

    for (size_t i = 0; i < count; i++) {
        if (!strokes[i].img.data || strokes[i].img.w == 0 || strokes[i].img.h == 0) {
            continue;
        }
        if (p.trim_strips && a7_scan_auto_trim_y8(&strokes[i].img, 4u, &prepared[i])) {
            owned[i] = true;
        } else {
            prepared[i] = strokes[i].img;
            owned[i] = false;
        }

        bg_sum += a7_scan_estimate_paper_bg(&prepared[i]);
        valid_cnt++;

        if (strokes[i].kind == A7_STRIP_KIND_FIGURE) {
            if (prepared[i].w > fig_max_w) fig_max_w = prepared[i].w;
            if (fig_cnt > 0) fig_total_h += p.fig_gap;
            fig_total_h += prepared[i].h;
            fig_cnt++;
        } else {
            if (prepared[i].w > text_max_w) text_max_w = prepared[i].w;
            if (text_cnt > 0) text_total_h += p.line_gap;
            text_total_h += prepared[i].h;
            text_cnt++;
        }
    }

    if (valid_cnt == 0) return false;

    uint8_t bg_luma = (uint8_t)(bg_sum / valid_cnt);
    uint32_t inner_w = (text_max_w >= fig_max_w) ? text_max_w : fig_max_w;
    uint32_t canvas_w = p.pad * 2u + inner_w;
    uint32_t canvas_h = p.pad * 2u + text_total_h +
                        ((text_cnt > 0 && fig_cnt > 0) ? p.section_gap : 0u) +
                        fig_total_h;

    if (canvas_w > p.max_w) canvas_w = p.max_w;
    if (canvas_h > p.max_h) canvas_h = p.max_h;

    uint8_t *buf = (uint8_t *)malloc((size_t)canvas_w * (size_t)canvas_h);
    if (!buf) {
        for (size_t i = 0; i < count; i++) {
            if (owned[i]) a7_gray_img_free(&prepared[i]);
        }
        return false;
    }
    memset(buf, bg_luma, (size_t)canvas_w * (size_t)canvas_h);

    uint32_t align_right = (canvas_w > p.pad) ? (canvas_w - p.pad) : canvas_w;
    if (text_cnt > 0 && p.pad + text_max_w <= align_right && fig_max_w <= text_max_w) {
        align_right = p.pad + text_max_w;
    }

    /* Pass 1: Stack continuous text/math long strips vertically from top-left */
    uint32_t cur_y = p.pad;
    bool first_text = true;
    uint32_t text_y0 = p.pad;
    for (size_t i = 0; i < count; i++) {
        if (!prepared[i].data || strokes[i].kind == A7_STRIP_KIND_FIGURE) continue;
        if (!first_text) cur_y += p.line_gap;
        first_text = false;

        uint32_t dx = p.pad;
        uint32_t dy = cur_y;
        blit_gray(buf, canvas_w, canvas_h, prepared[i].data, prepared[i].w, prepared[i].h, dx, dy);

        out->placed[i].x = dx;
        out->placed[i].y = dy;
        out->placed[i].w = (dx + prepared[i].w <= canvas_w) ? prepared[i].w : (canvas_w - dx);
        out->placed[i].h = (dy + prepared[i].h <= canvas_h) ? prepared[i].h : (canvas_h - dy);
        cur_y += prepared[i].h;
    }

    if (text_cnt > 0) {
        out->text_bbox.x = p.pad;
        out->text_bbox.y = text_y0;
        out->text_bbox.w = (p.pad + text_max_w <= canvas_w) ? text_max_w : (canvas_w - p.pad);
        out->text_bbox.h = (cur_y > text_y0) ? (cur_y - text_y0) : 0u;
    }

    /* Pass 2: Place discontinuous figure strips BELOW continuous text,
     * aligned flush to the RIGHT edge of continuous content. */
    uint32_t fig_y = (text_cnt > 0) ? (cur_y + p.section_gap) : p.pad;
    uint32_t fig_y0 = fig_y;
    uint32_t fig_min_x = canvas_w;
    uint32_t fig_max_right = 0;
    bool first_fig = true;

    for (size_t i = 0; i < count; i++) {
        if (!prepared[i].data || strokes[i].kind != A7_STRIP_KIND_FIGURE) continue;
        if (!first_fig) fig_y += p.fig_gap;
        first_fig = false;

        uint32_t fw = prepared[i].w;
        uint32_t dx = (align_right >= fw) ? (align_right - fw) : p.pad;
        uint32_t dy = fig_y;
        blit_gray(buf, canvas_w, canvas_h, prepared[i].data, fw, prepared[i].h, dx, dy);

        uint32_t pw = (dx + fw <= canvas_w) ? fw : (canvas_w - dx);
        uint32_t ph = (dy + prepared[i].h <= canvas_h) ? prepared[i].h : (canvas_h - dy);
        out->placed[i].x = dx;
        out->placed[i].y = dy;
        out->placed[i].w = pw;
        out->placed[i].h = ph;

        if (dx < fig_min_x) fig_min_x = dx;
        if (dx + pw > fig_max_right) fig_max_right = dx + pw;
        fig_y += prepared[i].h;
    }

    if (fig_cnt > 0 && fig_max_right > fig_min_x) {
        out->figure_bbox.x = fig_min_x;
        out->figure_bbox.y = fig_y0;
        out->figure_bbox.w = fig_max_right - fig_min_x;
        out->figure_bbox.h = (fig_y > fig_y0) ? (fig_y - fig_y0) : 0u;
    }

    for (size_t i = 0; i < count; i++) {
        if (owned[i]) a7_gray_img_free(&prepared[i]);
    }

    out->canvas.data = buf;
    out->canvas.w = canvas_w;
    out->canvas.h = canvas_h;
    out->bg_luma = bg_luma;
    out->text_count = text_cnt;
    out->figure_count = fig_cnt;
    return true;
}

void a7_compose_result_free(a7_compose_result_t *res) {
    if (!res) return;
    a7_gray_img_free(&res->canvas);
    memset(res, 0, sizeof(*res));
}

/* ---------------- Zero-Dependency Standard 8-bit Grayscale PNG Writer ---------------- */

static uint32_t png_crc32_update(uint32_t crc, const uint8_t *buf, size_t len) {
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint32_t)buf[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc & 1u) ? (0xEDB88320u ^ (crc >> 1)) : (crc >> 1);
        }
    }
    return crc;
}

static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)((v >> 24) & 0xFFu);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

static bool png_write_chunk(FILE *fp, const char type[4], const uint8_t *data, uint32_t len) {
    uint8_t hdr[8];
    put_be32(hdr, len);
    memcpy(hdr + 4, type, 4);
    if (fwrite(hdr, 1, 8, fp) != 8) return false;
    if (len > 0 && fwrite(data, 1, len, fp) != len) return false;

    uint32_t crc = 0xFFFFFFFFu;
    crc = png_crc32_update(crc, (const uint8_t *)type, 4);
    if (len > 0) crc = png_crc32_update(crc, data, len);
    crc ^= 0xFFFFFFFFu;

    uint8_t crc_be[4];
    put_be32(crc_be, crc);
    return fwrite(crc_be, 1, 4, fp) == 4;
}

bool a7_scan_save_png_y8(const char *path, const uint8_t *y8, uint32_t w, uint32_t h) {
    if (!path || !y8 || w == 0 || h == 0) return false;

    size_t row_bytes = (size_t)w + 1u;
    size_t raw_size = row_bytes * (size_t)h;
    if (raw_size > 16u * 1024u * 1024u) return false;

    const size_t max_blk = 65535u;
    size_t num_blks = (raw_size + max_blk - 1u) / max_blk;
    if (num_blks == 0) num_blks = 1;
    size_t zlib_size = 2u + raw_size + num_blks * 5u + 4u;

    uint8_t *zbuf = (uint8_t *)malloc(zlib_size);
    if (!zbuf) return false;

    size_t zp = 0;
    zbuf[zp++] = 0x78u;
    zbuf[zp++] = 0x01u;

    uint32_t s1 = 1u;
    uint32_t s2 = 0u;
    size_t remaining = raw_size;
    uint32_t cur_row = 0;
    size_t cur_col = 0;

    while (remaining > 0) {
        size_t chunk = (remaining > max_blk) ? max_blk : remaining;
        uint8_t bfinal = (remaining == chunk) ? 1u : 0u;
        uint16_t len16 = (uint16_t)chunk;
        uint16_t nlen16 = (uint16_t)(~len16);

        zbuf[zp++] = bfinal;
        zbuf[zp++] = (uint8_t)(len16 & 0xFFu);
        zbuf[zp++] = (uint8_t)((len16 >> 8) & 0xFFu);
        zbuf[zp++] = (uint8_t)(nlen16 & 0xFFu);
        zbuf[zp++] = (uint8_t)((nlen16 >> 8) & 0xFFu);

        size_t left = chunk;
        while (left > 0) {
            if (cur_col == 0) {
                zbuf[zp++] = 0x00u;
                s2 += s1;
                if (s2 >= 65521u) s2 -= 65521u;
                cur_col = 1;
                left--;
            } else {
                size_t avail = (size_t)w - (cur_col - 1u);
                size_t take = (left < avail) ? left : avail;
                const uint8_t *src = y8 + (size_t)cur_row * w + (cur_col - 1u);
                memcpy(zbuf + zp, src, take);
                for (size_t k = 0; k < take; k++) {
                    s1 += src[k];
                    if (s1 >= 65521u) s1 -= 65521u;
                    s2 += s1;
                    if (s2 >= 65521u) s2 -= 65521u;
                }
                zp += take;
                cur_col += take;
                left -= take;
                if (cur_col > (size_t)w) {
                    cur_col = 0;
                    cur_row++;
                }
            }
        }
        remaining -= chunk;
    }

    uint32_t adler = (s2 << 16) | s1;
    put_be32(zbuf + zp, adler);
    zp += 4;

    FILE *fp = fopen(path, "wb");
    if (!fp) {
        free(zbuf);
        return false;
    }

    static const uint8_t k_sig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
    uint8_t ihdr[13];
    put_be32(ihdr + 0, w);
    put_be32(ihdr + 4, h);
    ihdr[8] = 8u;
    ihdr[9] = 0u;
    ihdr[10] = 0u;
    ihdr[11] = 0u;
    ihdr[12] = 0u;

    bool ok = (fwrite(k_sig, 1, 8, fp) == 8) &&
              png_write_chunk(fp, "IHDR", ihdr, 13u) &&
              png_write_chunk(fp, "IDAT", zbuf, (uint32_t)zp) &&
              png_write_chunk(fp, "IEND", NULL, 0u);
    if (fclose(fp) != 0) ok = false;
    free(zbuf);
    return ok;
}

bool a7_scan_save_pgm_y8(const char *path, const uint8_t *y8, uint32_t w, uint32_t h) {
    if (!path || !y8 || w == 0 || h == 0) return false;
    FILE *fp = fopen(path, "wb");
    if (!fp) return false;
    bool ok = (fprintf(fp, "P5\n%u %u\n255\n", w, h) > 0) &&
              (fwrite(y8, 1, (size_t)w * (size_t)h, fp) == (size_t)w * (size_t)h);
    if (fclose(fp) != 0) ok = false;
    return ok;
}

void a7_scan_gray_to_rgb565_fit(const uint8_t *y8,
                                uint32_t src_w, uint32_t src_h,
                                uint16_t *dst_rgb565,
                                int dst_w, int dst_h,
                                uint16_t bg_rgb565) {
    if (!dst_rgb565 || dst_w <= 0 || dst_h <= 0) return;
    int total = dst_w * dst_h;
    for (int i = 0; i < total; i++) dst_rgb565[i] = bg_rgb565;
    if (!y8 || src_w == 0 || src_h == 0) return;

    double sx = (double)dst_w / (double)src_w;
    double sy = (double)dst_h / (double)src_h;
    double scale = (sx < sy) ? sx : sy;
    int rw = (int)((double)src_w * scale);
    int rh = (int)((double)src_h * scale);
    if (rw < 1) rw = 1;
    if (rh < 1) rh = 1;
    if (rw > dst_w) rw = dst_w;
    if (rh > dst_h) rh = dst_h;

    int ox = (dst_w - rw) / 2;
    int oy = (dst_h - rh) / 2;

    for (int y = 0; y < rh; y++) {
        uint32_t sy0 = (uint32_t)(((uint64_t)y * src_h) / (uint64_t)rh);
        if (sy0 >= src_h) sy0 = src_h - 1u;
        const uint8_t *srow = y8 + (size_t)sy0 * src_w;
        uint16_t *drow = dst_rgb565 + (size_t)(oy + y) * (size_t)dst_w + ox;
        for (int x = 0; x < rw; x++) {
            uint32_t sx0 = (uint32_t)(((uint64_t)x * src_w) / (uint64_t)rw);
            if (sx0 >= src_w) sx0 = src_w - 1u;
            uint8_t g = srow[sx0];
            drow[x] = (uint16_t)(((uint16_t)(g >> 3) << 11) |
                                 ((uint16_t)(g >> 2) << 5) |
                                 (uint16_t)(g >> 3));
        }
    }
}
