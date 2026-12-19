// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "hosino_media_player.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A single control worker owns all five lifecycle calls. Do not call them
 * from LVGL. open closes any previous player before starting the new one.
 * Always retry stop on error, including cleanup after a failed open. */
esp_err_t dy_media_open(const char *url, const char *base, const char *token,
                        uint16_t width, uint16_t height, uint16_t fps, uint32_t pcm_hz);
esp_err_t dy_media_pause(bool paused);
esp_err_t dy_media_volume(int value);
esp_err_t dy_media_poll(hosino_media_player_snapshot_t *out);
esp_err_t dy_media_stop(void);

/* GUI task only. Use an unpadded opaque black parent, with a canvas as its
 * direct child. Present only for the currently accepted playback request.
 * detach before changing clips, hiding or deleting that canvas. */
typedef bool (*dy_media_presenter_t)(lv_obj_t *, uint8_t *);
void dy_media_set_presenter(dy_media_presenter_t presenter);
bool dy_media_present(lv_obj_t *canvas, int viewport_w, int viewport_h);
/* Opt in only on Douyin's portrait feed, after the first frame is bound.
 * Rebinds the most recent source synchronously, including while paused.
 * True means the fitted canvas is active. False keeps/restores the full
 * frame, including on allocation failure. Disable before comments or clean
 * playback. Detaching the canvas also discards its fitted surface. */
enum { DY_FEED_W = 200, DY_FEED_H = 356 };
bool dy_media_set_feed_fit(lv_obj_t *canvas, bool enable);
void dy_media_detach(lv_obj_t *canvas);

#ifdef __cplusplus
}
#endif
