// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define HOSINO_LCD_TRANSPOSE_TILE 16

// One pair of adjacent native pixels per word. The caller keeps this in
// internal SRAM so that PSRAM is read and written in short contiguous runs.
typedef struct __attribute__((aligned(16))) {
    uint32_t rows[HOSINO_LCD_TRANSPOSE_TILE][HOSINO_LCD_TRANSPOSE_TILE / 2];
} hosino_lcd_transpose_scratch_t;

// Logical (x, y) maps to native (y, panel_height - 1 - x).
// The caller supplies an in-bounds rectangle and a source stride in pixels.
static inline __attribute__((__always_inline__)) void hosino_lcd_copy_native_rgb565(
    uint16_t *canvas, const uint16_t *pixels, size_t stride_pixels,
    int panel_width, int panel_height, int x1, int y1, int width, int height,
    bool swap_bytes)
{
    for (int ty = 0; ty < height; ty += HOSINO_LCD_TRANSPOSE_TILE) {
        const int end_y = ty + HOSINO_LCD_TRANSPOSE_TILE < height ?
                          ty + HOSINO_LCD_TRANSPOSE_TILE : height;
        for (int tx = 0; tx < width; tx += HOSINO_LCD_TRANSPOSE_TILE) {
            const int end_x = tx + HOSINO_LCD_TRANSPOSE_TILE < width ?
                              tx + HOSINO_LCD_TRANSPOSE_TILE : width;
            for (int x = tx; x < end_x; ++x) {
                const int native_y = panel_height - 1 - x1 - x;
                uint16_t *dst = canvas + native_y * panel_width + y1;
                for (int y = ty; y < end_y; ++y) {
                    const uint16_t pixel = pixels[y * stride_pixels + x];
                    dst[y] = swap_bytes ? __builtin_bswap16(pixel) : pixel;
                }
            }
        }
    }
}

static inline __attribute__((__always_inline__)) void hosino_lcd_copy_native_rgb565_staged(
    uint16_t *canvas, const uint16_t *pixels, size_t stride_pixels,
    int panel_width, int panel_height, int x1, int y1, int width, int height,
    bool swap_bytes, hosino_lcd_transpose_scratch_t *scratch)
{
    const int tile = HOSINO_LCD_TRANSPOSE_TILE;
    const int full_width = width - width % tile;
    const int full_height = height - height % tile;
    // A native row must start on a word boundary for the fixed-width copies.
    if (!scratch || !full_width || !full_height || (panel_width & 1) ||
        ((uintptr_t)(canvas + y1) & 3U)) {
        hosino_lcd_copy_native_rgb565(canvas, pixels, stride_pixels, panel_width,
                                     panel_height, x1, y1, width, height, swap_bytes);
        return;
    }
    for (int ty = 0; ty < full_height; ty += tile) {
        for (int tx = 0; tx < full_width; tx += tile) {
            for (int y = 0; y < tile; y += 2) {
                const uint16_t *first = pixels + (ty + y) * stride_pixels + tx;
                const uint16_t *second = first + stride_pixels;
                for (int x = 0; x < tile; ++x) {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
                    uint32_t pair = ((uint32_t)first[x] << 16) | second[x];
#else
                    uint32_t pair = ((uint32_t)second[x] << 16) | first[x];
#endif
                    if (swap_bytes) {
                        pair = ((pair & 0x00ff00ffU) << 8) | ((pair >> 8) & 0x00ff00ffU);
                    }
                    scratch->rows[x][y / 2] = pair;
                }
            }
            for (int x = 0; x < tile; ++x) {
                const int native_y = panel_height - 1 - (x1 + tx + x);
                uint16_t *dst = canvas + native_y * panel_width + y1 + ty;
                memcpy(__builtin_assume_aligned(dst, 4), scratch->rows[x], sizeof scratch->rows[x]);
            }
        }
    }
    // The two disjoint fringe rectangles also cover odd LVGL flush sizes.
    if (full_width < width) {
        hosino_lcd_copy_native_rgb565(canvas, pixels + full_width, stride_pixels,
                                     panel_width, panel_height, x1 + full_width, y1,
                                     width - full_width, full_height, swap_bytes);
    }
    if (full_height < height) {
        hosino_lcd_copy_native_rgb565(canvas, pixels + full_height * stride_pixels, stride_pixels,
                                     panel_width, panel_height, x1, y1 + full_height,
                                     width, height - full_height, swap_bytes);
    }
}
