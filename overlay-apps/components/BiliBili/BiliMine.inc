// SPDX-License-Identifier: Apache-2.0
// Included inside esp_brookesia::apps. All widget ownership stays on the LVGL task.

lv_obj_t *BiliBili::mineKey(lv_obj_t *parent,int x,int y,int w,int h,Action a,int value) {
    auto *key=button(parent,nullptr,x,y,w,h,a,value);
    lv_obj_set_style_pad_all(key,0,0);
    lv_obj_set_style_bg_opa(key,LV_OPA_TRANSP,0);
    lv_obj_set_style_bg_color(key,lv_color_hex(_palette.accent),LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(key,LV_OPA_10,LV_STATE_PRESSED);
    return key;
}

lv_obj_t *BiliBili::mineLine(lv_obj_t *parent,const char *text,int x,int y,int width,uint32_t color,
                             const lv_font_t *font) {
    auto *line=label(parent,text,x,y,width,font);
    lv_obj_set_height(line,lv_font_get_line_height(lv_obj_get_style_text_font(line,LV_PART_MAIN))+2);
    lv_label_set_long_mode(line,LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_color(line,lv_color_hex(color),0);
    lv_obj_remove_flag(line,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
    return line;
}

bool BiliBili::creatorRow(unsigned index,int y) {
    if(_extraKind!=ExtraKind::Following&&_extraKind!=ExtraKind::Followers&&_extraKind!=ExtraKind::Creators)return false;
    const auto &item=_model->extra_items[index];
    auto *card=feedKey(_body,0,y,_width,83,Action::ExtraSelect,index);
    auto *photo=panel(card,9,14,54,54,27,dayMode()?0xffe4ed:0x502d41);
    lv_obj_center(glyph(photo,bili_glyph_person,_palette.accent));
    bindAvatar(photo,item.avatar[0]?item.avatar:item.cover,54);
    const char *name=item.title[0]?item.title:item.author[0]?item.author:"UP 主";
    const bool bio=*item.text&&strcmp(name,item.text);
    feedLine(card,name,75,bio?10:29,_width-112,_palette.text,&hosino_font_18);
    if(bio)feedLine(card,item.text,75,35,_width-112,_palette.muted,bodyFont(),2);
    lv_obj_align(glyph(card,bili_glyph_arrow,_palette.muted),LV_ALIGN_RIGHT_MID,-4,0);
    panel(card,75,82,_width-75,1,0,dayMode()?0xeef0f3:_palette.surface);
    return true;
}
// The folders API returns only id, title and count. Never trigger one network
// request per folder: reuse the real cards seen during a previous visit. Weak
// references allow CoverStore to evict all of them during playback.
void BiliBili::rememberFolderPreviews() {
    const uint64_t owner=_model&&_model->account==bili::AccountState::SignedIn?_model->mid:0;
    if(owner!=_folderPreviewOwner||!_foreground) {
        for(auto &entry:_folderPreviews) entry=FolderPreview{};
        _folderPreviewOwner=owner;
        _folderPreviewNext=0;
        return;
    }
    if(!owner||_presentedView!=View::Videos||!_presentedFolder||_presentedPage!=1||_waitingFor) return;
    FolderPreview found;
    unsigned count=0;
    for(unsigned i=0;i<3;++i) {
        if(_coverCards[i]&&_coverImages[i]) found.pictures[count++]=_coverImages[i];
    }
    if(!count) return;
    found.id=_presentedFolder;
    for(auto &entry:_folderPreviews) {
        if(entry.id==found.id) { entry=found; return; }
    }
    _folderPreviews[_folderPreviewNext]=found;
    _folderPreviewNext=(_folderPreviewNext+1)%3;
}

// Only a visible canvas takes a strong lease. detachCovers() severs the draw
// buffer before releasing the lease, as it does for ordinary video lists.
void BiliBili::mineThumbnail(lv_obj_t *parent,int x,int y,unsigned slot,bili::CoverPtr image) {
    if(!image||!image->pixels||slot>=CoverRows) return;
    auto *canvas=lv_canvas_create(parent);
    lv_obj_remove_flag(canvas,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(canvas,x,y);
    _coverCanvases[slot]=canvas;
    _coverImages[slot]=image;
    bili_cover_canvas_set(canvas,image->pixels,&_placeholder);
}

void BiliBili::renderMine() {
    const auto &m=*_model;
    const bool signedIn=_loaded&&m.ready&&m.account==bili::AccountState::SignedIn;
    const bool canLogin=_loaded&&m.ready&&bili::canRequestQr(m.account);
    const Action accountAction=canLogin?Action::Login:m.configured?Action::Refresh:Action::Settings;
    const bool light=_smallScreen.theme()==bili::BiliTheme::Day;
    const uint32_t blue=light?0x159fd5:0x69c5ed;
    const uint32_t surface=light?_palette.background:_palette.surface,ink=_palette.text,sub=_palette.muted,pink=_palette.accent;
    const uint32_t seam=light?0xeff1f4:_palette.background;
    const int w=_width;
    // Keep all first-screen controls as direct children of _body so swipes
    // that begin over a button participate in the system's page gesture.
    panel(_body,0,0,w,159,0,surface);
    auto tool=[&](const lv_image_dsc_t &icon,int x,Action a,int value=0) {
        auto *b=mineKey(_body,x,0,46,42,a,value);
        lv_obj_center(glyph(b,icon,ink));
    };
    tool(bili_glyph_refresh,0,Action::Refresh);
    auto *connection=mineKey(_body,47,0,64,42,Action::Settings);
    lv_obj_center(mineLine(connection,"连接",0,0,LV_SIZE_CONTENT,sub,&hosino_font_16));
    tool(bili_glyph_mail,w-145,signedIn?Action::Inbox:accountAction);
    tool(bili_glyph_settings,w-97,Action::Preferences);
    tool(bili_glyph_moon,w-49,Action::WearTheme);

    auto *avatar=panel(_body,14,46,58,58,29,0x9ddfff);
    lv_obj_set_style_bg_grad_color(avatar,lv_color_hex(0x61bce9),0);
    lv_obj_set_style_bg_grad_dir(avatar,LV_GRAD_DIR_VER,0);
    lv_obj_set_style_clip_corner(avatar,true,0);
    panel(avatar,19,31,54,48,24,0xff9dba);
    auto *tv=glyph(avatar,bili_glyph_tv,0xffffff);
    lv_obj_center(tv);
    if(signedIn)makeUserAvatar(avatar,58);
    if(signedIn) {
        const char *displayName=*m.name?m.name:"哔哩哔哩";
        auto *name=mineLine(_body,displayName,84,47,w-166,pink);
        lv_point_t size{};
        // LV_LABEL_LONG_MODE_DOTS can still contain a temporary "..." before
        // the first layout pass. Measure the source string for badge placement.
        lv_text_get_size(&size,displayName,lv_obj_get_style_text_font(name,LV_PART_MAIN),
                         0,0,LV_COORD_MAX,LV_TEXT_FLAG_NONE);
        const int x=std::min(w-69,92+static_cast<int>(size.x));
        auto *badge=panel(_body,x,48,52,21,5,0xff915a);
        char rank[16];
        snprintf(rank,sizeof(rank),"LV %d",m.level);
        lv_obj_center(mineLine(badge,rank,0,0,LV_SIZE_CONTENT,0xffffff,&hosino_font_14));
        char money[64];
        snprintf(money,sizeof(money),"硬币 %.1f",m.coins);
        int start=84;
        if(*m.vip) {
            lv_point_t vipSize{};
            lv_text_get_size(&vipSize,m.vip,&hosino_font_14,0,0,LV_COORD_MAX,LV_TEXT_FLAG_NONE);
            const int vipWidth=std::clamp(int(vipSize.x)+18,48,108);
            auto *vip=panel(_body,84,78,vipWidth,22,11,pink);
            auto *value=mineLine(vip,m.vip,3,0,vipWidth-6,0xffffff,&hosino_font_14);
            lv_obj_set_style_text_align(value,LV_TEXT_ALIGN_CENTER,0); lv_obj_center(value);
            start=94+vipWidth;
        }
        mineLine(_body,money,start,80,w-start-8,sub,&hosino_font_14);
    } else {
        const bool stale=m.account==bili::AccountState::Reauthorize;
        const char *title=!_loaded||!m.ready?"正在读取连接配置…":stale?"授权已失效":
                          canLogin?"登录哔哩哔哩":m.configured?"登录状态待确认":"尚未连接服务器";
        mineLine(_body,title,84,47,w-199,ink);
        mineLine(_body,"仍可查看本机进度和离线缓存",84,78,w-94,sub,&hosino_font_14);
        if(_loaded&&m.ready) {
            auto *key=button(_body,canLogin?"扫码登录":m.configured?"刷新":"连接",w-110,41,102,36,accountAction,0,true);
            lv_obj_set_style_radius(key,18,0);
        }
    }
    if(signedIn&&m.mid) {
        const char *titles[]={"动态","关注","粉丝"};
        const ExtraKind next[]={ExtraKind::Dynamics,ExtraKind::Following,ExtraKind::Followers};
        for(int i=0;i<3;++i) {
            int x=w*i/3;
            auto *key=mineKey(_body,x,112,w*(i+1)/3-x,44,Action::ExtraOpen,static_cast<int>(next[i]));
            lv_obj_center(mineLine(key,titles[i],0,0,LV_SIZE_CONTENT,ink,&hosino_font_16));
            if(i) panel(_body,x,124,1,20,0,seam);
        }
    } else {
        auto *key=mineKey(_body,4,111,w-8,45,signedIn?Action::ExtraOpen:Action::LocalHistory,
                          signedIn?static_cast<int>(ExtraKind::Dynamics):0);
        lv_obj_center(mineLine(key,signedIn?"图文动态":"本机续播",0,0,LV_SIZE_CONTENT,blue,&hosino_font_16));
    }
    panel(_body,0,159,w,7,0,seam);
    panel(_body,0,166,w,76,0,surface);
    const lv_image_dsc_t *icons[]={&bili_glyph_offline,&bili_glyph_history,&bili_glyph_star,&bili_glyph_clock};
    const char *names[]={"离线缓存","历史记录","我的收藏","稍后再看"};
    const Action actions[]={Action::OfflineOpen,Action::History,Action::Folders,Action::WatchLater};
    for(int i=0;i<4;++i) {
        const int x=w*i/4;
        auto *key=mineKey(_body,x,168,w*(i+1)/4-x,71,(i==0||signedIn)?actions[i]:accountAction);
        lv_obj_align(glyph(key,*icons[i],blue),LV_ALIGN_TOP_MID,0,8);
        lv_obj_align(mineLine(key,names[i],0,0,LV_SIZE_CONTENT,ink,&hosino_font_16),LV_ALIGN_BOTTOM_MID,0,-8);
    }
    panel(_body,0,242,w,7,0,seam);
    panel(_body,0,249,w,108,0,surface);
    mineLine(_body,"继续观看",14,257,w-116,ink,&hosino_font_18);
    auto *more=mineKey(_body,w-85,249,80,38,Action::LocalHistory);
    mineLine(more,"更多",13,10,36,sub,&hosino_font_14);
    lv_obj_align(glyph(more,bili_glyph_arrow,sub),LV_ALIGN_RIGHT_MID,-5,0);
    const auto *last=_watchPrefs?_watchPrefs->bookmarkAt(0):nullptr;
    if(last) {
        auto *resume=mineKey(_body,8,284,w-16,72,Action::LocalSelect,0);
        bili::CoverPtr image;
        if(_worker&&_worker->covers) {
            if(!strcmp(m.selected.bvid,last->bvid)) image=_worker->covers->copy(m.selected.cover);
            for(unsigned i=0;!image&&i<m.count&&i<bili::PageSize;++i)
                if(!strcmp(m.rows[i].video.bvid,last->bvid)) image=_worker->covers->copy(m.rows[i].video.cover);
        }
        if(image) mineThumbnail(resume,4,0,0,image);
        else {
            auto *cover=panel(resume,4,3,124,65,8,light?0xe3f4fc:0x234458);
            lv_obj_set_style_bg_grad_color(cover,lv_color_hex(light?0xf8e6ef:0x392638),0);
            lv_obj_set_style_bg_grad_dir(cover,LV_GRAD_DIR_VER,0);
            lv_obj_center(glyph(cover,bili_glyph_history,blue));
        }
        mineLine(resume,*last->title?last->title:last->bvid,144,9,w-207,ink);
        char elapsed[48];
        snprintf(elapsed,sizeof(elapsed),"上次看到 %u:%02u",unsigned(last->seconds/60),unsigned(last->seconds%60));
        mineLine(resume,elapsed,144,40,w-207,sub,&hosino_font_14);
        lv_obj_align(glyph(resume,bili_glyph_play,pink),LV_ALIGN_RIGHT_MID,-12,0);
    } else {
        auto *empty=mineKey(_body,10,286,w-20,63,signedIn?Action::History:Action::Home);
        lv_obj_align(glyph(empty,bili_glyph_history,sub),LV_ALIGN_LEFT_MID,12,0);
        mineLine(empty,"暂无本机观看进度",48,20,w-210,sub);
        lv_obj_align(mineLine(empty,signedIn?"观看历史":"去首页",0,0,LV_SIZE_CONTENT,blue),
                     LV_ALIGN_RIGHT_MID,-12,0);
    }
    int y=365;
    panel(_body,0,357,w,8,0,seam);
    const int cell=(w-8)/2;
    auto line=[&](const lv_image_dsc_t &a,const char *aText,Action left,
                  const lv_image_dsc_t &b,const char *bText,Action right) {
        iconButton(_body,a,aText,0,y,cell,48,left);
        iconButton(_body,b,bText,cell+8,y,w-cell-8,48,right);
        y+=56;
    };
    if(signedIn) line(bili_glyph_pulse,"关注动态",Action::Dynamics,bili_glyph_history,"本机续播",Action::LocalHistory);
    line(bili_glyph_keys,"普通页按键",Action::Shortcuts,bili_glyph_play,"播放设置",Action::Options);
    line(bili_glyph_sliders,"设置",Action::Preferences,bili_glyph_grid,"快捷菜单",Action::WearMenu);
    if(signedIn) button(_body,"退出登录",0,y,w,46,Action::Logout);
}

void BiliBili::renderFolders() {
    const auto &m=*_model;
    if(!m.ready||!m.count) {
        auto *badge=panel(_body,(_width-62)/2,58,62,62,20,_palette.surface);
        lv_obj_center(glyph(badge,bili_glyph_folder,_palette.accent));
        const char *hint=!m.ready||m.busy?"正在读取收藏夹…":
                         bili::canRequestQr(m.account)?"请先登录哔哩哔哩":"暂无收藏夹";
        auto *message=mineLine(_body,hint,0,135,_width,_palette.muted);
        lv_obj_set_style_text_align(message,LV_TEXT_ALIGN_CENTER,0);
        if(!m.busy&&bili::canRequestQr(m.account))
            button(_body,"扫码登录",(_width-156)/2,179,156,44,Action::Login,0,true);
        return;
    }
    const bool pick=_view==View::FavoritePick;
    const bool light=_smallScreen.theme()==bili::BiliTheme::Day;
    const int w=_width-10;
    int y=5;
    unsigned slot=0;
    for(unsigned i=0;i<m.count&&i<bili::PageSize;++i) {
        const auto &row=m.rows[i];
        bili::CoverPtr pictures[3];
        int count=0;
        if(!pick&&row.folder&&row.count&&m.mid&&m.mid==_folderPreviewOwner) {
            for(const auto &entry:_folderPreviews) if(entry.id==row.folder) {
                for(const auto &ref:entry.pictures) {
                    if(slot+count>=CoverRows||static_cast<unsigned>(count)>=row.count) break;
                    if(auto image=ref.lock()) pictures[count++]=image;
                }
                break;
            }
        }
        const int height=count?133:75;
        auto *card=button(_body,nullptr,5,y,w,height,Action::PickFolder,i);
        lv_obj_set_style_pad_all(card,0,0);
        lv_obj_set_style_radius(card,11,0);
        if(!row.folder) lv_obj_add_state(card,LV_STATE_DISABLED);
        char amount[40];
        snprintf(amount,sizeof(amount),"%u 个视频",row.count);
        const char *title=*row.video.title?row.video.title:"收藏夹";
        if(count) {
            mineLine(card,title,15,14,w-170,_palette.text);
            auto *info=mineLine(card,amount,w-146,16,110,_palette.muted,&hosino_font_14);
            lv_obj_set_style_text_align(info,LV_TEXT_ALIGN_RIGHT,0);
            lv_obj_set_pos(glyph(card,bili_glyph_arrow,_palette.muted),w-33,12);
            const int pad=(w-3*BILI_COVER_WIDTH)/4;
            for(int j=0;j<count;++j)
                mineThumbnail(card,pad+j*(BILI_COVER_WIDTH+pad),48,slot++,pictures[j]);
        } else {
            auto *thumb=panel(card,12,11,71,53,8,light?0xe0f2fd:0x253d50);
            lv_obj_set_style_bg_grad_color(thumb,lv_color_hex(light?0xfceaf1:0x412636),0);
            lv_obj_set_style_bg_grad_dir(thumb,LV_GRAD_DIR_VER,0);
            lv_obj_center(glyph(thumb,bili_glyph_folder,light?0x398ec3:0x7cc9ef));
            mineLine(card,title,97,13,w-144,_palette.text);
            mineLine(card,amount,97,42,w-144,_palette.muted,&hosino_font_14);
            lv_obj_align(glyph(card,pick?bili_glyph_plus:bili_glyph_arrow,pick?_palette.accent:_palette.muted),
                         LV_ALIGN_RIGHT_MID,-10,0);
        }
        y+=height+9;
    }
    if(_page>1||m.more) pageControls(y);
}

void BiliBili::quickSlide(lv_obj_t *sheet,int from,int duration) {
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a,sheet);
    lv_anim_set_values(&a,from,0);
    lv_anim_set_duration(&a,duration);
    lv_anim_set_path_cb(&a,lv_anim_path_ease_out);
    lv_anim_set_exec_cb(&a,[](void *obj,int32_t y) {
        lv_obj_set_style_translate_y(static_cast<lv_obj_t *>(obj),y,0);
    });
    if(!lv_anim_start(&a)) lv_obj_set_style_translate_y(sheet,0,0);
}

void BiliBili::quickTouch(lv_event_t *event) {
    auto *self=static_cast<BiliBili *>(lv_event_get_user_data(event));
    if(!self||!self->_foreground||self->_view!=View::Quick) return;
    auto *input=lv_event_get_indev(event);
    if(!input) return;
    auto *sheet=static_cast<lv_obj_t *>(lv_event_get_current_target(event));
    if(lv_obj_get_parent(sheet)!=self->_body) sheet=lv_obj_get_parent(sheet);
    const auto code=lv_event_get_code(event);
    lv_point_t point{};
    lv_indev_get_point(input,&point);
    if(code==LV_EVENT_PRESSED) {
        self->_quickPulling=self->_suppressPageClick=false;
        self->_quickStartY=point.y;
        self->_quickDownAt=lv_tick_get();
        return;
    }
    const int delta=std::max(0,int(point.y)-self->_quickStartY);
    if(!self->_quickPulling&&delta>=8&&code!=LV_EVENT_PRESS_LOST) {
        self->_quickPulling=self->_suppressPageClick=true;
        lv_anim_delete(sheet,nullptr);
    }
    if(!self->_quickPulling) return;
    if(code==LV_EVENT_PRESSING) {
        lv_obj_set_style_translate_y(sheet,delta,0);
    } else if(code==LV_EVENT_RELEASED||code==LV_EVENT_PRESS_LOST) {
        self->_quickPulling=false;
        if(code==LV_EVENT_RELEASED&&(delta>=54||(delta>=32&&lv_tick_elaps(self->_quickDownAt)<=250)))
            self->action(Action::Back,0);
        else quickSlide(sheet,lv_obj_get_style_translate_y(sheet,LV_PART_MAIN),130);
    }
}

void BiliBili::renderQuickPanel() {
    const int w=_width;
    const int h=std::min(290,_height-16);
    const int top=_height-h-4;
    // Keeping the whole sheet on one LVGL object also makes interruption safe:
    // deleting it cancels its animation before any controls can be reused.
    lv_obj_set_scroll_dir(_body,LV_DIR_NONE);
    auto *shade=mineKey(_body,0,0,w,_height,Action::Back);
    lv_obj_set_style_bg_color(shade,lv_color_hex(0x111722),0);
    lv_obj_set_style_bg_opa(shade,LV_OPA_40,0);
    lv_obj_set_style_radius(shade,0,0);
    const bool light=_smallScreen.theme()==bili::BiliTheme::Day;
    auto *sheet=panel(_body,0,top,w,h,21,light?_palette.background:_palette.surface);
    lv_obj_add_flag(sheet,LV_OBJ_FLAG_CLICKABLE);
    panel(sheet,(w-44)/2,9,44,4,2,_palette.muted);
    auto *close=mineKey(sheet,7,14,46,45,Action::Back);
    lv_obj_center(glyph(close,bili_glyph_close,_palette.text));
    auto *title=mineLine(sheet,"快捷入口",65,24,w-130,_palette.text,&hosino_font_20);
    lv_obj_set_style_text_align(title,LV_TEXT_ALIGN_CENTER,0);
    auto *more=mineKey(sheet,w-54,14,46,45,Action::WearMenu);
    lv_obj_center(glyph(more,bili_glyph_more,_palette.muted));
    const bool signedOut=_model&&bili::canRequestQr(_model->account);
    struct Entry {const char *name; const lv_image_dsc_t *icon; Action action; int value; uint32_t color;};
    const Entry entries[]={
        {"离线缓存",&bili_glyph_offline,Action::OfflineOpen,0,0xfa759b},
        {"历史记录",&bili_glyph_history,signedOut?Action::Login:Action::History,0,0xf3ab32},
        {"我的收藏",&bili_glyph_star,signedOut?Action::Login:Action::Folders,0,0xff8642},
        {"稍后再看",&bili_glyph_clock,signedOut?Action::Login:Action::WatchLater,0,0x38abe7},
        {"排行榜",&bili_glyph_chart,Action::Ranking,0,0x8798f2},
        {"每周必看",&bili_glyph_calendar,Action::ExtraOpen,static_cast<int>(ExtraKind::Weekly),0x6cbb76},
        {"入站必刷",&bili_glyph_fire,Action::ExtraOpen,static_cast<int>(ExtraKind::MustWatch),0xf86d96},
        {"番剧时间表",&bili_glyph_clock,Action::AnimeSchedule,0,0x34bcb0}
    };
    const int available=w-16;
    for(int i=0;i<8;++i) {
        const auto &entry=entries[i];
        const int col=i%4, left=col*available/4;
        auto *key=mineKey(sheet,8+left,61+(i/4)*77,(col+1)*available/4-left,73,entry.action,entry.value);
        lv_obj_align(glyph(key,*entry.icon,entry.color),LV_ALIGN_TOP_MID,0,8);
        auto *caption=mineLine(key,entry.name,0,0,LV_SIZE_CONTENT,_palette.text,&hosino_font_16);
        lv_obj_align(caption,LV_ALIGN_BOTTOM_MID,0,-9);
    }
    auto *cancel=button(sheet,"取消",18,h-61,w-36,45,Action::Back);
    lv_obj_set_style_bg_color(cancel,lv_color_hex(light?0xf4f5f7:_palette.background),0);
    const auto bind=[this](lv_obj_t *target) {
        lv_obj_add_flag(target,LV_OBJ_FLAG_PRESS_LOCK);
        for(auto code:{LV_EVENT_PRESSED,LV_EVENT_PRESSING,LV_EVENT_RELEASED,LV_EVENT_PRESS_LOST})
            lv_obj_add_event_cb(target,quickTouch,code,this);
    };
    bind(sheet);
    for(uint32_t i=0;i<lv_obj_get_child_count(sheet);++i) {
        auto *child=lv_obj_get_child(sheet,i);
        if(lv_obj_has_flag(child,LV_OBJ_FLAG_CLICKABLE)) bind(child);
    }
    quickSlide(sheet,h,190);
}
