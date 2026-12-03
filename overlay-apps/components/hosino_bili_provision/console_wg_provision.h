/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdbool.h>
#include "hosino_console_wg_profile.h"

#define HOSINO_WG_SYNC_PREFIX "HOSINO_WG_SYNC "
#define HOSINO_WG_CONFIG_PREFIX "HOSINO_WG_CONFIG "
#define HOSINO_WG_REQUEST_ID_SIZE 17

bool hosino_console_wg_validate(const hosino_console_wg_profile_t *profile);
bool hosino_console_wg_sync_id(const char *line, char request_id[HOSINO_WG_REQUEST_ID_SIZE]);
bool hosino_console_wg_frame(const char *line, hosino_console_wg_profile_t *profile,
                             char request_id[HOSINO_WG_REQUEST_ID_SIZE]);
esp_err_t hosino_console_wg_config_save(const hosino_console_wg_profile_t *profile);
