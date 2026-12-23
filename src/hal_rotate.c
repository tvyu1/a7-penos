#include "hal_rotate.h"

#include <stddef.h>
#include <string.h>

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

    /* Iterate x from cx2 down to cx1 so phys_y = (639 - x) increases monotonically,
     * and y from cy1 to cy2 so phys_x = y writes sequentially within each physical row. */
    for (int x = cx2; x >= cx1; x--) {
        int phys_y = (A7_LOGICAL_W - 1) - x;
        uint8_t *dst_row = phys_fb + (size_t)phys_y * (size_t)phys_pitch_bytes;
        int sx = x - x1;

        for (int y = cy1; y <= cy2; y++) {
            uint16_t px = src_rect[(size_t)(y - y1) * (size_t)src_w + (size_t)sx];
            memcpy(dst_row + (size_t)y * 2u, &px, sizeof(px));
        }
    }
}
