// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_lcd_panel_io.h"
#include "sdkconfig.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifdef HOSINO_APPS_BUFFER_64
#define HOSINO_LCD_BUFFER_ROWS 64U
#else
#define HOSINO_LCD_BUFFER_ROWS CONFIG_HOSINO_DISPLAY_BUFFER_HEIGHT
#endif
#define HOSINO_LCD_DEFAULT_STAGING_BYTES (480U * 50U * 2U)
#define HOSINO_LCD_STAGING_BYTES (480U * HOSINO_LCD_BUFFER_ROWS * 2U)

// 64 RGB565 rows span two native cache lines after rotation. The drawing
// buffers live in PSRAM; the separate DMA staging buffer keeps its own size.
#if defined(HOSINO_TE_ASYNC) && !defined(HOSINO_APPS_BUFFER_64)
#define HOSINO_LCD_DRAW_ROWS 64U
#else
#define HOSINO_LCD_DRAW_ROWS HOSINO_LCD_BUFFER_ROWS
#endif

/**
 * Startup-only: attach the SPI2/CS12 display before the LVGL task starts.
 * Allocates one permanent, aligned internal DMA buffer. The caller must abort
 * display setup and delete its just-created IO if this function fails.
 * Capacity matches the 480x480 RGB565 PARTIAL buffer height. The 64-row
 * experiment can fall back to the established 50-row staging allocation.
 * Stock callers use the GUI/display lock. Async builds also serialize LCD
 * parameter writes against the staging lock.
 */
esp_err_t hosino_lcd_staging_attach(esp_lcd_panel_io_handle_t io, size_t capacity);

#ifdef HOSINO_TE_ASYNC
// Startup only, after the native presenter succeeds. The returned aligned
// strip is valid for the display lifetime. On failure DMA capacity is intact.
void *hosino_lcd_staging_take_draw_tail(esp_lcd_panel_io_handle_t io, size_t bytes);
#endif

typedef struct {
    int column_cmd;
    int row_cmd;
    int color_cmd;
    unsigned x1, y1, x2, y2;
    const void *pixels;
    size_t stride_bytes;
} hosino_lcd_staging_window_t;

typedef struct {
    int64_t edge_us;             // Qualified GPIO ISR timestamp, zero on timeout.
    int64_t first_submit_us;     // Entry to first successful RAMWR submission.
    int64_t drained_us;          // Software observed a successful final DMA drain.
    uint32_t transfer_us;        // Wait return to final drain, also valid without TE.
} hosino_lcd_staging_timing_t;

/**
 * Present one RGB565 window using alternating halves of the internal buffer.
 * Commands use the panel IO's encoded form, coordinates are inclusive, and
 * the row range must start even and end odd. Pixels point to the window's
 * top-left pixel in panel byte order. The caller owns the pixel source and
 * the IO completion callback through this synchronous operation.
 * The first stripe and address window are prepared before wait_for_te. The
 * callback must return within a bounded time and must not call staging APIs.
 * A zero timestamp still sends the frame. Timing fields use esp_timer_get_time.
 */
esp_err_t hosino_lcd_staging_present_window(esp_lcd_panel_io_handle_t io,
                                          const hosino_lcd_staging_window_t *window,
                                          int64_t (*wait_for_te)(void),
                                          hosino_lcd_staging_timing_t *timing);

typedef struct {
    size_t capacity;
    size_t max_transaction_bytes;
    uint32_t color_calls;
    uint32_t submitted_calls;
    uint64_t copied_bytes;
    uint32_t drain_failures;
    uint32_t submit_failures;
    uint32_t rejected_calls;
} hosino_lcd_staging_stats_t;

/** Thread-safe task-context snapshot. Submission counters are not FPS. */
void hosino_lcd_staging_get_stats(hosino_lcd_staging_stats_t *stats);

#ifdef __cplusplus
}
#endif
