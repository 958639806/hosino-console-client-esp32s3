// SPDX-License-Identifier: Apache-2.0
#include "hosino_lcd_te_present.h"

#include <inttypes.h>
#include <stdint.h>

#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "esp_lcd_panel_commands.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "hosino_lcd_native_copy.h"
#if defined(HOSINO_TE_ASYNC) && CONFIG_IDF_TARGET_ESP32S3
#include "hosino_lcd_native_copy_s3.h"
#endif
#include "hosino_lcd_staging.h"
#include "hosino_te_gpio_probe.h"

#ifdef HOSINO_TE_ASYNC
#include <string.h>
#include "hosino_lcd_video.h"

#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#if CONFIG_HOSINO_PERF_DEMO
#include "hosino_perf_overlay.h"
#endif
#endif

#define PANEL_WIDTH 480
#define PANEL_HEIGHT 480
#define PANEL_MADCTL_NATIVE 0x00
#define PANEL_MADCTL_BSP 0xA0
#define QSPI_WRITE_COMMAND 0x02
#define QSPI_WRITE_COLOR 0x32
#define STATS_PERIOD_US 5000000

static const lv_area_t s_full_area = {0, 0, PANEL_WIDTH - 1, PANEL_HEIGHT - 1};

typedef struct {
    uint32_t checked, video_rows; // logical rows
    uint32_t mismatch, fixed;     // whole strips
    uint32_t dark;                // short dark runs in the source, not errors
    uint16_t last_bad_y, last_dark_y;
} row_guard_stats_t;

typedef struct {
    uint32_t reused_latest;
    uint32_t preferred_other;
    uint32_t repaired_frames;
    uint32_t repair_max_us;
    uint64_t repair_total_bytes;
    row_guard_stats_t rows;
} canvas_stats_t;

typedef struct {
    uint32_t compose_us;
    uint32_t snapshot_us;
    uint32_t repair_bytes;
    uint32_t queue_us;
    uint32_t published;
    uint32_t coalesced;
#ifdef HOSINO_TE_ASYNC
    canvas_stats_t canvas;
#endif
} frame_profile_t;

typedef struct {
    esp_lcd_panel_io_handle_t io;
    int64_t (*wait_for_te)(void);
    uint16_t *canvas;
    lv_area_t dirty;
    bool dirty_valid;
    bool resend_full;
    uint32_t compose_us;
    uint32_t wait_us;
    uint32_t frames;
    uint32_t synchronized;
    uint32_t deadline_misses;
    uint32_t failures;
    uint32_t longest_transfer_us;
    uint32_t longest_edge_to_submit_us, longest_edge_to_drain_us;
    uint32_t full_synced;
    uint32_t min_full_us;
    uint32_t max_full_us;
    int64_t stats_at_us;
} presenter_t;

static const char *TAG = "lcd_te_present";
static presenter_t s_presenter;

#ifdef HOSINO_TE_ASYNC
#define PRESENT_WORKER_STACK_BYTES (8U * 1024U)
#define PRESENT_WORKER_PRIORITY 8
#define PRESENT_FRAME_COUNT 3
#define TILE_COLS (PANEL_WIDTH / 2)
#define TILE_ROWS (PANEL_HEIGHT / 2)
#define TILE_WORD_BITS 32U
#define TILE_ROW_WORDS ((TILE_COLS + TILE_WORD_BITS - 1U) / TILE_WORD_BITS)
#define TILE_MAP_WORDS (TILE_ROW_WORDS * TILE_ROWS)

typedef struct {
    uint16_t *canvas;
    uint32_t *stale_tiles; // Only the LVGL producer accesses the tile maps.
    lv_area_t stale;
    bool stale_valid;
    lv_area_t damage;
    int64_t published_at_us;
    frame_profile_t profile;
} snapshot_t;

static struct {
    TaskHandle_t worker;
    lv_display_t *display;
    snapshot_t slots[PRESENT_FRAME_COUNT];
    int latest;
    int ready;
    int sending;
    int rendering;
    uint32_t *painted_tiles;
    canvas_stats_t canvas_stats;
    uint32_t repair_us;
    uint32_t repair_bytes;
    uint32_t published;
    uint32_t coalesced;
} s_async = {
    .latest = -1,
    .ready = -1,
    .sending = -1,
    .rendering = -1,
};
static portMUX_TYPE s_snapshots_lock = portMUX_INITIALIZER_UNLOCKED;
#endif

static esp_err_t write_param(esp_lcd_panel_io_handle_t io, uint8_t command,
                            const uint8_t *payload, size_t bytes)
{
    return esp_lcd_panel_io_tx_param(io, (QSPI_WRITE_COMMAND << 24) | (command << 8),
                                    payload, bytes);
}

static void add_area(lv_area_t *union_area, const lv_area_t *area)
{
    union_area->x1 = LV_MIN(union_area->x1, area->x1);
    union_area->y1 = LV_MIN(union_area->y1, area->y1);
    union_area->x2 = LV_MAX(union_area->x2, area->x2);
    union_area->y2 = LV_MAX(union_area->y2, area->y2);
}

#if defined(LV_COLOR_16_SWAP) && LV_COLOR_16_SWAP
#define NATIVE_SWAP_BYTES false
#else
#define NATIVE_SWAP_BYTES true
#endif

#ifdef HOSINO_TE_ASYNC
typedef union {
    hosino_lcd_transpose_scratch_t staged;
#if CONFIG_IDF_TARGET_ESP32S3
    hosino_lcd_s3_burst_scratch_t burst;
#endif
} native_copy_scratch_t;
static native_copy_scratch_t *s_transpose_scratch;
typedef enum {
    COPY_SCALAR,
    COPY_STAGED,
    COPY_SIMD,
    COPY_BLOCKED,
    COPY_BURST,
    COPY_VERTICAL
} native_copy_mode_t;
static native_copy_mode_t s_copy_mode;

