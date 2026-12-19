// SPDX-License-Identifier: Apache-2.0
// Intro and comments share the same poster. Only the panes below it move.
// Attach directly to clickable children: release outside a button still
// belongs to that press, and an accepted drag must never activate the button.
void BiliBili::bindDetailSwipe(lv_obj_t *o) {
    if(lv_obj_has_flag(o,LV_OBJ_FLAG_CLICKABLE)) {
        lv_obj_add_flag(o,LV_OBJ_FLAG_PRESS_LOCK);
        lv_obj_add_event_cb(o,detailTouch,static_cast<lv_event_code_t>(LV_EVENT_ALL|LV_EVENT_PREPROCESS),this);
    }
    for(uint32_t i=0,n=lv_obj_get_child_count(o);i<n;++i)
        bindDetailSwipe(lv_obj_get_child(o,i));
}

void BiliBili::previewDetailTab() {
    if(!_detailNeighbor) {
        const auto &m=*_model;
        const uint32_t paper=dayMode()?0xffffff:_palette.surface;
        const uint32_t muted=dayMode()?0xeef0f4:_palette.background;
        const bool comments=_view==View::Detail;
        auto *page=_detailNeighbor=panel(_root,comments?_width:-_width,lv_obj_get_y(_body),
                                         _width,lv_obj_get_height(_body),0,paper);
        if(comments) {
            feedLine(page,_commentSort?"最新评论":"热门评论",13,10,176,_palette.text,&hosino_font_18);
            const bool warm=m.comments_page==1&&!strcmp(m.comments_bvid,_detailBvid)&&
                            !m.comments_root[0]&&m.comment_sort==_commentSort;
            if(warm&&!m.comment_count) feedLine(page,"暂无评论",13,56,176,_palette.muted,bodyFont());
            for(unsigned i=0;i<2&&(!warm||i<m.comment_count);++i) {
                const int y=53+i*97;
                if(warm) {
                    const auto &c=m.comments[i];
                    detailAvatar(page,c.author,12,y,35,0x5695ba);
                    feedLine(page,c.author,56,y,_width-80,_palette.muted,&hosino_font_14);
                    feedLine(page,c.message,56,y+24,_width-70,_palette.text,bodyFont(),2);
                } else {
                    panel(page,12,y,35,35,18,muted);
                    panel(page,56,y+2,117,14,6,muted);
                    panel(page,56,y+30,_width-80,14,6,muted);
                    panel(page,56,y+54,_width/2,14,6,muted);
                }
            }
        } else {
            detailAvatar(page,m.selected.author,12,7,36,0xe77399);
            feedLine(page,m.selected.author,57,12,_width-80,_palette.accent,bodyFont());
            feedLine(page,m.selected.title,13,54,_width-26,_palette.text,&hosino_font_18,2);
            const lv_image_dsc_t *icons[]={&bili_glyph_like,&bili_glyph_coin,&bili_glyph_star,
                                           &bili_glyph_download,&bili_glyph_share};
            for(int i=0;i<5;++i) {
                auto *mark=glyph(page,*icons[i],_palette.muted);
                lv_obj_align(mark,LV_ALIGN_TOP_MID,(i-2)*_width/5,112);
            }
        }
    }
    lv_obj_set_y(_detailNeighbor,lv_obj_get_y(_body));
    lv_obj_set_height(_detailNeighbor,lv_obj_get_height(_body));
    lv_obj_remove_flag(_detailNeighbor,LV_OBJ_FLAG_HIDDEN);
}

void BiliBili::moveDetailTab(int dx) {
    if(!_detailMarker||!_body||_detailOffset==dx) return;
    _detailOffset=dx;
    lv_obj_set_style_translate_x(_body,dx,0);
    lv_obj_set_style_translate_x(_detailMarker,-dx*DetailTabStep/_width,0);
    if(_detailNeighbor) {
        lv_obj_set_x(_detailNeighbor,dx+(_view==View::Detail?_width:-_width));
        if(!dx) lv_obj_add_flag(_detailNeighbor,LV_OBJ_FLAG_HIDDEN);
    }
}

void BiliBili::cancelDetailSwipe() {
    _detailTouching=_detailSwiping=_detailSettling=false;
    if(!_detailMarker||!_body) return;
    lv_anim_delete(_detailMarker,detailSlideStep);
    lv_obj_set_scroll_dir(_body,LV_DIR_VER);
    moveDetailTab(0);
}

void BiliBili::detailSlideStep(void *target,int32_t dx) {
    auto *mark=static_cast<lv_obj_t *>(target);
    auto *self=static_cast<BiliBili *>(lv_obj_get_user_data(mark));
    if(!self||!self->_foreground||self->_detailMarker!=mark||self->_presentedView!=self->_view||
       (self->_view!=View::Detail&&self->_view!=View::Comments)) return;
    self->moveDetailTab(dx);
    if(!self->_detailSettling||std::abs(dx)<self->_width) return;
    self->_detailSettling=false;
    const bool toComments=self->_view==View::Detail;
    // Use the same navigation path as a tap. If inline playback is running,
    // this queues Back behind a confirmed Stop, including the retry fallback.
    self->action(toComments?Action::Comments:Action::Back,0);
    if(self->_view!=self->_presentedView||self->_inlineStopping) {
        self->_detailPreviousTab=toComments?1:0;
        self->_pageSlide=0;
    } else self->moveDetailTab(0);
}

