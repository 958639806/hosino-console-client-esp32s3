// SPDX-License-Identifier: Apache-2.0
#include "BiliBili.hpp"
#include "BiliWifiPolicy.h"

namespace {
using namespace esp_brookesia::apps;
struct MediaContext {
    hosino_media_player_handle_t handle = nullptr;
    hosino_bili_wifi_policy_t wifi{};
    bool network = false;
} context;

esp_err_t stop(void *opaque)
{
    auto &ctx = *static_cast<MediaContext *>(opaque);
    esp_err_t result=ESP_OK;
    if (ctx.handle) {
        result=hosino_media_player_destroy(ctx.handle);
        if (result==ESP_OK) { ctx.handle=nullptr; ctx.network=false; }
    }
    /* Even failed teardown must not silently leave global modem sleep disabled.
     * Retain the media handle on failure and retain a failed restore for retry. */
    (void)hosino_bili_wifi_leave(&ctx.wifi);
    /* A restore-only failure must not keep Worker::media_active true after
     * successful destroy. The static policy retains that retry separately. */
    return result;
}
esp_err_t prepareOpen(void *opaque)
{
    auto &ctx = *static_cast<MediaContext *>(opaque);
    esp_err_t result = stop(opaque);
    if (result != ESP_OK) return result;
    /* Refuse a new acquisition while an old restore remains unresolved, but
     * never report a freed player as active merely for that policy failure. */
    return ctx.wifi.owned?hosino_bili_wifi_leave(&ctx.wifi):ESP_OK;
}

hosino_media_player_config_t mediaConfig(hosino_media_video_cb_t callback,void *callback_context)
{
    hosino_media_player_config_t config{};
    config.owner = HOSINO_MEDIA_OWNER_VIDEO;
    config.enable_video = true;
    config.allow_video_without_audio = false;
    config.max_width = 480;
    config.max_height = 480;
    config.render_fps = 30;
    config.video_decoder = HOSINO_MEDIA_DECODER_ESPRESSIF;
    config.video_cb = callback;
    config.video_ctx = callback_context;
    return config;
}

esp_err_t finishOpen(void *opaque,esp_err_t result)
{
    auto &ctx = *static_cast<MediaContext *>(opaque);
    if (result == ESP_OK) result = hosino_media_player_start(ctx.handle);
    if (result != ESP_OK) {
        const esp_err_t cleanup = stop(opaque);
        if (cleanup != ESP_OK) return cleanup;
    }
    return result;
}

esp_err_t open(void *opaque, const BiliPlaybackRequest &request,
               hosino_media_video_cb_t callback, void *callback_context)
{
    auto &ctx = *static_cast<MediaContext *>(opaque);
    esp_err_t result = prepareOpen(opaque);
    if (result != ESP_OK) return result;
    auto config=mediaConfig(callback,callback_context);
    config.network_video_width=request.video_width;
    config.network_video_height=request.video_height;
    config.network_video_fps=request.video_fps;
    config.optimize_network_vod=request.on_demand;
    config.exchange_vod_video_frames=request.on_demand;
    config.network_audio_sample_rate=request.audio_sample_rate;
    result = hosino_media_player_create(&config, &ctx.handle);
    if (result == ESP_OK)
        result = hosino_media_player_open_network(ctx.handle, request.stream_url,
                                                  request.allowed_base_url, request.device_token);
    if (result==ESP_OK) {
        ctx.network=true;
        ESP_LOGI("bili_wifi","STREAM_RX window=%d mailbox=%d",CONFIG_LWIP_TCP_WND_DEFAULT,CONFIG_LWIP_TCP_RECVMBOX_SIZE);
        result=hosino_bili_wifi_enter(&ctx.wifi);
    }
    return finishOpen(opaque,result);
}

esp_err_t openLocal(void *opaque,const char *path,hosino_media_video_cb_t callback,void *callback_context)
{
    auto &ctx = *static_cast<MediaContext *>(opaque);
    esp_err_t result = prepareOpen(opaque);
    if (result != ESP_OK) return result;
    const auto config=mediaConfig(callback,callback_context);
    result=hosino_media_player_create(&config,&ctx.handle);
    if(result==ESP_OK) result=hosino_media_player_open(ctx.handle,path);
    return finishOpen(opaque,result);
}

esp_err_t seekLocal(void *opaque,uint64_t position_ms)
{
    auto &ctx = *static_cast<MediaContext *>(opaque);
    return ctx.handle&&!ctx.network?hosino_media_player_seek(ctx.handle,position_ms):ESP_ERR_INVALID_STATE;
}
esp_err_t pause(void *opaque, bool paused)
{
    auto &ctx = *static_cast<MediaContext *>(opaque);
    if (!ctx.handle) return ESP_ERR_INVALID_STATE;
    if (!ctx.network) return paused?hosino_media_player_pause(ctx.handle):hosino_media_player_resume(ctx.handle);
    if (paused) {
        const esp_err_t result=hosino_media_player_pause(ctx.handle);
        if (result==ESP_OK) (void)hosino_bili_wifi_leave(&ctx.wifi);
        return result;
    }
    esp_err_t result=hosino_bili_wifi_enter(&ctx.wifi);
    if (result==ESP_OK) result=hosino_media_player_resume(ctx.handle);
    if (result!=ESP_OK) (void)hosino_bili_wifi_leave(&ctx.wifi);
    return result;
}
esp_err_t volume(void *opaque, int value)
{
    auto &ctx = *static_cast<MediaContext *>(opaque);
    return ctx.handle ? hosino_media_player_set_volume(ctx.handle, value) : ESP_ERR_INVALID_STATE;
}
esp_err_t snapshot(void *opaque, BiliMediaSnapshot &out)
{
    auto &ctx = *static_cast<MediaContext *>(opaque);
    if (!ctx.handle) { out = {}; (void)hosino_bili_wifi_leave(&ctx.wifi); return ESP_OK; }
    const esp_err_t result = hosino_media_player_poll(ctx.handle);
    hosino_media_player_snapshot_t value{};
    const esp_err_t copied = hosino_media_player_get_snapshot(ctx.handle, &value);
    if (copied != ESP_OK) { (void)hosino_bili_wifi_leave(&ctx.wifi);return copied; }
    out.state = value.state;
    out.error = value.last_error != ESP_OK ? value.last_error : result;
    if (out.error != ESP_OK) out.state = HOSINO_MEDIA_ERROR;
    out.seeking = value.seeking;
    out.position_ms = value.position_ms;
    out.duration_ms = value.duration_ms;
    if (result!=ESP_OK||value.state==HOSINO_MEDIA_PAUSED||value.state==HOSINO_MEDIA_FINISHED||value.state==HOSINO_MEDIA_ERROR)
        (void)hosino_bili_wifi_leave(&ctx.wifi);
    // The snapshot was copied. Publish terminal poll errors through it just
    // like asynchronous decoder errors, so the UI can offer the same retry.
    return ESP_OK;
}
} // namespace

void hosino_bili_install_media_hooks(esp_brookesia::apps::BiliBili *app)
{
    if (!app) return;
    BiliMediaHooks hooks{};
    hooks.context = &context;
    hooks.open = open;
    hooks.stop = stop;
    hooks.pause = pause;
    hooks.volume = volume;
    hooks.snapshot = snapshot;
    hooks.openLocal = openLocal;
    hooks.seekLocal = seekLocal;
    app->setMediaHooks(hooks);
}
