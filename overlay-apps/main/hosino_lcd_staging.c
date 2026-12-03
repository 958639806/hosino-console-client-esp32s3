// SPDX-License-Identifier: Apache-2.0
/* Fixed color staging for the ESP32-S3/CO5300 480x480 partial pipeline.
 *
 * IDF 5.5.5 esp_lcd_panel_io_spi.c:208-262 explicitly supports
 * tx_param(io, -1, NULL, 0): acquire bus, reap all queued transactions, send
 * neither command nor data, release bus. A slot must be idle before memcpy.
 * The ordinary adapter path still uses the whole allocation for each flush.
 * Synchronized presentation alternates two slots so the CPU can fill one
 * while SPI DMA reads the other.
 *
 * IDF splits large transfers and invokes the original last-chunk callback.
 * This module leaves LVGL flush completion to the caller or adapter.
 */
#include "sdkconfig.h"
#include "hosino_lcd_staging.h"

#include <string.h>
#include "driver/spi_master.h"
#include "esp_private/esp_cache_private.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#include "freertos/semphr.h"

#if !CONFIG_IDF_TARGET_ESP32S3
#error "Fixed LCD staging was audited for ESP32-S3 only"
#endif

static const char *TAG = "lcd_staging";
static esp_lcd_panel_io_handle_t s_io;
static uint8_t *s_buffer;
#ifdef HOSINO_TE_ASYNC
static bool s_queue_fault, s_wire_profile;
spi_device_handle_t hosino_lcd_spi_device(void);
void *hosino_lcd_spi_owner(void);
void hosino_lcd_spi_profile(bool ok);
void hosino_lcd_spi_profile(bool ok) { s_wire_profile = ok; }
static size_t s_raw_color_max;
#endif
static StaticSemaphore_t s_mutex_storage;
static SemaphoreHandle_t s_mutex;
static hosino_lcd_staging_stats_t s_stats;

esp_err_t __real_esp_lcd_panel_io_tx_color(esp_lcd_panel_io_handle_t io,
                                         int lcd_cmd, const void *color,
                                         size_t color_size);

#ifdef HOSINO_TE_ASYNC
static portMUX_TYPE s_stats_lock = portMUX_INITIALIZER_UNLOCKED;
static hosino_lcd_staging_stats_t s_completed_stats;

esp_err_t __real_esp_lcd_panel_io_tx_param(esp_lcd_panel_io_handle_t io, int lcd_cmd,
                                          const void *param, size_t param_size);

#define LCD_TX_PARAM_RAW __real_esp_lcd_panel_io_tx_param

esp_err_t __wrap_esp_lcd_panel_io_tx_param(esp_lcd_panel_io_handle_t io, int lcd_cmd,
                                          const void *param, size_t param_size)
{
    if (io == NULL || io != s_io) return LCD_TX_PARAM_RAW(io, lcd_cmd, param, param_size);
    // Brightness/backlight and other panel commands must not interrupt a
    // worker's pixel window. The worker does not need the GUI lock.
    if (xSemaphoreTake(s_mutex, portMAX_DELAY) != pdTRUE) return ESP_ERR_INVALID_STATE;
    const esp_err_t result =
        s_queue_fault ? ESP_ERR_INVALID_STATE : LCD_TX_PARAM_RAW(io, lcd_cmd, param, param_size);
    xSemaphoreGive(s_mutex);
    return result;
}
#else
#define LCD_TX_PARAM_RAW esp_lcd_panel_io_tx_param
#endif

static void publish_stats(void)
{
#ifdef HOSINO_TE_ASYNC
    // GUI health reporting reads the last completed batch without waiting
    // for the worker's TE edge or transfers.
    portENTER_CRITICAL(&s_stats_lock);
    s_completed_stats = s_stats;
    portEXIT_CRITICAL(&s_stats_lock);
#endif
}

