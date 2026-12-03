// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include "esp_err.h"

namespace esp_brookesia::apps::bili {

struct CoverImage;
struct DanmakuBatch;

struct BiliOfflineItem {
    char bvid[13]{}, title[97]{};
    uint64_t cid=0;
    uint32_t duration_seconds=0, file_bytes=0;
};

struct BiliOfflineCallbacks {
    void *context=nullptr;
    bool (*cancelled)(void *)=nullptr;
    void (*progress)(void *, uint32_t written, uint32_t total)=nullptr;
};

// All methods run on the Bili control worker. No card lease survives a call.
class BiliOfflineStore {
public:
    static constexpr uint32_t MaxFileBytes=256U*1024U*1024U;
    static constexpr const char *AlreadySaved="该分P已下载。要更换画质，请先在离线列表删除旧版。";
    static esp_err_t download(const BiliOfflineItem &,const char *base,const char *token,
                              const char *relativeFilePath,const char *sha256,const BiliOfflineCallbacks &callbacks={},
                              const char **failure=nullptr);
    static esp_err_t list(BiliOfflineItem *items,size_t capacity,size_t offset,size_t &count,bool &more);
    static esp_err_t localPath(const char *bvid,uint64_t cid,char *path,size_t capacity);
    static esp_err_t remove(const char *bvid,uint64_t cid);
    static bool cacheCover(const char *bvid,uint64_t cid,const char *coverUrl,const BiliOfflineCallbacks &callbacks={});
    static std::shared_ptr<const CoverImage> loadCover(const char *bvid,uint64_t cid);
    static bool saveDanmaku(const char *bvid,uint64_t cid,const DanmakuBatch &batch);
    static std::shared_ptr<const DanmakuBatch> loadDanmaku(const char *bvid,uint64_t cid);
};

} // namespace esp_brookesia::apps::bili
