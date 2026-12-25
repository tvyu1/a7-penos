#include "hal_rotate.h"

#include <stddef.h>
#include <string.h>

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#define A7_USE_NEON_ROTATE 1
#endif

void hal_rotate_rgb565_270(const uint16_t *src_rect,
                           int x1, int y1, int x2, int y2,
                           uint8_t *phys_fb, uint32_t phys_pitch_bytes) {
    if (!src_rect || !phys_fb) {
        return;
    }
    if (x2 < x1 || y2 < y1) {
        return;
    }
    if (phys_pitch_bytes < (uint32_t)(A7_PHYS_W * 2)) {
        return;
    }

    int src_w = x2 - x1 + 1;

    int cx1 = x1 < 0 ? 0 : x1;
    int cy1 = y1 < 0 ? 0 : y1;
    int cx2 = x2 >= A7_LOGICAL_W ? (A7_LOGICAL_W - 1) : x2;
    int cy2 = y2 >= A7_LOGICAL_H ? (A7_LOGICAL_H - 1) : y2;

    if (cx1 > cx2 || cy1 > cy2) {
        return;
    }

#if defined(A7_USE_NEON_ROTATE)
    /* 4x4 NEON register transpose for bulk interior:
     * phys_y = 639 - x (written in ascending physical row order), phys_x = y. */
    int bx = cx2 - 3;
    for (; bx >= cx1; bx -= 4) {
        int sx = bx - x1;
        uint8_t *dst3 = phys_fb + (size_t)((A7_LOGICAL_W - 1) - (bx + 3)) * (size_t)phys_pitch_bytes;
        uint8_t *dst2 = dst3 + phys_pitch_bytes;
        uint8_t *dst1 = dst2 + phys_pitch_bytes;
        uint8_t *dst0 = dst1 + phys_pitch_bytes;

        int y = cy1;
        for (; y + 3 <= cy2; y += 4) {
            const uint16_t *s0 = src_rect + (size_t)(y - y1 + 0) * (size_t)src_w + (size_t)sx;
            const uint16_t *s1 = s0 + src_w;
            const uint16_t *s2 = s1 + src_w;
            const uint16_t *s3 = s2 + src_w;

            uint16x4_t r0 = vld1_u16(s0);
            uint16x4_t r1 = vld1_u16(s1);
            uint16x4_t r2 = vld1_u16(s2);
            uint16x4_t r3 = vld1_u16(s3);

            uint16x4x2_t t01 = vtrn_u16(r0, r1);
            uint16x4x2_t t23 = vtrn_u16(r2, r3);

            uint32x2x2_t u0 = vtrn_u32(vreinterpret_u32_u16(t01.val[0]),
                                       vreinterpret_u32_u16(t23.val[0]));
            uint32x2x2_t u1 = vtrn_u32(vreinterpret_u32_u16(t01.val[1]),
                                       vreinterpret_u32_u16(t23.val[1]));

            size_t off = (size_t)y * 2u;
            vst1_u16((uint16_t *)(dst3 + off), vreinterpret_u16_u32(u1.val[1]));
            vst1_u16((uint16_t *)(dst2 + off), vreinterpret_u16_u32(u0.val[1]));
            vst1_u16((uint16_t *)(dst1 + off), vreinterpret_u16_u32(u1.val[0]));
            vst1_u16((uint16_t *)(dst0 + off), vreinterpret_u16_u32(u0.val[0]));
        }

        /* Remaining rows (0..3) for these 4 columns */
        for (; y <= cy2; y++) {
            const uint16_t *s = src_rect + (size_t)(y - y1) * (size_t)src_w + (size_t)sx;
            size_t off = (size_t)y * 2u;
            *(uint16_t *)(dst3 + off) = s[3];
            *(uint16_t *)(dst2 + off) = s[2];
            *(uint16_t *)(dst1 + off) = s[1];
            *(uint16_t *)(dst0 + off) = s[0];
        }
    }

    /* Remaining columns (0..3) */
    for (int x = bx + 3; x >= cx1; x--) {
        int phys_y = (A7_LOGICAL_W - 1) - x;
        uint8_t *dst_row = phys_fb + (size_t)phys_y * (size_t)phys_pitch_bytes;
        int sx = x - x1;
        for (int y = cy1; y <= cy2; y++) {
            uint16_t px = src_rect[(size_t)(y - y1) * (size_t)src_w + (size_t)sx];
            memcpy(dst_row + (size_t)y * 2u, &px, sizeof(px));
        }
    }
#else
    /* Cache-friendly 16x16 tiled rotation fallback for non-NEON builds */
    for (int tx = cx2; tx >= cx1; tx -= 16) {
        int tx_lo = tx - 15;
        if (tx_lo < cx1) tx_lo = cx1;
        for (int ty = cy1; ty <= cy2; ty += 16) {
            int ty_hi = ty + 15;
            if (ty_hi > cy2) ty_hi = cy2;
            for (int x = tx; x >= tx_lo; x--) {
                int phys_y = (A7_LOGICAL_W - 1) - x;
                uint8_t *dst_row = phys_fb + (size_t)phys_y * (size_t)phys_pitch_bytes;
                int sx = x - x1;
                for (int y = ty; y <= ty_hi; y++) {
                    uint16_t px = src_rect[(size_t)(y - y1) * (size_t)src_w + (size_t)sx];
                    memcpy(dst_row + (size_t)y * 2u, &px, sizeof(px));
                }
            }
        }
    }
#endif
}
