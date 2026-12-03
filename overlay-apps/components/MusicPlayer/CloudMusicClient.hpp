// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <atomic>
#include <memory>
#include <string>
#include <vector>
#include "hosino_media_player.h"
#include "esp_http_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"

namespace esp_brookesia::apps::ncm {
constexpr unsigned PageSize=12;
enum class Op { Account, Qr, CheckVerification, Forget, Search, Playlist, Library, Daily, Play, Toggle, Skip, Volume,
                Recent, Queue, PlayQueueIndex, PlayRecentIndex, CycleMode, SongDetails, Download,
                CancelDownload, Offline, PlayOffline, Quality, WebQr, WebCheck, WebCancel, WebForget };
enum class PlayMode : uint8_t { InOrder, RepeatOne, Shuffle };
enum class WebAuthorization : uint8_t { Retry, Missing, Expired, Mismatch, Ready };
constexpr size_t SessionCapacity=3968; // NVS strings support up to 4000 bytes including the terminator.
struct Item {
    uint64_t id=0;
    char name[128]{}, by[80]{};
    uint32_t duration=0;
};
struct Command {
    Op op=Op::Account;
    uint64_t id=0;
    int value=0;
    unsigned serial=0;
    bool personal=false;
    char query[96]{};
    Op sourceOp=Op::Account;
    uint64_t sourceId=0;
    Item downloadSong{}; // Own the displayed row even after its catalog page is replaced.
};
struct LyricLine {
    static constexpr unsigned MaxBytes=3*384+2;
    uint32_t ms;
    std::string text;
};
struct SongDetails {
    static constexpr int CoverSize=128;
    uint64_t id=0;
    std::unique_ptr<uint8_t[]> cover;
    std::vector<LyricLine> lyrics;
    std::string credit;
};
struct State {
    uint32_t revision=0, position=0, completed=0, authorizedScans=0, qrRevision=0;
    uint64_t user=0;
    char nickname[96]{}, qr[512]{}, notice[128]{}, authStatus[180]{};
    Item items[PageSize]{}, current{}, downloadSong{};
    unsigned count=0;
    bool busy=false, more=false, trial=false, confirmedScan=false, hasSession=false, needsVerification=false;
    bool official=false;
    WebAuthorization webAuthorization=WebAuthorization::Retry;
    bool webQr=false;
    char webStatus[160]{};
    hosino_media_state_t playback=HOSINO_MEDIA_IDLE;
    int volume=0;
    PlayMode mode=PlayMode::InOrder;
    unsigned quality=0,actualBitrate=0;
    uint32_t trialStartMs=0,playDurationMs=0;
    bool offlinePlayback=false,downloading=false,webLoginNeeded=false;
    int downloadPercent=-1;
    char format[12]{},downloadStatus[128]{};
    std::string downloadCredit;
    uint64_t detailsId=0;
    std::shared_ptr<const SongDetails> details;
};
class Session {
public:
    static std::shared_ptr<Session> start();
    ~Session();
    bool send(const Command &cmd);
    bool read(State &out);
    std::atomic_bool stop{false}, done{false};
private:
    static void task(void *);
    void run();
    void execute(const Command &);
    void pollPlayer();
    void publish();
    bool releasePlayer();
    void play(unsigned);
    void requestDetails();
    void collectDetails();
    void beginDownload(const std::shared_ptr<const SongDetails> &details);
    void pollDownload();
    void listPage(const Command &);
    bool fetchPage(const Command &);
    unsigned nextIndex(int direction) const;
    void rememberPlaying();
    void closeCatalogConnection();
    void profile();
    void pollLogin();
    bool officialAccount(bool start);
    void endQr(const char *status);
    void beginDirectQr();
    void setWebStatus(const char *status);
    void discardWebScan();
    bool eraseLegacyWebCookie();
    WebAuthorization checkWebOwner(const char *credential);
    void refreshWebAuthorization();
    void forgetWebAuthorization(uint64_t owner);
    State data{}, published{};
    bool unread=false; // Protected by mutex; the app is the sole reader.
    Item queueTracks[PageSize]{};
    struct HistoryEntry {
        uint64_t sequence=0;
        Item song{};
    };
    HistoryEntry recent[PageSize]{};
    unsigned recentOrder[PageSize]{}, recentCount=0;
    void sortRecent();
    esp_err_t preferences(int index, bool write);
    bool recorded=false;
    bool offlineQueue=false,historyQueue=false,downloadObserved=false;
    bool wantDetails=false, downloadPending=false;
    unsigned pendingQuality=0;
    struct DetailJob;
    std::shared_ptr<DetailJob> startDetailJob(uint64_t id);
    std::shared_ptr<DetailJob> detailJob,downloadJob;
    std::shared_ptr<const SongDetails> pendingDetails;
    struct CachedPage {
        Command request{};
        Item items[PageSize]{};
        uint64_t user=0;
        int64_t expiresUs=0;
        unsigned count=0;
        bool more=false;
    };
    static constexpr unsigned CacheSlots=6;
    std::unique_ptr<CachedPage[]> pages;
    Command displayedPage{};
    int64_t accountCheckedUs=0;
    esp_http_client_handle_t catalogHttp=nullptr;
    int64_t catalogUsedUs=0;
    unsigned trackCount=0,trackIndex=0;
    char cookie[SessionCapacity]{},key[100]{},qrDevice[256]{};
    char webCookie[SessionCapacity]{};
    std::string scannedWebCookie;
    uint64_t webScanUser=0,skippedMigrationUser=0;
    char deviceToken[193]{};
    int64_t nextAuthUs=0, qrExpiresUs=0, lastCheckUs=0;
    unsigned profileRetries=0;
    bool sessionUnsaved=false;
    QueueHandle_t commands=nullptr;
    SemaphoreHandle_t mutex=nullptr;
    hosino_media_player_handle_t player=nullptr;
};
}
