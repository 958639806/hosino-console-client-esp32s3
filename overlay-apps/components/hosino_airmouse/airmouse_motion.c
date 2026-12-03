#include "airmouse_motion.h"
#include "airmouse_motion_math.h"
#include <stdlib.h>
#include "bsp/esp-bsp.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "freertos/timers.h"
#include "hosino_imu_lease.h"
#ifdef M_PI
#undef M_PI
#endif
#include "qmi8658.h"

static const char *TAG = "airmotion";
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;

// One persistent state record, with a worker only while the app needs it. A
// new activation can arrive before the previous I2C call finishes.
static struct {
    bool requested, worker, tracking;
    uint32_t session, touch;
    esp_err_t status;
    int pending_x, pending_y;
    int64_t tracking_since_us;
    float sensitivity;
} motion = {.status = ESP_ERR_INVALID_STATE, .sensitivity = 1.0f};

static bool session_state(uint32_t session, uint32_t *touch, bool *tracking)
{
    portENTER_CRITICAL(&lock);
    bool current = motion.requested && motion.session == session;
    if (touch) *touch = motion.touch;
    if (tracking) *tracking = motion.tracking;
    portEXIT_CRITICAL(&lock);
    return current;
}

static void set_status(uint32_t session, esp_err_t e)
{
    portENTER_CRITICAL(&lock);
    if (motion.requested && motion.session == session) motion.status = e;
    portEXIT_CRITICAL(&lock);
}

static esp_err_t open_sensor(qmi8658_dev_t *dev)
{
    i2c_master_bus_handle_t bus = bsp_i2c_get_handle();
    if (!bus) return ESP_ERR_INVALID_STATE;
    uint8_t addr = QMI8658_ADDRESS_HIGH;
    if (i2c_master_probe(bus, addr, 25) != ESP_OK) {
        addr = QMI8658_ADDRESS_LOW;
        if (i2c_master_probe(bus, addr, 25) != ESP_OK) return ESP_ERR_NOT_FOUND;
    }
    esp_err_t err = qmi8658_init(dev, bus, addr);
    if (err == ESP_OK) err = qmi8658_enable_sensors(dev, QMI8658_DISABLE_ALL);
    // QMI8658C datasheet table 22: ADDR_AI=1, BE=0; +/-8g and +/-512dps
    // with the same ODR. Driver 2.0.1 initializes BE=1 and writes gFS=4 for
    // "512dps"; gFS=4 actually selects +/-256dps.
    const uint8_t cfg[] = {0x40, 0x26, 0x56};
    for (unsigned i = 0; i < sizeof(cfg) && err == ESP_OK; ++i) {
        err = qmi8658_write_register(dev, QMI8658_CTRL1 + i, cfg[i]);
    }
    uint8_t check[sizeof(cfg)] = {0};
    if (err == ESP_OK) err = qmi8658_read_register(dev, QMI8658_CTRL1, check, sizeof(check));
    if (err == ESP_OK && (check[0] != cfg[0] || check[1] != cfg[1] || check[2] != cfg[2])) {
        ESP_LOGW(TAG, "IMU control readback %02x/%02x/%02x", check[0], check[1], check[2]);
        err = ESP_ERR_INVALID_RESPONSE;
    }
    if (err == ESP_OK) err = qmi8658_enable_sensors(dev, QMI8658_ENABLE_ACCEL | QMI8658_ENABLE_GYRO);
    return err;
}

static void close_sensor(qmi8658_dev_t *dev, bool initialized)
{
    if (!dev->dev_handle) return;
    uint8_t id = 0;
    if (initialized || (qmi8658_get_who_am_i(dev, &id) == ESP_OK && id == 0x05)) {
        qmi8658_enable_sensors(dev, QMI8658_DISABLE_ALL);
    }
    i2c_master_bus_rm_device(dev->dev_handle);
}

static esp_err_t read_sample(const qmi8658_dev_t *dev, air_sample_t *sample, int16_t raw[6])
{
    // One contiguous 12-byte sample. Leave bandwidth for the touch controller
    // and use a short timeout rather than blocking a whole second on a bad read.
    uint8_t bytes[12], reg = QMI8658_AX_L;
    esp_err_t err = i2c_master_transmit_receive(dev->dev_handle, &reg, 1, bytes, sizeof(bytes), 20);
    if (err != ESP_OK) return err;
    for (int i = 0; i < 6; ++i) {
        raw[i] = (int16_t)(bytes[2*i] | (bytes[2*i+1] << 8));
    }
    for (int i = 0; i < 3; ++i) {
        sample->accel[i] = raw[i] / 4096.0f;
        sample->gyro[i] = raw[i+3] / 64.0f;
    }
    return ESP_OK;
}

