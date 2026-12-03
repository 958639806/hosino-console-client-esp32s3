// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include "esp_err.h"

namespace esp_brookesia::apps::bili {

struct BiliWatchBookmark {
    char bvid[13]{};
    uint64_t cid = 0;
    uint32_t seconds = 0;
    char title[97]{};
};

struct BiliDanmakuStyle {
    uint8_t lanes=2, size=1, contrast=2, speed=1;
};

class BiliWatchPrefs {
public:
    static constexpr size_t SearchLimit = 6;
    static constexpr size_t SearchBytes = 96; // Includes the terminator.
    static constexpr size_t BookmarkLimit = 8;

    esp_err_t load();
    size_t searchCount() const { return _searchCount; }
    const char *searchAt(size_t index) const;
    esp_err_t rememberSearch(const char *term);
    esp_err_t clearSearches();

    size_t bookmarkCount() const { return _bookmarkCount; }
    const BiliWatchBookmark *bookmarkAt(size_t index) const;
    const BiliWatchBookmark *bookmark(const char *bvid) const;
    // Save after a user-initiated stop. A completed episode removes its resume point.
    esp_err_t rememberPlayback(const char *bvid, uint64_t cid, uint32_t seconds, const char *title = nullptr);
    BiliDanmakuStyle danmakuStyle() const { return _danmakuStyle; }
    esp_err_t saveDanmakuStyle(const BiliDanmakuStyle &style);

private:
    std::array<std::array<char, SearchBytes>, SearchLimit> _searches{};
    std::array<BiliWatchBookmark, BookmarkLimit> _bookmarks{};
    size_t _searchCount = 0;
    size_t _bookmarkCount = 0;
    BiliDanmakuStyle _danmakuStyle{};
};

} // namespace esp_brookesia::apps::bili
