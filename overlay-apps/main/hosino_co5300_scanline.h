// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "esp_err.h"
#include "esp_lcd_panel_io.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Read-only startup diagnostic for the CO5300 on SPI2/CS12.
 * Call after the panel has initialized, before any concurrent display access.
 * The normal display retains its original QSPI device and configuration.
 */
esp_err_t hosino_co5300_probe_scanline(esp_lcd_panel_io_handle_t io);

#ifdef __cplusplus
}
#endif
