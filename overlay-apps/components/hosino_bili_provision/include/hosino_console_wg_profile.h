/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char private_key[45];
    char public_key[45];
    char endpoint[16];
    char address[16];
    char target[16];
    uint16_t port;
} hosino_console_wg_profile_t;

/* Called from a control worker. Blocks on an internal-stack NVS task.
 * ESP_ERR_NVS_NOT_FOUND means unprovisioned. Other failures return an empty
 * output, never a partially loaded profile. The caller owns the private key. */
esp_err_t hosino_console_wg_config_load(hosino_console_wg_profile_t *profile);

#ifdef __cplusplus
}
#endif
