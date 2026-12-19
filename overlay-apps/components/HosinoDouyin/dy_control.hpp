// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace dy {
enum class Tab : uint8_t { Recommend, Following, Picks, Search, Saved, History, Author, Comments, Hot,
                           New, Real, Comic, Ai, Prestige, Local, Episodes, Account,
                           Me, MyPosts, MyLikes, MyFavorites, MyHistory,
                           CloudHistory, CloudFavorites, CloudLikes };
constexpr int ProfilePageSize=12, ProfileMaxOffset=120;
constexpr int EpisodePageSize=30, PosterSlots=6;
constexpr int CloudMaxOffset=114;
constexpr int LoginQrSize=208;
constexpr size_t LoginQrBytes=LoginQrSize*LoginQrSize/8;
struct ProfileInfo {
    char nickname[112]{}, signature[336]{}, following[32]{}, followers[32]{}, liked[32]{}, works[32]{};
};
enum class Profile : uint8_t { Standard, Lite, Clear };
enum class Op : uint8_t { Feed, Play, Mark, Comments, Clear, Stop, Account, BeginLogin, CancelLogin, Posters=10 };
enum class Status : uint8_t { Loading, Listed, Playing, Paused, Finished, Error };
// Optional Hongguo fields. Unknown means the bridge only supplied legacy flags.
enum class Catalogue : uint8_t { Unknown, Mobile, Web, Local, Merged };
enum class EpisodeOrigin : uint8_t { Unknown, Mobile, Web, Local, Licensed, Catalogue };
enum class Availability : uint8_t { Unknown, Full, Preview, Retry, Listed, Restricted, Unavailable, Protected };
enum class PlayIssue : uint8_t { None, Refresh, Account };
struct Item {
    char id[20]{}, title[264]{}, author[112]{}, likes[16]{};
    uint32_t ms=0;
    uint16_t number=0, total=0;
    bool playable=true, saved=false, preview=false, local=false, web=false, licensed=false, retryable=false;
    char vid[48]{};
    EpisodeOrigin origin=EpisodeOrigin::Unknown;
    Availability availability=Availability::Unknown;
    bool canCheckFull=false;
};
struct Command {
    Op op=Op::Stop;
    Tab tab=Tab::Recommend;
    Profile profile=Profile::Standard;
    char query[104]{}, id[20]{}, next[20]{};
    uint32_t serial=0, seek=0, requestId=0;
    int offset=0;
    bool refresh=false, saved=false, drama=false;
};
// Episode rows often omit duration. Only /prepare knows the length of the
// stream selected today, which can be shorter than a saved bookmark.
constexpr uint32_t preparedSeek(const Command &cmd,uint32_t durationMs){
    if(!cmd.drama||cmd.op!=Op::Play)return cmd.seek;
    return durationMs>600&&cmd.seek<durationMs-600?cmd.seek:0;
}
struct ModelFields {
    Item current{};
    ProfileInfo profile{};
    char message[112]{}, intro[736]{};
    char account[24]{};
    int webCount=-1;
    int16_t mobileCount=-1;
    Catalogue catalogue=Catalogue::Unknown;
    PlayIssue playIssue=PlayIssue::None;
    uint32_t serial=0, position=0, revision=0;
    unsigned reply=0;
    int count=0, offset=-1;
    bool more=false, saved=false, checking=false;
    bool qrLogin=false, qrReady=false;
    Status state=Status::Loading;
    Tab tab=Tab::Recommend;
};
struct Model : ModelFields {
    // Only [0,count) is valid. Never copy an unused episode array on every
    // playback tick or while preparing a new page.
    Item rows[EpisodePageSize]{};
    void readFrom(const Model &other) {
        static_cast<ModelFields &>(*this)=other;
        for(int i=0;i<count;i++)rows[i]=other.rows[i];
    }
};
// UI thread. Changing the serial invalidates every previous clip or request.
bool start();
void shutdown();
bool send(const Command &cmd);
void pause(bool value);
void cancelComments();
void volume(int value);
bool snapshot(Model &out);
// Transient 1-bit image (MSB first, black=1). Only the currently pending
// account request can supply it. The caller must clear its copy on exit.
bool copyLoginQr(uint32_t serial,uint8_t *bits,size_t bytes);
// Best-effort Hongguo covers only, while idle/after a completed page. Never
// waits for the worker or publishes a new list. Use the new serial only on
// success; a later command with a different serial cancels pending covers.
bool requestPosters(uint32_t serial,const Item *items,int count,int first);
// Returns one new 128 x 168 RGB565 cover owned by the caller, or nullptr.
uint8_t *takePoster(uint32_t serial,int &slot);
void saveProgress(const char *sid,uint16_t number,uint32_t ms);
void loadProgress(const char *sid,uint16_t &number,uint32_t &ms);
}
