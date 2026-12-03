// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_lcd_panel_io.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Install the CO5300 native-order presenter before the LVGL task starts.
 * The wait callback returns the GPIO ISR timestamp of a fresh TE edge, or
 * zero on a bounded timeout. On timeout the presenter still sends the update.
 */
esp_err_t hosino_lcd_te_present_attach(lv_display_t *display, esp_lcd_panel_io_handle_t io,
                                     int64_t (*wait_for_te)(void));

/** Report whether an asynchronous presenter started successfully. */
bool hosino_lcd_te_present_async_active(void);

#ifdef __cplusplus
}
#endif
