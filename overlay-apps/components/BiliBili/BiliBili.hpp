// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <memory>
#include "BiliKeyShortcuts.hpp"
#include "hosino_playback_gesture.h"
#include "BiliSpeech.hpp"
#include "BiliSmallScreen.hpp"
#include "BiliWatchPrefs.hpp"
#include "BiliVodSettings.hpp"
#include "lvgl.h"
#include "hosino_media_player.h"
#include "video_view_math.h"
#include "systems/phone/esp_brookesia_phone_app.hpp"

namespace esp_brookesia::apps {
struct BiliPlaybackRequest {
    const char *stream_url;
    const char *allowed_base_url;
    const char *device_token;
    const char *session_id;
    double position_seconds;
    double duration_seconds;
    uint16_t video_width,video_height,video_fps;
    uint32_t audio_sample_rate=22050;
    bool on_demand=false;
};
struct BiliMediaSnapshot {
    hosino_media_state_t state = HOSINO_MEDIA_IDLE;
    esp_err_t error = ESP_OK;
    uint64_t position_ms = 0; // Relative FLV PTS; app adds source start offset.
    uint64_t duration_ms = 0;
    bool seeking = false;
};
// Called exclusively by the app's control worker. open must copy request fields
// it retains. stop must quiesce the borrowed-frame callback before returning OK.
// Hooks/context must outlive the installed singleton. No hook may call LVGL.
struct BiliMediaHooks {
    void *context = nullptr;
    esp_err_t (*open)(void *, const BiliPlaybackRequest &, hosino_media_video_cb_t, void *) = nullptr;
    esp_err_t (*stop)(void *) = nullptr;
    esp_err_t (*pause)(void *, bool) = nullptr;
    esp_err_t (*volume)(void *, int) = nullptr;
    esp_err_t (*snapshot)(void *, BiliMediaSnapshot &) = nullptr;
    esp_err_t (*openLocal)(void *, const char *, hosino_media_video_cb_t, void *) = nullptr;
    esp_err_t (*seekLocal)(void *, uint64_t) = nullptr;
};
namespace bili {
struct Worker; struct Model; struct Command; struct CoverImage; struct DanmakuBatch;
enum class ExtraKind : uint8_t; enum class Interaction : uint8_t;
}
class BiliBili : public systems::phone::App {
public:
    static BiliBili *requestInstance(bool use_status_bar = true, bool use_navigation_bar = false);
    void setMediaHooks(const BiliMediaHooks &hooks);
    using FramePresenter = bool (*)(lv_obj_t *, uint8_t *);
    void setFramePresenter(FramePresenter presenter) { _framePresenter=presenter; }
    static void schedulePendingFrame();
    ~BiliBili() override;
protected:
    bool init() override;
    bool run() override;
    bool back() override;
    bool pause() override;
    bool resume() override;
    bool close() override;
    bool cleanResource() override;
    bool deinit() override;
private:
    BiliBili(bool status, bool navigation);
    enum class View { Home, Discover, Profile, Videos, Detail, Folders, Login, Settings, Search, Player, Options, FavoritePick,
        Popular, Ranking, Dynamics, History, WatchLater, Related, Comments, Author, AuthorVideos, Share, Shortcuts, SearchStart, LocalHistory,
        HotSearch, AnimeSchedule, KeyActions, CommentThread, CommentComposer, DanmakuOptions,
        Extra, ExtraHub, ExtraSearch, ExtraImage, ExtraText, InteractionConfirm, ActivityComposer, Offline, OfflineItem, OfflineProgress,
        WearMenu, WearSettings, OfflineOptions, Quick, Preferences, Inbox, Conversation, DirectCompose, DirectReview, DirectTools };
    enum class Action : uintptr_t { Back=1, Home, Search, Profile, Settings, Save, Query,
        Previous, Next, Select, Play, Part, Login, Logout, Folders, Favorite, Remove,
        PickFolder, Pause, Options, Quality, Rate, FrameRate, AudioRate, ApplyVod, Fit, Seek, Keyboard, Rotate, Danmaku,
        Refresh, Discover, Popular, Dynamics, History, WatchLater, Related, Comments, Author, AuthorVideos,
        Share, PlayFromStart, WatchLaterAdd, WatchLaterRemove, Shortcuts, MapKey, SaveKeys, ClearSearch,
        SearchInput, RecentSearch, ClearSearchHistory, LocalHistory, LocalSelect, Ranking, AutoNextPart, SleepTimer,
        HotSearch, AnimeSchedule, CatalogSearch, SeasonShare, SetKey, ResetKeys,
        OpenCommentThread, ComposeComment, ReplyToComment, SendComment, ResolveComment,
        DanmakuOptions, DanmakuStyle, SaveDanmakuStyle, CommentSort, ExtraHub, ExtraOpen, ExtraSelect, ExtraSearch,
        ExtraImage, ExtraZoom, ExtraRelated, ExtraPlayLive, InteractionAsk, InteractionSend, InteractionResolve,
        ActivityCompose, OfflineOpen, OfflineStart, OfflineCancel, OfflineSelect, OfflinePlay, OfflineRemove,
        EmotePanel, InsertEmote, Speech, WearMenu, WearSettings, WearMenuPick, WearTheme, WearLanding, WearMenuMove, WearSave,
        OfflineConfirm, Channel, Quick, ExpandVideo, CardMenu, CardLater, CardAuthor, CardShare, DismissCard,
        Preferences, Preference, Inbox, DirectAuthor, DirectOpen, DirectCompose, DirectReview, DirectSend,
        DirectRead, DirectHistory, DirectRefresh, DirectCheck, DirectResolve, DirectMedia, DirectProfile, DirectNotice, DirectTools, DirectIntent };
    static void event(lv_event_t *);
    static void playerTouch(lv_event_t *);
    static void pageTouch(lv_event_t *);
    static void tick(lv_timer_t *);
    static void pollKeys(lv_timer_t *);
    bool ensureWorker();
    bool send(bili::Command &);
    void navigate(View, int slideDirection);
    bool open(View, bool nested=false);
    void selectTab(View);
    bool returnPage(bool reload=true, bool slide=false);
    bool playbackPage() const;
    bool showsVodOptions() const;
    static bool allowsPageSlide(View);
    static bool isVideoList(View);
    void refresh(bool force=false);
    void render();
    void renderPlayer();
    void renderDiscover();
    void renderShortcuts();
    void renderKeyActions();
    void renderComments();
    bool commentPageCurrent() const;
    void openCommentComposer(const char *root,const char *parent,const char *author);
    void renderDanmakuOptions();
    const lv_font_t *danmakuFont() const;
    void renderSearchStart();
    void renderCatalog(bool schedule);
    void renderLocalHistory();
    bool openExtra(bili::ExtraKind, const char *reference=nullptr, int variant=0);
    bool extraCurrent() const;
    void renderExtras();
    void renderExtraHub();
    void renderExtraImage();
    const char *extraCover(unsigned index) const;
    void renderOffline();
    int renderFormatOptions(const bili::VodSettings &, bool offline);
    void renderWearMenu(bool settings);
    void updateSpeech();
    void confirmInteraction(bili::Interaction, const char *bvid, const char *reference);
    void recordProgress(bool finished);
    void playFollowingPart();
    void pageControls(int y);
    void playerUi();
    void togglePlayerMenu();
    void handlePlayerTap(lv_point_t point, uint32_t now);
    void updatePlayerMenu(uint32_t now, bool current, bool terminal, bool busy);
    void togglePlayerInfo();
    void closePlayerInfo();
    void presentPendingFrame();
    void presentCurrentFrame(bool refreshLayout);
    int playerPictureHeight() const;
    const char *scaleCaption() const;
    bool scaleFitFrame(uint16_t &width,uint16_t &height);
    bool seekTo(double position);
    bool canSeek() const;
    void servicePlayerCommands();
    void resetPlayerCommands(uint32_t playbackSerial);
    void applyPlayerLevel(uint32_t now);
    void updateDanmaku(uint32_t now);
    void clearDanmakuLanes();
    void detachCanvas();
    void coverUi();
    void detachCovers();
    void action(Action, int);
    void showNotice(const char *);
    void sizeBrowseBody();
    enum class IconLayout { Row, Tile, Tab, Symbol };
    lv_obj_t *iconButton(lv_obj_t *,const lv_image_dsc_t &,const char *,int x,int y,int w,int h,
                         Action,int value=0,IconLayout layout=IconLayout::Row,bool accent=false);
    lv_obj_t *label(lv_obj_t *, const char *, int x, int y, int w, const lv_font_t * = nullptr);
    lv_obj_t *button(lv_obj_t *, const char *, int x, int y, int w, int h, Action, int value=0, bool accent=false);
    static BiliBili *_instance;
    BiliMediaHooks _hooks{};
    FramePresenter _framePresenter=nullptr;
    uint32_t _lastPlayerUi=0;
    std::shared_ptr<bili::Worker> _worker;
    bili::Model *_model = nullptr;
    lv_obj_t *_root=nullptr, *_body=nullptr, *_notice=nullptr, *_canvas=nullptr;
    lv_obj_t *_edit=nullptr, *_tokenEdit=nullptr, *_keyboard=nullptr, *_ime=nullptr;
    lv_obj_t *_time=nullptr, *_progress=nullptr, *_playLabel=nullptr, *_playerControls=nullptr;
    lv_obj_t *_qualityLabel=nullptr, *_fitLabel=nullptr, *_rotationLabel=nullptr, *_danmakuLabel=nullptr;
    lv_obj_t *_levelHud=nullptr, *_levelText=nullptr, *_levelBar=nullptr;
    HosinoPlaybackGesture _playerGesture{};
    lv_obj_t *_playerInfo=nullptr;
    bool _playerTapPending=false, _playerTerminal=false;
    lv_point_t _playerTapPoint{};
    uint32_t _playerTapAt=0;
    int _pendingBrightness=-1, _pendingVolume=-1, _lastBrightness=-1, _requestedVolume=-1;
    uint32_t _levelNext=0, _levelUntil=0, _volumeSerial=0;
    double _seekOrigin=0, _seekPreviewPosition=0, _seekDuration=0;
    bool _seekPreview=false;
    uint32_t _playbackSerial=0, _seekSerial=0, _controlSerial=0;
    uint32_t _seekChangedAt=0;
    double _seekTarget=-1;
    bool _seekQueued=false, _toggleAfterSeek=false;
    int _canvasWidth=0, _canvasHeight=0, _canvasTop=0, _rotation=0;
    struct FitBuffer;
    FitBuffer *_fitBuffer=nullptr;
    uint8_t *_sourcePixels=nullptr; // Worker::displayed pins this original slot.
    uint16_t _sourceWidth=0, _sourceHeight=0;
    bool _fitMemoryFailed=false;
    static constexpr unsigned DanmakuLanes=3;
    struct DanmakuLane {
        lv_obj_t *label=nullptr;
        int width=0;
        uint32_t start=0;
        bool active=false;
    };
    DanmakuLane _danmakuLanes[DanmakuLanes];
    std::shared_ptr<const bili::DanmakuBatch> _danmakuBatch;
    unsigned _danmakuNext=0;
    uint32_t _mediaPosition=0, _mediaTick=0, _danmakuPosition=0;
    static constexpr unsigned CoverRows=10;
    int _coverDemand=-1;
    lv_obj_t *_coverCards[CoverRows]{}, *_coverCanvases[CoverRows]{}, *_coverHints[CoverRows]{};
    std::shared_ptr<const bili::CoverImage> _coverImages[CoverRows];
    lv_timer_t *_timer=nullptr, *_buttonTimer=nullptr;
    bili::BiliKeyShortcuts _shortcuts;
    hosino_button_id_t _editingKey=HOSINO_BUTTON_POWER;
    bili::BiliWatchPrefs *_watchPrefs=nullptr;
    bili::BiliDanmakuStyle _danmakuStyle{};
    View _view=View::Home, _presentedView=View::Home;
    struct Route {
        View view;
        int page;
        uint64_t folder, author, resumeCid;
        double resumePosition;
        char bvid[16];
        bili::ExtraKind extraKind;
        int extraVariant;
        char extraRef[25], extraQuery[256];
        int32_t scrollY=-1;
    };
    Route _trail[10]{};
    int32_t _returnScroll=-1;
    unsigned _trailSize=0;
    uint32_t _revision=0, _qrNext=0, _chromeUntil=0;
    uint32_t _nextSerial=0, _waitingFor=0;
    int _width=0, _height=0, _playerWidth=0, _page=1, _keyboardMode=0;
    int _presentedPage=1;
    int _pageSlide=0;
    uint64_t _folder=0, _presentedFolder=0, _authorMid=0, _resumeCid=0, _shareSeason=0;
    double _resumePosition=0;
    bool _autoNextPart=false;
    bili::VodSettings _vodDraft{}, _offlineDraft{};
    uint32_t _vodSaveSerial=0;
    int _sleepMinutes=0;
    uint32_t _sleepUntil=0;
    bool _foreground=false, _rebuild=true, _loaded=false;
    hosino_video_scale_mode_t _videoScale=HOSINO_VIDEO_FIT;
    uint32_t _playerNoticeUntil=0;
    char _query[256]{}, _noticeText[192]{}, _detailBvid[16]{}, _qrRendered[1024]{};
    char _threadRoot[21]{}, _threadAuthor[80]{}, _threadMessage[385]{};
    char _draftBvid[16]{}, _draftRoot[21]{}, _draftParent[21]{}, _draftAuthor[80]{}, _commentDraft[385]{};
    uint32_t _commentSerial=0;
    bool _commentUnverified=false;
    int _commentSort=0;
    bili::ExtraKind _extraKind{};
    int _extraVariant=0;
    char _extraRef[25]{}, _extraQuery[256]{}, _extraImage[384]{}, _extraLink[384]{};
    char _extraTitle[161]{}, _extraText[385]{}, _extraBvid[16]{};
    int _imageZoom=1;
    bili::Interaction _interaction{};
    char _interactionBvid[16]{}, _interactionRef[25]{}, _activityDraft[385]{};
    uint32_t _interactionSerial=0;
    bool _interactionUnverified=false;
    char _offlineBvid[13]{}, _offlineTitle[97]{};
    uint64_t _offlineCid=0;
    uint32_t _offlineSeconds=0;
    bool _offlineDeleteArmed=false;
    bool _showEmotes=false;
    lv_obj_t *_speechLabel=nullptr;
    BiliSpeech _speech;
    bili::BiliSmallScreenPrefs _smallScreen;
    bili::ExperiencePrefs _experience;
    bili::BiliThemePalette _palette=bili::BiliSmallScreenPrefs::palette(bili::BiliTheme::Night);
    bili::BiliPageSwipe _pageSwipe;
    bili::BiliTopbarScroll _topbarScroll;
    lv_obj_t *_headerTitle=nullptr;
    bool _suppressPageClick=false, _compactBody=false;
#include "BiliDirectDecl.inc"
#include "BiliFeedDecl.inc"
    void showCardActions(int index);
    void dismissCardActions();
    int _menuIndex=-1;
    lv_obj_t *_cardActions=nullptr;
#include "BiliMineDecl.inc"
#include "BiliDetailDecl.inc"
#include "BiliInlineDecl.inc"
    alignas(LV_DRAW_BUF_ALIGN) uint16_t _placeholder=0;
};
} // namespace esp_brookesia::apps
