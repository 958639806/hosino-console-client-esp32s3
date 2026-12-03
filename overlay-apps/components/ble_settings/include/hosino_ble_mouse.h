/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "nimble/ble.h"

#ifdef __cplusplus
extern "C" {
#endif

#define HOSINO_BLE_MOUSE_NAME "Hosino Air Mouse"

/* Acquire/release the mouse application's radio lease. The Settings lease is
 * independent. Start is asynchronous; status is NOT_FINISHED until the host
 * advertises, ESP_OK while advertising or linked, or a terminal error. */
esp_err_t hosino_ble_mouse_start(void);
void hosino_ble_mouse_stop(void);
esp_err_t hosino_ble_mouse_status(void);
bool hosino_ble_mouse_connected(void);
#define HOSINO_MOUSE_MAX_HOSTS 3
typedef struct {
    ble_addr_t peers[HOSINO_MOUSE_MAX_HOSTS];
    ble_addr_t selected;
    uint32_t revision;
    uint8_t count;
    bool loaded, has_selected, pairing;
} hosino_mouse_hosts_t;
void hosino_ble_mouse_hosts(hosino_mouse_hosts_t *out);
/* NULL opens pairing for a new host. Existing hosts keep their bonds. */
esp_err_t hosino_ble_mouse_select(const ble_addr_t *host);
esp_err_t hosino_ble_mouse_forget(const ble_addr_t *host);
/* Bits 0/1 are left/right. dx, dy and wheel are signed relative increments.
 * ESP_OK means the stack accepted the report. Retry transient allocation or
 * busy errors, particularly for button releases. */
esp_err_t hosino_ble_mouse_report(uint8_t buttons, int8_t dx, int8_t dy, int8_t wheel);

#ifdef __cplusplus
}
#endif
