// SPDX-License-Identifier: Apache-2.0
    struct DirectUI {
        uint64_t owner=0, peer=0;
        char name[97]{}, draft[385]{}, ref[26]{}, preview[769]{};
        uint32_t pending=0;
        int intent=0;
        bool uncertain=false, bottom=false;
    } _dm;
    // Only account/peer pairs survive closing the app. Never retain message text here.
    struct DirectLock { uint64_t owner=0,peer=0; };
    DirectLock _directLocks[8]{};
    bool directLocked() const;
    bool directLockAvailable() const;
    void markDirectLock(bool lock);
    static void directTouch(lv_event_t *);
    lv_point_t _directPress{};
    bool _directMoved=false;
    uint32_t _directRefreshAt=0;
    void paintPreferences();
    void paintInbox();
    void paintConversation();
    void paintDirectReview();
    void directAction(Action,int);
    void openDirect(uint64_t,const char *);
    void directSnapshot();
    void directToggle(int index);
    bool directCurrent(bool list=false) const;
    bool isDirectView() const;
    void directAvatar(lv_obj_t *,int,int,int,const char *,bool);
