// SPDX-License-Identifier: Apache-2.0
// Included in BiliBili's private section. The object tree, not this class,
// owns all view pointers and every animation bound to them.
    void renderBiliDetail();
    void resetBiliDetailWidgets();
    void sizeBiliDetail();
    void foldBiliDetail(bool compact);
    static void detailHeightStep(void *target,int32_t value);
    static void detailScroll(lv_event_t *);
    void renderBiliIntro();
    lv_obj_t *detailKey(lv_obj_t *,const lv_image_dsc_t &,const char *,int,int,int,int,
                        Action,int,uint32_t,bool stack=false);
    void detailAvatar(lv_obj_t *,const char *,int,int,int,uint32_t,const char *url=nullptr);
    static constexpr int DetailOpen=184, DetailClosed=46, DetailTabs=44;
    lv_obj_t *_detailHero=nullptr, *_detailPoster=nullptr, *_detailPlay=nullptr, *_detailPill=nullptr;
    lv_obj_t *_detailTabs=nullptr, *_detailChevron=nullptr, *_detailFooter=nullptr;
    int _detailHeight=DetailOpen;
    bool _detailFolded[2]{}, _detailBookmarkDirty=false;
    int _detailPreviousTab=-1;
    char _detailLayoutBvid[16]{};

    // A pending detail may borrow an existing list thumbnail for this one
    // signed-in session. It never owns the cache entry between pages.
    void primeBiliDetail(int index);
    void clearBiliSeed();
    void detailCoverReady();
    void detailNativeCover();
    void detailProgress(double position,double duration);
    static void detailRevealStep(void *,int32_t);
    char _detailSeedBvid[16]{}, _detailSeedTitle[172]{}, _detailSeedAuthor[96]{};
    uint64_t _detailSeedMid=0;
    uint8_t _detailSeedState=0;
    int _detailSeedOffset=0, _detailSeedWidth=0, _detailScrollStart=0;
    uint32_t _detailOpenedAt=0;
    bool _detailEntering=false;
    std::weak_ptr<const bili::CoverImage> _detailSeedCover;
    lv_obj_t *_detailTrack=nullptr, *_detailTime=nullptr;
    int _detailReadout=-1, _detailProgressWidth=-1;

    void renderBiliAuthor();
    void buildPlayerCounts();
    void syncPlayerCounts(bool current);
    lv_obj_t *_playerCounts=nullptr, *_playerCountLabels[4]{};
    int64_t _playerCountValues[4]{};
    char _threadAvatar[384]{};

    static constexpr int DetailTabStep=108;
    static void detailTouch(lv_event_t *);
    static void detailSlideStep(void *,int32_t);
    void bindDetailSwipe(lv_obj_t *);
    void cancelDetailSwipe();
    void previewDetailTab();
    void moveDetailTab(int dx);
    void finishDetailTab(bool accept);
    lv_obj_t *_detailMarker=nullptr, *_detailNeighbor=nullptr;
    uint32_t _detailDownAt=0;
    int _detailDownX=0, _detailDownY=0, _detailOffset=0;
    bool _detailTouching=false, _detailSwiping=false, _detailBlockClick=false, _detailSettling=false;
    bool _detailTapOnly=false;
