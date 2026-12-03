// SPDX-License-Identifier: Apache-2.0
#include "hosino_co5300_scanline.h"

#include <stdbool.h>
#include <stdint.h>

#include "driver/spi_master.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/gpio_ll.h"
#include "soc/gpio_reg.h"
#include "soc/gpio_struct.h"
#include "soc/io_mux_reg.h"

#define LCD_CS_GPIO 12U
#define LCD_SIO_GPIO 4U
#define LCD_SCLK_GPIO 38U
#define READ_CLOCK_HZ 5000000
#define GPIO_HALF_PERIOD_US 2
#define PROBE_TIME_US 100000
#define MAX_PROBE_SAMPLES 120

static const char *TAG = "lcd_scanline";

typedef struct {
    uint32_t iomux;
    uint32_t matrix;
    bool enabled;
    bool level;
} pin_state_t;

typedef struct {
    unsigned samples;
    unsigned valid;
    unsigned rises;
    unsigned wraps;
    unsigned other_drops;
    unsigned periods;
    unsigned errors;
    uint16_t min_line;
    uint16_t max_line;
    uint32_t min_period_us;
    uint32_t max_period_us;
} scan_stats_t;

typedef esp_err_t (*register_reader_t)(spi_device_handle_t device, uint8_t reg, uint8_t *data, size_t size);

typedef struct {
    uint8_t id[3];
    esp_err_t id_result;
    scan_stats_t stats;
} probe_result_t;

static pin_state_t pin_state(unsigned pin)
{
    const uint32_t bit = 1U << (pin % 32);
    return (pin_state_t) {
        .iomux = REG_READ(GPIO_PIN_MUX_REG[pin]),
        .matrix = GPIO.func_out_sel_cfg[pin].val,
        .enabled = ((pin < 32 ? GPIO.enable : GPIO.enable1.val) & bit) != 0,
        .level = ((pin < 32 ? GPIO.out : GPIO.out1.val) & bit) != 0,
    };
}

static pin_state_t take_pin(unsigned pin, bool idle)
{
    const pin_state_t saved = pin_state(pin);
    // Set the inactive latch before routing software GPIO to the pad.
    gpio_ll_set_level(&GPIO, pin, idle);
    gpio_ll_output_enable(&GPIO, pin);
    GPIO.func_out_sel_cfg[pin].val = SIG_GPIO_OUT_IDX | GPIO_FUNC0_OEN_SEL_M;
    gpio_ll_func_sel(&GPIO, pin, PIN_FUNC_GPIO);
    return saved;
}

static bool restore_pin(unsigned pin, bool idle, const pin_state_t *saved)
{
    gpio_ll_set_level(&GPIO, pin, idle);
    GPIO.func_out_sel_cfg[pin].val = saved->matrix;
    REG_WRITE(GPIO_PIN_MUX_REG[pin], saved->iomux);
    gpio_ll_set_level(&GPIO, pin, saved->level);
    if (saved->enabled) {
        gpio_ll_output_enable(&GPIO, pin);
    } else {
        gpio_ll_output_disable(&GPIO, pin);
    }
    const pin_state_t restored = pin_state(pin);
    return restored.matrix == saved->matrix && restored.iomux == saved->iomux &&
           restored.enabled == saved->enabled && restored.level == saved->level;
}

static esp_err_t read_register_spi(spi_device_handle_t device, uint8_t reg, uint8_t *data, size_t size)
{
    // CO5300 datasheet p28: 03h, address 00/CMD/00, then RX on SIO0.
    // Hardware handles SIO0 turnaround within one continuous CS assertion.
    spi_transaction_t transaction = {
        .flags = SPI_TRANS_USE_RXDATA,
        .cmd = 0x03,
        .addr = (uint64_t)reg << 8,
        .rxlength = size * 8,
    };
    gpio_ll_set_level(&GPIO, LCD_CS_GPIO, 0);
    const esp_err_t result = spi_device_polling_transmit(device, &transaction);
    gpio_ll_set_level(&GPIO, LCD_CS_GPIO, 1);
    if (result == ESP_OK) {
        for (size_t i = 0; i < size; ++i) {
            data[i] = transaction.rx_data[i];
        }
    }
    return result;
}

