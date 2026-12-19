// SPDX-License-Identifier: Apache-2.0
// Navigation moves the feed only. The system bar, shortcuts and gesture area
// stay outside the scroller. No viewport snapshot is required for a swipe.
int BiliBili::feedChannel() const {
    if(_view==View::Home) return 1;
    if(_view==View::Popular) return 2;
    if(_view!=View::Extra) return -1;
    if(liveListKind(_extraKind)) return 0;
    if(_extraKind!=ExtraKind::CategoryRanking) return -1;
    return _extraVariant==1?3:_extraVariant==181?4:-1;
}
bool BiliBili::hasDock() const {
    return feedChannel()>=0||_view==View::Profile||_view==View::Dynamics||_view==View::Offline||_view==View::Discover;
}
void BiliBili::switchFeed(int index,int offset) {
    if(index<0||index>=Channels) return;
    const int old=feedChannel();
    if(old==index){if(!_waitingFor)action(Action::Refresh,0);return;}
    if(_feedHeader&&old>=0&&_body){
        rememberFeed();
        animateFeed(index,_dragOffset,index>old?-_width:_width);
    }
    (void)offset;
    _indicatorStart=-1;_entryShift=0;
    _extraRef[0]=_extraQuery[0]=0;
    _extraKind=index==0?ExtraKind::LiveRecommended:index>=3?ExtraKind::CategoryRanking:ExtraKind::None;
    _extraVariant=index==3?1:index==4?181:0;
    selectTab(index==1?View::Home:index==2?View::Popular:View::Extra);
    _pageSlide=0;
}
lv_obj_t *BiliBili::feedLine(lv_obj_t *p,const char *s,int x,int y,int width,uint32_t color,const lv_font_t *font,int lines) {
    auto *l=label(p,s,x,y,width,font);
    lv_obj_set_style_text_color(l,lv_color_hex(color),0);
    lv_obj_set_style_text_align(l,LV_TEXT_ALIGN_LEFT,0);
    lv_obj_set_height(l,lv_font_get_line_height(font)*lines+2);
    lv_label_set_long_mode(l,LV_LABEL_LONG_MODE_DOTS);
    lv_obj_remove_flag(l,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
    return l;
}
lv_obj_t *BiliBili::feedKey(lv_obj_t *p,int x,int y,int w,int h,Action a,int n) {
    auto *o=button(p,nullptr,x,y,w,h,a,n);
    lv_obj_set_style_pad_all(o,0,0);lv_obj_set_style_bg_opa(o,LV_OPA_TRANSP,0);
    lv_obj_set_style_bg_color(o,lv_color_hex(_palette.accent),LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(o,LV_OPA_10,LV_STATE_PRESSED);
    return o;
}
void BiliBili::paintFeedHeader() {
    const int sel=feedChannel();
    _feedHeader=panel(_root,0,0,_width,HeaderRow+TabsRow,0,_palette.background);
    lv_obj_set_user_data(_feedHeader,this);
    auto *ava=feedKey(_feedHeader,0,1,46,52,Action::Profile);
    auto *disc=panel(ava,4,7,38,38,19,dayMode()?0x82cdf6:0x447aad);
    lv_obj_center(glyph(disc,bili_glyph_tv,0xffffff));
    if(_model&&_model->account==bili::AccountState::SignedIn)makeUserAvatar(disc,38);
    auto *search=feedKey(_feedHeader,51,7,_width-147,39,Action::Search);
    lv_obj_set_style_radius(search,21,0);lv_obj_set_style_border_width(search,1,0);
    lv_obj_set_style_border_color(search,lv_color_hex(dayMode()?0xb7bcc5:0x646978),0);
    lv_obj_align(glyph(search,bili_glyph_search,_palette.muted),LV_ALIGN_LEFT_MID,10,0);
    auto *hint=feedLine(search,"搜索视频、UP 主",0,0,_width-197,_palette.muted,bodyFont());
    lv_obj_align(hint,LV_ALIGN_LEFT_MID,42,0);
    auto *rec=feedKey(_feedHeader,_width-92,2,45,48,Action::History);
    lv_obj_center(glyph(rec,bili_glyph_history,_palette.text));
    auto *msg=feedKey(_feedHeader,_width-46,2,46,48,Action::Inbox);
    lv_obj_center(glyph(msg,bili_glyph_mail,_palette.text));
    const char *names[]={"直播","推荐","热门","动画","影视"};
    for(int i=0;i<Channels;++i) {
        auto *b=feedKey(_feedHeader,i*80,HeaderRow,80,TabsRow,Action::Channel,i);
        auto *l=feedLine(b,names[i],0,0,79,i==sel?_palette.accent:_palette.text,i==sel?&hosino_font_20:&hosino_font_18);
        lv_obj_set_style_text_align(l,LV_TEXT_ALIGN_CENTER,0);lv_obj_center(l);
        bindSwipe(b);
    }
    auto *menu=feedKey(_feedHeader,400,HeaderRow,_width-400,TabsRow,Action::Discover);
    lv_obj_center(glyph(menu,bili_glyph_menu,_palette.text));
    panel(_feedHeader,0,HeaderRow+TabsRow-1,_width,1,0,dayMode()?0xe9ebee:_palette.surface);
    _feedMark=panel(_feedHeader,27+sel*80,HeaderRow+TabsRow-5,26,4,2,_palette.accent);
    if(_indicatorStart>=0) {
        hosino_ui_motion_enter(_feedMark,hosino_ui_motion_set_x,_indicatorStart-sel*80,178);
        _indicatorStart=-1;
    }
}
void BiliBili::paintDock() {
    auto *bar=panel(_root,0,_height-DockHeight,_width,DockHeight,0,_palette.background);
    panel(bar,0,0,_width,1,0,dayMode()?0xe6e8ee:_palette.surface);
    const char *names[]={"首页","关注","","离线","我的"};
    const lv_image_dsc_t *images[]={&bili_glyph_home,&bili_glyph_fan,&bili_glyph_plus,&bili_glyph_download,&bili_glyph_tv};
    const Action acts[]={Action::Home,Action::Dynamics,Action::Quick,Action::OfflineOpen,Action::Profile};
    int active=_view==View::Profile?4:_view==View::Offline?3:_view==View::Dynamics?1:0;
    for(int i=0;i<5;i++){
        const int x=i*_width/5,w=(i+1)*_width/5-x;
        auto *button=feedKey(bar,x,1,w,DockHeight-1,acts[i]);
        if(i==2) {
            auto *plus=panel(button,(w-51)/2,7,51,40,13,_palette.accent);
            lv_obj_center(glyph(plus,*images[i],0xffffff));continue;
        }
        const auto ink=i==active?_palette.accent:_palette.muted;
        lv_obj_align(glyph(button,*images[i],ink),LV_ALIGN_TOP_MID,0,4);
        auto *name=feedLine(button,names[i],0,0,w,ink,&hosino_font_14);
        lv_obj_set_style_text_align(name,LV_TEXT_ALIGN_CENTER,0);
        lv_obj_align(name,LV_ALIGN_TOP_MID,0,30);
    }
}
void BiliBili::feedTopStep(void *obj,int32_t dy) {
    auto *head=static_cast<lv_obj_t *>(obj);
    auto *app=static_cast<BiliBili *>(lv_obj_get_user_data(head));
    if(app&&app->_foreground&&app->_feedHeader==head&&app->_view==app->_presentedView) app->setFeedTop(dy);
}
void BiliBili::setFeedTop(int dy) {
    if(!_feedHeader||!_body) return;
    _headerDy=std::clamp(dy,0,HeaderRow);
    lv_obj_set_y(_feedHeader,-_headerDy);sizeBrowseBody();
    if(_nextPanel){
        lv_obj_set_y(_nextPanel,HeaderRow+TabsRow-_headerDy);
        lv_obj_set_height(_nextPanel,_height-DockHeight-HeaderRow-TabsRow+_headerDy);
    }
}
void BiliBili::syncFeedTop() {
    if(!_feedHeader||!_body||_waitingFor||_view!=_presentedView||_dragLive||_feedTransition||_quickBase)return;
    const int target=_experience.autoFold&&_topbarScroll.update(lv_obj_get_scroll_y(_body))?HeaderRow:0;
    if(target==_feedTarget) return;
    _feedTarget=target;lv_anim_delete(_feedHeader,feedTopStep);
    lv_anim_t a;lv_anim_init(&a);lv_anim_set_var(&a,_feedHeader);
    lv_anim_set_values(&a,_headerDy,target);lv_anim_set_exec_cb(&a,feedTopStep);
    lv_anim_set_duration(&a,145);lv_anim_set_path_cb(&a,lv_anim_path_ease_out);
    if(!lv_anim_start(&a)) setFeedTop(target);
}
void BiliBili::feedScroll(lv_event_t *e) {
    auto *app=static_cast<BiliBili *>(lv_event_get_user_data(e));
    if(app&&app->_foreground&&app->_body==lv_event_get_current_target(e))app->syncFeedTop();
}
void BiliBili::bindSwipe(lv_obj_t *o) {
    lv_obj_add_flag(o,LV_OBJ_FLAG_PRESS_LOCK);
    for(auto code:{LV_EVENT_PRESSED,LV_EVENT_PRESSING,LV_EVENT_RELEASED,LV_EVENT_PRESS_LOST})
        lv_obj_add_event_cb(o,pageTouch,code,this);
}
void BiliBili::previewDrag(int dx) {
    const int sel=feedChannel();
    if(sel<0||!_body||!_feedMark)return;
    const int to=sel+(dx<0?1:-1);
    const bool valid=to>=0&&to<Channels;
    if(_nextPanel&&to!=_dragNeighbor)lv_obj_add_flag(_nextPanel,LV_OBJ_FLAG_HIDDEN);
    _dragNeighbor=to;
    _dragOffset=std::clamp(valid?dx:dx/5,-_width,_width);
    lv_obj_set_style_translate_x(_body,_dragOffset,0);
    lv_obj_set_style_translate_x(_feedMark,-_dragOffset*80/_width,0);
    if(!valid)return;
    prepareNeighbor(to);
    lv_obj_remove_flag(_nextPanel,LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_x(_nextPanel,_dragOffset+(dx<0?_width:-_width));
}
void BiliBili::finishDrag(bool cancel) {
    if(!_dragLive)return;
    _dragLive=false;
    if(!_body||!_feedMark)return;
    const bool accept=!cancel&&std::abs(_dragOffset)>=54&&_dragNeighbor>=0&&_dragNeighbor<Channels;
    if(accept) switchFeed(_dragNeighbor,-_dragOffset*80/_width);
    else {
        if(_nextPanel)lv_obj_add_flag(_nextPanel,LV_OBJ_FLAG_HIDDEN);
        hosino_ui_motion_enter(_body,hosino_ui_motion_set_x,_dragOffset,115);
        hosino_ui_motion_enter(_feedMark,hosino_ui_motion_set_x,-_dragOffset*80/_width,115);
    }
    _dragOffset=0;
}
void BiliBili::paintLoading() {
    const auto shade=dayMode()?0xeff1f4:_palette.surface;
    if(_view==View::Home){
        for(int i=0;i<4;i++){
            const int x=(i%2)*232,y=6+i/2*208;
            panel(_body,x,y,224,126,7,shade);
            panel(_body,x+6,y+135,202,17,5,shade);
            panel(_body,x+6,y+163,110,12,4,shade);
        }
    }else for(int i=0;i<3;i++){
        panel(_body,8,10+101*i,144,81,7,shade);
        panel(_body,166,17+101*i,_width-178,17,5,shade);
        panel(_body,166,48+101*i,160,13,4,shade);
    }
    lv_obj_remove_flag(_body,LV_OBJ_FLAG_SCROLLABLE);
}
void BiliBili::clearFitCover(unsigned slot) {
    if(_fitCovers[slot]){heap_caps_free(_fitCovers[slot]);_fitCovers[slot]=nullptr;}
}
void BiliBili::fitCover(unsigned slot,const uint8_t *pixels) {
    auto *canvas=_coverCanvases[slot];
    const int w=_coverFitWidth[slot],h=w*9/16;
    if(!w||!pixels){bili_cover_canvas_set(canvas,pixels,&_placeholder);return;}
    // Each visible card is expanded once. The scroller then only copies
    // RGB565; it does not have to rescale every visible image on every tick.
    if(!_fitCovers[slot])_fitCovers[slot]=static_cast<uint8_t *>(
        heap_caps_aligned_alloc(16,w*h*2,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    if(!_fitCovers[slot]) {
        bili_cover_canvas_set(canvas,pixels,&_placeholder);
        lv_obj_set_size(canvas,BILI_COVER_WIDTH,BILI_COVER_HEIGHT);
        lv_image_set_pivot(canvas,0,0);lv_image_set_scale(canvas,w*256/BILI_COVER_WIDTH);
        return;
    }
    auto *dst=reinterpret_cast<uint16_t *>(_fitCovers[slot]);
    const auto *src=reinterpret_cast<const uint16_t *>(pixels);
    // A small thumbnail from a previous page still looks smooth when the
    // high-resolution response is unavailable. Interpolate RGB565 channels
    // independently in one packed operation, only on first bind.
    struct Column {uint8_t x,t;};
    Column columns[224];
    const auto lerp=[](uint16_t a,uint16_t b,unsigned t)->uint16_t{
        constexpr uint32_t mask=0x07e0f81fU;
        const uint32_t p=(uint32_t(a)*0x10001U)&mask;
        const uint32_t q=(uint32_t(b)*0x10001U)&mask;
        const uint32_t value=(((32-t)*p+t*q)>>5)&mask;
        return static_cast<uint16_t>(value|(value>>16));
    };
    for(int x=0;x<w;x++){
        const int u=std::clamp((2*x+1)*BILI_COVER_WIDTH*16/w-16,0,(BILI_COVER_WIDTH-1)*32);
        const int ix=std::min(u>>5,BILI_COVER_WIDTH-2);
        columns[x]={static_cast<uint8_t>(ix),static_cast<uint8_t>(u-ix*32)};
    }
    for(int y=0;y<h;y++){
        const int v=std::clamp((2*y+1)*BILI_COVER_HEIGHT*16/h-16,0,(BILI_COVER_HEIGHT-1)*32);
        const int iy=std::min(v>>5,BILI_COVER_HEIGHT-2);
        const auto *a=src+iy*BILI_COVER_WIDTH,*b=a+BILI_COVER_WIDTH;
        for(int x=0;x<w;x++){
            const auto col=columns[x];
            *dst++=lerp(lerp(a[col.x],a[col.x+1],col.t),lerp(b[col.x],b[col.x+1],col.t),v-iy*32);
        }
    }
    lv_image_set_scale(canvas,LV_SCALE_NONE);
    lv_canvas_set_buffer(canvas,_fitCovers[slot],w,h,LV_COLOR_FORMAT_RGB565);
    lv_obj_set_size(canvas,w,h);lv_obj_remove_flag(canvas,LV_OBJ_FLAG_HIDDEN);
}
void BiliBili::addCover(unsigned slot,lv_obj_t *card,int x,int y,int w,int h,int seconds) {
    auto *frame=panel(card,x,y,w,h,6,dayMode()?0xe9edf2:0x272d39);
    _coverCards[slot]=card;
    auto *placeholder=_coverHints[slot]=glyph(frame,bili_glyph_tv,dayMode()?0xc3cad4:0x727989);
    lv_obj_center(placeholder);
    auto *canvas=_coverCanvases[slot]=lv_canvas_create(frame);
    lv_obj_remove_flag(canvas,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
    bili_cover_canvas_set(canvas,nullptr,&_placeholder);
    lv_obj_set_pos(canvas,0,0);_coverFitWidth[slot]=w;
    const bool home=_view==View::Home&&_model&&slot<_model->count;
    coverFooter(frame,w,h,seconds,home?_model->rows[slot].video.views:-1,home?_model->rows[slot].video.danmaku:-1);
}
void BiliBili::coverFooter(lv_obj_t *frame,int w,int h,int seconds,int64_t views,int64_t danmaku) {
    const bool stats=_experience.showStats&&(views>=0||danmaku>=0);
    if(seconds<=0&&!stats)return;
    auto *shadow=panel(frame,0,h-36,w,36,0,0x07090c);
    lv_obj_set_style_bg_grad_color(shadow,lv_color_hex(0x07090c),0);
    lv_obj_set_style_bg_grad_dir(shadow,LV_GRAD_DIR_VER,0);
    lv_obj_set_style_bg_main_opa(shadow,0,0);lv_obj_set_style_bg_grad_opa(shadow,185,0);
    int right=w-6;
    if(seconds>0){
        char value[24];
        if(seconds>=3600)snprintf(value,sizeof(value),"%d:%02d:%02d",seconds/3600,seconds/60%60,seconds%60);
        else snprintf(value,sizeof(value),"%d:%02d",seconds/60,seconds%60);
        auto *time=label(frame,value,0,0,LV_SIZE_CONTENT,&lv_font_montserrat_14);
        lv_obj_set_style_text_color(time,lv_color_white(),0);
        lv_obj_align(time,LV_ALIGN_BOTTOM_RIGHT,-7,-5);
        lv_point_t extent{};
        lv_text_get_size(&extent,value,&lv_font_montserrat_14,0,0,LV_COORD_MAX,LV_TEXT_FLAG_NONE);
        right-=extent.x+9;
    }
    if(!stats)return;
    int x=7;
    for(unsigned k=0;k<2;++k){
        const int64_t count=k?danmaku:views;
        if(count<0)continue;
        char text[28];
        const int64_t unit=count>=100000000?100000000:count>=10000?10000:1;
        const char *suffix=unit==100000000?"亿":unit==10000?"万":"";
        const auto whole=static_cast<unsigned long long>(count/unit);
        const int decimal=unit>1?int(count/(unit/10)%10):0;
        if(whole<100&&decimal)snprintf(text,sizeof(text),"%llu.%d%s",whole,decimal,suffix);
        else snprintf(text,sizeof(text),"%llu%s",whole,suffix);
        lv_point_t extent{};
        lv_text_get_size(&extent,text,&hosino_font_14,0,0,LV_COORD_MAX,LV_TEXT_FLAG_NONE);
        if(x+20+extent.x>right)continue;
        auto *mark=panel(frame,x,h-19,16,12,3,0);
        lv_obj_set_style_bg_opa(mark,LV_OPA_TRANSP,0);
        lv_obj_set_style_border_color(mark,lv_color_white(),0);
        lv_obj_set_style_border_width(mark,1,0);
        if(k){
            panel(mark,3,3,8,1,0,0xffffff);
            panel(mark,3,6,5,1,0,0xffffff);
        }else{
            static const lv_point_precise_t triangle[]={{0,0},{4,2},{0,4},{0,0}};
            auto *play=lv_line_create(mark);
            lv_line_set_points(play,triangle,4);
            lv_obj_set_style_line_width(play,2,0);
            lv_obj_set_style_line_color(play,lv_color_white(),0);
            lv_obj_set_style_line_rounded(play,true,0);
            lv_obj_set_pos(play,5,3);
            lv_obj_remove_flag(play,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
        }
        auto *number=label(frame,text,0,0,LV_SIZE_CONTENT,&hosino_font_14);
        lv_obj_set_style_text_color(number,lv_color_white(),0);
        lv_obj_align(number,LV_ALIGN_BOTTOM_LEFT,x+20,-4);
        x+=extent.x+29;
    }
}
void BiliBili::paintGrid() {
    const auto &m=*_model;
    const auto paper=dayMode()?0xf1f2f4:_palette.background;
    lv_obj_set_style_bg_color(_body,lv_color_hex(paper),0);
    lv_obj_set_style_bg_opa(_body,LV_OPA_COVER,0);
    for(unsigned i=0;i<m.count&&i<CoverRows;i++){
        const auto &v=m.rows[i].video;
        auto *card=feedKey(_body,(i%2)*232,6+(i/2)*211,224,203,Action::Select,i);
        lv_obj_set_style_bg_color(card,lv_color_hex(dayMode()?0xffffff:_palette.surface),0);
        lv_obj_set_style_radius(card,8,0);lv_obj_set_style_bg_opa(card,LV_OPA_COVER,0);
        lv_obj_set_style_bg_color(card,lv_color_hex(dayMode()?0xffeff4:0x353746),LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(card,LV_OPA_COVER,LV_STATE_PRESSED);
        addCover(i,card,0,0,224,126,int(v.duration));
        feedLine(card,v.title,8,131,208,_palette.text,bodyFont(),2);
        auto *tag=feedLine(card,"UP",9,176,26,_palette.muted,&hosino_font_14);
        lv_obj_set_style_border_width(tag,1,0);lv_obj_set_style_radius(tag,4,0);
        lv_obj_set_style_border_color(tag,lv_color_hex(_palette.muted),0);lv_obj_set_style_text_align(tag,LV_TEXT_ALIGN_CENTER,0);
        auto *author=feedLine(card,v.author,41,176,140,_palette.muted,bodyFont());
        lv_obj_set_style_text_opa(author,LV_OPA_90,0);
        auto *more=feedKey(card,183,163,41,40,Action::CardMenu,i);
        lv_obj_center(glyph(more,bili_glyph_more,_palette.muted));
        bindSwipe(more);
    }
    pageControls(7+((m.count+1)/2)*211);
}
int BiliBili::paintHotTools() {
    const char *names[]={"排行榜","每周必看","入站必刷","番剧时间表"};
    const uint32_t colors[]={0xfb759e,0xffb431,0xff8843,0x47b1e8};
    const lv_image_dsc_t *icons[]={&bili_glyph_chart,&bili_glyph_calendar,&bili_glyph_fire,&bili_glyph_clock};
    const Action actions[]={Action::Ranking,Action::ExtraOpen,Action::ExtraOpen,Action::AnimeSchedule};
    for(int i=0;i<4;i++) {
        auto *key=feedKey(_body,i*114,3,114,76,actions[i],i==1?int(ExtraKind::Weekly):i==2?int(ExtraKind::MustWatch):0);
        auto *bg=panel(key,37,3,40,40,20,colors[i]);
        lv_obj_center(glyph(bg,*icons[i],0xffffff));
        auto *l=feedLine(key,names[i],0,48,114,_palette.text,&hosino_font_16);
        lv_obj_set_style_text_align(l,LV_TEXT_ALIGN_CENTER,0);
    }
    panel(_body,0,80,_width,6,0,dayMode()?0xf5f6f8:_palette.surface);
    return 93;
}
void BiliBili::paintChannel(bool films) {
    const auto &m=*_model;
    if(!extraCurrent()||!m.extra_count) {label(_body, "暂无内容，轻点频道刷新",16,20,_width-32);return;}
    const auto &v=m.extra_items[0];
    auto *hero=feedKey(_body,0,4,_width,164,Action::ExtraSelect,0);
    lv_obj_set_style_bg_color(hero,lv_color_hex(0x101621),0);lv_obj_set_style_bg_opa(hero,LV_OPA_COVER,0);
    auto *canvas=lv_canvas_create(hero);_coverCanvases[0]=canvas;_coverCards[0]=hero;
    auto *hint=_coverHints[0]=glyph(hero,bili_glyph_tv,0x8890a2);lv_obj_center(hint);
    lv_obj_remove_flag(canvas,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
    bili_cover_canvas_set(canvas,nullptr,&_placeholder);
    lv_obj_set_size(canvas,BILI_COVER_WIDTH,BILI_COVER_HEIGHT);
    lv_image_set_pivot(canvas,0,0);lv_image_set_scale(canvas,912);lv_obj_set_pos(canvas,0,-46);
    auto *shade=panel(hero,0,113,_width,51,0,0x060914);
    lv_obj_set_style_bg_opa(shade,LV_OPA_60,0);
    feedLine(shade,v.title,13,5,_width-26,0xffffff,bodyFont(),2);
    const int ids[]={1,3,4,36,95,160};
    const char *caps[]={"动画","音乐","游戏","知识","科技","生活"};
    for(int i=0;i<6;i++)button(_body,caps[i],i*76,175,72,38,Action::ExtraRelated,ids[i],!films&&i==0);
    int y=222;
    for(unsigned i=1;i<m.extra_count&&i<CoverRows;++i){
        const auto &item=m.extra_items[i];auto *r=feedKey(_body,0,y,_width,94,Action::ExtraSelect,i);
        addCover(i,r,0,5,144,81,0);
        feedLine(r,item.title,155,6,_width-163,_palette.text,bodyFont(),2);
        feedLine(r,item.author[0]?item.author:item.text,155,58,_width-163,_palette.muted,bodyFont());
        y+=98;
    }
    pageControls(y+3);
}
void BiliBili::paintDiscovery() {
    const char *captions[]={"全站热门","排行榜","看直播","热搜榜","番剧时间表","关注动态","更多发现","观看历史","收藏夹","稍后再看","本机续播","按键设置"};
    const lv_image_dsc_t *icons[]={&bili_glyph_fire,&bili_glyph_chart,&bili_glyph_tv,&bili_glyph_search,&bili_glyph_calendar,&bili_glyph_fan,&bili_glyph_grid,&bili_glyph_history,&bili_glyph_star,&bili_glyph_bookmark,&bili_glyph_play,&bili_glyph_keys};
    const Action actions[]={Action::Popular,Action::Ranking,Action::ExtraOpen,Action::HotSearch,Action::AnimeSchedule,Action::Dynamics,Action::ExtraHub,Action::History,Action::Folders,Action::WatchLater,Action::LocalHistory,Action::Shortcuts};
    const uint32_t palette[]={0xfb7299,0xffad42,0x35b9d1,0x9389ef,0x52a9ff,0x4ac3aa};
    feedLine(_body,"快捷访问",6,10,_width-12,_palette.text,&hosino_font_18);
    for(int i=0;i<12;i++){
        auto *key=feedKey(_body,(i%4)*114,42+(i/4)*73,114,72,actions[i],i==2?int(ExtraKind::LiveRecommended):0);
        lv_obj_align(glyph(key,*icons[i],palette[i%6]),LV_ALIGN_TOP_MID,0,8);
        auto *l=feedLine(key,captions[i],0,42,114,_palette.text,&hosino_font_16);
        lv_obj_set_style_text_align(l,LV_TEXT_ALIGN_CENTER,0);
    }
    button(_body,"设置",4,264,219,42,Action::Preferences);
    button(_body,"刷新首页",232,264,219,42,Action::Home);
}
