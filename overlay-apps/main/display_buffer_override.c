/* Keep LCD DMA staging and the LVGL display configuration in one place. */
#include "sdkconfig.h"

#if CONFIG_HOSINO_DISPLAY_BUFFERED

#include "driver/spi_master.h"
#ifdef HOSINO_TE_ASYNC
#include "bsp/esp-bsp.h"
#endif
#include "esp_heap_caps.h"
#include "esp_lcd_io_spi.h"
#include "esp_log.h"
#include "esp_lv_adapter.h"
#include "esp_psram.h"
#include "hosino_lcd_staging.h"
#ifdef HOSINO_TE_SYNC
#include "hosino_lcd_te_present.h"
#endif
#if defined(HOSINO_TE_SYNC) || defined(HOSINO_TE_STOCK_SINGLE)
#include "hosino_te_gpio_probe.h"
#endif
#ifdef HOSINO_TE_STOCK_SINGLE
#include <inttypes.h>

#include "esp_memory_utils.h"
#include "esp_timer.h"
#endif
#ifdef HOSINO_CO5300_SCANLINE_PROBE
#include "hosino_co5300_scanline.h"
#endif
#if CONFIG_HOSINO_DISPLAY_CORNERS
#include "hosino_corner_clip.h"
#endif

static const char *TAG = "lcd_buffered";
static esp_lcd_panel_io_handle_t s_display_io;
#ifdef HOSINO_TE_STOCK_SINGLE
static const unsigned s_buffer_rows = 50U;
static const char *STOCK_TE_TAG = "lcd_te_stock";
static struct {
    bool first_tile;
    uint32_t starts;
    uint32_t matched;
    uint32_t tiles;
    int64_t wait_us;
    int64_t next_report_us;
} s_stock_te;

static void stock_te_event(lv_event_t *event)
{
    const lv_event_code_t code = lv_event_get_code(event);
    if (code == LV_EVENT_REFR_START) {
        s_stock_te.first_tile = true;
        return;
    }

    if (code == LV_EVENT_FLUSH_START) {
        ++s_stock_te.tiles;
        if (s_stock_te.first_tile) {
            s_stock_te.first_tile = false;
            ++s_stock_te.starts;
            // LVGL's single-buffer DMA wait and drawing have finished. The
            // stock callback is about to submit the first tile of this refresh.
            const int64_t start_us = esp_timer_get_time();
            s_stock_te.matched += hosino_te_gpio_wait_for_edge() != 0;
            s_stock_te.wait_us = esp_timer_get_time() - start_us;
        }
        return;
    }

    // REFR_READY follows the last submission. Logging here leaves the first
    // tile's timing after the TE edge untouched.
    const int64_t now = esp_timer_get_time();
    if (!s_stock_te.first_tile && now >= s_stock_te.next_report_us) {
        ESP_LOGI(STOCK_TE_TAG, "starts=%" PRIu32 " matched=%" PRIu32 " unmatched=%" PRIu32
                              " tiles=%" PRIu32 " wait_us=%" PRId64,
                 s_stock_te.starts, s_stock_te.matched, s_stock_te.starts - s_stock_te.matched,
                 s_stock_te.tiles, s_stock_te.wait_us);
        s_stock_te.next_report_us = now + 5000000;
    }
}

static esp_err_t stock_te_attach(lv_display_t *display)
{
    const lv_draw_buf_t *draw = lv_display_get_buf_active(display);
    if (draw == NULL || draw->data == NULL || lv_display_is_double_buffered(display)) {
        return ESP_ERR_INVALID_STATE;
    }

    const uint32_t original_events = lv_display_get_event_count(display);
    lv_display_add_event_cb(display, stock_te_event, LV_EVENT_REFR_START, NULL);
    lv_display_add_event_cb(display, stock_te_event, LV_EVENT_FLUSH_START, NULL);
    lv_display_add_event_cb(display, stock_te_event, LV_EVENT_REFR_READY, NULL);
    const uint32_t registered = lv_display_get_event_count(display);
    const esp_err_t result = registered == original_events + 3 ?
                             hosino_te_gpio_probe_start() : ESP_ERR_NO_MEM;
    if (result != ESP_OK) {
        for (uint32_t i = registered; i > original_events; --i) {
            lv_display_delete_event(display, i - 1);
        }
        return result;
    }

    ESP_LOGI(STOCK_TE_TAG, "Stock CO5300 flush with GPIO44 TE: count=1 rows=%u bytes=%u psram=%d",
             s_buffer_rows, (unsigned)draw->data_size, esp_ptr_external_ram(draw->data));
    return ESP_OK;
}
#else
static unsigned s_buffer_rows = HOSINO_LCD_DRAW_ROWS;
#endif

esp_err_t __real_esp_lv_adapter_init(const esp_lv_adapter_config_t *cfg);