static esp_err_t read_register_gpio(spi_device_handle_t device, uint8_t reg, uint8_t *data, size_t size)
{
    (void)device;
    const uint8_t command[] = {0x03, 0, reg, 0};
    gpio_ll_set_level(&GPIO, LCD_SIO_GPIO, 0);
    gpio_ll_output_enable(&GPIO, LCD_SIO_GPIO);
    gpio_ll_set_level(&GPIO, LCD_CS_GPIO, 0);
    for (size_t i = 0; i < sizeof(command); ++i) {
        for (uint8_t bit = 0x80; bit != 0; bit >>= 1) {
            gpio_ll_set_level(&GPIO, LCD_SIO_GPIO, (command[i] & bit) != 0);
            esp_rom_delay_us(GPIO_HALF_PERIOD_US);
            gpio_ll_set_level(&GPIO, LCD_SCLK_GPIO, 1);
            esp_rom_delay_us(GPIO_HALF_PERIOD_US);
            gpio_ll_set_level(&GPIO, LCD_SCLK_GPIO, 0);
        }
    }

    // The first response bit follows the 32-bit header. Keep CS low and
    // release the bidirectional pin before any clock of the receive phase.
    gpio_ll_output_disable(&GPIO, LCD_SIO_GPIO);
    for (size_t i = 0; i < size; ++i) {
        uint8_t byte = 0;
        for (unsigned bit = 0; bit < 8; ++bit) {
            esp_rom_delay_us(GPIO_HALF_PERIOD_US);
            gpio_ll_set_level(&GPIO, LCD_SCLK_GPIO, 1);
            esp_rom_delay_us(GPIO_HALF_PERIOD_US);
            byte = (uint8_t)((byte << 1) | gpio_ll_get_level(&GPIO, LCD_SIO_GPIO));
            gpio_ll_set_level(&GPIO, LCD_SCLK_GPIO, 0);
        }
        data[i] = byte;
    }
    gpio_ll_set_level(&GPIO, LCD_CS_GPIO, 1);
    return ESP_OK;
}

static scan_stats_t sample_lines(spi_device_handle_t device, register_reader_t read_register)
{
    scan_stats_t stats = {.min_line = UINT16_MAX, .min_period_us = UINT32_MAX};
    const int64_t deadline = esp_timer_get_time() + PROBE_TIME_US;
    int64_t last_wrap = 0;
    uint16_t previous = UINT16_MAX;

    while (stats.samples < MAX_PROBE_SAMPLES && esp_timer_get_time() < deadline) {
        uint8_t bytes[2] = {0};
        const esp_err_t result = read_register(device, 0x45, bytes, sizeof(bytes));
        const uint16_t line = ((uint16_t)bytes[0] << 8) | bytes[1];
        const int64_t now = esp_timer_get_time();
        stats.samples++;
        if (result != ESP_OK || line > 2047) {
            stats.errors++;
            previous = UINT16_MAX;
        } else {
            stats.valid++;
            if (line < stats.min_line) stats.min_line = line;
            if (line > stats.max_line) stats.max_line = line;
            if (previous != UINT16_MAX) {
                if (line > previous) {
                    stats.rises++;
                } else if (previous >= 320 && line <= 160) {
                    // The panel is 480 lines plus blanking. Require a clear wrap.
                    stats.wraps++;
                    if (last_wrap != 0) {
                        const uint32_t period = (uint32_t)(now - last_wrap);
                        if (period < stats.min_period_us) stats.min_period_us = period;
                        if (period > stats.max_period_us) stats.max_period_us = period;
                        stats.periods++;
                    }
                    last_wrap = now;
                } else if (line < previous) {
                    stats.other_drops++;
                }
            }
            previous = line;
        }
        vTaskDelay(1);
    }

    if (stats.valid == 0) stats.min_line = 0;
    if (stats.periods == 0) stats.min_period_us = 0;
    return stats;
}

static probe_result_t probe_registers(spi_device_handle_t device, register_reader_t read_register)
{
    probe_result_t probe = {0};
    probe.id_result = read_register(device, 0x04, probe.id, sizeof(probe.id));
    probe.stats = sample_lines(device, read_register);
    return probe;
}

static bool stable_scanline(const scan_stats_t *stats)
{
    return stats->valid >= 16 && stats->errors * 10 <= stats->samples && stats->rises >= 10 &&
           stats->other_drops <= 2 && stats->periods >= 2 && stats->min_period_us >= 8000 &&
           stats->max_period_us <= 50000 && stats->max_period_us - stats->min_period_us <= 4500;
}

