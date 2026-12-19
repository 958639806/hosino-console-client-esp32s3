// SPDX-License-Identifier: Apache-2.0
// The preview uses a pinned thumbnail until the player binds a live frame.
// Playback starts only on request. The controls reserve their hit targets
// independently of both the comment scroller and the frame buffer lifetime.
void BiliBili::resetBiliDetailWidgets() {
    _detailHero=_detailPoster=_detailPlay=_detailPill=nullptr;
    _detailTabs=_detailChevron=_detailFooter=nullptr;
    _detailTrack=_detailTime=nullptr;
    _detailReadout=_detailProgressWidth=-1;
    _detailScrollStart=0;
    _detailMarker=_detailNeighbor=nullptr;
    _detailTouching=_detailSwiping=_detailBlockClick=_detailSettling=false;
    _detailOffset=0;
    _playerCounts=nullptr;
    for(auto &item:_playerCountLabels) item=nullptr;
}

lv_obj_t *BiliBili::detailKey(lv_obj_t *parent,const lv_image_dsc_t &image,const char *caption,
                             int x,int y,int w,int h,Action a,int value,uint32_t ink,bool stack) {
    auto *o=button(parent,nullptr,x,y,w,h,a,value);
    lv_obj_set_style_pad_all(o,0,0);
    lv_obj_set_style_bg_opa(o,LV_OPA_TRANSP,0);
    lv_obj_set_style_bg_opa(o,LV_OPA_20,LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(o,lv_color_hex(_palette.muted),LV_STATE_PRESSED);
    auto *icon=glyph(o,image,ink);
    if(!caption) lv_obj_center(icon);
    else {
        lv_obj_align(icon,stack?LV_ALIGN_TOP_MID:LV_ALIGN_LEFT_MID,stack?0:8,stack?5:0);
        auto *name=label(o,caption,0,0,stack?w-2:w-36,stack?&hosino_font_14:bodyFont());
        lv_label_set_long_mode(name,LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_style_text_align(name,stack?LV_TEXT_ALIGN_CENTER:LV_TEXT_ALIGN_LEFT,0);
        lv_obj_set_height(name,stack?21:23);
        lv_obj_set_style_text_color(name,lv_color_hex(ink),0);
        lv_obj_align(name,stack?LV_ALIGN_BOTTOM_MID:LV_ALIGN_LEFT_MID,stack?0:36,stack?-2:0);
        lv_obj_remove_flag(name,LV_OBJ_FLAG_CLICKABLE);
    }
    return o;
}

void BiliBili::detailAvatar(lv_obj_t *parent,const char *name,int x,int y,int size,uint32_t color,const char *url) {
    auto *disc=panel(parent,x,y,size,size,size/2,color);
    const uint32_t shadow=((color>>1)&0x7f7f7f)+0x282434;
    lv_obj_set_style_bg_grad_color(disc,lv_color_hex(shadow),0);
    lv_obj_set_style_bg_grad_dir(disc,LV_GRAD_DIR_VER,0);
    // Leave a stable monogram in place while the shared avatar cache loads.
    char first[5]{};
    if(name&&*name) {
        const auto lead=static_cast<unsigned char>(*name);
        const unsigned n=lead<128?1:lead<224?2:lead<240?3:4;
        if(n<4&&strlen(name)>=n) memcpy(first,name,n);
    }
    if(*first) {
        auto *initial=label(disc,first,0,0,size,bodyFont());
        lv_obj_set_style_text_color(initial,lv_color_white(),0);
        lv_obj_set_style_text_align(initial,LV_TEXT_ALIGN_CENTER,0);
        lv_obj_set_height(initial,lv_font_get_line_height(bodyFont())+2);
        lv_obj_center(initial);
    } else lv_obj_center(glyph(disc,bili_glyph_person,0xffffff));
    if(url&&*url) bindAvatar(disc,url,size);
}

void BiliBili::sizeBiliDetail() {
    if(!_body) return;
    const int notice=*_noticeText?26:0;
    const int footer=_detailFooter?44:0;
    const int top=_detailHero?_detailHeight+DetailTabs:0;
    lv_obj_set_pos(_body,0,top);
    lv_obj_set_size(_body,_width,std::max(1,_height-top-notice-footer-2));
    if(_detailFooter) lv_obj_set_y(_detailFooter,_height-notice-footer);
    if(_detailNeighbor) {
        lv_obj_set_y(_detailNeighbor,top);
        lv_obj_set_height(_detailNeighbor,std::max(1,_height-top-notice-footer-2));
    }
    if(!_detailHero) return;
    lv_obj_set_height(_detailHero,_detailHeight);
    lv_obj_set_y(_detailTabs,_detailHeight);
    const bool mini=_detailHeight<=DetailClosed+12;
    if(_detailPlay) {
        lv_obj_set_height(_detailPlay,_detailHeight);
        auto *pill=_detailPill;
        lv_obj_set_style_bg_opa(pill,mini?LV_OPA_TRANSP:LV_OPA_70,0);
        lv_obj_center(pill);
    }
    if(mini) lv_obj_add_flag(_detailPoster,LV_OBJ_FLAG_HIDDEN);
    else {
        lv_obj_remove_flag(_detailPoster,LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_y(_detailPoster,(_detailHeight-DetailOpen)/2);
    }
    if(_detailTime) {
        if(_detailHeight!=DetailOpen) lv_obj_add_flag(_detailTime,LV_OBJ_FLAG_HIDDEN);
        else lv_obj_remove_flag(_detailTime,LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_set_style_bg_color(_detailHero,lv_color_hex(mini?_palette.accent:0x090b10),0);
}

void BiliBili::detailHeightStep(void *target,int32_t value) {
    auto *o=static_cast<lv_obj_t *>(target);
    auto *self=static_cast<BiliBili *>(lv_obj_get_user_data(o));
    if(!self||self->_detailHero!=o||!self->_foreground||self->_view!=self->_presentedView) return;
    if(self->_detailHeight!=value) { self->_detailHeight=value; self->sizeBiliDetail(); }
}

void BiliBili::foldBiliDetail(bool compact) {
    if(!_detailHero||!_foreground||_view!=_presentedView||(_view!=View::Comments&&_view!=View::Detail)) return;
    auto &folded=_detailFolded[_view==View::Comments?1:0];
    if(folded==compact) return;
    folded=compact;
    if(_view==View::Comments) inlineFold(compact);
    lv_image_set_rotation(_detailChevron,folded?0:1800);
    lv_anim_delete(_detailHero,detailHeightStep);
    if(!_experience.animate) { detailHeightStep(_detailHero,compact?DetailClosed:DetailOpen); return; }
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a,_detailHero);
    lv_anim_set_values(&a,_detailHeight,compact?DetailClosed:DetailOpen);
    lv_anim_set_exec_cb(&a,detailHeightStep);
    lv_anim_set_path_cb(&a,lv_anim_path_ease_out);
    const int travel=std::abs(_detailHeight-(compact?DetailClosed:DetailOpen));
    lv_anim_set_duration(&a,90+travel*80/(DetailOpen-DetailClosed));
    // Binding the animation to the widget makes deletion cancel it, including
    // navigation during the first frame of a collapse.
    if(!lv_anim_start(&a)) detailHeightStep(_detailHero,compact?DetailClosed:DetailOpen);
}

void BiliBili::detailScroll(lv_event_t *e) {
    auto *self=static_cast<BiliBili *>(lv_event_get_user_data(e));
    if(!self||!self->_foreground||self->_view!=self->_presentedView||
       self->_body!=lv_event_get_current_target(e)||self->_waitingFor||self->_detailSwiping) return;
    auto *input=lv_indev_active();
    if(!input||lv_indev_get_type(input)!=LV_INDEV_TYPE_POINTER||
            lv_indev_get_state(input)!=LV_INDEV_STATE_PRESSED) return;
    // Ignore programmatic restoration, inertial scrolling, and relayout. A
    // deliberate pull past the beginning is also a way to reopen the cover.
    const int y=lv_obj_get_scroll_y(self->_body);
    if(lv_event_get_code(e)==LV_EVENT_SCROLL_BEGIN) {
        self->_detailScrollStart=std::max(0,y);
        return;
    }
    if(y-self->_detailScrollStart>=25) self->foldBiliDetail(true);
    else if(y<=-15) self->foldBiliDetail(false);
}

// Missing values are distinct from a genuine zero. Compact notation is
// shared by detail, comment totals, and full-screen playback controls.
static void detailCount(char *buf,size_t n,int64_t number) {
    if(number<0) { buf[0]=0; return; }
    const int unit=number>=100000000?100000000:number>=10000?10000:1;
    const long long whole=number/unit;
    const int tenth=unit==1?0:int(number/(unit/10)%10);
    const char *suffix=unit==1?"":unit==10000?"万":"亿";
    if(tenth) snprintf(buf,n,"%lld.%d%s",whole,tenth,suffix);
    else snprintf(buf,n,"%lld%s",whole,suffix);
}

void BiliBili::renderBiliDetail() {
    const auto &m=*_model;
    const bool comments=_view==View::Comments;
    const int tab=comments?1:0;
    const bool match=_detailBvid[0]&&!strcmp(m.selected.bvid,_detailBvid);
    if(_detailSeedMid!=m.mid||_detailSeedState!=static_cast<uint8_t>(m.account)||
       strcmp(_detailSeedBvid,_detailBvid)) clearBiliSeed();
    const bool seeded=_detailSeedBvid[0]&&!strcmp(_detailSeedBvid,_detailBvid);
    if(strcmp(_detailLayoutBvid,_detailBvid)) {
        copyText(_detailLayoutBvid,sizeof(_detailLayoutBvid),_detailBvid);
        _detailFolded[0]=_detailFolded[1]=false;
        _detailPreviousTab=-1;
    }
    if(_detailBookmarkDirty&&match) {
        _detailBookmarkDirty=false;
        if(_watchPrefs) {
            const auto *last=_watchPrefs->bookmark(_detailBvid);
            _resumeCid=last?last->cid:0;
            _resumePosition=last?last->seconds:0;
        }
    }
    _detailHeight=_detailFolded[tab]?DetailClosed:DetailOpen;
    _detailHero=panel(_root,0,0,_width,_detailHeight,0,0x090b10);
    lv_obj_set_user_data(_detailHero,this);
    _detailPoster=panel(_detailHero,0,0,_width,DetailOpen,0,0x090b10);
    // During the request, a matching weak lease can supply the same card
    // the user just touched. It is never used as playback authorization.
    if(match||seeded) {
        auto *hint=glyph(_detailPoster,bili_glyph_tv,0x797f8d);
        lv_obj_align(hint,LV_ALIGN_TOP_MID,0,28);
        auto *canvas=lv_canvas_create(_detailPoster);
        lv_obj_remove_flag(canvas,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
        bili_cover_canvas_set(canvas,nullptr,&_placeholder);
        lv_obj_set_pos(canvas,(_width-BILI_COVER_WIDTH)/2,(DetailOpen-BILI_COVER_HEIGHT)/2);
        lv_obj_set_size(canvas,BILI_COVER_WIDTH,BILI_COVER_HEIGHT);
        lv_image_set_pivot(canvas,BILI_COVER_WIDTH/2,BILI_COVER_HEIGHT/2);
        lv_image_set_scale(canvas,DetailOpen*256/BILI_COVER_HEIGHT);
        _coverCards[0]=_detailPoster; _coverCanvases[0]=canvas; _coverHints[0]=hint;
        if(seeded) {
            auto seed=_detailSeedCover.lock();
            if(seed&&seed->pixels) {
                _coverImages[0]=std::move(seed);
                detailCoverReady();
                lv_obj_add_flag(hint,LV_OBJ_FLAG_HIDDEN);
            }
        }
        if(!_coverImages[0]&&match&&_worker&&_worker->covers&&m.selected.cover[0]) {
            auto cached=_worker->covers->copy(m.selected.cover);
            if(cached&&cached->pixels) {
                _coverImages[0]=std::move(cached);
                detailCoverReady();
                lv_obj_add_flag(hint,LV_OBJ_FLAG_HIDDEN);
            }
        }
    }
    if(match) {
        _detailPlay=button(_detailHero,nullptr,0,0,_width,_detailHeight,Action::Play);
        lv_obj_set_style_pad_all(_detailPlay,0,0);
        lv_obj_set_style_bg_opa(_detailPlay,LV_OPA_TRANSP,0);
        lv_obj_set_style_bg_opa(_detailPlay,LV_OPA_20,LV_STATE_PRESSED);
        auto *pill=_detailPill=panel(_detailPlay,0,0,_resumePosition>=1?156:102,42,21,0x10141b);
        auto *play=glyph(pill,bili_glyph_play,0xffffff);
        lv_obj_align(play,LV_ALIGN_LEFT_MID,14,0);
        char caption[40]="播放";
        if(_resumePosition>=1) {
            const unsigned seconds=static_cast<unsigned>(_resumePosition);
            snprintf(caption,sizeof(caption),"继续 %u:%02u",seconds/60,seconds%60);
        }
        auto *txt=label(pill,caption,0,0,_resumePosition>=1?110:53,&hosino_font_18);
        lv_obj_set_style_text_color(txt,lv_color_white(),0);
        lv_obj_align(txt,LV_ALIGN_LEFT_MID,43,0);
        auto *track=panel(_detailHero,0,DetailOpen-2,_width,2,0,0x383944);
        _detailTrack=panel(track,0,0,0,2,0,_palette.accent);
        _detailTime=label(_detailHero,"",_width-67,DetailOpen-27,64,&hosino_font_14);
        lv_obj_set_style_text_align(_detailTime,LV_TEXT_ALIGN_CENTER,0);
        lv_obj_set_style_text_color(_detailTime,lv_color_hex(0xe5e6ed),0);
        detailProgress(_resumePosition,m.selected.duration);
    } else if(!seeded||!_coverImages[0]) {
        auto *hint=label(_detailPoster,_waitingFor?"正在获取视频详情…":"视频详情不可用，点右上角重试",0,0,_width);
        lv_obj_set_style_text_align(hint,LV_TEXT_ALIGN_CENTER,0);
        lv_obj_set_style_text_color(hint,lv_color_white(),0);
        lv_obj_center(hint);
    }
    detailKey(_detailHero,bili_glyph_back,nullptr,2,0,48,46,Action::Back,0,0xffffff);
    // Leave both the video rectangle and its TE checks unobstructed. The
    // expanded cover has black side gutters for back and full-screen only.
    if(match) detailKey(_detailHero,bili_glyph_expand,nullptr,_width-50,0,48,46,Action::ExpandVideo,0,0xffffff);
    else detailKey(_detailHero,bili_glyph_refresh,nullptr,_width-50,0,48,46,Action::Refresh,0,0xffffff);

    _detailTabs=panel(_root,0,_detailHeight,_width,DetailTabs,0,dayMode()?0xffffff:_palette.surface);
    const auto tabKey=[&](const char *caption,int which,Action action) {
        auto *key=button(_detailTabs,caption,which?84:4,0,which?136:80,42,action);
        lv_obj_set_style_bg_opa(key,LV_OPA_TRANSP,0);
        auto *text=lv_obj_get_child(key,0);
        lv_obj_set_style_text_color(text,lv_color_hex(which==tab?_palette.accent:_palette.text),0);
        if(which==tab||!match) lv_obj_remove_flag(key,LV_OBJ_FLAG_CLICKABLE);
    };
    tabKey("简介",0,Action::Back);
    char commentsText[48]="评论";
    if(match&&m.selected_replies>=0) {
        char count[28]; detailCount(count,sizeof(count),m.selected_replies);
        snprintf(commentsText,sizeof(commentsText),"评论 %s",count);
    }
    tabKey(commentsText,1,Action::Comments);
    panel(_detailTabs,0,DetailTabs-1,_width,1,0,dayMode()?0xe8eaef:_palette.background);
    auto *mark=_detailMarker=panel(_detailTabs,30+DetailTabStep*tab,DetailTabs-4,28,3,2,_palette.accent);
    lv_obj_set_user_data(mark,this);
    if(_experience.animate&&_detailPreviousTab>=0&&_detailPreviousTab!=tab)
        hosino_ui_motion_enter(mark,hosino_ui_motion_set_x,(_detailPreviousTab-tab)*DetailTabStep,166);
    _detailPreviousTab=tab;
    if(match) detailKey(_detailTabs,bili_glyph_refresh,nullptr,_width-220,1,47,42,Action::Refresh,0,_palette.muted);
    auto *dm=detailKey(_detailTabs,bili_glyph_chat,"弹幕样式",_width-168,4,117,35,
                       Action::DanmakuOptions,0,_palette.muted);
    lv_obj_set_style_bg_color(dm,lv_color_hex(dayMode()?0xf4f5f7:_palette.background),0);
    lv_obj_set_style_bg_opa(dm,LV_OPA_COVER,0);
    lv_obj_set_style_radius(dm,18,0);
    auto *toggle=detailKey(_detailTabs,bili_glyph_down,nullptr,_width-48,0,48,43,Action::Back,0,_palette.muted);
    _detailChevron=lv_obj_get_child(toggle,0);
    lv_image_set_rotation(_detailChevron,_detailFolded[tab]?0:1800);
    lv_obj_remove_event_cb(toggle,event);
    lv_obj_add_event_cb(toggle,[](lv_event_t *e) {
        auto *self=static_cast<BiliBili *>(lv_event_get_user_data(e));
        self->foldBiliDetail(!self->_detailFolded[self->_view==View::Comments?1:0]);
    },LV_EVENT_CLICKED,this);
    if(comments&&m.comment_publish&&match&&!_waitingFor) {
        _detailFooter=button(_root,"发一条友善的评论",8,0,_width-16,39,Action::ComposeComment);
        lv_obj_set_style_radius(_detailFooter,20,0);
        auto *prompt=lv_obj_get_child(_detailFooter,0);
        lv_obj_set_width(prompt,_width-95);
        lv_obj_set_style_text_color(prompt,lv_color_hex(_palette.muted),0);
        lv_obj_set_style_text_align(prompt,LV_TEXT_ALIGN_LEFT,0);
        lv_obj_align(prompt,LV_ALIGN_LEFT_MID,12,0);
        lv_obj_align(glyph(_detailFooter,bili_glyph_message,_palette.muted),LV_ALIGN_RIGHT_MID,-10,0);
    }
    sizeBiliDetail();
    lv_obj_set_style_bg_color(_body,lv_color_hex(dayMode()?0xffffff:_palette.surface),0);
    lv_obj_set_style_bg_opa(_body,LV_OPA_COVER,0);
    lv_obj_add_event_cb(_body,detailScroll,LV_EVENT_SCROLL_BEGIN,this);
    lv_obj_add_event_cb(_body,detailScroll,LV_EVENT_SCROLL,this);
    bindDetailSwipe(_detailHero);
    if(_detailFooter) bindDetailSwipe(_detailFooter);
    if(_waitingFor||!match) {
        if(match&&comments) {
            lv_obj_add_flag(_detailTabs,LV_OBJ_FLAG_CLICKABLE);
            bindDetailSwipe(_detailTabs);
            bindDetailSwipe(_body);
        }
        if(_waitingFor) {
            const auto tint=dayMode()?0xeff1f4:_palette.background;
            if(seeded&&!comments) {
                detailAvatar(_body,_detailSeedAuthor,13,8,36,0xe77399);
                feedLine(_body,_detailSeedAuthor,59,15,_width-86,_palette.accent,bodyFont());
                feedLine(_body,_detailSeedTitle,13,54,_width-26,_palette.text,bodyFont(),2);
                for(int i=0;i<5;++i) panel(_body,_width*(2*i+1)/10-14,111,28,28,14,tint);
            } else {
                panel(_body,15,12,112,14,5,tint);
                panel(_body,14,50,34,34,17,tint);
                panel(_body,60,51,110,15,6,tint);
                panel(_body,60,80,_width-84,15,6,tint);
                panel(_body,60,104,_width/2,15,6,tint);
            }
        } else button(_body,"重新加载",(_width-154)/2,18,154,44,Action::Refresh);
        return;
    }
    if(comments) renderComments();
    else renderBiliIntro();
    lv_obj_add_flag(_detailTabs,LV_OBJ_FLAG_CLICKABLE);
    bindDetailSwipe(_detailTabs);
    bindDetailSwipe(_body);
}

void BiliBili::renderBiliIntro() {
    const auto &m=*_model;
    const auto &v=m.selected;
    const auto can=[&](Interaction a){return (m.interactions&bili::interactionBit(a))!=0;};
    const bool contact=v.author_mid&&v.author_mid!=m.mid&&m.account==bili::AccountState::SignedIn;
    const int authorWidth=_width-(contact?192:124);
    auto *author=button(_body,nullptr,8,2,authorWidth,47,Action::Author);
    lv_obj_set_style_pad_all(author,0,0);
    lv_obj_set_style_bg_opa(author,LV_OPA_TRANSP,0);
    if(!v.author_mid) lv_obj_remove_flag(author,LV_OBJ_FLAG_CLICKABLE);
    detailAvatar(author,v.author,4,5,36,0xe77399,m.selected_avatar);
    auto *name=label(author,v.author[0]?v.author:"UP 主",49,2,authorWidth-52,bodyFont());
    lv_label_set_long_mode(name,LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_height(name,23);
    lv_obj_set_style_text_color(name,lv_color_hex(_palette.accent),0);
    char info[84]{};
    if(!_experience.showStats) copyText(info,sizeof(info),v.bvid);
    else if(m.selected_views>=100000000)
        snprintf(info,sizeof(info),"%llu.%llu 亿播放",static_cast<unsigned long long>(m.selected_views/100000000),
                 static_cast<unsigned long long>(m.selected_views/10000000%10));
    else if(m.selected_views>=10000)
        snprintf(info,sizeof(info),"%llu.%llu 万播放",static_cast<unsigned long long>(m.selected_views/10000),
                 static_cast<unsigned long long>(m.selected_views/1000%10));
    else if(m.selected_views) snprintf(info,sizeof(info),"%llu 次播放",static_cast<unsigned long long>(m.selected_views));
    else copyText(info,sizeof(info),v.bvid);
    if(v.duration>0&&v.duration<864000 && std::isfinite(v.duration)) {
        const unsigned sec=static_cast<unsigned>(v.duration);
        const size_t len=strlen(info);
        if(sec>=3600) snprintf(info+len,sizeof(info)-len,"  ·  %u:%02u:%02u",sec/3600,sec/60%60,sec%60);
        else snprintf(info+len,sizeof(info)-len,"  ·  %u:%02u",sec/60,sec%60);
    }
    if(_experience.showStats&&m.selected_danmaku>=0) {
        char number[28]; detailCount(number,sizeof(number),m.selected_danmaku);
        const size_t len=strlen(info);
        snprintf(info+len,sizeof(info)-len,"  ·  %s弹幕",number);
    }
    feedLine(author,info,49,24,authorWidth-52,_palette.muted,&hosino_font_14);
    if(contact) {
        auto *dm=button(_body,"私信",_width-174,8,61,34,Action::DirectAuthor);
        lv_obj_set_style_radius(dm,17,0);
        lv_obj_set_style_bg_color(dm,lv_color_hex(dayMode()?0xf3f4f7:_palette.background),0);
        lv_obj_set_style_text_color(lv_obj_get_child(dm,0),lv_color_hex(_palette.accent),0);
    }
    const bool follow=contact&&can(Interaction::Follow);
    auto *profile=button(_body,follow?"+ 关注":v.author_mid?"UP 主空间":"相关视频",_width-107,8,96,34,
                         follow?Action::InteractionAsk:v.author_mid?Action::Author:Action::Related,
                         follow?static_cast<int>(Interaction::Follow):0);
    lv_obj_set_style_pad_all(profile,0,0);
    lv_obj_set_style_radius(profile,17,0);
    lv_obj_set_style_border_width(profile,1,0);
    lv_obj_set_style_border_color(profile,lv_color_hex(_palette.accent),0);
    lv_obj_set_style_bg_color(profile,lv_color_hex(follow?_palette.accent:dayMode()?0xffffff:_palette.surface),0);
    lv_obj_set_style_text_color(lv_obj_get_child(profile,0),lv_color_hex(follow?0xffffff:_palette.accent),0);
    auto *title=label(_body,v.title,13,54,_width-26,&hosino_font_18);
    lv_label_set_long_mode(title,LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_text_line_space(title,2,0);
    lv_obj_update_layout(title);
    int y=54+lv_obj_get_height(title)+8;
    // Public statistics remain readable without granting write capabilities.
    const bool like=can(Interaction::Like),coin=can(Interaction::Coin);
    const int count=2+int(v.cid!=0)+int(like||m.selected_likes>=0)+int(coin||m.selected_coins>=0);
    int at=0;
    auto tool=[&](const lv_image_dsc_t &ico,const char *word,Action a,int64_t number=-1,int value=0,bool enabled=true) {
        const int x=_width*at/count;
        ++at;
        char countText[28]; detailCount(countText,sizeof(countText),number);
        auto *key=detailKey(_body,ico,*countText?countText:word,x,y,_width*at/count-x,56,a,value,
                            dayMode()?0x616670:_palette.muted,true);
        if(!enabled) lv_obj_remove_flag(key,LV_OBJ_FLAG_CLICKABLE);
    };
    if(like||m.selected_likes>=0)
        tool(bili_glyph_like,"点赞",Action::InteractionAsk,m.selected_likes,static_cast<int>(Interaction::Like),like);
    if(coin||m.selected_coins>=0)
        tool(bili_glyph_coin,"投币",Action::InteractionAsk,m.selected_coins,static_cast<int>(Interaction::Coin),coin);
    tool(bili_glyph_star,"收藏",Action::Favorite,m.selected_favorites);
    if(v.cid) tool(bili_glyph_download,"缓存",Action::OfflineStart);
    tool(bili_glyph_share,"分享",Action::Share,m.selected_shares);
    y+=62;
    panel(_body,0,y,_width,6,0,dayMode()?0xf4f5f7:_palette.background);
    y+=12;
    const bool fromLater=_trailSize&&_trail[_trailSize-1].view==View::WatchLater;
    const int cell=(_width-24)/2;
    auto pair=[&](const lv_image_dsc_t &ico,const char *word,Action a,int col,int value=0) {
        auto *key=detailKey(_body,ico,word,8+col*(cell+8),y,cell,43,a,value,_palette.text);
        lv_obj_set_style_bg_color(key,lv_color_hex(dayMode()?0xf4f5f7:_palette.background),0);
        lv_obj_set_style_bg_opa(key,LV_OPA_COVER,0);
        lv_obj_set_style_radius(key,9,0);
    };
    pair(bili_glyph_film,"相关视频",Action::Related,0);
    pair(bili_glyph_clock,fromLater?"从稍后再看移除":"稍后再看",fromLater?Action::WatchLaterRemove:Action::WatchLaterAdd,1);
    y+=51;
    int col=0;
    const auto additional=[&](const lv_image_dsc_t &ico,const char *title,Action action,int value=0) {
        pair(ico,title,action,col,value);
        if(++col==2) { col=0; y+=51; }
    };
    if(_resumePosition>0) additional(bili_glyph_play,"从头播放",Action::PlayFromStart);
    if(can(Interaction::Triple)) additional(bili_glyph_like,"一键三连",Action::InteractionAsk,static_cast<int>(Interaction::Triple));
    if(can(Interaction::Unlike)) additional(bili_glyph_like,"取消点赞",Action::InteractionAsk,static_cast<int>(Interaction::Unlike));
    if(_folder) additional(bili_glyph_folder,"从当前收藏夹移除",Action::Remove);
    if(col) y+=51;
    if(m.part_count) {
        auto *header=label(_body,"选集",12,y+4,_width-24,&hosino_font_18);
        lv_obj_set_style_text_color(header,lv_color_hex(_palette.text),0);
        y+=35;
        for(unsigned i=0;i<m.part_count;++i) {
            char line[168]; snprintf(line,sizeof(line),"P%u  %s",i+1,m.parts[i].title);
            auto *part=button(_body,line,8,y,_width-16,46,Action::Part,i);
            lv_obj_set_style_bg_color(part,lv_color_hex(dayMode()?0xf4f5f7:_palette.background),0);
            auto *text=lv_obj_get_child(part,0);
            lv_obj_set_style_text_align(text,LV_TEXT_ALIGN_LEFT,0);
            lv_obj_set_height(text,24);
            lv_obj_set_width(text,_width-42);
            if(m.parts[i].cid==(_resumeCid?_resumeCid:v.cid))
                lv_obj_set_style_text_color(text,lv_color_hex(_palette.accent),0);
            y+=52;
        }
    }
    if(m.selected_description[0]) {
        auto *description=label(_body,m.selected_description,13,y+6,_width-26);
        lv_label_set_long_mode(description,LV_LABEL_LONG_MODE_WRAP);
        lv_obj_set_style_text_line_space(description,4,0);
    }
}

void BiliBili::renderComments() {
    const auto &m=*_model;
    const bool thread=_view==View::CommentThread;
    int y=0;
    if(thread) {
        auto *head=panel(_body,0,0,_width,48,10,_palette.surface);
        detailAvatar(head,_threadAuthor,10,9,34,0xd9658c,_threadAvatar);
        char author[120]; snprintf(author,sizeof(author),"楼主 · %s",_threadAuthor);
        auto *name=label(head,author,54,10,_width-68);
        lv_label_set_long_mode(name,LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_height(name,24);
        lv_obj_set_style_text_color(name,lv_color_hex(_palette.accent),0);
        auto *message=label(head,_threadMessage,54,38,_width-68);
        lv_label_set_long_mode(message,LV_LABEL_LONG_MODE_WRAP);
        lv_obj_set_style_text_line_space(message,3,0);
        lv_obj_update_layout(message);
        const int bottom=lv_obj_get_height(message)+50;
        lv_obj_set_height(head,bottom);
        y=bottom+6;
        if(m.comment_publish) {
            button(_body,"回复楼主",0,y,_width,42,Action::ComposeComment,0,true);
            y+=49;
        }
    } else {
        label(_body,_commentSort?"最新评论":"热门评论",13,10,164,&hosino_font_18);
        if(m.watch_extras)
            detailKey(_body,bili_glyph_sliders,_commentSort?"按热度":"按时间",
                      _width-112,1,108,42,Action::CommentSort,_commentSort?0:1,_palette.muted);
        y=44;
    }
    if(!commentPageCurrent()) {
        button(_body,"重新加载评论",(_width-184)/2,y+8,184,42,Action::Refresh);
        return;
    }
    static constexpr uint32_t colors[]={0x5695ba,0xe18b62,0x8f80b9,0x41a69b,0xd9658c};
    for(unsigned i=0;i<m.comment_count;++i) {
        const auto &comment=m.comments[i];
        auto *card=panel(_body,0,y,_width,92,thread?8:0,dayMode()?0xffffff:_palette.surface);
        // The same name keeps its avatar tint across pages and sort changes.
        unsigned seed=0;
        for(const char *p=comment.author;*p;++p) seed=seed*31+static_cast<unsigned char>(*p);
        detailAvatar(card,comment.author,12,10,35,colors[seed%5],comment.avatar);
        const bool creator=comment.author_mid&&m.selected.author_mid==comment.author_mid;
        const int start=creator?90:56;
        if(creator) {
            auto *badge=panel(card,56,10,28,18,4,_palette.accent);
            auto *up=label(badge,"UP",0,0,28,&hosino_font_14);
            lv_obj_set_style_text_align(up,LV_TEXT_ALIGN_CENTER,0);
            lv_obj_set_style_text_color(up,lv_color_white(),0);
            lv_obj_center(up);
        }
        auto *author=label(card,comment.author[0]?comment.author:"用户",start,9,_width-start-116,&hosino_font_14);
        lv_label_set_long_mode(author,LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_height(author,21);
        lv_obj_set_style_text_color(author,lv_color_hex(creator?_palette.accent:_palette.muted),0);
        char counts[36]; snprintf(counts,sizeof(counts),"%u",comment.likes);
        auto *meta=label(card,counts,0,0,LV_SIZE_CONTENT,&hosino_font_14);
        lv_obj_set_style_text_color(meta,lv_color_hex(_palette.muted),0);
        lv_obj_align(meta,LV_ALIGN_TOP_RIGHT,-13,9);
        auto *mark=glyph(card,bili_glyph_like,_palette.muted);
        lv_image_set_scale(mark,168);
        lv_obj_align_to(mark,meta,LV_ALIGN_OUT_LEFT_MID,-2,0);
        auto *message=label(card,comment.message,56,31,_width-70);
        lv_label_set_long_mode(message,LV_LABEL_LONG_MODE_WRAP);
        lv_obj_set_style_text_line_space(message,3,0);
        lv_obj_update_layout(message);
        int bottom=lv_obj_get_height(message)+40;
        int imageCount=0;
        const int imageWidth=(_width-88)/4;
        for(unsigned j=0;j<4;++j) if(trustedPicture(comment.images[j])) {
            char name[24]; snprintf(name,sizeof(name),"图片 %u",j+1);
            auto *picture=button(card,name,56+imageCount++*(imageWidth+6),bottom,imageWidth,38,Action::ExtraImage,16+i*4+j);
            lv_obj_set_style_bg_color(picture,lv_color_hex(dayMode()?0xf4f5f7:_palette.background),0);
        }
        if(imageCount) bottom+=44;
        if(comment.id[0]&&(!thread||m.comment_publish)&&(comment.replies||m.comment_publish)) {
            char entry[64]="回复";
            if(!thread&&comment.replies) snprintf(entry,sizeof(entry),"共 %u 条回复",comment.replies);
            const bool replies=!thread&&comment.replies;
            const auto link=dayMode()?0x147da1:0x6fc9f7;
            auto *reply=button(card,entry,56,bottom,replies?_width-70:92,36,
                              thread?Action::ReplyToComment:Action::OpenCommentThread,i);
            auto *target=lv_obj_get_child(reply,0);
            lv_obj_set_width(target,LV_SIZE_CONTENT);
            lv_obj_set_style_text_color(target,lv_color_hex(replies?link:_palette.muted),0);
            lv_obj_set_style_text_font(target,&hosino_font_14,0);
            lv_obj_align(target,LV_ALIGN_LEFT_MID,replies?7:0,0);
            if(replies) {
                auto *arrow=glyph(reply,bili_glyph_arrow,link);
                lv_image_set_scale(arrow,157);
                lv_obj_align_to(arrow,target,LV_ALIGN_OUT_RIGHT_MID,2,0);
            }
            lv_obj_set_style_bg_color(reply,lv_color_hex(dayMode()?0xf4f5f7:_palette.background),0);
            lv_obj_set_style_bg_opa(reply,replies?LV_OPA_COVER:LV_OPA_TRANSP,0);
            lv_obj_set_style_radius(reply,7,0);
            bottom+=42;
        }
        lv_obj_set_height(card,bottom+5);
        if(!thread) panel(card,54,bottom+4,_width-66,1,0,dayMode()?0xe9eaee:_palette.background);
        y+=bottom+(thread?11:6);
    }
    if(!m.comment_count) { label(_body,thread?"暂无回复":"暂无评论",12,y+12,_width-24); y+=48; }
    pageControls(y+6);
}

void BiliBili::clearBiliSeed() {
    _detailSeedCover.reset();
    _threadAvatar[0]=0;
    _detailSeedBvid[0]=_detailSeedTitle[0]=_detailSeedAuthor[0]=0;
    _detailSeedMid=0; _detailSeedState=0;
    _detailEntering=false;
}

void BiliBili::primeBiliDetail(int index) {
    clearBiliSeed();
    if(!_model||_view!=_presentedView||_waitingFor||index<0||
       static_cast<unsigned>(index)>=_model->count||static_cast<unsigned>(index)>=CoverRows) return;
    const auto &video=_model->rows[index].video;
    if(!video.bvid[0]) return;
    copyText(_detailSeedBvid,sizeof(_detailSeedBvid),video.bvid);
    copyText(_detailSeedTitle,sizeof(_detailSeedTitle),video.title);
    copyText(_detailSeedAuthor,sizeof(_detailSeedAuthor),video.author);
    _detailSeedMid=_model->mid;
    _detailSeedState=static_cast<uint8_t>(_model->account);
    _detailSeedCover=_coverImages[index];
    _detailEntering=true; _detailOpenedAt=lv_tick_get();
    _detailSeedOffset=0; _detailSeedWidth=224;
    if(_coverCanvases[index]&&_coverImages[index]) {
        lv_area_t box{},root{};
        lv_obj_get_coords(_coverCanvases[index],&box);
        lv_obj_get_coords(_root,&root);
        _detailSeedWidth=std::clamp(int(lv_area_get_width(&box)),128,320);
        _detailSeedOffset=std::clamp(int((box.x1+box.x2-root.x1-root.x2)/2),-110,110);
    }
    // Open the new selection in its normal size, including a second visit.
    _detailFolded[0]=_detailFolded[1]=false;
    _detailPreviousTab=-1;
}

void BiliBili::detailRevealStep(void *target,int32_t phase) {
    auto *canvas=static_cast<lv_obj_t *>(target);
    auto *self=static_cast<BiliBili *>(lv_obj_get_user_data(canvas));
    if(!self||!self->_foreground||self->_coverCanvases[0]!=canvas||
       self->_view!=self->_presentedView) return;
    const int t=256-phase;
    const int scale=256-(320-self->_detailSeedWidth)*t/320;
    // The single poster moves within its own clip. No whole-page bitmap or
    // transparent overlay is needed for the transition.
    lv_image_set_scale(canvas,scale);
    lv_obj_set_style_translate_x(canvas,self->_detailSeedOffset*t/256,0);
    lv_obj_set_style_translate_y(canvas,(256-scale)*90/256,0);
    if(phase>=256) self->_detailEntering=false;
}

void BiliBili::detailNativeCover() {
    auto *canvas=_coverCanvases[0];
    if(!canvas||!_coverImages[0]) return;
    const auto &image=*_coverImages[0];
    const int w=image.feed?bili::CoverImage::FeedWidth:bili::CoverImage::Width;
    const int h=image.feed?bili::CoverImage::FeedHeight:bili::CoverImage::Height;
    const uint8_t *src=image.feed?image.feed:image.pixels;
    if(!src) return;
    // LVGL needs a non-const pointer to attach the canvas. This surface
    // remains read-only and the lease covers both the high and low sizes.
    lv_canvas_set_buffer(canvas,const_cast<uint8_t *>(src),w,h,LV_COLOR_FORMAT_RGB565);
    lv_obj_set_size(canvas,w,h);
    lv_image_set_pivot(canvas,w/2,h/2);
    lv_image_set_scale(canvas,(320*256+w/2)/w);
    lv_obj_center(canvas);
    lv_obj_remove_flag(canvas,LV_OBJ_FLAG_HIDDEN);
}

void BiliBili::detailCoverReady() {
    if(!_model||!_detailPoster||!_coverImages[0]||!_coverCanvases[0]||_inlineActive||
       _view!=_presentedView||(_view!=View::Detail&&_view!=View::Comments)) return;
    const auto &image=*_coverImages[0];
    const int sw=image.feed?bili::CoverImage::FeedWidth:bili::CoverImage::Width;
    const int sh=image.feed?bili::CoverImage::FeedHeight:bili::CoverImage::Height;
    const auto *src=reinterpret_cast<const uint16_t *>(image.feed?image.feed:image.pixels);
    if(!src) return;
    auto *canvas=_coverCanvases[0];
    constexpr int W=320,H=180;
    // Prefer the native 224 x 126 tile when present. Upscale just once with
    // bilinear interpolation, then scroll/fold an opaque RGB565 surface.
    if(!_fitCovers[0])
        _fitCovers[0]=static_cast<uint8_t *>(heap_caps_aligned_alloc(
            16,W*H*2,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    if(!_fitCovers[0]) {
        detailNativeCover();
        _detailEntering=false;
        return;
    }
    auto *dst=reinterpret_cast<uint16_t *>(_fitCovers[0]);
    constexpr unsigned mask=0x07e0f81fu;
    const auto mix=[](uint32_t a,uint32_t b,unsigned frac)->uint32_t {
        const uint32_t folded=((a|(a<<16))&mask)*(32-frac)+((b|(b<<16))&mask)*frac;
        const uint32_t v=(folded>>5)&mask;
        return (v|(v>>16))&0xffff;
    };
    // Signed fixed-point centre sampling, clamped at both edges.
    uint16_t columns[W];
    for(int x=0;x<W;++x) columns[x]=std::clamp(((x*2+1)*16*sw+W/2)/W-16,0,(sw-1)*32);
    for(int y=0;y<H;++y) {
        int v=std::clamp(((y*2+1)*16*sh+H/2)/H-16,0,(sh-1)*32);
        auto *row=src+(v/32)*sw;
        auto *below=(v/32==sh-1)?row:row+sw;
        for(int x=0;x<W;++x) {
            const int u=columns[x],l=u>>5,r=std::min(l+1,sw-1);
            const uint32_t a=mix(row[l],row[r],u&31);
            const uint32_t b=mix(below[l],below[r],u&31);
            *dst++=static_cast<uint16_t>(mix(a,b,v&31));
        }
    }
    lv_canvas_set_buffer(canvas,_fitCovers[0],W,H,LV_COLOR_FORMAT_RGB565);
    lv_obj_set_size(canvas,W,H);
    lv_image_set_pivot(canvas,W/2,H/2);
    lv_image_set_scale(canvas,LV_SCALE_NONE);
    lv_obj_center(canvas);
    lv_obj_remove_flag(canvas,LV_OBJ_FLAG_HIDDEN);
    const int elapsed=static_cast<int>(lv_tick_elaps(_detailOpenedAt));
    if(_experience.animate&&_view==View::Detail&&_detailEntering&&elapsed>=0&&elapsed<185) {
        lv_obj_set_user_data(canvas,this);
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a,canvas);
        lv_anim_set_values(&a,elapsed*256/185,256);
        lv_anim_set_exec_cb(&a,detailRevealStep);
        lv_anim_set_path_cb(&a,lv_anim_path_ease_out);
        lv_anim_set_duration(&a,185-elapsed);
        if(!lv_anim_start(&a)) detailRevealStep(canvas,256);
    } else _detailEntering=false;
}

void BiliBili::detailProgress(double position,double duration) {
    if(!_detailTime||!_detailTrack||!std::isfinite(duration)||duration<=0||duration>864000||
       !std::isfinite(position)) return;
    const int elapsed=static_cast<int>(std::clamp(position,0.0,duration));
    const int seconds=_inlineActive?elapsed:static_cast<int>(duration);
    if(seconds!=_detailReadout) {
        _detailReadout=seconds;
        char t[24];
        if(seconds>=3600) snprintf(t,sizeof(t),"%d:%02d:%02d",seconds/3600,seconds/60%60,seconds%60);
        else snprintf(t,sizeof(t),"%d:%02d",seconds/60,seconds%60);
        updateText(_detailTime,t);
    }
    const int filled=std::clamp(static_cast<int>(elapsed*_width/duration),0,_width);
    if(filled!=_detailProgressWidth) {
        _detailProgressWidth=filled;
        lv_obj_set_width(_detailTrack,filled);
    }
}


void BiliBili::renderBiliAuthor() {
    const auto &m=*_model;
    if(!_authorMid||m.author_mid!=_authorMid) { label(_body,"请刷新 UP 主资料",0,12,_width); return; }
    const bool other=m.mid!=_authorMid&&m.account==bili::AccountState::SignedIn;
    auto *head=panel(_body,0,0,_width,86,14,dayMode()?0xfff1f5:_palette.surface);
    detailAvatar(head,m.author_name,14,13,60,0xe77399,m.author_avatar);
    const int room=_width-(other?194:103);
    feedLine(head,m.author_name,86,17,room,_palette.text,&hosino_font_20);
    char uid[40]; snprintf(uid,sizeof(uid),"UID  %llu",static_cast<unsigned long long>(_authorMid));
    feedLine(head,uid,86,48,room,_palette.muted,&hosino_font_14);
    if(other) {
        auto *contact=detailKey(head,bili_glyph_mail,"私信",_width-98,22,86,42,Action::DirectAuthor,1,_palette.accent);
        lv_obj_set_style_radius(contact,21,0);
        lv_obj_set_style_bg_color(contact,lv_color_hex(dayMode()?0xffffff:_palette.background),0);
        lv_obj_set_style_bg_opa(contact,LV_OPA_COVER,0);
    }
    int y=96;
    if(m.author_description[0]) {
        auto *bio=label(_body,m.author_description,11,y,_width-22);
        lv_label_set_long_mode(bio,LV_LABEL_LONG_MODE_WRAP);
        lv_obj_set_style_text_line_space(bio,3,0);
        lv_obj_update_layout(bio);
        y+=lv_obj_get_height(bio)+12;
    }
    button(_body,"查看投稿",0,y,_width,48,Action::AuthorVideos,0,true); y+=56;
    const int cell=(_width-8)/2;
    button(_body,"关注列表",0,y,cell,46,Action::ExtraOpen,static_cast<int>(ExtraKind::Following));
    button(_body,"粉丝列表",cell+8,y,cell,46,Action::ExtraOpen,static_cast<int>(ExtraKind::Followers)); y+=54;
    if(other&&(m.interactions&bili::interactionBit(Interaction::Follow))) {
        button(_body,"关注",0,y,cell,46,Action::InteractionAsk,static_cast<int>(Interaction::Follow));
        button(_body,"取消关注",cell+8,y,cell,46,Action::InteractionAsk,static_cast<int>(Interaction::Unfollow));
    }
}

// The default 480 x 270 surface leaves a 27 px gutter under the picture.
// The counts use 26 px in that gutter. Portrait video may occupy the gutter,
// so keep the strip transient and let the presenter check for real overlap.
void BiliBili::buildPlayerCounts() {
    if(!_model||!_detailBvid[0]||strcmp(_model->selected.bvid,_detailBvid)) return;
    _playerCounts=panel(_root,(_playerWidth-_width)/2,playerPictureHeight()-26,_width,26,0,0x101117);
    lv_obj_add_flag(_playerCounts,LV_OBJ_FLAG_HIDDEN);
    const lv_image_dsc_t *icons[]={&bili_glyph_like,&bili_glyph_coin,&bili_glyph_star,&bili_glyph_share};
    for(int i=0;i<4;++i) {
        const int left=_width*i/4;
        auto *icon=glyph(_playerCounts,*icons[i],0xe6e8ed);
        lv_image_set_scale(icon,190);
        lv_obj_align(icon,LV_ALIGN_LEFT_MID,left+10,0);
        auto *text=_playerCountLabels[i]=feedLine(_playerCounts,"",left+40,0,_width/4-42,0xffffff,&hosino_font_14);
        lv_obj_align(text,LV_ALIGN_LEFT_MID,left+40,0);
        _playerCountValues[i]=-2;
    }
}

void BiliBili::syncPlayerCounts(bool current) {
    if(!_playerCounts||!_playerControls||!_model) return;
    const auto &m=*_model;
    const int64_t values[]={m.selected_likes,m.selected_coins,m.selected_favorites,m.selected_shares};
    const bool visible=current&&m.media_source==bili::MediaSource::Video&&
        !_playerInfo&&!lv_obj_has_flag(_playerControls,LV_OBJ_FLAG_HIDDEN)&&
        _detailBvid[0]&&!strcmp(m.selected.bvid,_detailBvid)&&
        (values[0]>=0||values[1]>=0||values[2]>=0||values[3]>=0);
    const bool hidden=lv_obj_has_flag(_playerCounts,LV_OBJ_FLAG_HIDDEN);
    if(!visible) {
        if(!hidden) lv_obj_add_flag(_playerCounts,LV_OBJ_FLAG_HIDDEN);
        return;
    }
    for(int i=0;i<4;++i) if(_playerCountValues[i]!=values[i]) {
        _playerCountValues[i]=values[i];
        char text[28]; detailCount(text,sizeof(text),values[i]);
        updateText(_playerCountLabels[i],*text?text:"--");
    }
    if(hidden) lv_obj_remove_flag(_playerCounts,LV_OBJ_FLAG_HIDDEN);
}

#include "BiliDetailSwipe.inc"
