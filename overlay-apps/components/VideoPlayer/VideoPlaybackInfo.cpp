// SPDX-License-Identifier: Apache-2.0
#include "VideoPlaybackInfo.hpp"
#include "VideoPlayer.hpp"

#include <cstdio>
#include <cstring>
#include <inttypes.h>
#include "bsp/esp-bsp.h"
#include "ff.h"
#include "diskio_sdmmc.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "hosino_buttons.h"
#include "hosino_chat_fonts.h"
#include "storage_service.h"

namespace esp_brookesia::apps {
namespace {
portMUX_TYPE clip_lock = portMUX_INITIALIZER_UNLOCKED;

uint64_t file_bytes(const char *path)
{
    constexpr size_t prefix = sizeof(STORAGE_SERVICE_MOUNT_POINT) - 1;
    if (!bsp_sdcard || strncmp(path, STORAGE_SERVICE_MOUNT_POINT "/", prefix + 1)) return 0;
    const BYTE drive = ff_diskio_get_pdrv_card(bsp_sdcard);
    if (drive >= FF_VOLUMES || drive > 9) return 0;
    char volume_path[HOSINO_MEDIA_PATH_MAX];
    const int n = snprintf(volume_path, sizeof(volume_path), "%u:%s", unsigned(drive), path + prefix);
    if (n <= 0 || size_t(n) >= sizeof(volume_path)) return 0;
    // FatFs exposes the full 64-bit exFAT file size even on a 32-bit VFS.
    FILINFO info{};
    return f_stat(volume_path, &info) == FR_OK && !(info.fattrib & AM_DIR) ? info.fsize : 0;
}

lv_obj_t *line(lv_obj_t *panel, lv_color_t color)
{
    lv_obj_t *text = lv_label_create(panel);
    lv_obj_set_width(text, lv_pct(100));
    lv_label_set_long_mode(text, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_color(text, color, 0);
    return text;
}
} // namespace

void VideoPlaybackInfo::opened(const char *path, hosino_media_decoder_t decoder)
{
    File next{};
    strlcpy(next.path, path, sizeof(next.path));
    next.decoder = decoder;
    next.bytes = file_bytes(path);
    portENTER_CRITICAL(&clip_lock);
    _file = next;
    ++_revision;
    portEXIT_CRITICAL(&clip_lock);
}

void VideoPlaybackInfo::update(const hosino_media_player_snapshot_t &s)
{
    portENTER_CRITICAL(&clip_lock);
    if (_file.duration_ms != s.duration_ms || _file.width != s.source_width ||
        _file.height != s.source_height || _file.fps != s.source_fps) {
        _file.duration_ms = s.duration_ms;
        _file.width = s.source_width;
        _file.height = s.source_height;
        _file.fps = s.source_fps;
        ++_revision;
    }
    portEXIT_CRITICAL(&clip_lock);
}

void VideoPlaybackInfo::keys(VideoPlayer *player, bool active)
{
    if (!_keys_requested && active) {
        _keys_ready = hosino_buttons_init() == ESP_OK;
    } else if (_keys_requested && !active && _keys_ready) {
        hosino_buttons_set_active(false);
        _keys_ready = false;
    }
    _keys_requested = active;
    if (!active || !_keys_ready) return;
    // The existing 16 ms GUI timer owns input. Frame-ready wakeups can arrive earlier.
    const uint32_t now = lv_tick_get();
    if (now - _last_poll < 15) return;
    _last_poll = now;
    hosino_buttons_set_active(true);
    hosino_buttons_poll(now);
    hosino_button_event_t key{};
    while (hosino_buttons_take_event(&key)) {
        // Seen from the screen with USB below: BOOT (left), PWR (middle), GPIO18 (right).
        switch (key.button) {
        case HOSINO_BUTTON_BOOT:
            if (player->toggleInfoOverlay()) ESP_LOGI("VideoPlayer", "VIDEO_KEY left info=%d", visible());
            break;
        case HOSINO_BUTTON_POWER:
            if (player->shortcutTogglePause()) ESP_LOGI("VideoPlayer", "VIDEO_KEY middle pause_toggle");
            break;
        case HOSINO_BUTTON_USER:
            player->shortcutToggleMenu();
            break;
        }
    }
}

void VideoPlaybackInfo::toggle(lv_obj_t *viewport)
{
    if (_panel) {
        hide();
        return;
    }
    _panel = lv_obj_create(viewport);
    lv_obj_remove_style_all(_panel);
    lv_obj_set_size(_panel, lv_pct(84), LV_SIZE_CONTENT);
    lv_obj_set_style_max_height(_panel, lv_pct(87), 0);
    lv_obj_center(_panel);
    lv_obj_set_style_radius(_panel, 12, 0);
    lv_obj_set_style_bg_color(_panel, lv_color_hex(0x171820), 0);
    lv_obj_set_style_bg_opa(_panel, LV_OPA_90, 0);
    lv_obj_set_style_pad_all(_panel, 14, 0);
    lv_obj_set_style_pad_row(_panel, 6, 0);
    lv_obj_set_style_text_font(_panel, &hosino_chat_font_16, 0);
    lv_obj_set_flex_flow(_panel, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(_panel, LV_DIR_VER);
    lv_obj_add_event_cb(_panel, [](lv_event_t *e) {
        auto *self = static_cast<VideoPlaybackInfo *>(lv_event_get_user_data(e));
        self->_panel = self->_name = self->_details = self->_path = nullptr;
    }, LV_EVENT_DELETE, this);
    _name = line(_panel, lv_color_white());
    _details = line(_panel, lv_color_hex(0xd7d8e2));
    _path = line(_panel, lv_color_hex(0xaabacf));
    portENTER_CRITICAL(&clip_lock);
    _shown_revision = _revision - 1;
    portEXIT_CRITICAL(&clip_lock);
    refresh();
}

void VideoPlaybackInfo::refresh()
{
    if (!_panel) return;
    portENTER_CRITICAL(&clip_lock);
    if (_shown_revision == _revision) {
        portEXIT_CRITICAL(&clip_lock);
        return;
    }
    const File file = _file;
    _shown_revision = _revision;
    portEXIT_CRITICAL(&clip_lock);

    const char *slash = strrchr(file.path, '/');
    lv_label_set_text(_name, slash ? slash + 1 : file.path);
    lv_label_set_text(_path, file.path);
    char duration[32] = "--", size[64] = "--", rate[44] = "--";
    char geometry[32] = "--", fps[20] = "--";
    if (file.duration_ms) {
        const uint64_t seconds = file.duration_ms / 1000;
        snprintf(duration, sizeof(duration), "%02" PRIu64 ":%02u:%02u",
                 seconds / 3600, unsigned(seconds / 60 % 60), unsigned(seconds % 60));
    }
    if (file.bytes) {
        snprintf(size, sizeof(size), "%" PRIu64 ".%u MiB (%" PRIu64 " B)", file.bytes >> 20,
                 unsigned((file.bytes % (1 << 20)) * 10 >> 20), file.bytes);
        if (file.duration_ms) {
            const uint64_t kbps = uint64_t(double(file.bytes) * 8.0 / double(file.duration_ms) + 0.5);
            snprintf(rate, sizeof(rate), "%" PRIu64 " kbps", kbps);
        }
    }
    if (file.width && file.height) snprintf(geometry, sizeof(geometry), "%u × %u", file.width, file.height);
    if (file.fps) snprintf(fps, sizeof(fps), "%u FPS", file.fps);
    char detail[350];
    snprintf(detail, sizeof(detail),
             "时长  %s    大小  %s\n"
             "画面  %s    %s\n"
             "格式  AVI / MJPEG    解码  %s\n"
             "平均总码率  %s（按大小和时长估算）",
             duration, size, geometry, fps,
             file.decoder == HOSINO_MEDIA_DECODER_JPEGDEC ? "JPEGDEC" : "乐鑫", rate);
    lv_label_set_text(_details, detail);
}

void VideoPlaybackInfo::hide()
{
    if (_panel) lv_obj_delete(_panel);
}
} // namespace esp_brookesia::apps
