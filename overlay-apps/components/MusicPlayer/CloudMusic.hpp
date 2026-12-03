// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "CloudMusicClient.hpp"
#include "systems/phone/esp_brookesia_phone_app.hpp"

namespace esp_brookesia::apps {
class CloudMusic : public systems::phone::App {
public:
    static CloudMusic *requestInstance();
private:
    CloudMusic();
    bool init() override { return true; }
    bool deinit() override { return cleanResource(); }
    bool run() override;
    bool pause() override;
    bool resume() override;
    bool close() override;
    bool cleanResource() override;
    bool back() override;

    enum class Page { Menu, Player, Search, Charts, Results, Lists, Recent, Queue, Account, Qr, Volume,
                      Lyrics, Offline, Quality, Downloads, WebAccess, WebQr };
    enum Action { Menu=1, Search, Submit, Chart, Account, Login, Library, Daily, Row, Toggle, Prev, Next,
                  Back, PagePrev, PageNext, Volume, Quieter, Louder, Forget, ReturnPlayer, CheckVerification,
                  Recent, Queue, Mode, ChartPick, Retry, Lyrics, Offline, Quality, Downloads,
                  Download, CancelDownload, SetQuality, DownloadRow, WebAccess, WebLogin, WebCheck, WebForget, FollowLyric };
    struct ListView {
        ncm::Command request{};
        ncm::Item items[ncm::PageSize]{};
        char notice[128]{};
        unsigned count=0;
        uint32_t fetchedAt=0;
        int scroll=0;
        bool ready=false, more=false;
    };
    enum class Load { Open, Return, Reload };
    struct Views {
        ListView catalog, library, recent, queue, offline;
    };
    struct FreeViews { void operator()(Views *views) const; };

    static void event(lv_event_t *);
    static void tick(lv_timer_t *);
    void select(Action,int);
    bool send(ncm::Command);
    void completed();
    void load(Load policy=Load::Open);
    ListView *listFor(ncm::Op);
    ListView *activeList();
    void go(Page);
    void draw();
    void drawHome(int height);
    void drawPlayer(int height);
    void drawLyrics(int height);
    void drawDownloads(int height);
    void drawQuality();
    void drawList();
    void cacheList();
    void releaseListCache();
    void updateTime();
    void updateLyrics();
    void bindLyricRows();
    void updateLyricHeader();
    int lyricTargetY() const;
    static void lyricScrollEvent(lv_event_t *);
    void updateDownload();
    void drawArtwork(lv_obj_t *,int size);
    void releaseArtwork();
    lv_obj_t *text(lv_obj_t *,const char *,int,int,int,const lv_font_t *,uint32_t);
    lv_obj_t *button(lv_obj_t *,int,int,int,int,Action,int,uint32_t,int);
    lv_obj_t *key(lv_obj_t *,const char *,int,int,int,int,Action,int=0,bool=false,const lv_font_t *font=nullptr);
    void tile(lv_obj_t *,const char *,const char *,int,int,int,int,Action,int,uint32_t,uint32_t);
    void shortcut(lv_obj_t *,const char *,int,int,int,int,Action);

    std::shared_ptr<ncm::Session> session;
    std::unique_ptr<ncm::State> model;
    std::unique_ptr<Views,FreeViews> views;
    lv_obj_t *listSheet=nullptr;
    lv_draw_buf_t listPixels{};
    bool listCachePending=false;
    lv_obj_t *root=nullptr,*body=nullptr,*edit=nullptr,*ime=nullptr,*clockText=nullptr,*durationText=nullptr,*progress=nullptr;
    struct LyricLayout {
        int top=0, height=0;
        int partHeights[3]{};
    };
    struct LyricSlot {
        lv_obj_t *row=nullptr,*part[3]{};
        int index=-1;
        bool highlighted=false;
    };
    lv_obj_t *lyricPane=nullptr,*meter=nullptr,*downloadLabel=nullptr,*downloadBar=nullptr;
    lv_obj_t *lyricFollow=nullptr,*lyricTitle=nullptr,*lyricArtist=nullptr;
    std::vector<LyricLayout> lyricLayout;
    std::vector<LyricSlot> lyricSlots;
    std::weak_ptr<const ncm::SongDetails> measuredLyrics;
    int measuredWidth=0,boundFirst=-1,boundActive=-2;
    int lyricLead=0,lyricViewport=0,lyricBrowseY=0,lyricPreview=-2;
    uint64_t lyricSong=0;
    uint32_t lyricLastTouch=0;
    bool lyricBrowsing=false,lyricHeld=false;
    lv_image_dsc_t coverDescriptor{};
    std::shared_ptr<const ncm::SongDetails> displayedDetails;
    lv_timer_t *timer=nullptr;
    Page page=Page::Player,drawnPage=Page::Player,catalogParent=Page::Menu,playerParent=Page::Player,
         accountParent=Page::Menu,offlineParent=Page::Menu,recentParent=Page::Menu,downloadsParent=Page::Player,
         webParent=Page::Account;
    ncm::Command list{},flight{},pending{};
    ncm::Item downloadSelection{};
    unsigned serial=0,waiting=0;
    bool deferred=false,visible=false,dirty=false,confirmForget=false;
    int w=0,h=0,libraryPage=0,offlinePage=0,activeLyric=-2,transition=0;
    unsigned lastBeat=0;
    uint32_t shownPositionSec=UINT32_MAX,shownDurationSec=UINT32_MAX;
    char query[96]{},listName[128]{},hint[128]{},playerNotice[128]{};
};
}
