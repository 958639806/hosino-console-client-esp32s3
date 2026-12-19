// SPDX-License-Identifier: Apache-2.0
    void renderMine();
    void renderFolders();
    void renderQuickPanel();
    static void quickTouch(lv_event_t *);
    static void quickSlide(lv_obj_t *,int,int);
    int _quickStartY=0;
    uint32_t _quickDownAt=0;
    bool _quickPulling=false;
    void rememberFolderPreviews();
    void mineThumbnail(lv_obj_t *parent,int x,int y,unsigned slot,std::shared_ptr<const bili::CoverImage> image);
    lv_obj_t *mineKey(lv_obj_t *parent,int x,int y,int w,int h,Action action,int value=0);
    lv_obj_t *mineLine(lv_obj_t *parent,const char *text,int x,int y,int width,uint32_t color,
                       const lv_font_t *font=nullptr);
    struct FolderPreview {
        uint64_t id=0;
        std::weak_ptr<const bili::CoverImage> pictures[3];
    };
    FolderPreview _folderPreviews[3]{};
    unsigned _folderPreviewNext=0;
    uint64_t _folderPreviewOwner=0;
