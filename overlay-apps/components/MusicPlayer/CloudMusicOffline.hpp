// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include "esp_err.h"

namespace esp_brookesia::apps::ncm {
struct Item;
struct SongDetails;

namespace offline {
// Synthetic IDs for files copied to /Music are disjoint from NetEase song IDs.
constexpr bool isLocalFile(uint64_t id) { return (id>>63)!=0; }
enum class Stage { Idle, Downloading, Ready, Cancelled, Failed };
struct Status {
    Stage stage=Stage::Idle;
    uint64_t id=0;
    uint32_t received=0, total=0;
    esp_err_t error=ESP_OK;
};

// Start only with a freshly authorized download URL for this song. The caller
// owns the account check. No session cookie or bridge token is sent to the CDN.
// The worker copies the input strings and retains the immutable details.
esp_err_t start(const Item &song,const char *authorizedDownloadUrl,const char *format,
                uint32_t expectedBytes,std::shared_ptr<const SongDetails> details,unsigned bitrate,
                const char *attribution=nullptr);
void cancel();
Status status();

// Blocking card operations for the control worker. offset counts saved tracks.
esp_err_t list(unsigned offset,Item *out,unsigned capacity,unsigned &count,bool &more);
// The playback facade acquires its own card lease when opening the returned path.
esp_err_t resolve(uint64_t id,char *path,size_t pathCapacity,Item *song=nullptr,unsigned *bitrate=nullptr);
std::shared_ptr<SongDetails> readDetails(uint64_t id);
}
}
