// SPDX-License-Identifier: Apache-2.0
#include "BiliWatchPrefs.hpp"
#include <cstring>
#include "nvs.h"

namespace esp_brookesia::apps::bili {
namespace {
constexpr char Namespace[] = "bili_watch";
constexpr char SearchesKey[] = "searches";
constexpr char BookmarksKey[] = "bookmarks";
constexpr char DanmakuKey[] = "danmaku_style";
constexpr uint8_t Version = 1;
constexpr uint32_t MaxPositionSeconds = 86400;

struct SearchBlob {
    uint8_t version = Version;
    uint8_t count = 0;
    std::array<std::array<char, BiliWatchPrefs::SearchBytes>, BiliWatchPrefs::SearchLimit> entries{};
};

// Store fields without compiler-specific padding. Numbers use the board's little-endian order.
struct BookmarkRecord {
    char bvid[13]{};
    uint8_t cid[8]{};
    uint8_t seconds[4]{};
    char title[97]{};
};

struct BookmarkBlob {
    uint8_t version = Version;
    uint8_t count = 0;
    std::array<BookmarkRecord, BiliWatchPrefs::BookmarkLimit> entries{};
};

struct DanmakuBlob {
    uint8_t version=Version;
    BiliDanmakuStyle style{};
};
static_assert(sizeof(DanmakuBlob)==5);

bool validStyle(const BiliDanmakuStyle &style)
{
    return style.lanes>=1 && style.lanes<=3 && style.size<3 && style.contrast<3 && style.speed<3;
}

static_assert(sizeof(SearchBlob) == 578 && sizeof(BookmarkBlob) == 978);

esp_err_t readBlob(nvs_handle_t handle, const char *key, void *output, size_t expected)
{
    size_t length = expected;
    const esp_err_t result = nvs_get_blob(handle, key, output, &length);
    if (result != ESP_OK) return result;
    if (length != expected) return ESP_ERR_INVALID_SIZE;
    return static_cast<const uint8_t *>(output)[0] == Version ? ESP_OK : ESP_ERR_INVALID_VERSION;
}

esp_err_t writeBlob(const char *key, const void *blob, size_t length)
{
    nvs_handle_t handle;
    esp_err_t result = nvs_open(Namespace, NVS_READWRITE, &handle);
    if (result != ESP_OK) return result;
    result = nvs_set_blob(handle, key, blob, length);
    if (result == ESP_OK) result = nvs_commit(handle);
    nvs_close(handle);
    return result;
}

bool validBvid(const char *bvid)
{
    if (!bvid || strnlen(bvid, 13) != 12 || bvid[0] != 'B' || bvid[1] != 'V') return false;
    for (size_t i = 2; i < 12; ++i) {
        const char c = bvid[i];
        if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'))) return false;
    }
    return true;
}

// Return the longest complete UTF-8 prefix within the byte limit.
size_t utf8Prefix(const char *text, size_t limit)
{
    size_t used = 0;
    while (used < limit && text[used]) {
        const auto *bytes = reinterpret_cast<const uint8_t *>(text + used);
        const uint8_t first = bytes[0];
        const size_t width = first < 0x80 ? 1 : first >= 0xC2 && first <= 0xDF ? 2 :
                             first >= 0xE0 && first <= 0xEF ? 3 : first >= 0xF0 && first <= 0xF4 ? 4 : 0;
        if (!width || width > limit - used || first < 0x20 || first == 0x7F) break;
        for (size_t i = 1; i < width; ++i) {
            if ((bytes[i] & 0xC0) != 0x80) return used;
        }
        if ((first == 0xE0 && bytes[1] < 0xA0) || (first == 0xED && bytes[1] >= 0xA0) ||
                (first == 0xF0 && bytes[1] < 0x90) || (first == 0xF4 && bytes[1] >= 0x90)) break;
        used += width;
    }
    return used;
}

bool validSearchBlob(const SearchBlob &data)
{
    if (data.count > data.entries.size()) return false;
    for (size_t i = 0; i < data.count; ++i) {
        const auto &entry = data.entries[i];
        const size_t length = strnlen(entry.data(), entry.size());
        if (!length || length == entry.size() || utf8Prefix(entry.data(), length) != length) return false;
        for (size_t j = 0; j < i; ++j) {
            if (!strcmp(entry.data(), data.entries[j].data())) return false;
        }
    }
    return true;
}

bool readBookmarks(const BookmarkBlob &data, std::array<BiliWatchBookmark, BiliWatchPrefs::BookmarkLimit> &output)
{
    if (data.count > data.entries.size()) return false;
    for (size_t i = 0; i < data.count; ++i) {
        const auto &record = data.entries[i];
        BiliWatchBookmark entry;
        memcpy(&entry.cid, record.cid, sizeof(record.cid));
        memcpy(&entry.seconds, record.seconds, sizeof(record.seconds));
        const size_t titleLength = strnlen(record.title, sizeof(record.title));
        if (!validBvid(record.bvid) || !entry.cid || !entry.seconds || entry.seconds > MaxPositionSeconds ||
                titleLength == sizeof(record.title) || utf8Prefix(record.title, titleLength) != titleLength) return false;
        for (size_t j = 0; j < i; ++j) {
            if (!strcmp(record.bvid, output[j].bvid)) return false;
        }
        memcpy(entry.bvid, record.bvid, sizeof(record.bvid));
        memcpy(entry.title, record.title, titleLength + 1);
        output[i] = entry;
    }
    return true;
}

void encodeBookmark(BookmarkRecord &dest, const BiliWatchBookmark &source)
{
    memcpy(dest.bvid, source.bvid, sizeof(dest.bvid));
    memcpy(dest.cid, &source.cid, sizeof(dest.cid));
    memcpy(dest.seconds, &source.seconds, sizeof(dest.seconds));
    memcpy(dest.title, source.title, sizeof(dest.title));
}
}

esp_err_t BiliWatchPrefs::load()
{
    _searchCount = _bookmarkCount = 0;
    _danmakuStyle = {};
    nvs_handle_t handle;
    esp_err_t result = nvs_open(Namespace, NVS_READONLY, &handle);
    if (result != ESP_OK) return result == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : result;

    SearchBlob searches;
    esp_err_t searchResult = readBlob(handle, SearchesKey, &searches, sizeof(searches));
    if (searchResult == ESP_OK) {
        if (validSearchBlob(searches)) {
            _searches = searches.entries;
            _searchCount = searches.count;
        } else searchResult = ESP_ERR_INVALID_ARG;
    }

    BookmarkBlob bookmarks;
    esp_err_t bookmarkResult = readBlob(handle, BookmarksKey, &bookmarks, sizeof(bookmarks));
    DanmakuBlob danmaku;
    if (readBlob(handle, DanmakuKey, &danmaku, sizeof(danmaku))==ESP_OK && validStyle(danmaku.style))
        _danmakuStyle=danmaku.style;
    nvs_close(handle);
    if (bookmarkResult == ESP_OK) {
        if (readBookmarks(bookmarks, _bookmarks)) _bookmarkCount = bookmarks.count;
        else bookmarkResult = ESP_ERR_INVALID_ARG;
    }
    if (searchResult != ESP_OK && searchResult != ESP_ERR_NVS_NOT_FOUND) return searchResult;
    return bookmarkResult == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : bookmarkResult;
}

esp_err_t BiliWatchPrefs::saveDanmakuStyle(const BiliDanmakuStyle &style)
{
    if (!validStyle(style)) return ESP_ERR_INVALID_ARG;
    const DanmakuBlob blob{Version, style};
    const esp_err_t result=writeBlob(DanmakuKey, &blob, sizeof(blob));
    if (result==ESP_OK) _danmakuStyle=style;
    return result;
}

const char *BiliWatchPrefs::searchAt(size_t index) const
{
    return index < _searchCount ? _searches[index].data() : nullptr;
}

esp_err_t BiliWatchPrefs::rememberSearch(const char *term)
{
    if (!term) return ESP_ERR_INVALID_ARG;
    const size_t length = strnlen(term, SearchBytes);
    if (length == SearchBytes) return ESP_ERR_INVALID_SIZE;
    if (!length || utf8Prefix(term, length) != length) return ESP_ERR_INVALID_ARG;

    size_t index = 0;
    while (index < _searchCount && strcmp(_searches[index].data(), term)) ++index;
    if (_searchCount && !index) return ESP_OK;

    SearchBlob next;
    memcpy(next.entries[0].data(), term, length + 1);
    next.count = 1;
    for (size_t i = 0; i < _searchCount && next.count < next.entries.size(); ++i) {
        if (i != index) next.entries[next.count++] = _searches[i];
    }
    const esp_err_t result = writeBlob(SearchesKey, &next, sizeof(next));
    if (result == ESP_OK) {
        _searches = next.entries;
        _searchCount = next.count;
    }
    return result;
}

esp_err_t BiliWatchPrefs::clearSearches()
{
    const SearchBlob empty;
    const esp_err_t result = writeBlob(SearchesKey, &empty, sizeof(empty));
    if (result == ESP_OK) {
        _searches = empty.entries;
        _searchCount = 0;
    }
    return result;
}

const BiliWatchBookmark *BiliWatchPrefs::bookmarkAt(size_t index) const
{
    return index < _bookmarkCount ? &_bookmarks[index] : nullptr;
}

const BiliWatchBookmark *BiliWatchPrefs::bookmark(const char *bvid) const
{
    if (!validBvid(bvid)) return nullptr;
    for (size_t i = 0; i < _bookmarkCount; ++i) {
        if (!strcmp(_bookmarks[i].bvid, bvid)) return &_bookmarks[i];
    }
    return nullptr;
}

esp_err_t BiliWatchPrefs::rememberPlayback(const char *bvid, uint64_t cid, uint32_t seconds, const char *title)
{
    if (!validBvid(bvid) || !cid || seconds > MaxPositionSeconds) return ESP_ERR_INVALID_ARG;
    const BiliWatchBookmark *previous = bookmark(bvid);
    if (!seconds && (!previous || previous->cid != cid)) return ESP_OK;

    BookmarkBlob next;
    if (seconds) {
        BiliWatchBookmark current;
        memcpy(current.bvid, bvid, sizeof(current.bvid));
        current.cid = cid;
        current.seconds = seconds;
        const size_t length = title ? utf8Prefix(title, sizeof(current.title) - 1) : 0;
        if (length) memcpy(current.title, title, length);
        else if (previous) memcpy(current.title, previous->title, sizeof(current.title));
        if (previous == &_bookmarks[0] && previous->cid == cid && previous->seconds == seconds &&
                !strcmp(previous->title, current.title)) return ESP_OK;
        encodeBookmark(next.entries[next.count++], current);
    }
    for (size_t i = 0; i < _bookmarkCount && next.count < next.entries.size(); ++i) {
        if (&_bookmarks[i] != previous) encodeBookmark(next.entries[next.count++], _bookmarks[i]);
    }
    const esp_err_t result = writeBlob(BookmarksKey, &next, sizeof(next));
    if (result == ESP_OK) {
        (void)readBookmarks(next, _bookmarks);
        _bookmarkCount = next.count;
    }
    return result;
}

} // namespace esp_brookesia::apps::bili
