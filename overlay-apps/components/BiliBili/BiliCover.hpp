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
    const uint8_t *pixels=nullptr;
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
    static std::unique_ptr<CoverStore> create();
    ~CoverStore();
    static void operator delete(void *) noexcept;
    bool desired(const char *const *urls,size_t count);
    CoverPtr copy(const char *url);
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
    };
    SemaphoreHandle_t _mutex=nullptr;
    std::atomic<uint32_t> _epoch{1};
    std::atomic<bool> _disabled{true};
    char _wanted[VisibleLimit][UrlCapacity]{};
    size_t _wantedCount=0;
    int _loadingSlot=-1;
    Entry _entries[Slots];
    uint32_t _clock=0;
    esp_http_client_handle_t _http=nullptr;
    char _origin[24]{};
};
} // namespace esp_brookesia::apps::bili
