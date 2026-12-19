// SPDX-License-Identifier: Apache-2.0
#include "dy_media.h"
#include "dy_feed_fit.h"
#include "src/misc/cache/instance/lv_image_cache.h"
#include "BiliWifiPolicy.h"
#include "video_view_math.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <algorithm>
#include <cstring>

namespace {
// Never share BiliBili's player context. A stop from a background app must
// not tear down the next foreground player's audio or decoder.
hosino_media_player_handle_t player;
hosino_bili_wifi_policy_t wifi;

struct Frame {
    uint8_t *pixels;
    size_t capacity;
    uint16_t w, h;
    void release() { heap_caps_free(pixels); *this = {}; }
};

// The decoder owns submitted frames until they are exchanged here. The
// mailbox collapses late frames instead of building up latency behind audio.
StaticSemaphore_t storage;
SemaphoreHandle_t frameLock()
{
    static SemaphoreHandle_t lock = xSemaphoreCreateMutexStatic(&storage);
    return lock;
}
Frame pending;
bool ready, accepting;

// Only the GUI touches these. A worker may stop at any point without freeing
// the frame still referenced by LVGL or its synchronous TE presenter.
Frame shown;
lv_obj_t *attached;
dy_media_presenter_t presenter;
alignas(16) uint16_t blank[8];
int lastW, lastH;

// This one scratch surface is owned by the UI thread. The presenter copies
// its pixels synchronously to an independent TE snapshot. The decoder only
// exchanges full-size frames, so clean mode always has the latest original.
static_assert(DY_FEED_W % 8 == 0 && DY_PORTRAIT_W * 5 == DY_FEED_W * 6);
constexpr size_t fitBytes = DY_FEED_W * DY_FEED_H * sizeof(uint16_t);
uint16_t *fitPixels;
struct FitStats {
    int64_t since = 0, total = 0;
    unsigned frames = 0, direct = 0, peak = 0;
} fitStats;

void discardFit()
{
    if (!fitPixels) return;
    heap_caps_free(fitPixels);
    fitPixels = nullptr;
    fitStats = {};
}

void bindSurface(lv_obj_t *canvas, void *pixels, int w, int h)
{
    if (presenter) presenter(canvas, nullptr);
    lv_canvas_set_buffer(canvas, pixels, w, h, LV_COLOR_FORMAT_RGB565);
    lv_obj_set_size(canvas, w, h);
    lv_image_set_pivot(canvas, w / 2, h / 2);
    lv_image_set_scale(canvas, LV_SCALE_NONE);
    lv_obj_center(canvas);
}

void presentFit(lv_obj_t *canvas, const Frame &next)
{
    const int64_t start = esp_timer_get_time();
    dy_feed_fit_rgb565(fitPixels, reinterpret_cast<const uint16_t *>(next.pixels));
    const int64_t finish = esp_timer_get_time();
    const unsigned us = static_cast<unsigned>(finish - start);
    ++fitStats.frames;
    fitStats.total += us;
    if (us > fitStats.peak) fitStats.peak = us;
    if (presenter && presenter(canvas, reinterpret_cast<uint8_t *>(fitPixels))) {
        ++fitStats.direct;
    } else {
        // The pointer and geometry have not changed. Drop any decoded image
        // cache before LVGL composites a visible overlay or a new layout.
        lv_image_cache_drop(lv_canvas_get_draw_buf(canvas));
        lv_obj_invalidate(canvas);
    }
    if (finish - fitStats.since >= 2000000) {
        ESP_LOGI("dy_fit", "frames=%u direct=%u fallback=%u scale_avg_us=%u scale_max_us=%u",
                 fitStats.frames, fitStats.direct, fitStats.frames - fitStats.direct,
                 static_cast<unsigned>(fitStats.total / fitStats.frames), fitStats.peak);
        fitStats = {};
        fitStats.since = finish;
    }
}

void enableFrames(bool on)
{
    xSemaphoreTake(frameLock(), portMAX_DELAY);
    accepting = on;
    ready = false;
    pending.release();
    xSemaphoreGive(frameLock());
}

esp_err_t acceptFrame(const hosino_media_video_frame_t *f, void *)
{
    if (!f || !f->data || !f->width || !f->height || f->width > 480 || f->height > 480 ||
        f->stride_bytes != f->width * 2U || f->bytes < f->stride_bytes * f->height) return ESP_ERR_INVALID_SIZE;
    if (xSemaphoreTake(frameLock(), 0) != pdTRUE) return ESP_OK;
    if (!accepting) { xSemaphoreGive(frameLock()); return ESP_OK; }
    const size_t size = f->stride_bytes * f->height;
    if (!hosino_media_exchange_video_frame(f->owner, f->data, size, &pending.pixels, &pending.capacity)) {
        if (pending.capacity < size) {
            auto *buf = static_cast<uint8_t *>(heap_caps_aligned_alloc(64, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            if (!buf) { xSemaphoreGive(frameLock()); return ESP_ERR_NO_MEM; }
            pending.release();
            pending.pixels = buf;
            pending.capacity = size;
        }
        memcpy(pending.pixels, f->data, size);
    }
    pending.w = f->width;
    pending.h = f->height;
    ready = true;
    xSemaphoreGive(frameLock());
    return ESP_OK;
}

void deleted(lv_event_t *event)
{
    if (lv_event_get_current_target(event) == attached) {
        attached = nullptr;
        discardFit();
        shown.release();
    }
}
} // namespace

esp_err_t dy_media_stop(void)
{
    // No frame mutex held during stop: ESP Player joins the renderer callback.
    enableFrames(false);
    // Return the modem to its old setting before destroy releases the board
    // audio lease. A different app may acquire that lease immediately.
    // If the radio is offline the policy retains the retry, not the player.
    (void)hosino_bili_wifi_leave(&wifi);
    const esp_err_t result = hosino_media_player_destroy(player);
    if (result == ESP_OK) player = nullptr;
    return result;
}

esp_err_t dy_media_open(const char *url, const char *base, const char *token,
                        uint16_t width, uint16_t height, uint16_t fps, uint32_t pcm_hz)
{
    esp_err_t result = dy_media_stop();
    if (result != ESP_OK) return result;
    if (wifi.owned && (result = hosino_bili_wifi_leave(&wifi)) != ESP_OK) return result;
    hosino_media_player_config_t cfg{};
    cfg.owner = HOSINO_MEDIA_OWNER_VIDEO;
    cfg.enable_video = true;
    cfg.max_width = cfg.max_height = 480;
    cfg.render_fps = 30;
    cfg.video_decoder = HOSINO_MEDIA_DECODER_ESPRESSIF;
    cfg.video_cb = acceptFrame;
    cfg.network_video_width = width;
    cfg.network_video_height = height;
    cfg.network_video_fps = fps;
    cfg.network_audio_sample_rate = pcm_hz;
    cfg.optimize_network_vod = cfg.exchange_vod_video_frames = true;
    result = hosino_media_player_create(&cfg, &player);
    if (result == ESP_OK) result = hosino_media_player_open_network(player, url, base, token);
    if (result == ESP_OK) result = hosino_bili_wifi_enter(&wifi);
    if (result == ESP_OK) {
        enableFrames(true);
        result = hosino_media_player_start(player);
    }
    if (result != ESP_OK) {
        const esp_err_t cleanup = dy_media_stop();
        if (cleanup != ESP_OK) return cleanup;
    }
    return result;
}

esp_err_t dy_media_pause(bool paused)
{
    if (!player) return ESP_ERR_INVALID_STATE;
    if (paused) {
        const auto err = hosino_media_player_pause(player);
        if (err == ESP_OK) (void)hosino_bili_wifi_leave(&wifi);
        return err;
    }
    auto err = hosino_bili_wifi_enter(&wifi);
    if (err == ESP_OK) err = hosino_media_player_resume(player);
    if (err != ESP_OK) (void)hosino_bili_wifi_leave(&wifi);
    return err;
}

esp_err_t dy_media_volume(int value)
{
    return player ? hosino_media_player_set_volume(player, value) : ESP_ERR_INVALID_STATE;
}

esp_err_t dy_media_poll(hosino_media_player_snapshot_t *out)
{
    if (!out) return ESP_ERR_INVALID_ARG;
    *out = {};
    if (!player) return ESP_OK;
    const auto polled = hosino_media_player_poll(player);
    const auto copied = hosino_media_player_get_snapshot(player, out);
    if (copied != ESP_OK) return copied;
    if (out->last_error == ESP_OK) out->last_error = polled;
    if (out->last_error != ESP_OK) out->state = HOSINO_MEDIA_ERROR;
    if (out->state == HOSINO_MEDIA_ERROR || out->state == HOSINO_MEDIA_FINISHED ||
        out->state == HOSINO_MEDIA_PAUSED) (void)hosino_bili_wifi_leave(&wifi);
    return ESP_OK;
}

void dy_media_set_presenter(dy_media_presenter_t fn) { presenter = fn; }

bool dy_media_set_feed_fit(lv_obj_t *canvas, bool enable)
{
    if (!canvas || canvas != attached || !shown.pixels) return false;
    if (!enable || shown.w != DY_PORTRAIT_W || shown.h != DY_PORTRAIT_H) {
        if (fitPixels) {
            bindSurface(canvas, shown.pixels, shown.w, shown.h);
            discardFit();
        }
        return false;
    }
    if (fitPixels) return true;
    fitPixels = static_cast<uint16_t *>(heap_caps_aligned_alloc(
        64, fitBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!fitPixels) {
        ESP_LOGW("dy_fit", "no fit buffer, using LVGL scaling");
        return false;
    }
    dy_feed_fit_rgb565(fitPixels, reinterpret_cast<const uint16_t *>(shown.pixels));
    bindSurface(canvas, fitPixels, DY_FEED_W, DY_FEED_H);
    fitStats.since = esp_timer_get_time();
    return true;
}

void dy_media_detach(lv_obj_t *canvas)
{
    if (canvas && canvas != attached) return;
    if (attached) {
        if (presenter) presenter(attached, nullptr);
        lv_obj_remove_event_cb(attached, deleted);
        lv_canvas_set_buffer(attached, blank, 1, 1, LV_COLOR_FORMAT_RGB565);
        attached = nullptr;
    }
    discardFit();
    shown.release();
}

bool dy_media_present(lv_obj_t *canvas, int viewport_w, int viewport_h)
{
    if (!canvas || viewport_w <= 0 || viewport_h <= 0 || xSemaphoreTake(frameLock(), 0) != pdTRUE) return false;
    if (!ready) { xSemaphoreGive(frameLock()); return false; }
    // Take the buffer out of the mailbox, leaving the producer free to run
    // while the GUI is copying a snapshot to the panel.
    Frame next = pending;
    pending = {};
    ready = false;
    xSemaphoreGive(frameLock());
    if (canvas != attached) {
        dy_media_detach(attached);
        if (!lv_obj_add_event_cb(canvas, deleted, LV_EVENT_DELETE, nullptr)) { next.release(); return false; }
        attached = canvas;
    }
    const bool changed = shown.w != next.w || shown.h != next.h;
    if (fitPixels && changed) dy_media_set_feed_fit(canvas, false);
    const bool layout = changed || viewport_w != lastW || viewport_h != lastH;
    const bool native = next.w <= viewport_w && next.h <= viewport_h;
    if (fitPixels) {
        presentFit(canvas, next);
    } else if (layout || !native || !presenter || !presenter(canvas, next.pixels)) {
        lv_canvas_set_buffer(canvas, next.pixels, next.w, next.h, LV_COLOR_FORMAT_RGB565);
        if (layout) {
            lastW = viewport_w;
            lastH = viewport_h;
            lv_obj_set_size(canvas, next.w, next.h);
            lv_image_set_pivot(canvas, next.w / 2, next.h / 2);
            lv_image_set_scale(canvas, native ? LV_SCALE_NONE :
                hosino_video_scale_256(HOSINO_VIDEO_FIT, next.w, next.h, viewport_w, viewport_h));
            lv_obj_center(canvas);
        }
    }
    // LVGL has dropped the old image. Only now may the next decoder callback
    // exchange it for freshly decoded pixels. Never overwrite a newer frame.
    std::swap(shown, next);
    if (next.pixels && xSemaphoreTake(frameLock(), 0) == pdTRUE) {
        if (accepting && !pending.pixels) std::swap(next, pending);
        xSemaphoreGive(frameLock());
    }
    next.release();
    return true;
}
