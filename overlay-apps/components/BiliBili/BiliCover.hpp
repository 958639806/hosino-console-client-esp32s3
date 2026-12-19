// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include "esp_http_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

namespace esp_brookesia::apps::bili {
struct CoverImage final {
    static constexpr unsigned Width=128, Height=72, Bytes=Width*Height*2;
    static constexpr unsigned FeedWidth=224, FeedHeight=126, FeedBytes=FeedWidth*FeedHeight*2;
    static constexpr unsigned AvatarSize=64, AvatarBytes=AvatarSize*AvatarSize*2;
    const uint8_t *pixels=nullptr;
    // A native-size home tile, if available. Both buffers are immutable and
    // share the lifetime of the same lease, even after a mode or page change.
    const uint8_t *feed=nullptr;
    // A portrait lease never aliases a landscape cover, even for the same URL.
    const uint8_t *avatar=nullptr;
    ~CoverImage();
    static void operator delete(void *) noexcept;
};
using CoverPtr=std::shared_ptr<const CoverImage>;

// No LVGL calls. The app's existing control worker is the sole service caller.
// desired/copy/disable may be called by the GUI. UI MUST detach its canvas
// before releasing the immutable CoverPtr; never retain a raw unleased buffer.
class CoverStore final {
public:
    static constexpr size_t VisibleLimit=6, Slots=12, UrlCapacity=384, CompressedLimit=16*1024;
    static constexpr size_t FeedLimit=6, FeedCompressedLimit=32*1024;
    static constexpr size_t AvatarSlots=12, AvatarLimit=6;
    static std::unique_ptr<CoverStore> create();
    ~CoverStore();
    static void operator delete(void *) noexcept;
    bool desired(const char *const *urls,size_t count);
    bool desired(const char *const *urls,size_t count,const char *const *avatars,size_t avatarCount);
    void preferFeed(bool enabled) { _preferFeed.store(enabled); }
    CoverPtr copy(const char *url);
    CoverPtr copyAvatar(const char *url);
    bool service(bool (*active)(void *),void *context,void (*beforeFetch)(void *)=nullptr);
    void disable();
    // Worker only. Releases the unauthenticated CDN socket before other network work.
    void closeHttp();
private:
    CoverStore()=default;
    struct Entry {
        char url[UrlCapacity]{};
        CoverPtr image;
        uint32_t touched=0;
        int64_t retry_after=0;
        bool feedAttempted=false;
    };
    SemaphoreHandle_t _mutex=nullptr;
    std::atomic<uint32_t> _epoch{1};
    std::atomic<bool> _disabled{true};
    std::atomic<bool> _preferFeed{false};
    char _wanted[VisibleLimit+AvatarLimit][UrlCapacity]{};
    size_t _wantedCount=0,_wantedAvatars=0;
    bool _avatarTurn=false;
    int _loadingSlot=-1;
    Entry _entries[Slots+AvatarSlots];
    uint32_t _clock=0;
    esp_http_client_handle_t _http=nullptr;
    char _origin[24]{};
};
} // namespace esp_brookesia::apps::bili
