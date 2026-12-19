// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <atomic>
#include <memory>
#include "BiliBili.hpp"
#include "BiliCover.hpp"
#include "BiliOffline.hpp"
#include "esp_http_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"

namespace esp_brookesia::apps::bili {
constexpr unsigned PageSize=10, PartCount=20;
constexpr unsigned MaxDanmakuItems=64, MaxDanmakuTextBytes=96;
enum class DanmakuStatus : uint8_t { Off, Loading, Ready, Empty, Unavailable };
struct DanmakuItem { uint32_t time_ms=0; char text[MaxDanmakuTextBytes+1]{}; };
struct DanmakuBatch {
    uint64_t cid=0;
    uint32_t start_ms=0, end_ms=0;
    unsigned count=0;
    DanmakuItem items[MaxDanmakuItems]{};
};
struct Video {
    char bvid[16]{}, title[256]{}, author[96]{}, cover[384]{};
    uint64_t cid=0, author_mid=0;
    double duration=0, resume_seconds=0;
    int64_t views=-1, danmaku=-1;
};
struct Row { Video video; uint64_t folder=0; unsigned count=0; };
struct Part { uint64_t cid=0; double duration=0; char title[128]{}; };
struct Comment {
    char id[21]{}, author[80]{}, message[385]{}, images[4][384]{};
    char avatar[384]{};
    uint64_t author_mid=0;
    unsigned likes=0,replies=0;
};
enum class CommentResult : uint8_t { None, Published, Rejected, Unverified };
enum class ExtraKind : uint8_t {
    None, Weekly, MustWatch, CategoryRanking, Creators, Series, SeriesDetail,
    NotificationReply, NotificationMention, NotificationLike, NotificationSystem,
    Following, Followers, Dynamics, DynamicDetail, Article, LiveRecommended, LiveFollowing, LiveRoom, Suggestions,
};
enum class Interaction : uint8_t { Like, Unlike, Coin, Triple, Follow, Unfollow, DynamicLike, DynamicUnlike, DynamicPost, DynamicRepost, Count };
constexpr uint16_t interactionBit(Interaction action) { return 1U << static_cast<unsigned>(action); }
enum class MediaSource : uint8_t { Video, Live, Offline };
enum class OfflineState : uint8_t { Idle, Preparing, Transferring, Saved, Cancelled, Failed };
struct ExtraItem {
    char id[25]{}, kind[16]{}, title[161]{}, text[385]{}, author[81]{}, bvid[16]{}, cover[384]{};
    char avatar[384]{};
    uint64_t mid=0, cid=0, article_id=0;
    bool active=false;
};
constexpr unsigned CatalogSize=12;
struct CatalogItem { char title[145]{}, detail[97]{}, airdate[9]{}, airtime[7]{}; uint64_t season=0; bool published=false; };
struct DirectItem {
    uint64_t mid=0;
    uint32_t timestamp=0,unread=0;
    char name[97]{}, text[769]{}, picture[384]{}, seq[26]{}, id[26]{}, bvid[16]{}, kind[16]{};
    bool mine=false,can_recall=false;
    int8_t pinned=-1,muted=-1;
};
struct DirectPage {
    uint64_t account=0,peer=0;
    unsigned page=0,count=0;
    bool more=false;
    int8_t pinned=-1,muted=-1;
    char name[97]{},avatar[384]{},latest[26]{};
    DirectItem rows[PageSize]{};
};
enum class AccountState : uint8_t { Unknown, SignedOut, SignedIn, Reauthorize };
inline bool canRequestQr(AccountState account) {
    return account==AccountState::SignedOut||account==AccountState::Reauthorize;
}
struct Model {
    uint32_t revision=0;
    uint32_t completed_serial=0;
    uint32_t playback_serial=0, seek_serial=0;
    bool ready=false, configured=false, busy=false, more=false, playing=false, paused=false, token_present=false;
    AccountState account=AccountState::Unknown;
    char base[256]{}, error[192]{}, name[96]{}, vip[80]{}, login_id[96]{}, qr_url[1024]{}, qr_status[24]{};
    int64_t qr_deadline_us=0;
    char session_id[96]{}, avatar[384]{};
    std::shared_ptr<const DirectPage> direct;
    uint32_t direct_serial=0;
    CommentResult direct_result=CommentResult::None;
    bool dm_recall=false,dm_settings=false;
    Row rows[PageSize]{}; unsigned count=0, page=1;
    Video selected{};
    char selected_description[513]{};
    uint64_t selected_views=0;
    char selected_avatar[384]{}, author_avatar[384]{};
    int64_t selected_likes=-1, selected_coins=-1, selected_favorites=-1, selected_shares=-1;
    int64_t selected_replies=-1, selected_danmaku=-1;
    Part parts[PartCount]{}; unsigned part_count=0;
    Comment comments[PageSize]{}; unsigned comment_count=0;
    char comments_bvid[16]{}, comments_root[21]{};
    unsigned comments_page=0;
    uint32_t comment_serial=0;
    CommentResult comment_result=CommentResult::None;
    bool comment_publish=false;
    int comment_sort=0;
    ExtraKind extra_kind=ExtraKind::None;
    unsigned extra_count=0, extra_page=0, extra_variant=0;
    char extra_ref[25]{}, extra_query[256]{}, extra_images[4][384]{}, extra_document[1537]{}, extra_original[25]{};
    ExtraItem extra_items[PageSize]{};
    bool watch_extras=false, live_playback=false;
    uint16_t interactions=0;
    uint32_t interaction_serial=0;
    CommentResult interaction_result=CommentResult::None;
    MediaSource media_source=MediaSource::Video;
    uint64_t live_room=0, offline_media_cid=0;
    char offline_media_path[160]{};
    OfflineState offline_state=OfflineState::Idle;
    BiliOfflineItem offline_items[PageSize]{};
    unsigned offline_count=0, offline_page=0;
    uint32_t offline_written=0, offline_total=0, offline_progress_seconds=0, offline_duration_seconds=0;
    CatalogItem catalog[CatalogSize]{}; unsigned catalog_count=0;
    char author_name[96]{}, author_description[257]{};
    uint64_t author_mid=0;
    uint64_t mid=0; int level=0; double coins=0;
    VodSettings vod{};
    VodSupport vod_support=VodSupport::Unknown;
    VodSupport offline_support=VodSupport::Unknown;
    int volume=50;
    bool danmaku_enabled=false;
    DanmakuStatus danmaku_status=DanmakuStatus::Off;
    double source_start=0, position=0, duration=0;
    hosino_media_state_t media_state=HOSINO_MEDIA_IDLE;
};
enum class Op { Feed, Search, Detail, Me, Folders, Favorites, Qr, PollQr, Logout, Favorite,
    Configure, Play, Stop, Pause, Seek, Retry, ApplyVod, CheckCapabilities, Volume, Danmaku,
    Popular, Ranking, Dynamics, History, WatchLater, Related, Author, AuthorVideos, Comments, WatchLaterWrite,
    HotSearch, AnimeSchedule, CommentReplies, CommentWrite,
    Extra, Interaction, PlayLive, OfflineList, OfflineDownload, OfflinePlay, OfflineRemove, OfflinePreview,
    DirectList, DirectHistory, DirectSend, DirectRead, DirectRecall, DirectSetting };
inline bool isVideoPage(Op op) {
    switch(op) {
        case Op::Feed: case Op::Search: case Op::Favorites: case Op::Popular: case Op::Ranking: case Op::Dynamics:
        case Op::History: case Op::WatchLater: case Op::Related: case Op::AuthorVideos: return true;
        default: return false;
    }
}
struct Command {
    Op op=Op::Feed;
    bool force_refresh=false;
    uint32_t serial=0;
    uint32_t playback_serial=0;
    int page=1, value=0;
    VodSettings vod{};
    uint64_t cid=0, folder=0, author_mid=0;
    ExtraKind extra_kind=ExtraKind::None;
    double position=0;
    char text[385]{}, token[256]{}, bvid[16]{}, root_id[21]{}, parent_id[21]{}, extra_ref[26]{};
};
// Owned exclusively by the control worker. Only immutable list rows are
// retained. Media, QR codes and pending commands never enter a page snapshot.
class BrowseCache {
public:
    ~BrowseCache();
    bool restore(const Command &,Model &,int64_t now);
    void remember(const Command &,const Model &,int64_t now);
    void clear(bool keepPublicFeed=false);
private:
    struct Page {
        Row rows[PageSize];
        Op op;
        int page;
        uint64_t owner;
        char key[sizeof(Command::text)];
        unsigned count;
        bool more;
        int64_t expires,last_used;
    };
    Page *pages[6]{};
    int64_t profile_expires=0;
};
struct Worker {
    SemaphoreHandle_t mutex=nullptr;
    QueueHandle_t queue=nullptr;
    std::atomic<bool> stop{false}, done{false}, foreground{true}, frames{false};
    std::atomic<bool> offline_cancel{false}, offline_active{false};
    BiliMediaHooks hooks{};
    std::unique_ptr<CoverStore> covers;
    BrowseCache browse;
    // Used only by the control task, never by media or CDN transfers.
    esp_http_client_handle_t browse_http=nullptr;
    int64_t browse_http_until=0;
    void closeBrowseHttp();
    std::shared_ptr<const DanmakuBatch> danmaku; // Published under mutex by the control task.
    CoverPtr offline_cover;
    char offline_cover_bvid[13]{};
    uint64_t offline_cover_cid=0;
    uint64_t danmaku_attempted_cid=0;
    Model model{};
    char token[256]{};
    uint8_t *pixels[2]{nullptr,nullptr};
    size_t capacity[2]{0,0};
    uint16_t width[2]{0,0}, height[2]{0,0};
    int displayed=-1;
    std::atomic<int> pending{-1};
    bool media_active=false;
    bool vod_fast_control=false;
    int64_t vod_pause_until=0;
    double vod_pause_position=0;
    bool native_aspect_known=false, native_aspect_supported=false;
    static std::shared_ptr<Worker> create(const BiliMediaHooks &);
    bool submit(const Command &);
    bool copy(Model &);
    bool copyDanmaku(std::shared_ptr<const DanmakuBatch> &);
    CoverPtr copyOfflineCover(const char *bvid,uint64_t cid);
    ~Worker();
    static void task(void *);
    static esp_err_t frame(const hosino_media_video_frame_t *, void *);
};
} // namespace esp_brookesia::apps::bili
