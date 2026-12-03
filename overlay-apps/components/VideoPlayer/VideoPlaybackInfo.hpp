// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "hosino_media_player.h"
#include "lvgl.h"

namespace esp_brookesia::apps {

class VideoPlayer;

class VideoPlaybackInfo {
public:
    // Called by the playback worker, which owns the mounted file.
    void opened(const char *path, hosino_media_decoder_t decoder);
    void update(const hosino_media_player_snapshot_t &snapshot);

    // Called only from the player's GUI thread.
    void keys(VideoPlayer *player, bool active);
    void toggle(lv_obj_t *viewport);
    bool visible() const { return _panel != nullptr; }
    lv_obj_t *surface() const { return _panel; }
    void refresh();
    void hide();

private:
    struct File {
        char path[HOSINO_MEDIA_PATH_MAX]{};
        uint64_t bytes = 0, duration_ms = 0;
        uint16_t width = 0, height = 0, fps = 0;
        hosino_media_decoder_t decoder = HOSINO_MEDIA_DECODER_ESPRESSIF;
    } _file;
    unsigned _revision = 0, _shown_revision = 0;
    bool _keys_requested = false, _keys_ready = false;
    uint32_t _last_poll = 0;
    lv_obj_t *_panel = nullptr, *_name = nullptr, *_details = nullptr, *_path = nullptr;
};

} // namespace esp_brookesia::apps