typedef struct {
    int16_t low[6], high[6];
    int32_t sum[6];
    int count;
} calibration_log_t;

static void add_raw(calibration_log_t *m, const int16_t v[6])
{
    for (int i = 0; i < 6; ++i) {
        if (!m->count || v[i] < m->low[i]) m->low[i] = v[i];
        if (!m->count || v[i] > m->high[i]) m->high[i] = v[i];
        m->sum[i] += v[i];
    }
    ++m->count;
}

static void log_calibration(const calibration_log_t *m, bool stable)
{
    if (!m->count) return;
    for (int i = 0; i < 6; i += 3) {
        ESP_LOGI(TAG, "cal %c n=%d stable=%d raw min=%d,%d,%d mean=%d,%d,%d max=%d,%d,%d",
                 i ? 'G' : 'A', m->count, stable, m->low[i], m->low[i+1], m->low[i+2],
                 (int)(m->sum[i]/m->count), (int)(m->sum[i+1]/m->count),
                 (int)(m->sum[i+2]/m->count), m->high[i], m->high[i+1], m->high[i+2]);
    }
}

static int limit_pending(int n)
{
    // Up to three relative reports. Bound the lag if the host stops accepting them.
    return n < -381 ? -381 : (n > 381 ? 381 : n);
}

static void sample_loop(qmi8658_dev_t *dev, uint32_t session)
{
    air_pointer_t pointer = {0};
    air_calibration_t calibration = {0};
    calibration_log_t measured = {0};
    bool ready = false, tracking = false;
    bool reported = false;
    uint32_t touch = 0;
    uint32_t last_touch = 0;
    int64_t previous_us = 0;
    unsigned failures = 0;
    vTaskDelay(pdMS_TO_TICKS(190)); // gyro turn-on: 150 ms + 3 ODR periods
    const int64_t deadline = esp_timer_get_time() + 6000000;
    while (session_state(session, &touch, &tracking)) {
        air_sample_t sample;
        int16_t raw[6];
        esp_err_t err = read_sample(dev, &sample, raw);
        int64_t now = esp_timer_get_time();
        if (err != ESP_OK) {
            previous_us = 0;
            calibration.count = calibration.blocks = calibration.next = 0;
            if (++failures >= 4) {
                set_status(session, err);
                return;
            }
        } else {
            failures = 0;
            air_update_up(&pointer, sample.accel);
            if (!reported) add_raw(&measured, raw);
            if (!ready && air_calibrate(&calibration, &sample)) {
                ready = true;
                pointer = (air_pointer_t){0};
                air_update_up(&pointer, calibration.gravity);
                set_status(session, ESP_OK);
                ESP_LOGI(TAG, "Gyro calibration ready");
            }
            if (!reported && (ready || now >= deadline)) {
                reported = true;
                log_calibration(&measured, ready);
                if (!ready) set_status(session, ESP_ERR_TIMEOUT);
            }
            if (ready && tracking && previous_us) {
                if (touch != last_touch) pointer.fraction_x = pointer.fraction_y = 0;
                portENTER_CRITICAL(&lock);
                const int64_t pressed_us = motion.tracking_since_us;
                const float sensitivity = motion.sensitivity;
                portEXIT_CRITICAL(&lock);
                const int64_t begin = previous_us > pressed_us ? previous_us : pressed_us;
                int dx, dy;
                air_move(&pointer, sample.gyro, calibration.bias, (float)(now - begin) * 1e-6f, sensitivity, &dx, &dy);
                portENTER_CRITICAL(&lock);
                if (motion.requested && motion.session == session && motion.tracking && motion.touch == touch) {
                    motion.pending_x = limit_pending(motion.pending_x + dx);
                    motion.pending_y = limit_pending(motion.pending_y + dy);
                }
                portEXIT_CRITICAL(&lock);
            } else {
                pointer.fraction_x = pointer.fraction_y = 0;
            }
            previous_us = now;
            last_touch = touch;
        }
        vTaskDelay(pdMS_TO_TICKS(8));
    }
}

static void delete_worker(void *worker, uint32_t unused)
{
    (void)unused;
    vTaskDeleteWithCaps((TaskHandle_t)worker);
}

