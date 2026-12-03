/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdbool.h>
#include "esp_err.h"

/* The settings worker owns all NimBLE lifecycle operations. */
void ble_settings_wake_worker(void);
int mouse_service_register(void);
void mouse_service_request(bool enable);
bool mouse_service_requested(void);
void mouse_service_fail(esp_err_t error);
void mouse_service_reset(void);
void mouse_service_quiesce(void);
void mouse_service_poll(void);