static esp_err_t drain_pending(esp_lcd_panel_io_handle_t io)
{
#ifdef HOSINO_TE_ASYNC
    if (s_queue_fault)
        return ESP_ERR_INVALID_STATE;
#endif
    const esp_err_t result = LCD_TX_PARAM_RAW(io, -1, NULL, 0);
    if (result != ESP_OK) {
        s_stats.drain_failures++;
        ESP_LOGE(TAG, "Color drain failed: %s", esp_err_to_name(result));
    }
    return result;
}

#ifdef HOSINO_TE_ASYNC
void *hosino_lcd_staging_take_draw_tail(esp_lcd_panel_io_handle_t io, size_t bytes)
{
    // Called once during display registration, before LVGL can queue any pixels.
    // The original API can still accept a whole legacy raw color transfer.
    if (io != s_io || !s_mutex || s_raw_color_max || !s_wire_profile || !hosino_lcd_spi_device() || !bytes ||
        bytes > 32U * 960U)
        return NULL;
    if (xSemaphoreTake(s_mutex, portMAX_DELAY) != pdTRUE)
        return NULL;
    void *tail = NULL;
    if (!s_raw_color_max && s_stats.capacity == HOSINO_LCD_DEFAULT_STAGING_BYTES) {
        const uintptr_t base = (uintptr_t)s_buffer;
        const uintptr_t begin = (base + s_stats.capacity - bytes) & ~(uintptr_t)63U;
        const size_t dma = begin - base;
        if (begin >= base && dma >= 4U * 960U && dma + bytes <= s_stats.capacity &&
            drain_pending(io) == ESP_OK) {
            s_raw_color_max = s_stats.capacity;
            s_stats.capacity = dma;
            publish_stats();
            tail = (void *)begin;
        }
    }
    xSemaphoreGive(s_mutex);
    return tail;
}
#endif

static esp_err_t submit_color(esp_lcd_panel_io_handle_t io, int lcd_cmd,
                              const void *color, size_t color_size)
{
    const esp_err_t result = __real_esp_lcd_panel_io_tx_color(io, lcd_cmd, color, color_size);
    if (result == ESP_OK) {
        s_stats.submitted_calls++;
        if (s_stats.submitted_calls == 1) {
            ESP_LOGI(TAG, "First color submission through fixed staging: %u bytes, command=0x%08x",
                     (unsigned)color_size, (unsigned)lcd_cmd);
        }
    } else {
        s_stats.submit_failures++;
        ESP_LOGE(TAG, "Staged color submission failed: %s", esp_err_to_name(result));
    }
    return result;
}