esp_err_t __wrap_esp_lv_adapter_init(const esp_lv_adapter_config_t *cfg)
{
    if (cfg == NULL) return __real_esp_lv_adapter_init(cfg);
    esp_lv_adapter_config_t adjusted = *cfg;
#ifdef HOSINO_TE_ASYNC
    // The TE presenter occupies core 1 during its display deadline.
    adjusted.task_core_id = 0;
#endif
    if (adjusted.task_stack_size < 16384) adjusted.task_stack_size = 16384;
    ESP_LOGI(TAG, "LVGL task stack=%u bytes (was %u), stack_in_psram=%d",
             (unsigned)adjusted.task_stack_size, (unsigned)cfg->task_stack_size,
             adjusted.stack_in_psram);
    return __real_esp_lv_adapter_init(&adjusted);
}

#ifdef HOSINO_TE_ASYNC
void hosino_lcd_spi_profile(bool ok);

esp_err_t __real_spi_bus_initialize(spi_host_device_t, const spi_bus_config_t *, spi_dma_chan_t);
esp_err_t __wrap_spi_bus_initialize(spi_host_device_t host, const spi_bus_config_t *cfg, spi_dma_chan_t dma)
{
    if (host != BSP_LCD_SPI_NUM || !cfg || cfg->sclk_io_num != BSP_LCD_PCLK ||
        cfg->data0_io_num != BSP_LCD_DATA0 || cfg->data1_io_num != BSP_LCD_DATA1 ||
        cfg->data2_io_num != BSP_LCD_DATA2 || cfg->data3_io_num != BSP_LCD_DATA3) {
        return __real_spi_bus_initialize(host, cfg, dma);
    }
    // On this board the TE sender runs on APP_CPU_NUM. Finish the SPI ISR
    // on that same core before a woken sender can retire its bus ownership.
    spi_bus_config_t lcd = *cfg;
    lcd.isr_cpu_id = ESP_INTR_CPU_AFFINITY_1;
    esp_err_t err = __real_spi_bus_initialize(host, &lcd, dma);
    if (err == ESP_OK) ESP_LOGI(TAG, "Panel SPI interrupt assigned to TE sender core 1");
    return err;
}
#endif
esp_err_t __real_esp_lcd_new_panel_io_spi(esp_lcd_spi_bus_handle_t bus,
                                       const esp_lcd_panel_io_spi_config_t *cfg,
                                       esp_lcd_panel_io_handle_t *ret_io);

esp_err_t __wrap_esp_lcd_new_panel_io_spi(esp_lcd_spi_bus_handle_t bus,
                                       const esp_lcd_panel_io_spi_config_t *cfg,
                                       esp_lcd_panel_io_handle_t *ret_io)
{
    if (cfg == NULL || ret_io == NULL ||
            bus != (esp_lcd_spi_bus_handle_t)SPI2_HOST || cfg->cs_gpio_num != 12) {
        return __real_esp_lcd_new_panel_io_spi(bus, cfg, ret_io);
    }

    esp_lcd_panel_io_spi_config_t lcd_cfg = *cfg;
    /* The stock CO5300 QSPI config leaves direct PSRAM DMA disabled. Retain
     * the fixed internal staging buffer at 80 MHz, where enabling direct
     * PSRAM DMA produced underflow. SPI IO splits transactions at 32768 bytes. */
    lcd_cfg.flags.psram_dma_direct = 0;
    esp_err_t err = __real_esp_lcd_new_panel_io_spi(bus, &lcd_cfg, ret_io);
    if (err == ESP_OK) {
#ifdef HOSINO_TE_STOCK_SINGLE
        err = hosino_lcd_staging_attach(*ret_io, HOSINO_LCD_DEFAULT_STAGING_BYTES);
#else
        err = hosino_lcd_staging_attach(*ret_io, HOSINO_LCD_STAGING_BYTES);
#ifdef HOSINO_APPS_BUFFER_64
        if (err == ESP_ERR_NO_MEM) {
            ESP_LOGW(TAG, "64-row staging unavailable; using 50 rows for DMA and LVGL");
            err = hosino_lcd_staging_attach(*ret_io, HOSINO_LCD_DEFAULT_STAGING_BYTES);
            if (err == ESP_OK) s_buffer_rows = 50;
        }
#endif
#endif
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Fixed LCD DMA staging allocation failed: %s", esp_err_to_name(err));
            esp_lcd_panel_io_del(*ret_io);
            *ret_io = NULL;
            return err;
        }
#ifdef HOSINO_TE_ASYNC
        hosino_lcd_spi_profile(lcd_cfg.flags.quad_mode && !lcd_cfg.flags.octal_mode &&
                               !lcd_cfg.flags.sio_mode && !lcd_cfg.flags.lsb_first &&
                               lcd_cfg.dc_gpio_num == -1 && lcd_cfg.lcd_cmd_bits == 32 &&
                               lcd_cfg.lcd_param_bits == 8 && lcd_cfg.trans_queue_depth >= 3);
#endif
        s_display_io = *ret_io;
        ESP_LOGI(TAG, "SPI2/CS12 color transfers: internal DMA staging, direct PSRAM DMA disabled");
    }
    return err;
}