void hosino_lcd_s3_transpose_vertical(const uint16_t *, uint16_t *, int, int, int, int);
static void copy_region(native_copy_mode_t mode, uint16_t *dst, const uint16_t *src,
                        size_t stride, int x, int y, int width, int height)
{
#if CONFIG_IDF_TARGET_ESP32S3

    if (mode == COPY_VERTICAL) {
        const bool aligned = (((uintptr_t)src | (uintptr_t)(dst + y)) & 15U) == 0U;
        if (aligned && !(stride & 7U) && !(width & 7) && !(height & 7) && height >= 8) {
            for (int col = 0; col < width; col += 8) {
                uint16_t *native = dst + (PANEL_HEIGHT - 1 - x - col) * PANEL_WIDTH + y;
                hosino_lcd_s3_transpose_vertical(src + col, native, stride * 2, -PANEL_WIDTH * 2,
                                                 NATIVE_SWAP_BYTES, height / 8);
            }
        } else {
            hosino_lcd_copy_native_rgb565_s3(dst, src, stride, PANEL_WIDTH, PANEL_HEIGHT, x, y, width, height,
                                             NATIVE_SWAP_BYTES);
        }
        return;
    }
    if (mode == COPY_BLOCKED) {
        hosino_lcd_copy_native_rgb565_s3_blocked(dst, src, stride, PANEL_WIDTH, PANEL_HEIGHT,
            x, y, width, height, NATIVE_SWAP_BYTES);
        return;
    }
    if (mode == COPY_BURST) {
        hosino_lcd_copy_native_rgb565_s3_burst(dst, src, stride, PANEL_WIDTH, PANEL_HEIGHT,
            x, y, width, height, NATIVE_SWAP_BYTES, &s_transpose_scratch->burst);
        return;
    }
    if (mode == COPY_SIMD) {
        hosino_lcd_copy_native_rgb565_s3(dst, src, stride, PANEL_WIDTH, PANEL_HEIGHT,
                                        x, y, width, height, NATIVE_SWAP_BYTES);
        return;
    }
#endif
    if (mode == COPY_STAGED) {
        hosino_lcd_copy_native_rgb565_staged(dst, src, stride, PANEL_WIDTH, PANEL_HEIGHT,
            x, y, width, height, NATIVE_SWAP_BYTES, &s_transpose_scratch->staged);
        return;
    }
    hosino_lcd_copy_native_rgb565(dst, src, stride, PANEL_WIDTH, PANEL_HEIGHT,
                                 x, y, width, height, NATIVE_SWAP_BYTES);
}

// Time the configured flush shape in the already reserved PSRAM canvases.
// The worker has no published frame before the first LVGL flush.
static uint32_t time_full_copy(uint16_t *dst, const uint16_t *src, native_copy_mode_t mode)
{
    const int stripe_rows = HOSINO_LCD_DRAW_ROWS;
    const int64_t start = esp_timer_get_time();
    for (int y = 0; y < PANEL_HEIGHT; y += stripe_rows) {
        const int height = LV_MIN(stripe_rows, PANEL_HEIGHT - y);
        const uint16_t *pixels = src + y * PANEL_WIDTH;
        copy_region(mode, dst, pixels, PANEL_WIDTH, 0, y, PANEL_WIDTH, height);
    }
    return (uint32_t)(esp_timer_get_time() - start);
}