esp_err_t hosino_lcd_staging_attach(esp_lcd_panel_io_handle_t io, size_t capacity)
{
    if (io == NULL || (capacity != HOSINO_LCD_STAGING_BYTES && capacity != HOSINO_LCD_DEFAULT_STAGING_BYTES)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_io != NULL) {
        return s_io == io && s_stats.capacity == capacity ? ESP_OK : ESP_ERR_INVALID_STATE;
    }

    size_t max_transaction = 0;
    esp_err_t result = spi_bus_get_max_transaction_len(SPI2_HOST, &max_transaction);
    if (result != ESP_OK) return result;
    // Internal SRAM on S3 is uncached. IDF therefore only requires aligned
    // starting addresses, not 4/64-byte color lengths: a 2-byte pixel is valid.
    size_t cache_alignment = 0;
    result = esp_cache_get_alignment(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL, &cache_alignment);
    if (result != ESP_OK) return result;
    // The buffer base is 64-byte aligned; 4-byte-aligned chunk boundaries
    // suffice for internal DMA too (e.g. a smaller bus maximum of 4092).
    if (cache_alignment > 1 || max_transaction == 0 || (max_transaction % 4) != 0) {
        ESP_LOGE(TAG, "Unexpected SPI DMA constraints: cache=%u max_chunk=%u",
                 (unsigned)cache_alignment, (unsigned)max_transaction);
        return ESP_ERR_NOT_SUPPORTED;
    }

    uint8_t *buffer = heap_caps_aligned_alloc(
        64, capacity, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
    if (buffer == NULL) {
        ESP_LOGE(TAG, "Cannot reserve %u-byte fixed DMA buffer; largest=%u free=%u",
                 (unsigned)capacity,
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
        return ESP_ERR_NO_MEM;
    }
    if (!esp_ptr_internal(buffer) || !esp_ptr_dma_capable(buffer) || ((uintptr_t)buffer % 64) != 0) {
        heap_caps_free(buffer);
        return ESP_ERR_INVALID_STATE;
    }
    // Static mutex storage avoids another general-heap allocation. It guards
    // staging reuse and serializes external commands with an async worker.
    s_mutex = xSemaphoreCreateMutexStatic(&s_mutex_storage);
    if (s_mutex == NULL) {
        heap_caps_free(buffer);
        return ESP_ERR_NO_MEM;
    }
    s_buffer = buffer;
    s_stats.capacity = capacity;
    s_stats.max_transaction_bytes = max_transaction;
    s_io = io;
    publish_stats();
    ESP_LOGI(TAG, "Fixed internal DMA staging ready: %u bytes @%p, chunk=%u, cache_align=%u",
             (unsigned)capacity, buffer, (unsigned)max_transaction, (unsigned)cache_alignment);
    return ESP_OK;
}

#ifdef HOSINO_TE_ASYNC
/* A large public tx_color() call still passes its real command and final
 * descriptor through esp_lcd 5.5.5. That driver asserts CS, sends the
 * command if present, then calls spi_device_queue_trans() under its bus lock.
 * At that exact point stream additional data pieces with CS held before
 * letting its own final descriptor release CS and call on_color_trans_done.
 * s_mutex excludes address/brightness/pixel writers for this display.
 */
static struct {
    const uint8_t *source;
    size_t length;
    size_t chunk;
    size_t last;
    bool entered;
} s_public_write;

static esp_err_t finish_failed_write(spi_device_handle_t dev, esp_err_t original_error)
{
    // cs_keep_active=0 with no command/address/data clocks terminates the
    // incomplete CS interval. IDF 5.5.5 accepts an empty TX-only transaction.
    spi_transaction_t end = {.user = hosino_lcd_spi_owner()};
    if (spi_device_polling_transmit(dev, &end) != ESP_OK)
        s_queue_fault = true;
    return original_error;
}

esp_err_t __real_spi_device_queue_trans(spi_device_handle_t, spi_transaction_t *, TickType_t);
esp_err_t __wrap_spi_device_queue_trans(spi_device_handle_t dev, spi_transaction_t *transaction,
                                        TickType_t ticks_to_wait)
{
    if (dev != hosino_lcd_spi_device() || !s_public_write.source) {
        return __real_spi_device_queue_trans(dev, transaction, ticks_to_wait);
    }
    // All sources/callers except this native data submission are delegated.
    // tx_color only ever queues data; it uses polling for its optional command.
    if (s_public_write.entered || !transaction || transaction->tx_buffer != s_buffer ||
        transaction->length != s_public_write.last * 8U || transaction->flags != SPI_TRANS_MODE_QIO ||
        transaction->user == hosino_lcd_spi_owner()) {
        return finish_failed_write(dev, ESP_ERR_INVALID_STATE);
    }
    s_public_write.entered = true;
    spi_transaction_t prefix = {
        .flags = SPI_TRANS_MODE_QIO | SPI_TRANS_CS_KEEP_ACTIVE | SPI_TRANS_DMA_BUFFER_ALIGN_MANUAL,
        .length = s_public_write.chunk * 8U,
        .tx_buffer = s_buffer,
        .user = hosino_lcd_spi_owner(),
    };
    size_t offset = 0;
    const size_t prefix_len = s_public_write.length - s_public_write.last;
    while (offset < prefix_len) {
        memmove(s_buffer, s_public_write.source + offset, s_public_write.chunk);
        s_stats.copied_bytes += s_public_write.chunk;
        const esp_err_t err = spi_device_polling_transmit(dev, &prefix);
        if (err != ESP_OK)
            return finish_failed_write(dev, err);
        offset += s_public_write.chunk;
    }
    memmove(s_buffer, s_public_write.source + offset, s_public_write.last);
    s_stats.copied_bytes += s_public_write.last;
    transaction->flags |= SPI_TRANS_DMA_BUFFER_ALIGN_MANUAL;
    const esp_err_t last = __real_spi_device_queue_trans(dev, transaction, ticks_to_wait);
    return last == ESP_OK ? ESP_OK : finish_failed_write(dev, last);
}

static esp_err_t submit_large_color(esp_lcd_panel_io_handle_t io, int command, const void *color,
                                    size_t bytes)
{
    size_t chunk = s_stats.capacity;
    if (chunk > s_stats.max_transaction_bytes)
        chunk = s_stats.max_transaction_bytes;
    chunk &= ~(size_t)3;
    if (!chunk || !color || bytes <= chunk || s_public_write.source)
        return ESP_ERR_INVALID_STATE;
    s_public_write.chunk = chunk;
    s_public_write.length = bytes;
    s_public_write.last = 1U + (bytes - 1U) % chunk;
    s_public_write.entered = false;
    s_public_write.source = color;
    esp_err_t err = submit_color(io, command, s_buffer, s_public_write.last);
    if (err == ESP_OK && !s_public_write.entered)
        err = ESP_ERR_INVALID_STATE;
    s_public_write.source = NULL;
    return err;
}

#endif

esp_err_t __wrap_esp_lcd_panel_io_tx_color(esp_lcd_panel_io_handle_t io,
                                         int lcd_cmd, const void *color,
                                         size_t color_size)
{
    if (io == NULL || io != s_io) {
        return __real_esp_lcd_panel_io_tx_color(io, lcd_cmd, color, color_size);
    }
    if (xSemaphoreTake(s_mutex, portMAX_DELAY) != pdTRUE) return ESP_ERR_INVALID_STATE;
    s_stats.color_calls++;
    esp_err_t result;
    size_t max_payload = s_stats.capacity;

#ifdef HOSINO_TE_ASYNC
    if (s_raw_color_max)
        max_payload = s_raw_color_max;
#endif
    if ((color == NULL && color_size != 0) || color_size > max_payload) {
        s_stats.rejected_calls++;
        ESP_LOGE(TAG, "Reject color payload: ptr=%p bytes=%u capacity=%u", color, (unsigned)color_size,
                 (unsigned)max_payload);
        result = color_size > max_payload ? ESP_ERR_INVALID_SIZE : ESP_ERR_INVALID_ARG;
        goto done;
    }

    // No SPI wire traffic for -1/NULL/0. Returning successfully proves that
    // all old descriptors, including ones from a partial failure, are reaped.
    result = drain_pending(io);
    if (result != ESP_OK) goto done;
#ifdef HOSINO_TE_ASYNC
    if (color_size > s_stats.capacity) {
        result = submit_large_color(io, lcd_cmd, color, color_size);
        goto done;
    }
#endif
    if (color_size != 0) {
        memcpy(s_buffer, color, color_size);
        s_stats.copied_bytes += color_size;
    }
    result = submit_color(io, lcd_cmd, color_size != 0 ? s_buffer : color, color_size);
done:
    publish_stats();
    xSemaphoreGive(s_mutex);
    return result;
}

static esp_err_t write_range(esp_lcd_panel_io_handle_t io, int command,
                             unsigned first, unsigned last)
{
    const uint8_t range[] = {first >> 8, first & 0xFF, last >> 8, last & 0xFF};
    const esp_err_t result = LCD_TX_PARAM_RAW(io, command, range, sizeof(range));
    if (result != ESP_OK) s_stats.submit_failures++;
    return result;
}

static void pack_stripe(uint8_t *slot, const hosino_lcd_staging_window_t *window,
                        size_t row_offset, size_t row_bytes, size_t rows)
{
    const uint8_t *source = (const uint8_t *)window->pixels + row_offset * window->stride_bytes;
    const size_t size = row_bytes * rows;
    if (window->stride_bytes == row_bytes) {
        memcpy(slot, source, size);
    } else {
        for (size_t row = 0; row < rows; ++row) {
            memcpy(slot + row * row_bytes, source + row * window->stride_bytes, row_bytes);
        }
    }
    s_stats.copied_bytes += size;
}

#ifdef HOSINO_TE_ASYNC
static spi_transaction_ext_t s_row_transfers[2], s_color_transfers[2];
typedef struct {
    spi_device_handle_t dev;
    spi_transaction_t *pending[3];
    unsigned count;
} display_queue_t;

static esp_err_t retire_transfer(display_queue_t *q)
{
    spi_transaction_t *done = NULL;
    esp_err_t err;
    do {
        err = spi_device_get_trans_result(q->dev, &done, portMAX_DELAY);
    } while (err == ESP_ERR_TIMEOUT);
    // IDF 5.5.5 returns the *retired* descriptor even for DMA RX/TX_FAIL.
    // Any other missing/wrong descriptor leaves slot ownership unknown.
    if (!q->count || done != q->pending[0]) {
        s_queue_fault = true;
        s_stats.drain_failures++;
        return ESP_ERR_INVALID_STATE;
    }
    q->pending[0] = q->pending[1];
    q->pending[1] = q->pending[2];
    --q->count;
    if (err != ESP_OK)
        s_stats.drain_failures++;
    return err;
}
static esp_err_t queue_transfer(display_queue_t *q, spi_transaction_ext_t *t)
{
    if (q->count == 3) {
        const esp_err_t retired = retire_transfer(q);
        if (retired != ESP_OK)
            return retired;
    }
    const esp_err_t err = spi_device_queue_trans(q->dev, &t->base, portMAX_DELAY);
    if (err == ESP_OK)
        q->pending[q->count++] = &t->base;
    else
        s_stats.submit_failures++;
    return err;
}
static bool owns_transfer(const display_queue_t *q, const spi_transaction_t *t)
{
    for (unsigned k = 0; k < q->count; ++k)
        if (q->pending[k] == t)
            return true;
    return false;
}
static void init_window_command(spi_transaction_ext_t *t, int command)
{
    memset(t, 0, sizeof(*t));
    t->base.user = hosino_lcd_spi_owner();
    // IDF must reject a bad DMA pointer rather than allocate a bounce buffer.
    // Even row count, RGB565 and word-aligned slab slots keep lengths aligned.
    t->base.flags = SPI_TRANS_VARIABLE_CMD | SPI_TRANS_VARIABLE_ADDR | SPI_TRANS_VARIABLE_DUMMY |
                    SPI_TRANS_DMA_BUFFER_ALIGN_MANUAL;
    t->command_bits = 8;
    t->address_bits = 24;
    t->dummy_bits = 0;
    t->base.cmd = ((uint32_t)command) >> 24;
    t->base.addr = ((uint32_t)command) & 0xFFFFFFU;
}
static esp_err_t present_queued(const hosino_lcd_staging_window_t *w, size_t row_bytes, size_t row_count,
                                size_t rows_per_stripe, size_t slot_bytes, int64_t (*wait_for_te)(void),
                                hosino_lcd_staging_timing_t *timing)
{
    display_queue_t q = {.dev = hosino_lcd_spi_device()};
    esp_err_t err = spi_device_acquire_bus(q.dev, portMAX_DELAY);
    if (err != ESP_OK)
        return err;
    const int64_t edge = wait_for_te();
    const int64_t start = esp_timer_get_time();
    unsigned i = 0;
    for (size_t off = 0; off < row_count;) {
        size_t rows = row_count - off;
        if (rows > rows_per_stripe)
            rows = rows_per_stripe;
        const unsigned k = i & 1;
        uint8_t *slot = s_buffer + k * slot_bytes;
        while (owns_transfer(&q, &s_color_transfers[k].base) || owns_transfer(&q, &s_row_transfers[k].base)) {
            err = retire_transfer(&q);
            if (err != ESP_OK)
                break;
        }
        if (err != ESP_OK)
            break;
        if (off) {
            pack_stripe(slot, w, off, row_bytes, rows);
            init_window_command(&s_row_transfers[k], w->row_cmd);
            s_row_transfers[k].base.flags |= SPI_TRANS_USE_TXDATA;
            s_row_transfers[k].base.length = 32;
            unsigned first = w->y1 + off, last = first + rows - 1;
            uint8_t *b = s_row_transfers[k].base.tx_data;
            b[0] = first >> 8;
            b[1] = first;
            b[2] = last >> 8;
            b[3] = last;
            err = queue_transfer(&q, &s_row_transfers[k]);
            if (err != ESP_OK)
                break;
        }
        init_window_command(&s_color_transfers[k], w->color_cmd);
        s_color_transfers[k].base.flags |= SPI_TRANS_MODE_QIO;
        s_color_transfers[k].base.length = row_bytes * rows * 8;
        s_color_transfers[k].base.tx_buffer = slot;
        s_stats.color_calls++;
        const int64_t entry = off ? 0 : esp_timer_get_time();
        err = queue_transfer(&q, &s_color_transfers[k]);
        if (err != ESP_OK)
            break;
        if (!off && timing)
            timing->first_submit_us = entry;
        s_stats.submitted_calls++;
        off += rows;
        ++i;
    }
    while (q.count && !s_queue_fault) {
        const esp_err_t retired = retire_transfer(&q);
        if (err == ESP_OK)
            err = retired;
    }
    const int64_t finish = esp_timer_get_time();
    // A lost result is a driver contract fault. Isolate this display for the
    // rest of the boot. Never release its private bus/slab into other users.
    if (!s_queue_fault)
        spi_device_release_bus(q.dev);
    if (timing) {
        timing->edge_us = edge;
        timing->transfer_us = (uint32_t)(finish - start);
        if (err == ESP_OK)
            timing->drained_us = finish;
    }
    return err;
}

#endif

esp_err_t hosino_lcd_staging_present_window(esp_lcd_panel_io_handle_t io,
                                          const hosino_lcd_staging_window_t *window,
                                          int64_t (*wait_for_te)(void),
                                          hosino_lcd_staging_timing_t *timing)
{
    if (timing != NULL) *timing = (hosino_lcd_staging_timing_t){0};
    if (io == NULL || window == NULL || window->pixels == NULL || wait_for_te == NULL ||
        window->column_cmd < 0 || window->row_cmd < 0 || window->color_cmd < 0 ||
        window->x1 > window->x2 || window->y1 > window->y2 ||
        window->x2 > UINT16_MAX || window->y2 > UINT16_MAX ||
        (window->y1 & 1U) != 0 || (window->y2 & 1U) == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (io != s_io) return ESP_ERR_INVALID_STATE;

    const size_t row_bytes = (window->x2 - window->x1 + 1U) * sizeof(uint16_t);
    const size_t row_count = window->y2 - window->y1 + 1U;
    if (window->stride_bytes < row_bytes ||
        window->stride_bytes > (SIZE_MAX - row_bytes) / (row_count - 1U)) {
        return ESP_ERR_INVALID_SIZE;
    }

    if (xSemaphoreTake(s_mutex, portMAX_DELAY) != pdTRUE)
        return ESP_ERR_INVALID_STATE;
    size_t slot_bytes = s_stats.capacity / 2U;
    if (slot_bytes > HOSINO_LCD_DEFAULT_STAGING_BYTES / 2U) {
        slot_bytes = HOSINO_LCD_DEFAULT_STAGING_BYTES / 2U;
    }
    slot_bytes &= ~(size_t)3U; // Both DMA start addresses must be word aligned.
    const size_t rows_per_stripe = (slot_bytes / row_bytes) & ~(size_t)1U;
    if (rows_per_stripe == 0) {
        xSemaphoreGive(s_mutex);
        return ESP_ERR_INVALID_SIZE;
    }

    esp_err_t result = drain_pending(io);
    if (result != ESP_OK) {
        publish_stats();
        xSemaphoreGive(s_mutex);
        return result;
    }

    size_t stripe_rows = row_count < rows_per_stripe ? row_count : rows_per_stripe;
    uint8_t *slot = s_buffer;
    pack_stripe(slot, window, 0, row_bytes, stripe_rows);
    // Address commands do not modify GRAM. Prepare them under the I/O lock
    // so the first panel write following the TE wakeup is pixel data.
    result = write_range(io, window->column_cmd, window->x1, window->x2);
    if (result == ESP_OK) {
        result = write_range(io, window->row_cmd, window->y1, window->y1 + stripe_rows - 1U);
    }
    if (result != ESP_OK) {
        publish_stats();
        xSemaphoreGive(s_mutex);
        return result;
    }
#ifdef HOSINO_TE_ASYNC
    if (s_wire_profile && hosino_lcd_spi_device() && window->column_cmd == 0x02002a00 &&
        window->row_cmd == 0x02002b00 && window->color_cmd == 0x32002c00 &&
        row_bytes * stripe_rows <= s_stats.max_transaction_bytes) {
        result =
            present_queued(window, row_bytes, row_count, rows_per_stripe, slot_bytes, wait_for_te, timing);
        publish_stats();
        xSemaphoreGive(s_mutex);
        return result;
    }
#endif
    const int64_t edge_us = wait_for_te();
    const int64_t start_us = esp_timer_get_time();
    for (size_t row_offset = 0; result == ESP_OK;) {
        s_stats.color_calls++;
        const int64_t first_entry = row_offset == 0 ? esp_timer_get_time() : 0;
        result = submit_color(io, window->color_cmd, slot, row_bytes * stripe_rows);
        if (row_offset == 0 && timing != NULL && result == ESP_OK) {
            timing->first_submit_us = first_entry;
        }

        row_offset += stripe_rows;
        if (result != ESP_OK || row_offset == row_count) break;
        slot = slot == s_buffer ? s_buffer + slot_bytes : s_buffer;
        const size_t remaining = row_count - row_offset;
        stripe_rows = remaining < rows_per_stripe ? remaining : rows_per_stripe;
        pack_stripe(slot, window, row_offset, row_bytes, stripe_rows);
        // Polling RASET drains the previous stripe, releasing its slot.
        const unsigned first = window->y1 + row_offset;
        result = write_range(io, window->row_cmd, first, first + stripe_rows - 1U);
    }

    // Also drain after a failed color submission, which may have started DMA.
    const esp_err_t drain = drain_pending(io);
    const int64_t finish_us = esp_timer_get_time();
    if (timing != NULL) {
        timing->edge_us = edge_us;
        timing->transfer_us = (uint32_t)(finish_us - start_us);
        if (drain == ESP_OK) timing->drained_us = finish_us;
    }
    publish_stats();
    xSemaphoreGive(s_mutex);
    return result == ESP_OK ? drain : result;
}

void hosino_lcd_staging_get_stats(hosino_lcd_staging_stats_t *stats)
{
    if (stats == NULL) return;
#ifdef HOSINO_TE_ASYNC
    portENTER_CRITICAL(&s_stats_lock);
    *stats = s_completed_stats;
    portEXIT_CRITICAL(&s_stats_lock);
#else
    if (s_mutex == NULL) { memset(stats, 0, sizeof(*stats)); return; }
    if (xSemaphoreTake(s_mutex, portMAX_DELAY) == pdTRUE) {
        *stats = s_stats;
        xSemaphoreGive(s_mutex);
    }
#endif
}