static void log_probe(const char *method, const probe_result_t *probe, esp_err_t result, bool cs_restored)
{
    const scan_stats_t *stats = &probe->stats;
    ESP_LOGI(TAG, "status=%s method=%s error=%s id=%02x%02x%02x id_result=%s samples=%u valid=%u "
                 "changes=%u wraps=%u min=%u max=%u rises=%u drops=%u errors=%u period_us=%u..%u cs_restored=%d",
             result == ESP_OK ? "PASS" : "FAIL", method, esp_err_to_name(result),
             (unsigned)probe->id[0], (unsigned)probe->id[1], (unsigned)probe->id[2], esp_err_to_name(probe->id_result),
             stats->samples, stats->valid, stats->rises + stats->wraps + stats->other_drops,
             stats->wraps, (unsigned)stats->min_line, (unsigned)stats->max_line,
             stats->rises, stats->other_drops, stats->errors,
             (unsigned)stats->min_period_us, (unsigned)stats->max_period_us, cs_restored);
}

static esp_err_t setup_failure(const char *phase, esp_err_t result)
{
    ESP_LOGW(TAG, "status=FAIL method=spi3wire phase=%s error=%s id=none samples=0 changes=0 wraps=0 min=0 max=0",
             phase, esp_err_to_name(result));
    return result;
}

esp_err_t hosino_co5300_probe_scanline(esp_lcd_panel_io_handle_t io)
{
    if (io == NULL) return setup_failure("check_io", ESP_ERR_INVALID_ARG);

    // This no-command transaction reaps the regular LCD device's queued DMA.
    esp_err_t result = esp_lcd_panel_io_tx_param(io, -1, NULL, 0);
    if (result != ESP_OK) return setup_failure("drain", result);

    const spi_device_interface_config_t config = {
        .command_bits = 8,
        .address_bits = 24,
        .mode = 0,
        .clock_speed_hz = READ_CLOCK_HZ,
        .spics_io_num = -1,
        .flags = SPI_DEVICE_HALFDUPLEX | SPI_DEVICE_3WIRE | SPI_DEVICE_NO_DUMMY,
        .queue_size = 1,
    };
    spi_device_handle_t read_device = NULL;
    result = spi_bus_add_device(SPI2_HOST, &config, &read_device);
    if (result != ESP_OK) return setup_failure("add_device", result);

    result = spi_device_acquire_bus(read_device, portMAX_DELAY);
    if (result != ESP_OK) {
        (void)spi_bus_remove_device(read_device);
        return setup_failure("acquire_bus", result);
    }

    const pin_state_t saved_cs = take_pin(LCD_CS_GPIO, true);
    const probe_result_t spi = probe_registers(read_device, read_register_spi);
    const bool spi_valid = stable_scanline(&spi.stats);
    probe_result_t gpio = {0};
    bool pins_restored = true;
    uint8_t pullup_id[3] = {0};
    int idle_level = 0;
    int pullup_idle_level = 0;
    if (!spi_valid) {
        const pin_state_t saved_clk = take_pin(LCD_SCLK_GPIO, false);
        const pin_state_t saved_sio = take_pin(LCD_SIO_GPIO, false);
        gpio_ll_input_enable(&GPIO, LCD_SIO_GPIO);
        gpio = probe_registers(read_device, read_register_gpio);
        idle_level = gpio_ll_get_level(&GPIO, LCD_SIO_GPIO);
        gpio_ll_pulldown_dis(&GPIO, LCD_SIO_GPIO);
        gpio_ll_pullup_en(&GPIO, LCD_SIO_GPIO);
        esp_rom_delay_us(10);
        pullup_idle_level = gpio_ll_get_level(&GPIO, LCD_SIO_GPIO);
        read_register_gpio(read_device, 0x04, pullup_id, sizeof(pullup_id));

        // The panel is deselected. Always restore both pads even on mismatch.
        const bool sio_restored = restore_pin(LCD_SIO_GPIO, false, &saved_sio);
        const bool clk_restored = restore_pin(LCD_SCLK_GPIO, false, &saved_clk);
        pins_restored = sio_restored && clk_restored;
    }
    const bool restored = restore_pin(LCD_CS_GPIO, true, &saved_cs);
    spi_device_release_bus(read_device);
    const esp_err_t removal = spi_bus_remove_device(read_device);

    const esp_err_t cleanup_result = restored && pins_restored ? removal : ESP_ERR_INVALID_STATE;
    result = cleanup_result != ESP_OK ? cleanup_result : spi_valid ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
    log_probe("spi3wire", &spi, result, restored);
    if (!spi_valid) {
        result = cleanup_result != ESP_OK ? cleanup_result : stable_scanline(&gpio.stats) ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
        log_probe("gpio", &gpio, result, restored);
        ESP_LOGI(TAG, "method=gpio idle=%d idle_pullup=%d id_pullup=%02x%02x%02x data_clock_restored=%d",
                 idle_level, pullup_idle_level, (unsigned)pullup_id[0], (unsigned)pullup_id[1],
                 (unsigned)pullup_id[2], pins_restored);
    }
    return result;
}