lv_display_t *__real_esp_lv_adapter_register_display(const esp_lv_adapter_display_config_t *cfg);

lv_display_t *__wrap_esp_lv_adapter_register_display(const esp_lv_adapter_display_config_t *cfg)
{
    if (cfg == NULL || s_display_io == NULL || cfg->panel_io != s_display_io) {
        return __real_esp_lv_adapter_register_display(cfg);
    }
    if (cfg->profile.interface != ESP_LV_ADAPTER_PANEL_IF_OTHER ||
            cfg->profile.hor_res != 480 || cfg->profile.ver_res != 480 ||
            cfg->tear_avoid_mode != ESP_LV_ADAPTER_TEAR_AVOID_MODE_NONE) {
        ESP_LOGE(TAG, "Unexpected LCD profile; refusing buffered display setup");
        return NULL;
    }

#ifdef HOSINO_CO5300_SCANLINE_PROBE
    // The BSP has already woken the panel. No LVGL task or color flush exists yet.
    esp_err_t scanline_result = hosino_co5300_probe_scanline(s_display_io);
    if (scanline_result != ESP_OK) {
        ESP_LOGW(TAG, "Scanline diagnostic: %s; continuing with the normal display", esp_err_to_name(scanline_result));
    }
#endif

    esp_lv_adapter_display_config_t buffered = *cfg;
    buffered.profile.buffer_height = s_buffer_rows;
    buffered.profile.use_psram = true;
#ifdef HOSINO_TE_STOCK_SINGLE
    buffered.profile.require_double_buffer = false;
#else
    buffered.profile.require_double_buffer = true;
#endif
    const size_t before = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    ESP_LOGI(TAG, "PSRAM total=%u free=%u largest=%u; draw buffers=%ux%u bytes",
             (unsigned)esp_psram_get_size(), (unsigned)before,
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM),
             buffered.profile.require_double_buffer ? 2U : 1U, 480U * s_buffer_rows * 2U);

    /* NONE keeps the adapter's LVGL PARTIAL render mode. The default returns
     * to the proven 50-row pipeline after full-height buffers slowed scrolling.
     * Do not use DIRECT: the SPI adapter
     * packs stride and swaps RGB565 in-place before submission. */
    lv_display_t *disp = __real_esp_lv_adapter_register_display(&buffered);
    if (disp != NULL) {
#ifdef HOSINO_TE_STOCK_SINGLE
        const esp_err_t te_result = stock_te_attach(disp);
        if (te_result != ESP_OK) {
            ESP_LOGW(STOCK_TE_TAG, "GPIO44 TE hook unavailable; stock flush remains active: %s",
                     esp_err_to_name(te_result));
        }
#elif defined(HOSINO_TE_SYNC)
        esp_err_t te_result = hosino_te_gpio_probe_start();
        if (te_result == ESP_OK) {
            te_result = hosino_lcd_te_present_attach(disp, s_display_io, hosino_te_gpio_wait_for_edge);
        }
        if (te_result != ESP_OK) {
            ESP_LOGW(TAG, "GPIO44 TE setup unavailable; continuing with the standard flush: %s",
                     esp_err_to_name(te_result));
        }
#endif
#if CONFIG_HOSINO_DISPLAY_CORNERS
        const esp_err_t corner_err = hosino_corner_clip_attach(&buffered, disp);
        if (corner_err != ESP_OK) {
            ESP_LOGE(TAG, "Corner clipping unavailable; original display path retained: %s", esp_err_to_name(corner_err));
        }
#endif
        const lv_draw_buf_t *actual = lv_display_get_buf_active(disp);
        const unsigned draw_rows = actual ? (unsigned)(actual->data_size / (480U * 2U)) : s_buffer_rows;
#ifdef HOSINO_TE_ASYNC
        if (hosino_lcd_te_present_async_active() && actual && esp_ptr_internal(actual->data) &&
            draw_rows == 32 && !lv_display_is_double_buffered(disp)) {
            // LVGL otherwise subdivides this short strip again for its two SW
            // workers, walking the widget tree twice. Both workers can still
            // schedule independent draw tasks on a single tile.
            lv_display_set_tile_cnt(disp, 1);
            ESP_LOGI(TAG, "LVGL internal strip: %u rows, one render tile", draw_rows);
        }
#endif
        ESP_LOGI(TAG, "Buffered display ready: height=%u count=%u mode=PARTIAL free PSRAM=%u", draw_rows,
                 lv_display_is_double_buffered(disp) ? 2U : 1U,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    }
    return disp;
}

#endif