static void worker_task(void *arg)
{
    (void)arg;
    for (;;) {
        portENTER_CRITICAL(&lock);
        bool requested = motion.requested;
        uint32_t session = motion.session;
        if (!requested) motion.worker = false;
        portEXIT_CRITICAL(&lock);
        if (!requested) break;
        if (!hosino_imu_try_acquire()) {
            vTaskDelay(pdMS_TO_TICKS(15));
            continue;
        }
        qmi8658_dev_t dev = {0};
        set_status(session, ESP_ERR_NOT_FINISHED);
        esp_err_t err = open_sensor(&dev);
        if (err == ESP_OK) sample_loop(&dev, session);
        else set_status(session, err);
        close_sensor(&dev, err == ESP_OK);
        hosino_imu_release();
        // Retry a disconnected sensor while the app is open. A quick close
        // and reopen has its own session and skips this delay.
        for (int i = 0; i < 20 && session_state(session, NULL, NULL); ++i) {
            vTaskDelay(pdMS_TO_TICKS(40));
        }
    }
    // A WithCaps task deleting itself in IDF 5.5 allocates another internal
    // stack. The existing timer service can release both TCB and stack without
    // allocating at the exact moment the BLE controller needs internal RAM.
    TaskHandle_t self = xTaskGetCurrentTaskHandle();
    while (xTimerPendFunctionCall(delete_worker, self, 0, portMAX_DELAY) != pdPASS) {
        vTaskDelay(1);
    }
    vTaskSuspend(NULL);
}

esp_err_t airmouse_motion_start(void)
{
    portENTER_CRITICAL(&lock);
    if (motion.requested) {
        portEXIT_CRITICAL(&lock);
        return ESP_OK;
    }
    motion.requested = true;
    ++motion.session;
    motion.status = ESP_ERR_NOT_FINISHED;
    bool spawn = !motion.worker;
    motion.worker = true;
    portEXIT_CRITICAL(&lock);
    // This worker only does I2C, pointer math and lifecycle management.
    // Pairing persistence and any other flash writes run on internal stacks.
    if (spawn && xTaskCreateWithCaps(worker_task, "air_motion", 3584, NULL, 4, NULL,
                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        portENTER_CRITICAL(&lock);
        motion.worker = motion.requested = false;
        motion.status = ESP_ERR_NO_MEM;
        portEXIT_CRITICAL(&lock);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void airmouse_motion_stop(void)
{
    portENTER_CRITICAL(&lock);
    motion.requested = motion.tracking = false;
    motion.status = ESP_ERR_INVALID_STATE;
    motion.pending_x = motion.pending_y = 0;
    ++motion.touch;
    portEXIT_CRITICAL(&lock);
}

esp_err_t airmouse_motion_status(void)
{
    portENTER_CRITICAL(&lock);
    esp_err_t e = motion.status;
    portEXIT_CRITICAL(&lock);
    return e;
}

void airmouse_motion_set_tracking(bool enabled)
{
    portENTER_CRITICAL(&lock);
    enabled = enabled && motion.requested;
    if (motion.tracking != enabled) {
        ++motion.touch;
        motion.tracking = enabled;
        motion.tracking_since_us = esp_timer_get_time();
        motion.pending_x = motion.pending_y = 0;
    }
    portEXIT_CRITICAL(&lock);
}

void airmouse_motion_set_sensitivity(float scale)
{
    portENTER_CRITICAL(&lock);
    motion.sensitivity = scale;
    portEXIT_CRITICAL(&lock);
}

void airmouse_motion_take_delta(int8_t *dx, int8_t *dy)
{
    portENTER_CRITICAL(&lock);
    int x = motion.pending_x, y = motion.pending_y;
    int peak = abs(x) > abs(y) ? abs(x) : abs(y);
    if (peak > 127) {
        x = x * 127 / peak;
        y = y * 127 / peak;
    }
    *dx = (int8_t)x;
    *dy = (int8_t)y;
    motion.pending_x -= x;
    motion.pending_y -= y;
    portEXIT_CRITICAL(&lock);
}

void airmouse_motion_return_delta(int8_t dx, int8_t dy)
{
    portENTER_CRITICAL(&lock);
    if (motion.tracking) {
        motion.pending_x = limit_pending(motion.pending_x + dx);
        motion.pending_y = limit_pending(motion.pending_y + dy);
    }
    portEXIT_CRITICAL(&lock);
}
