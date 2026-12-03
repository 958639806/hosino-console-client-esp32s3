#include <inttypes.h>

#include "hosino_te_gpio_probe.h"
#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_rom_gpio.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hal/gpio_ll.h"
#include "soc/gpio_pins.h"
#include "soc/gpio_sig_map.h"
#include "soc/gpio_struct.h"

#define TE_PROBE_PIN GPIO_NUM_44
#define TE_REPORT_INTERVAL_US 2000000

typedef struct {
    uint32_t rises, falls, periods, high_pulses;
    int64_t period_total_us, period_min_us, period_max_us, high_total_us;
#ifdef HOSINO_TE_GPIO_WAIT
    int64_t max_wake_us;
#endif
} te_window_t;

static const char *TAG = "lcd_te_probe";
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static te_window_t s_window;
static int64_t s_previous_rise, s_high_start;
#ifdef HOSINO_TE_GPIO_WAIT
static int64_t s_valid_rise;
static int64_t s_matched_rise, s_following_rise;
static StaticSemaphore_t s_edge_storage;
static SemaphoreHandle_t s_edge;
#endif

static void IRAM_ATTR capture_edge(void *arg)
{
    const int64_t now = esp_timer_get_time();
    const bool high = gpio_ll_get_level(&GPIO, TE_PROBE_PIN);
#ifdef HOSINO_TE_GPIO_WAIT
    bool valid_rise = false;
#endif

    portENTER_CRITICAL_ISR(&s_lock);
    if (high) {
        ++s_window.rises;
        if (s_previous_rise) {
            const int64_t period = now - s_previous_rise;
#ifdef HOSINO_TE_GPIO_WAIT
            // Pulse cadence distinguishes the panel's frame signal from noise.
            valid_rise = period >= 13000 && period <= 23000;
            if (valid_rise) {
                s_valid_rise = now;
                if (s_matched_rise && !s_following_rise) s_following_rise = now;
            }
#endif
            ++s_window.periods;
            s_window.period_total_us += period;
            if (s_window.period_min_us == 0 || period < s_window.period_min_us) {
                s_window.period_min_us = period;
            }
            if (period > s_window.period_max_us) {
                s_window.period_max_us = period;
            }
        }
        s_previous_rise = s_high_start = now;
    } else {
        ++s_window.falls;
        if (s_high_start) {
            ++s_window.high_pulses;
            s_window.high_total_us += now - s_high_start;
            s_high_start = 0;
        }
    }
    portEXIT_CRITICAL_ISR(&s_lock);
#ifdef HOSINO_TE_GPIO_WAIT
    if (valid_rise) {
        BaseType_t woken = pdFALSE;
        xSemaphoreGiveFromISR(s_edge, &woken);
        if (woken == pdTRUE) portYIELD_FROM_ISR();
    }
#endif
}

static void report_edges(void *arg)
{
    portENTER_CRITICAL(&s_lock);
    const te_window_t window = s_window;
    s_window = (te_window_t){0};
    portEXIT_CRITICAL(&s_lock);

    const int64_t period = window.periods ? window.period_total_us / window.periods : 0;
    const int64_t high = window.high_pulses ? window.high_total_us / window.high_pulses : 0;
    ESP_LOGI(TAG, "GPIO44 rises=%" PRIu32 " falls=%" PRIu32 " level=%d "
             "period_us=%" PRId64 " min_us=%" PRId64 " max_us=%" PRId64 " high_us=%" PRId64,
             window.rises, window.falls, gpio_get_level(TE_PROBE_PIN),
             period, window.period_min_us, window.period_max_us, high);
#ifdef HOSINO_TE_GPIO_WAIT
    if (window.max_wake_us) ESP_LOGI(TAG, "TE waiter max_wake_us=%" PRId64, window.max_wake_us);
#endif
}

esp_err_t hosino_te_gpio_probe_start(void)
{
#ifdef HOSINO_TE_GPIO_WAIT
    s_edge = xSemaphoreCreateBinaryStatic(&s_edge_storage);
    if (s_edge == NULL) return ESP_ERR_NO_MEM;
#endif
    const gpio_config_t config = {
        .pin_bit_mask = 1ULL << TE_PROBE_PIN,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t result = gpio_config(&config);
    if (result != ESP_OK) return result;

    // Keep UART0 RX at idle without changing UART0 TX or the native USB console.
    esp_rom_gpio_connect_in_signal(GPIO_MATRIX_CONST_ONE_INPUT, U0RXD_IN_IDX, false);
    result = gpio_install_isr_service(0);
    if (result != ESP_OK && result != ESP_ERR_INVALID_STATE) return result;

    const esp_timer_create_args_t timer_config = {
        .callback = report_edges,
        .name = "te_probe",
        .skip_unhandled_events = true,
    };
    esp_timer_handle_t timer;
    result = esp_timer_create(&timer_config, &timer);
    if (result != ESP_OK) return result;

    result = gpio_isr_handler_add(TE_PROBE_PIN, capture_edge, NULL);
    if (result != ESP_OK) {
        esp_timer_delete(timer);
        return result;
    }
    if ((result = gpio_set_intr_type(TE_PROBE_PIN, GPIO_INTR_ANYEDGE)) == ESP_OK &&
        (result = gpio_intr_enable(TE_PROBE_PIN)) == ESP_OK) {
        result = esp_timer_start_periodic(timer, TE_REPORT_INTERVAL_US);
    }
    if (result != ESP_OK) {
        gpio_isr_handler_remove(TE_PROBE_PIN);
        esp_timer_delete(timer);
    }
    return result;
}

#ifdef HOSINO_TE_GPIO_WAIT
int64_t hosino_te_gpio_wait_for_edge(void)
{
    const int64_t ready_us = esp_timer_get_time();
    portENTER_CRITICAL(&s_lock);
    const int64_t last_rise = s_valid_rise;
    portEXIT_CRITICAL(&s_lock);
    // One missed GPIO interrupt makes the *next* interval twice as long;
    // that edge is correctly rejected by the 13–23 ms qualification above.
    // On a recently active line allow time for the following qualified edge.
    // An unwired or long-inactive panel still takes the immediate fallback.
    const unsigned reacquire_ms = 72;
    if (!last_rise || ready_us - last_rise > reacquire_ms * 1000) return 0;

    // A binary semaphore can contain an old pulse. Judge freshness against
    // the ready timestamp, and charge discarded tokens to the same timeout.
    TimeOut_t timeout;
    TickType_t remaining = pdMS_TO_TICKS(reacquire_ms);
    vTaskSetTimeOutState(&timeout);
    while (xSemaphoreTake(s_edge, remaining) == pdTRUE) {
        portENTER_CRITICAL(&s_lock);
        const int64_t rise = s_valid_rise;
        if (rise > ready_us) {
            const int64_t delay_us = esp_timer_get_time() - rise;
            if (delay_us > s_window.max_wake_us) s_window.max_wake_us = delay_us;
            s_matched_rise = rise;
            s_following_rise = 0;
        }
        portEXIT_CRITICAL(&s_lock);
        if (rise > ready_us) return rise;
        if (xTaskCheckForTimeOut(&timeout, &remaining) != pdFALSE) break;
    }
    return 0;
}

bool hosino_te_gpio_crossed_edge(int64_t matched_us, int64_t drain_us)
{
    portENTER_CRITICAL(&s_lock);
    const int64_t next = s_matched_rise == matched_us ? s_following_rise : 0;
    portEXIT_CRITICAL(&s_lock);
    return next != 0 && next <= drain_us;
}
#endif
