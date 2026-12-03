#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// Start and stop are nonblocking. NOT_FINISHED means waiting for a stable bias.
esp_err_t airmouse_motion_start(void);
void airmouse_motion_stop(void);
esp_err_t airmouse_motion_status(void);
void airmouse_motion_set_tracking(bool enabled);
void airmouse_motion_set_sensitivity(float scale);
void airmouse_motion_take_delta(int8_t *dx, int8_t *dy);
void airmouse_motion_return_delta(int8_t dx, int8_t dy);

#ifdef __cplusplus
}
#endif