static void select_native_copy(void)
{
    uint16_t *source = s_async.slots[0].canvas;
    uint16_t *baseline = s_async.slots[1].canvas;
    uint16_t *candidate = s_async.slots[2].canvas;
    const size_t pixels = (size_t)PANEL_HEIGHT * PANEL_WIDTH;
    const size_t bytes = pixels * sizeof(*source);
    for (size_t i = 0; i < pixels; ++i) {
        source[i] = (uint16_t)(i * 251U + i / PANEL_WIDTH);
    }
    const char *const names[] = {"scalar", "staged", "simd", "blocked", "burst"};
    const native_copy_mode_t modes[] = {COPY_STAGED,
#if CONFIG_IDF_TARGET_ESP32S3
                                        COPY_SIMD, COPY_BLOCKED, COPY_BURST,
#endif
    };
    const uint32_t first = time_full_copy(baseline, source, COPY_SCALAR);
    const uint32_t second = time_full_copy(baseline, source, COPY_SCALAR);
    uint32_t best_us = LV_MIN(first, second);
    s_copy_mode = COPY_SCALAR;
    s_transpose_scratch = heap_caps_aligned_alloc(16, sizeof(*s_transpose_scratch),
                                                  MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    ESP_LOGI(TAG, "RGB565 full-frame scalar=%" PRIu32 "us", best_us);
    for (size_t i = 0; i < sizeof(modes) / sizeof(modes[0]); ++i) {
        const native_copy_mode_t mode = modes[i];
        if ((mode == COPY_STAGED || mode == COPY_BURST) && !s_transpose_scratch) continue;
        memset(candidate, 0xa5, bytes);
        const uint32_t a = time_full_copy(candidate, source, mode);
        const uint32_t b = time_full_copy(candidate, source, mode);
        const uint32_t elapsed = LV_MIN(a, b);
        const bool identical = memcmp(baseline, candidate, bytes) == 0;
        ESP_LOGI(TAG, "RGB565 full-frame %s=%" PRIu32 "us identical=%d",
                 names[mode], elapsed, identical);
        if (identical && elapsed < best_us) {
            s_copy_mode = mode;
            best_us = elapsed;
        }
    }
    ESP_LOGI(TAG, "RGB565 selected=%s", names[s_copy_mode]);
    if (s_copy_mode != COPY_STAGED && s_copy_mode != COPY_BURST) {
        heap_caps_free(s_transpose_scratch);
        s_transpose_scratch = NULL;
    }
    memset(source, 0, bytes);
    memset(baseline, 0, bytes);
    memset(candidate, 0, bytes);
}
#endif

#ifdef HOSINO_TE_ASYNC

static uint16_t *s_verified_strip;
static native_copy_mode_t s_strip_copy_mode;
static bool select_internal_strip_copy(uint16_t *draw, size_t bytes, native_copy_mode_t mode)
{
    if (!esp_ptr_internal(draw) || bytes != 32U * PANEL_WIDTH * sizeof(uint16_t))
        return false;
    bool allocated = false;
    if ((mode == COPY_BURST || mode == COPY_STAGED) && !s_transpose_scratch) {
        s_transpose_scratch =
            heap_caps_aligned_alloc(16, sizeof(*s_transpose_scratch), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (!s_transpose_scratch)
            return false;
        allocated = true;
    }
    // Display setup owns both already-allocated canvases until its first flush.
    // Include a full internal strip and clipped regions with odd or aligned stride.
    uint16_t *ref = s_async.slots[0].canvas, *candidate = s_async.slots[1].canvas;
    const size_t canvas_bytes = (size_t)PANEL_WIDTH * PANEL_HEIGHT * sizeof(uint16_t);
    for (size_t i = 0; i < bytes / sizeof(uint16_t); ++i)
        draw[i] = (uint16_t)(i * 251U + i / PANEL_WIDTH + 17U);
    const unsigned windows[][6] = {
        {0, 16, 480, 32, 480, 0}, {5, 11, 157, 13, 161, 1}, {16, 40, 112, 24, 112, 0}};
    bool equal = true;
    for (unsigned i = 0; i < sizeof(windows) / sizeof(*windows) && equal; ++i) {
        const unsigned *w = windows[i];
        memset(ref, 0xa5, canvas_bytes);
        memset(candidate, 0xa5, canvas_bytes);
        copy_region(COPY_SCALAR, ref, draw + w[5], w[4], w[0], w[1], w[2], w[3]);
        copy_region(mode, candidate, draw + w[5], w[4], w[0], w[1], w[2], w[3]);
        equal = memcmp(ref, candidate, canvas_bytes) == 0;
    }
    memset(ref, 0, canvas_bytes);
    memset(candidate, 0, canvas_bytes);
    memset(draw, 0, bytes);
    if (equal) {
        s_strip_copy_mode = mode;
        s_verified_strip = draw;
    } else if (allocated) {
        heap_caps_free(s_transpose_scratch);
        s_transpose_scratch = NULL;
    }
    return equal;
}
#endif

#ifdef HOSINO_TE_ASYNC
// Only the GUI producer touches this state. The sender receives immutable
// counters in the published canvas profile, never a pointer to the draw strip.
static struct {
    int x, width, next_y;
    bool bright;
    unsigned dark_run;
} s_row_tail;

static bool verify_scalar_strip(const uint16_t *canvas, const uint16_t *pixels, size_t stride,
                                int x, int y, int width, int height)
{
    // Fault path only. Check every rewritten pixel, not just the samples.
    for (int col = 0; col < width; ++col) {
        const volatile uint16_t *native = canvas + (PANEL_HEIGHT - 1 - x - col) * PANEL_WIDTH + y;
        for (int row = 0; row < height; ++row) {
            const uint16_t p = pixels[row * stride + col];
            if (native[row] != (NATIVE_SWAP_BYTES ? __builtin_bswap16(p) : p)) return false;
        }
    }
    return true;
}

static void guard_rows(uint16_t *canvas, const uint16_t *src, size_t stride,
                       int x, int y, int width, int height, bool first, const uint16_t *video)
{
    if (first || x != s_row_tail.x || width != s_row_tail.width || y != s_row_tail.next_y) {
        s_row_tail.bright = false;
        s_row_tail.dark_run = 0;
    }
    s_row_tail.x = x;
    s_row_tail.width = width;
    s_row_tail.next_y = y + height;
    if (width < 160) return;

    row_guard_stats_t *stats = &s_async.canvas_stats.rows;
    stats->checked += height;
    if (video) stats->video_rows += height;
    int bad = -1;
    // Eight sectors per logical row. Vary the position within each sector
    // across frames. Walk native pixels contiguously (up to one cache line)
    // while the source is still the LVGL/verified internal strip.
    for (int off = 0; off < height; off += 32) {
        uint8_t light[32] = {0};
        const int lines = LV_MIN(32, height - off);
        for (unsigned sample = 0; sample < 8; ++sample) {
            const unsigned phase = (s_async.published + sample * 5U) & 15U;
            const int col = (int)(((sample * 16U + phase) * (unsigned)width) >> 7);
            const volatile uint16_t *native =
                canvas + (PANEL_HEIGHT - 1 - x - col) * PANEL_WIDTH + y + off;
            const uint16_t *source = src + off * stride + col;
            for (int row = 0; row < lines; ++row) {
                const uint16_t p = source[row * stride];
                const uint16_t expected = NATIVE_SWAP_BYTES ? __builtin_bswap16(p) : p;
                if (native[row] != expected && bad < 0) bad = y + off + row;
                const uint16_t rgb = NATIVE_SWAP_BYTES ? p : __builtin_bswap16(p);
                // Bit 7: any channel >=16. Low bits count samples with a
                // channel >=32. A dark run is diagnostic only, never patched.
                if (rgb & 0xf79eU) light[row] |= 0x80U;
                if (rgb & 0xe71cU) ++light[row];
            }
        }
        for (int row = 0; row < lines; ++row) {
            if (!light[row]) {
                if (s_row_tail.bright) ++s_row_tail.dark_run;
                continue;
            }
            const bool bright = (light[row] & 0x7fU) >= 4;
            if (bright && s_row_tail.dark_run && s_row_tail.dark_run <= 8) {
                ++stats->dark;
                stats->last_dark_y = y + off + row - s_row_tail.dark_run;
            }
            s_row_tail.bright = bright;
            s_row_tail.dark_run = 0;
        }
    }
    if (bad < 0) return;
    ++stats->mismatch;
    stats->last_bad_y = bad;
    // Until publication the source is stable, and no sender can own canvas.
    // Direct video also retains the original decoded frame for this retry.
    const uint16_t *original = video ? video : src;
    hosino_lcd_copy_native_rgb565(canvas, original, stride, PANEL_WIDTH, PANEL_HEIGHT,
                                  x, y, width, height, NATIVE_SWAP_BYTES);
    if (verify_scalar_strip(canvas, original, stride, x, y, width, height)) ++stats->fixed;
}
#endif

static void compose(uint16_t *canvas, const lv_area_t *area, const uint16_t *pixels, size_t stride)
{
#ifdef HOSINO_TE_ASYNC
    const bool verified = s_verified_strip && (uintptr_t)pixels - (uintptr_t)s_verified_strip <
                                                  32U * PANEL_WIDTH * sizeof(uint16_t);
    copy_region(verified ? s_strip_copy_mode : s_copy_mode, canvas, pixels, stride, area->x1, area->y1,
                lv_area_get_width(area), lv_area_get_height(area));
    if (s_async.worker) {
        guard_rows(canvas, pixels, stride, area->x1, area->y1, lv_area_get_width(area),
                   lv_area_get_height(area), !s_presenter.dirty_valid, NULL);
    }
#else
    hosino_lcd_copy_native_rgb565(canvas, pixels, stride, PANEL_WIDTH, PANEL_HEIGHT,
                                  area->x1, area->y1, lv_area_get_width(area),
                                  lv_area_get_height(area), NATIVE_SWAP_BYTES);
#endif
}


static lv_area_t native_area(const lv_area_t *area)
{
    return (lv_area_t) {
        .x1 = area->y1,
        .y1 = PANEL_HEIGHT - 1 - area->x2,
        .x2 = area->y2,
        .y2 = PANEL_HEIGHT - 1 - area->x1,
    };
}

static void mark_dirty(const lv_area_t *native)
{
    if (!s_presenter.dirty_valid) {
        s_presenter.dirty = *native;
        s_presenter.dirty_valid = true;
    } else {
        add_area(&s_presenter.dirty, native);
    }
}

static int64_t wait_for_te(void)
{
    const int64_t started = esp_timer_get_time();
    const int64_t rise = s_presenter.wait_for_te();
    s_presenter.wait_us = esp_timer_get_time() - started;
    return rise;
}

static bool transfer(const uint16_t *canvas, lv_area_t area, const frame_profile_t *profile)
{
    if (s_presenter.resend_full) {
        area = s_full_area;
    }
    // CO5300 requires even window starts and odd window ends. Preserve that
    // alignment even if this LVGL invalidation came from outside the BSP rounder.
    area.x1 &= ~1;
    area.y1 &= ~1;
    area.x2 |= 1;
    area.y2 |= 1;

    const hosino_lcd_staging_window_t window = {
        .column_cmd = (QSPI_WRITE_COMMAND << 24) | (LCD_CMD_CASET << 8),
        .row_cmd = (QSPI_WRITE_COMMAND << 24) | (LCD_CMD_RASET << 8),
        .color_cmd = (QSPI_WRITE_COLOR << 24) | (LCD_CMD_RAMWR << 8),
        .x1 = area.x1,
        .y1 = area.y1,
        .x2 = area.x2,
        .y2 = area.y2,
        .pixels = canvas + area.y1 * PANEL_WIDTH + area.x1,
        .stride_bytes = PANEL_WIDTH * sizeof(uint16_t),
    };
    hosino_lcd_staging_timing_t timing;
    s_presenter.wait_us = 0;
    // Staging prepares the first stripe before TE and returns after the final
    // DMA drain. All stripes read the same completed LVGL update.
    const esp_err_t result = hosino_lcd_staging_present_window(
        s_presenter.io, &window, wait_for_te, &timing);
    const int64_t now = esp_timer_get_time();
    const uint32_t elapsed = timing.transfer_us;
    const bool synced = timing.edge_us != 0;
    const uint32_t edge_to_submit = synced && timing.first_submit_us ?
                                    (uint32_t)(timing.first_submit_us - timing.edge_us) : 0;
    const uint32_t edge_to_drain = synced && result == ESP_OK ?
                                   (uint32_t)(timing.drained_us - timing.edge_us) : 0;

    ++s_presenter.frames;
    s_presenter.synchronized += synced;
    if (synced && result == ESP_OK) {
        s_presenter.deadline_misses += hosino_te_gpio_crossed_edge(timing.edge_us, timing.drained_us);
        s_presenter.longest_edge_to_submit_us = LV_MAX(s_presenter.longest_edge_to_submit_us, edge_to_submit);
        s_presenter.longest_edge_to_drain_us = LV_MAX(s_presenter.longest_edge_to_drain_us, edge_to_drain);
    }
    s_presenter.longest_transfer_us = LV_MAX(s_presenter.longest_transfer_us, elapsed);
    const unsigned bytes = lv_area_get_width(&area) * lv_area_get_height(&area) * sizeof(uint16_t);
    if (synced && result == ESP_OK && bytes == PANEL_WIDTH * PANEL_HEIGHT * sizeof(uint16_t)) {
        ++s_presenter.full_synced;
        s_presenter.min_full_us = s_presenter.full_synced == 1 ? elapsed :
                                 LV_MIN(s_presenter.min_full_us, elapsed);
        s_presenter.max_full_us = LV_MAX(s_presenter.max_full_us, elapsed);
    }
    s_presenter.resend_full = result != ESP_OK;
    if (s_presenter.resend_full) {
        if (++s_presenter.failures == 1) {
            ESP_LOGE(TAG, "LCD transfer failed: %s", esp_err_to_name(result));
        }
    }
    if (s_presenter.stats_at_us == 0 || now >= s_presenter.stats_at_us) {
        ESP_LOGI(TAG, "frames=%" PRIu32 " synced=%" PRIu32 " unsynced=%" PRIu32
                      " errors=%" PRIu32 " over_period=%" PRIu32
                      " last=%" PRIu32 "us max=%" PRIu32 "us bytes=%u"
                      " compose=%" PRIu32 "us wait=%" PRIu32 "us"
                      " full_synced=%" PRIu32 " full_min=%" PRIu32 "us full_max=%" PRIu32 "us"
                      " snapshot=%" PRIu32 "us queue=%" PRIu32 "us"
                      " published=%" PRIu32 " coalesced=%" PRIu32 " repair_bytes=%" PRIu32
                      " edge_submit=%" PRIu32 "us edge_drain=%" PRIu32 "us"
                      " edge_submit_max=%" PRIu32 "us edge_drain_max=%" PRIu32 "us",
                 s_presenter.frames, s_presenter.synchronized,
                 s_presenter.frames - s_presenter.synchronized, s_presenter.failures,
                 s_presenter.deadline_misses, elapsed, s_presenter.longest_transfer_us,
                 bytes, profile->compose_us, s_presenter.wait_us, s_presenter.full_synced,
                 s_presenter.min_full_us, s_presenter.max_full_us, profile->snapshot_us,
                 profile->queue_us, profile->published, profile->coalesced, profile->repair_bytes,
                 edge_to_submit, edge_to_drain, s_presenter.longest_edge_to_submit_us,
                 s_presenter.longest_edge_to_drain_us);
#ifdef HOSINO_TE_ASYNC
        ESP_LOGI("lcd_canvas", "reused_latest=%" PRIu32 " preferred_other=%" PRIu32
                 " repaired_frames=%" PRIu32 " repair_total_bytes=%" PRIu64 " repair_max_us=%" PRIu32,
                 profile->canvas.reused_latest, profile->canvas.preferred_other,
                 profile->canvas.repaired_frames, profile->canvas.repair_total_bytes,
                 profile->canvas.repair_max_us);
        const row_guard_stats_t *rows = &profile->canvas.rows;
        ESP_LOGI("lcd_row_guard", "checked=%" PRIu32 " video=%" PRIu32 " mismatch=%" PRIu32
                 " fixed=%" PRIu32 " dark=%" PRIu32 " bad_y=%u dark_y=%u",
                 rows->checked, rows->video_rows, rows->mismatch, rows->fixed, rows->dark,
                 (unsigned)rows->last_bad_y, (unsigned)rows->last_dark_y);
#endif
        s_presenter.stats_at_us = now + STATS_PERIOD_US;
    }
    return result == ESP_OK;
}

#ifdef HOSINO_TE_ASYNC
static void mark_tiles(uint32_t *tiles, const lv_area_t *tile)
{
    const unsigned first_col = tile->x1 / 2U;
    const unsigned last_col = tile->x2 / 2U;
    const unsigned first_word = first_col / TILE_WORD_BITS;
    const unsigned last_word = last_col / TILE_WORD_BITS;
    const uint32_t first_mask = UINT32_MAX << (first_col % TILE_WORD_BITS);
    const uint32_t last_mask = UINT32_MAX >> (TILE_WORD_BITS - 1U - last_col % TILE_WORD_BITS);
    for (unsigned y = tile->y1 / 2U; y <= tile->y2 / 2U; ++y) {
        uint32_t *row = tiles + y * TILE_ROW_WORDS;
        if (first_word == last_word) {
            row[first_word] |= first_mask & last_mask;
        } else {
            row[first_word] |= first_mask;
            for (unsigned w = first_word + 1; w < last_word; ++w) {
                row[w] = UINT32_MAX;
            }
            row[last_word] |= last_mask;
        }
    }
}

static void accumulate_stale(snapshot_t *slot, const lv_area_t *damage)
{
    const unsigned first_word = damage->x1 / (2U * TILE_WORD_BITS);
    const unsigned last_word = damage->x2 / (2U * TILE_WORD_BITS);
    for (unsigned y = damage->y1 / 2U; y <= damage->y2 / 2U; ++y) {
        const unsigned row = y * TILE_ROW_WORDS;
        for (unsigned w = first_word; w <= last_word; ++w) {
            slot->stale_tiles[row + w] |= s_async.painted_tiles[row + w];
        }
    }
    if (slot->stale_valid) {
        add_area(&slot->stale, damage);
    } else {
        slot->stale = *damage;
        slot->stale_valid = true;
    }
}

static uint32_t repair_run(uint16_t *dst, const uint16_t *src,
                           unsigned row, unsigned first, unsigned end)
{
    if (end == first) {
        return 0;
    }
    const size_t row_bytes = (end - first) * 2U * sizeof(uint16_t);
    const size_t offset = (row * PANEL_WIDTH + first) * 2U;
    dst += offset;
    src += offset;
    if (first == 0 && end == TILE_COLS) {
        memcpy(dst, src, row_bytes * 2U);
    } else {
        memcpy(dst, src, row_bytes);
        memcpy(dst + PANEL_WIDTH, src + PANEL_WIDTH, row_bytes);
    }
    return row_bytes * 2U;
}

static void repair_frame(snapshot_t *slot)
{
    if (!slot->stale_valid) {
        return;
    }
    slot->stale_valid = false;

    // The producer advances latest only on publication. The worker may read
    // that completed frame at the same time, and neither task writes it.
    const uint16_t *latest = s_async.slots[s_async.latest].canvas;
    const unsigned first_word = slot->stale.x1 / (2U * TILE_WORD_BITS);
    const unsigned last_word = slot->stale.x2 / (2U * TILE_WORD_BITS);
    const int64_t started = esp_timer_get_time();
    for (unsigned y = slot->stale.y1 / 2U; y <= slot->stale.y2 / 2U; ++y) {
        const unsigned row = y * TILE_ROW_WORDS;
        unsigned run_first = 0;
        unsigned run_end = 0;
        for (unsigned w = first_word; w <= last_word; ++w) {
            const unsigned word_offset = w * TILE_WORD_BITS;
            uint32_t missing = slot->stale_tiles[row + w] & ~s_async.painted_tiles[row + w];
            slot->stale_tiles[row + w] = 0;
            while (missing != 0) {
                const unsigned bit = __builtin_ctz(missing);
                const uint32_t run = missing >> bit;
                const unsigned length = run == UINT32_MAX ? TILE_WORD_BITS : __builtin_ctz(~run);
                if (run_end != word_offset + bit) {
                    s_async.repair_bytes += repair_run(slot->canvas, latest, y, run_first, run_end);
                    run_first = word_offset + bit;
                }
                run_end = word_offset + bit + length;
                missing = bit + length == TILE_WORD_BITS ? 0 :
                          missing & (UINT32_MAX << (bit + length));
            }
        }
        s_async.repair_bytes += repair_run(slot->canvas, latest, y, run_first, run_end);
    }
    s_async.repair_us = esp_timer_get_time() - started;
}

// Called with s_snapshots_lock held. An idle latest canvas is already coherent.
// Otherwise each free canvas lacks the union of the updates since its last
// publication: the newest one's missing tiles are a subset of an older one's,
// even after excluding whatever tiles this frame will paint.
static int select_render_slot(void)
{
    const int latest = s_async.latest;
    if (latest >= 0 && latest != s_async.ready && latest != s_async.sending) {
        ++s_async.canvas_stats.reused_latest;
        return latest;
    }
    int first = -1;
    int newest = -1;
    for (int i = 0; i < PRESENT_FRAME_COUNT; ++i) {
        if (i == s_async.ready || i == s_async.sending) continue;
        if (first < 0) first = i;
        if (newest < 0 || s_async.slots[i].published_at_us > s_async.slots[newest].published_at_us) {
            newest = i;
        }
    }
    if (newest != first) ++s_async.canvas_stats.preferred_other;
    return newest;
}

static uint16_t *render_canvas(const lv_area_t *tile)
{
    if (s_async.rendering < 0) {
        // The worker reserves at most two distinct slots (ready and sending).
        portENTER_CRITICAL(&s_snapshots_lock);
        s_async.rendering = select_render_slot();
        portEXIT_CRITICAL(&s_snapshots_lock);
        memset(s_async.painted_tiles, 0, TILE_MAP_WORDS * sizeof(uint32_t));
        s_async.repair_us = 0;
        s_async.repair_bytes = 0;
    }
    snapshot_t *slot = &s_async.slots[s_async.rendering];
    if ((tile->x1 & 1) != 0 || (tile->y1 & 1) != 0 ||
        (tile->x2 & 1) == 0 || (tile->y2 & 1) == 0) {
        // The map can exclude only fully painted cells. Repair before the
        // first unaligned tile so a later copy cannot overwrite its pixels.
        repair_frame(slot);
    }
    mark_tiles(s_async.painted_tiles, tile);
    return slot->canvas;
}

static void publish(lv_area_t damage, uint32_t compose_us)
{
    const int selected = s_async.rendering;
    s_async.rendering = -1;
    snapshot_t *slot = &s_async.slots[selected];
    repair_frame(slot);
    const int64_t complete = esp_timer_get_time();
    if (s_async.repair_bytes != 0) {
        ++s_async.canvas_stats.repaired_frames;
        s_async.canvas_stats.repair_total_bytes += s_async.repair_bytes;
        s_async.canvas_stats.repair_max_us = LV_MAX(s_async.canvas_stats.repair_max_us, s_async.repair_us);
    }

    for (int i = 0; i < PRESENT_FRAME_COUNT; ++i) {
        if (i == selected) {
            continue;
        }
        accumulate_stale(&s_async.slots[i], &damage);
    }

    portENTER_CRITICAL(&s_snapshots_lock);
    if (s_async.ready >= 0) {
        // A READY frame that the worker did not claim will never reach the
        // panel. Its damage must be included in the newer snapshot's window.
        add_area(&damage, &s_async.slots[s_async.ready].damage);
        ++s_async.coalesced;
    }
    slot->damage = damage;
    slot->published_at_us = complete;
    slot->profile = (frame_profile_t) {
        .compose_us = compose_us,
        .snapshot_us = s_async.repair_us,
        .repair_bytes = s_async.repair_bytes,
        .published = ++s_async.published,
        .coalesced = s_async.coalesced,
        .canvas = s_async.canvas_stats,
    };
    s_async.latest = selected;
    s_async.ready = selected;
    portEXIT_CRITICAL(&s_snapshots_lock);
    xTaskNotifyGive(s_async.worker);
}

bool hosino_lcd_present_video_pixels(const lv_area_t *area, const uint16_t *pixels)
{
    if (!s_async.worker || !s_verified_strip || s_async.rendering >= 0 || s_presenter.dirty_valid) return false;
    const int width = lv_area_get_width(area);
    if (width < 8 || (width & 7) || ((uintptr_t)pixels & 15U)) return false;
    const lv_area_t native = native_area(area);
    // Exclude the aligned interior from snapshot repair before touching an
    // odd edge. Its neighbours in partially covered 2x2 cells must survive.
    lv_area_t interior = {
        (native.x1 + 1) & ~1, (native.y1 + 1) & ~1, (native.x2 - 1) | 1, (native.y2 - 1) | 1,
    };
    if (interior.x1 <= interior.x2 && interior.y1 <= interior.y2) render_canvas(&interior);
    uint16_t *dst = render_canvas(&native);
    const int64_t start = esp_timer_get_time();
    for (int y = area->y1; y <= area->y2;) {
        const int rows = LV_MIN(32 - (y & 31), area->y2 - y + 1);
        const size_t count = (size_t)width * rows;
        memcpy(s_verified_strip, pixels, count * sizeof(*pixels));
        copy_region(s_strip_copy_mode, dst, s_verified_strip, width, area->x1, y, width, rows);
        guard_rows(dst, s_verified_strip, width, area->x1, y, width, rows, y == area->y1, pixels);
        pixels += count;
        y += rows;
    }
    publish(native, (uint32_t)(esp_timer_get_time() - start));
    return true;
}

static void present_worker(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        for (;;) {
            portENTER_CRITICAL(&s_snapshots_lock);
            const int index = s_async.ready;
            if (index >= 0) {
                s_async.ready = -1;
                s_async.sending = index;
            }
            portEXIT_CRITICAL(&s_snapshots_lock);
            if (index < 0) {
                break;
            }

            const snapshot_t *slot = &s_async.slots[index];
            frame_profile_t profile = slot->profile;
            profile.queue_us = esp_timer_get_time() - slot->published_at_us;
            const bool sent = transfer(slot->canvas, slot->damage, &profile);
#if CONFIG_HOSINO_PERF_DEMO
            if (sent) {
                hosino_perf_overlay_te_presented(s_async.display);
            }
#else
            (void)sent;
#endif

            portENTER_CRITICAL(&s_snapshots_lock);
            s_async.sending = -1;
            portEXIT_CRITICAL(&s_snapshots_lock);
        }
    }
}

static void start_async(lv_display_t *display)
{
    uint32_t *tiles = heap_caps_aligned_calloc(64, TILE_MAP_WORDS * (PRESENT_FRAME_COUNT + 1),
                                              sizeof(uint32_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (tiles == NULL) {
        ESP_LOGW(TAG, "Async TE tile maps unavailable, using synchronous TE");
        return;
    }
    s_async.painted_tiles = tiles;
    for (size_t i = 0; i < PRESENT_FRAME_COUNT; ++i) {
        s_async.slots[i].stale_tiles = tiles + (i + 1) * TILE_MAP_WORDS;
    }
    s_async.slots[0].canvas = s_presenter.canvas;
    for (size_t i = 1; i < PRESENT_FRAME_COUNT; ++i) {
        s_async.slots[i].canvas = heap_caps_aligned_calloc(64, PANEL_WIDTH * PANEL_HEIGHT,
                                                          sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    s_async.display = display;
    if (s_async.slots[1].canvas != NULL && s_async.slots[2].canvas != NULL &&
        xTaskCreatePinnedToCoreWithCaps(present_worker, "lcd_te", PRESENT_WORKER_STACK_BYTES, NULL,
                                       PRESENT_WORKER_PRIORITY, &s_async.worker, APP_CPU_NUM,
                                       MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS) {
#if CONFIG_HOSINO_PERF_DEMO
        hosino_perf_overlay_set_te_presenter(display);
#endif
        ESP_LOGI(TAG, "Async TE worker ready: core=%d priority=%d direct canvases=3x%u tile_maps=%u tile=%d",
                 APP_CPU_NUM, PRESENT_WORKER_PRIORITY,
                 (unsigned)(PANEL_WIDTH * PANEL_HEIGHT * sizeof(uint16_t)),
                 (unsigned)(TILE_MAP_WORDS * (PRESENT_FRAME_COUNT + 1) * sizeof(uint32_t)),
                 HOSINO_LCD_TRANSPOSE_TILE);
        return;
    }
    s_async.worker = NULL;
    for (size_t i = 1; i < PRESENT_FRAME_COUNT; ++i) {
        heap_caps_free(s_async.slots[i].canvas);
        s_async.slots[i].canvas = NULL;
    }
    heap_caps_free(tiles);
    s_async.painted_tiles = NULL;
    ESP_LOGW(TAG, "Async TE worker or canvases unavailable, using synchronous TE");
}
#endif

bool hosino_lcd_te_present_async_active(void)
{
#ifdef HOSINO_TE_ASYNC
    return s_async.worker != NULL;
#else
    return false;
#endif
}

static void present(void)
{
    const bool dirty = s_presenter.dirty_valid;
    s_presenter.dirty_valid = false;
    const uint32_t compose_us = s_presenter.compose_us;
    s_presenter.compose_us = 0;
#ifdef HOSINO_TE_ASYNC
    if (s_async.worker != NULL) {
        if (dirty) {
            publish(s_presenter.dirty, compose_us);
        }
        return;
    }
#endif
    if (dirty || s_presenter.resend_full) {
        const frame_profile_t profile = {.compose_us = compose_us};
        transfer(s_presenter.canvas, s_presenter.dirty, &profile);
    }
}

static void flush(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    const lv_draw_buf_t *buf = lv_display_get_buf_active(display);
    if (buf != NULL && pixels != NULL && area->x1 >= 0 && area->y1 >= 0 &&
        area->x2 < PANEL_WIDTH && area->y2 < PANEL_HEIGHT &&
        area->x2 >= area->x1 && area->y2 >= area->y1 &&
        buf->header.stride >= (size_t)lv_area_get_width(area) * sizeof(uint16_t)) {
        const lv_area_t native = native_area(area);
        uint16_t *canvas = s_presenter.canvas;
#ifdef HOSINO_TE_ASYNC
        if (s_async.worker != NULL) {
            canvas = render_canvas(&native);
        }
#endif
        const int64_t started = esp_timer_get_time();
        compose(canvas, area, (const uint16_t *)pixels, buf->header.stride / sizeof(uint16_t));
        s_presenter.compose_us += esp_timer_get_time() - started;
        mark_dirty(&native);
    }
    if (lv_display_flush_is_last(display)) {
        present();
    }
    lv_display_flush_ready(display);
}

esp_err_t hosino_lcd_te_present_attach(lv_display_t *display, esp_lcd_panel_io_handle_t io,
                                     int64_t (*wait_for_te)(void))
{
    if (display == NULL || io == NULL || wait_for_te == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_presenter.io != NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (lv_display_get_horizontal_resolution(display) != PANEL_WIDTH ||
        lv_display_get_vertical_resolution(display) != PANEL_HEIGHT ||
        lv_display_get_rotation(display) != LV_DISPLAY_ROTATION_0 ||
        lv_display_get_offset_x(display) != 0 || lv_display_get_offset_y(display) != 0 ||
        lv_display_get_color_format(display) != LV_COLOR_FORMAT_RGB565) {
        return ESP_ERR_NOT_SUPPORTED;
    }

    hosino_lcd_staging_stats_t staging;
    hosino_lcd_staging_get_stats(&staging);
    if (staging.capacity < HOSINO_LCD_DEFAULT_STAGING_BYTES) {
        return ESP_ERR_INVALID_SIZE;
    }
    uint16_t *canvas = heap_caps_aligned_calloc(64, PANEL_WIDTH * PANEL_HEIGHT, sizeof(uint16_t),
                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (canvas == NULL) {
        return ESP_ERR_NO_MEM;
    }

    const uint8_t native = PANEL_MADCTL_NATIVE;
    esp_err_t result = write_param(io, LCD_CMD_MADCTL, &native, sizeof(native));
    if (result == ESP_OK) {
        // We acknowledge exactly one flush per LVGL tile. The stock SPI ISR
        // would acknowledge each native DMA submission as a separate LVGL flush.
        const esp_lcd_panel_io_callbacks_t callbacks = {0};
        result = esp_lcd_panel_io_register_event_callbacks(io, &callbacks, NULL);
    }
    if (result != ESP_OK) {
        const uint8_t bsp = PANEL_MADCTL_BSP;
        const esp_err_t restore = write_param(io, LCD_CMD_MADCTL, &bsp, sizeof(bsp));
        if (restore != ESP_OK) {
            ESP_LOGE(TAG, "Could not restore BSP MADCTL: %s", esp_err_to_name(restore));
        }
        heap_caps_free(canvas);
        return result;
    }

    s_presenter.io = io;
    s_presenter.wait_for_te = wait_for_te;
    s_presenter.canvas = canvas;
    s_presenter.resend_full = true;
#ifdef HOSINO_TE_ASYNC
    start_async(display);
    if (s_async.worker != NULL) {
        select_native_copy();
        const size_t draw_bytes = 32U * PANEL_WIDTH * sizeof(uint16_t);
        const lv_draw_buf_t *original = lv_display_get_buf_active(display);
        if (original != NULL &&
            original->data_size == HOSINO_LCD_DRAW_ROWS * PANEL_WIDTH * sizeof(uint16_t) &&
            lv_display_is_double_buffered(display) &&
            lv_draw_buf_width_to_stride(PANEL_WIDTH, LV_COLOR_FORMAT_RGB565) ==
                PANEL_WIDTH * sizeof(uint16_t)) {
            uint8_t *draw = hosino_lcd_staging_take_draw_tail(io, draw_bytes);
            if (draw != NULL) {
                // The adapter retains ownership of its original PSRAM buffers
                // for teardown and its optional dummy-draw restoration.
                lv_display_set_buffers(display, draw, NULL, draw_bytes, LV_DISPLAY_RENDER_MODE_PARTIAL);
                const bool verified = select_internal_strip_copy((uint16_t *)draw, draw_bytes, COPY_VERTICAL);
                ESP_LOGI(TAG, "Internal strip copy vertical verified=%d", verified);
                if (verified) hosino_lcd_video_init(display);
                hosino_lcd_staging_get_stats(&staging);
                ESP_LOGI(TAG, "LVGL internal draw rows=32 count=1, DMA prefix=%u",
                         (unsigned)staging.capacity);
            }
        }
    }
#endif
    lv_display_set_flush_wait_cb(display, NULL);
    lv_display_set_flush_cb(display, flush);
    lv_obj_invalidate(lv_display_get_screen_active(display));
    ESP_LOGI(TAG, "CO5300 native-order TE presentation enabled, PSRAM canvas=%u, DMA staging=%u",
             (unsigned)(PANEL_WIDTH * PANEL_HEIGHT * sizeof(uint16_t)), (unsigned)staging.capacity);
    return ESP_OK;
}
