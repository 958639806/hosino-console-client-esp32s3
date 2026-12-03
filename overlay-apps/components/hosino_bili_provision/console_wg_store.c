/* SPDX-License-Identifier: Apache-2.0 */
#include "console_wg_provision.h"
#include "provision_parser.h"

#include <string.h>
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

/* Encode only byte fields. Neither enum nor struct padding goes into flash. */
typedef struct {
    uint8_t version;
    uint8_t reserved[3];
    char private_key[45];
    char public_key[45];
    char endpoint[16];
    char address[16];
    char target[16];
    uint8_t port_be[2];
} wg_record_v1;
typedef char wg_record_size_must_be_144[(sizeof(wg_record_v1) == 144) ? 1 : -1];

typedef struct {
    hosino_console_wg_profile_t profile;
    SemaphoreHandle_t done;
    esp_err_t result;
    bool save;
} wg_store_request;

static portMUX_TYPE store_lock = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t store_mutex;

static esp_err_t access_record(wg_store_request *request)
{
    nvs_handle_t handle;
    esp_err_t result = nvs_open("hosino_wg", request->save ? NVS_READWRITE : NVS_READONLY, &handle);
    if (result != ESP_OK) return result;

    wg_record_v1 record = {0};
    hosino_console_wg_profile_t *profile = &request->profile;
    if (request->save) {
        record.version = 1;
        memcpy(record.private_key, profile->private_key, sizeof(record.private_key));
        memcpy(record.public_key, profile->public_key, sizeof(record.public_key));
        memcpy(record.endpoint, profile->endpoint, sizeof(record.endpoint));
        memcpy(record.address, profile->address, sizeof(record.address));
        memcpy(record.target, profile->target, sizeof(record.target));
        record.port_be[0] = (uint8_t)(profile->port >> 8);
        record.port_be[1] = (uint8_t)profile->port;
        result = nvs_set_blob(handle, "profile_v1", &record, sizeof(record));
        if (result == ESP_OK) result = nvs_commit(handle);
    } else {
        size_t bytes = sizeof(record);
        result = nvs_get_blob(handle, "profile_v1", &record, &bytes);
        if (result == ESP_OK) {
            if (bytes != sizeof(record) || record.version != 1 || record.reserved[0]
                || record.reserved[1] || record.reserved[2]) {
                result = ESP_ERR_INVALID_RESPONSE;
            } else {
                memcpy(profile->private_key, record.private_key, sizeof(profile->private_key));
                memcpy(profile->public_key, record.public_key, sizeof(profile->public_key));
                memcpy(profile->endpoint, record.endpoint, sizeof(profile->endpoint));
                memcpy(profile->address, record.address, sizeof(profile->address));
                memcpy(profile->target, record.target, sizeof(profile->target));
                profile->port = (uint16_t)((record.port_be[0] << 8) | record.port_be[1]);
                if (!hosino_console_wg_validate(profile)) result = ESP_ERR_INVALID_RESPONSE;
            }
        }
    }
    bili_provision_clear(&record, sizeof(record));
    nvs_close(handle);
    return result;
}

static void store_task(void *argument)
{
    wg_store_request *request = argument;
    request->result = access_record(request);
    const SemaphoreHandle_t done = request->done;
    xSemaphoreGive(done);
    /* The waiting worker can release the request and its semaphore now. */
    vTaskDeleteWithCaps(NULL);
}

static SemaphoreHandle_t get_store_mutex(void)
{
    portENTER_CRITICAL(&store_lock);
    SemaphoreHandle_t mutex = store_mutex;
    portEXIT_CRITICAL(&store_lock);
    if (mutex) return mutex;

    SemaphoreHandle_t candidate = xSemaphoreCreateMutex();
    if (!candidate) return NULL;
    portENTER_CRITICAL(&store_lock);
    if (!store_mutex) {
        store_mutex = candidate;
        candidate = NULL;
    }
    mutex = store_mutex;
    portEXIT_CRITICAL(&store_lock);
    if (candidate) vSemaphoreDelete(candidate);
    return mutex;
}

static esp_err_t store_profile(const hosino_console_wg_profile_t *source,
                               hosino_console_wg_profile_t *output)
{
    SemaphoreHandle_t mutex = get_store_mutex();
    if (!mutex) return ESP_ERR_NO_MEM;
    if (xSemaphoreTake(mutex, portMAX_DELAY) != pdTRUE) return ESP_FAIL;

    esp_err_t result = ESP_ERR_NO_MEM;
    wg_store_request *request = heap_caps_calloc(1, sizeof(*request), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (request) {
        request->save = source != NULL;
        if (source) request->profile = *source;
        request->done = xSemaphoreCreateBinary();
        if (request->done && xTaskCreateWithCaps(store_task, "console_wg_nvs", 4096, request, 2, NULL,
                MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) == pdPASS) {
            xSemaphoreTake(request->done, portMAX_DELAY);
            result = request->result;
            if (result == ESP_OK && output) *output = request->profile;
        }
        if (request->done) vSemaphoreDelete(request->done);
        bili_provision_clear(request, sizeof(*request));
        heap_caps_free(request);
    }
    xSemaphoreGive(mutex);
    return result;
}

esp_err_t hosino_console_wg_config_load(hosino_console_wg_profile_t *profile)
{
    if (!profile) return ESP_ERR_INVALID_ARG;
    bili_provision_clear(profile, sizeof(*profile));
    return store_profile(NULL, profile);
}

esp_err_t hosino_console_wg_config_save(const hosino_console_wg_profile_t *profile)
{
    if (!hosino_console_wg_validate(profile)) return ESP_ERR_INVALID_ARG;
    return store_profile(profile, NULL);
}
