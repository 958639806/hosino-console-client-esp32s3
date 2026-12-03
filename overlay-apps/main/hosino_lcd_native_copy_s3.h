// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "hosino_lcd_native_copy.h"

#ifdef __cplusplus
extern "C" {
#endif

// Src and dst point to the first pixel of an aligned 8x8 tile. Destination
// rows are traversed in reverse to rotate the tile into the native canvas.
void hosino_lcd_s3_transpose8(const uint16_t *src, uint16_t *dst,
                              int src_stride_bytes, int dst_backstep_bytes, int swap);

void hosino_lcd_s3_transpose_run(const uint16_t *src, uint16_t *dst,
                                 int src_stride_bytes, int dst_backstep_bytes,
                                 int swap, int tiles);

static inline void hosino_lcd_copy_native_rgb565_s3(
    uint16_t *canvas, const uint16_t *pixels, size_t stride_pixels,
    int panel_width, int panel_height, int x1, int y1, int width, int height,
    bool swap_bytes)
{
    // Source X and native destination X (= logical Y) must both start on
    // a 16-byte boundary. Non-multiple strides misalign the following rows.
    const int left = (int)((-(uintptr_t)pixels & 15U) / sizeof(uint16_t));
    const int top = (int)((-(uintptr_t)(canvas + y1) & 15U) / sizeof(uint16_t));
    if ((stride_pixels & 7U) || (panel_width & 7) || width < left + 8 || height < top + 8) {
        hosino_lcd_copy_native_rgb565(canvas, pixels, stride_pixels, panel_width,
                                     panel_height, x1, y1, width, height, swap_bytes);
        return;
    }

    const int right = left + ((width - left) & ~7);
    const int bottom = top + ((height - top) & ~7);
    for (int x = left; x < right; x += 8) {
        uint16_t *row = canvas + (panel_height - 1 - x1 - x) * panel_width + y1;
        for (int y = top; y < bottom; y += 8) {
            hosino_lcd_s3_transpose8(pixels + y * stride_pixels + x, row + y,
                                     (int)stride_pixels * 2, -panel_width * 2, swap_bytes);
        }
    }

    // Four disjoint margins cover narrow damage and the fractional last slab.
    if (top) {
        hosino_lcd_copy_native_rgb565(canvas, pixels, stride_pixels, panel_width,
                                     panel_height, x1, y1, width, top, swap_bytes);
    }
    if (bottom < height) {
        hosino_lcd_copy_native_rgb565(canvas, pixels + bottom * stride_pixels, stride_pixels,
                                     panel_width, panel_height, x1, y1 + bottom,
                                     width, height - bottom, swap_bytes);
    }
    if (left) {
        hosino_lcd_copy_native_rgb565(canvas, pixels + top * stride_pixels, stride_pixels,
                                     panel_width, panel_height, x1, y1 + top,
                                     left, bottom - top, swap_bytes);
    }
    if (right < width) {
        hosino_lcd_copy_native_rgb565(canvas, pixels + top * stride_pixels + right, stride_pixels,
                                     panel_width, panel_height, x1 + right, y1 + top,
                                     width - right, bottom - top, swap_bytes);
    }
}

// One 32-pixel RGB565 row occupies a complete 64-byte S3 D-cache line.
enum { HOSINO_S3_BLOCK = 32 };
typedef struct __attribute__((aligned(16))) {
    uint16_t row[HOSINO_S3_BLOCK][HOSINO_S3_BLOCK];
} hosino_lcd_s3_burst_scratch_t;

static inline void hosino_lcd_s3_copy_side_margins(
    uint16_t *canvas, const uint16_t *pixels, size_t stride_pixels,
    int panel_width, int panel_height, int x1, int y1, int width, int height,
    int left, int right, bool swap_bytes)
{
    if (left) {
        hosino_lcd_copy_native_rgb565(canvas, pixels, stride_pixels, panel_width, panel_height,
                                     x1, y1, left, height, swap_bytes);
    }
    if (right < width) {
        hosino_lcd_copy_native_rgb565(canvas, pixels + right, stride_pixels, panel_width, panel_height,
                                     x1 + right, y1, width - right, height, swap_bytes);
    }
}

static inline void hosino_lcd_copy_native_rgb565_s3_blocked(
    uint16_t *canvas, const uint16_t *pixels, size_t stride_pixels,
    int panel_width, int panel_height, int x1, int y1, int width, int height,
    bool swap_bytes)
{
    const int left = (int)((-(uintptr_t)pixels & 15U) / sizeof(uint16_t));
    const int top = (int)((-(uintptr_t)(canvas + y1) & 15U) / sizeof(uint16_t));
    if ((stride_pixels & 7U) || (panel_width & 7) || width < left + 8 || height < top + 8) {
        hosino_lcd_copy_native_rgb565(canvas, pixels, stride_pixels, panel_width, panel_height,
                                     x1, y1, width, height, swap_bytes);
        return;
    }
    const int right = left + ((width - left) & ~7);
    const int bottom = top + ((height - top) & ~7);
    for (int y = top; y < bottom; y += HOSINO_S3_BLOCK) {
        const int rows = bottom - y < HOSINO_S3_BLOCK ? bottom - y : HOSINO_S3_BLOCK;
        for (int x = left; x < right; x += HOSINO_S3_BLOCK) {
            const int cols = right - x < HOSINO_S3_BLOCK ? right - x : HOSINO_S3_BLOCK;
            uint16_t *dst = canvas + (panel_height - 1 - x1 - x) * panel_width + y1 + y;
            for (int yy = 0; yy < rows; yy += 8) {
                hosino_lcd_s3_transpose_run(pixels + (y + yy) * stride_pixels + x, dst + yy,
                                            (int)stride_pixels * 2, -panel_width * 2,
                                            swap_bytes, cols / 8);
            }
        }
    }
    if (top) {
        hosino_lcd_copy_native_rgb565(canvas, pixels + left, stride_pixels, panel_width, panel_height,
                                     x1 + left, y1, right - left, top, swap_bytes);
    }
    if (bottom < height) {
        hosino_lcd_copy_native_rgb565(canvas, pixels + bottom * stride_pixels + left, stride_pixels,
                                     panel_width, panel_height, x1 + left, y1 + bottom,
                                     right - left, height - bottom, swap_bytes);
    }
    hosino_lcd_s3_copy_side_margins(canvas, pixels, stride_pixels, panel_width, panel_height,
                                   x1, y1, width, height, left, right, swap_bytes);
}

static inline void hosino_lcd_copy_native_rgb565_s3_burst(
    uint16_t *canvas, const uint16_t *pixels, size_t stride_pixels,
    int panel_width, int panel_height, int x1, int y1, int width, int height,
    bool swap_bytes, hosino_lcd_s3_burst_scratch_t *scratch)
{
    // The internal scratch provides an aligned vector destination when a
    // 50-row LVGL slab starts in the middle of a native PSRAM cache line.
    const int left = (int)((-(uintptr_t)pixels & 15U) / sizeof(uint16_t));
    if (!scratch || (stride_pixels & 7U) || width < left + 8 || height < 8) {
        hosino_lcd_copy_native_rgb565(canvas, pixels, stride_pixels, panel_width, panel_height,
                                     x1, y1, width, height, swap_bytes);
        return;
    }
    const int right = left + ((width - left) & ~7);
    for (int y = 0; y < height; y += HOSINO_S3_BLOCK) {
        const int rows = height - y < HOSINO_S3_BLOCK ? height - y : HOSINO_S3_BLOCK;
        const int vector_rows = rows & ~7;
        for (int x = left; x < right; x += HOSINO_S3_BLOCK) {
            const int cols = right - x < HOSINO_S3_BLOCK ? right - x : HOSINO_S3_BLOCK;
            for (int yy = 0; yy < vector_rows; yy += 8) {
                // Positive scratch stride yields one ascending, contiguous
                // native row per logical source column. Canvas rows descend.
                hosino_lcd_s3_transpose_run(pixels + (y + yy) * stride_pixels + x,
                                            &scratch->row[0][yy], (int)stride_pixels * 2,
                                            HOSINO_S3_BLOCK * 2, swap_bytes, cols / 8);
            }
            for (int yy = vector_rows; yy < rows; ++yy) {
                const uint16_t *src = pixels + (y + yy) * stride_pixels + x;
                for (int xx = 0; xx < cols; ++xx) {
                    scratch->row[xx][yy] = swap_bytes ? __builtin_bswap16(src[xx]) : src[xx];
                }
            }
            for (int xx = 0; xx < cols; ++xx) {
                uint16_t *dst = canvas + (panel_height - 1 - x1 - x - xx) * panel_width + y1 + y;
                memcpy(dst, scratch->row[xx], (size_t)rows * sizeof(uint16_t));
            }
        }
    }
    hosino_lcd_s3_copy_side_margins(canvas, pixels, stride_pixels, panel_width, panel_height,
                                   x1, y1, width, height, left, right, swap_bytes);
}

#ifdef __cplusplus
}
#endif
