// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "lvgl.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Called only by the GUI thread, with a replacement for an existing canvas
 * of the same dimensions. True means a new snapshot was published for TE.
 * Pass NULL pixels when detaching the canvas to stop observing its redraws. */
bool hosino_lcd_video_frame(lv_obj_t *canvas, uint8_t *pixels);
void hosino_lcd_video_init(lv_display_t *display);
bool hosino_lcd_present_video_pixels(const lv_area_t *area, const uint16_t *pixels);

#ifdef __cplusplus
}
#endif
