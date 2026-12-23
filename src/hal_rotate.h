#ifndef A7_HAL_ROTATE_H
#define A7_HAL_ROTATE_H
#include <stdint.h>

#define A7_LOGICAL_W  640
#define A7_LOGICAL_H  172
#define A7_PHYS_W     172
#define A7_PHYS_H     640

/* Rotate logical RGB565 sub-rect [x1..x2, y1..y2] (inclusive, width = x2-x1+1, height = y2-y1+1)
 * 270 deg clockwise into physical framebuffer:
 *   phys_x = y
 *   phys_y = (A7_LOGICAL_W - 1) - x
 * src_rect is tightly packed row-major (width = x2 - x1 + 1 pixels per row).
 * phys_fb row stride is phys_pitch_bytes (may exceed A7_PHYS_W * 2, e.g., 352 or 384).
 * Bounds check x1/y1/x2/y2 safely (no OOB writes). */
void hal_rotate_rgb565_270(const uint16_t *src_rect,
                           int x1, int y1, int x2, int y2,
                           uint8_t *phys_fb, uint32_t phys_pitch_bytes);
#endif