void BiliBili::finishDetailTab(bool accept) {
    _detailTouching=_detailSwiping=false;
    lv_obj_set_scroll_dir(_body,LV_DIR_VER);
    _detailSettling=accept;
    const int end=accept?(_view==View::Detail?-_width:_width):0;
    if(!_experience.animate||_detailOffset==end) { detailSlideStep(_detailMarker,end); return; }
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a,_detailMarker);
    lv_anim_set_values(&a,_detailOffset,end);
    lv_anim_set_exec_cb(&a,detailSlideStep);
    lv_anim_set_path_cb(&a,lv_anim_path_ease_out);
    lv_anim_set_duration(&a,80+std::abs(end-_detailOffset)*96/_width);
    if(!lv_anim_start(&a)) detailSlideStep(_detailMarker,end);
}

void BiliBili::detailTouch(lv_event_t *e) {
    const auto code=lv_event_get_code(e);
    if(code!=LV_EVENT_PRESSED&&code!=LV_EVENT_PRESSING&&code!=LV_EVENT_RELEASED&&
       code!=LV_EVENT_PRESS_LOST&&code!=LV_EVENT_CLICKED) return;
    auto *self=static_cast<BiliBili *>(lv_event_get_user_data(e));
    if(!self||lv_event_get_current_target(e)!=lv_event_get_target(e)) return;
    if(code==LV_EVENT_CLICKED) {
        if(self->_detailBlockClick) lv_event_stop_processing(e);
        return;
    }
    if(!self->_foreground||self->_view!=self->_presentedView||!self->_detailMarker||
       (self->_view!=View::Detail&&self->_view!=View::Comments)) return;
    // The stop barrier already accepts Back to supersede a queued refresh.
    // Let a fresh tap on the video back button reach it. Keep every other
    // action blocked and still reject a drag that started on that button.
    if(self->_detailSettling||self->_inlineStopping) {
        auto *key=static_cast<lv_obj_t *>(lv_event_get_current_target(e));
        const bool back=self->_inlineStopping&&!self->_detailSettling&&lv_obj_get_parent(key)==self->_detailHero&&
            reinterpret_cast<uintptr_t>(lv_obj_get_user_data(key))==(static_cast<uintptr_t>(Action::Back)<<16);
        if(!back) { self->_detailBlockClick=true; return; }
    }
    if(code==LV_EVENT_PRESS_LOST) {
        self->_detailBlockClick=true;
        self->_detailTouching=false;
        if(self->_detailSwiping) self->finishDetailTab(false);
        return;
    }
    auto *input=lv_event_get_indev(e);
    if(!input||lv_indev_get_type(input)!=LV_INDEV_TYPE_POINTER) return;
    lv_point_t point{};
    lv_indev_get_point(input,&point);
    if(code==LV_EVENT_PRESSED) {
        self->_detailBlockClick=false;
        self->_detailTouching=false;
        lv_area_t root{};
        lv_obj_get_coords(self->_root,&root);
        // Video and the composer accept taps, but own no tab gesture. Watch
        // movement at the system edge too: a drag starting on a partly
        // visible action (e.g. Watch Later) must not dispatch its click.
        self->_detailTapOnly=point.y>=root.y2-20||point.y<root.y1+self->_detailHeight||
            (self->_detailFooter&&point.y>=root.y1+lv_obj_get_y(self->_detailFooter));
        if(self->_detailOffset) self->cancelDetailSwipe();
        self->_detailTouching=true;
        self->_detailDownAt=lv_tick_get();
        self->_detailDownX=point.x;
        self->_detailDownY=point.y;
        return;
    }
    if(!self->_detailTouching) return;
    const int dx=point.x-self->_detailDownX,dy=point.y-self->_detailDownY;
    const int ax=std::abs(dx),ay=std::abs(dy);
    if(self->_detailTapOnly) {
        if(ax>=12||ay>=12) self->_detailBlockClick=true;
        if(code==LV_EVENT_RELEASED) self->_detailTouching=false;
        return;
    }
    if(!self->_detailSwiping) {
        if((ay>=9&&ay>ax)||lv_indev_get_scroll_obj(input)) {
            self->_detailTouching=false;
            self->_detailBlockClick=true;
            return;
        }
        if(ax<12||ax*2<ay*3) {
            if(code==LV_EVENT_RELEASED) {
                self->_detailTouching=false;
                if(ax>=12||ay>=12) self->_detailBlockClick=true;
            }
            return;
        }
        self->_detailSwiping=self->_detailBlockClick=true;
        lv_obj_set_scroll_dir(self->_body,LV_DIR_NONE);
        hosino_ui_motion_stop(self->_body);
        hosino_ui_motion_stop(self->_detailMarker);
    }
    const bool toward=self->_view==View::Detail?dx<0:dx>0;
    if(toward&&(!self->_detailNeighbor||lv_obj_has_flag(self->_detailNeighbor,LV_OBJ_FLAG_HIDDEN)))
        self->previewDetailTab();
    self->moveDetailTab(toward?std::clamp(dx,-self->_width,self->_width):dx/5);
    if(code==LV_EVENT_RELEASED) {
        const bool fast=lv_tick_elaps(self->_detailDownAt)<=260;
        self->finishDetailTab(toward&&ax*2>=ay*3&&ax>=(fast?38:60));
    }
}
