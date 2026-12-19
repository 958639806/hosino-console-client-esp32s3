// SPDX-License-Identifier: Apache-2.0
void BiliBili::makeUserAvatar(lv_obj_t *parent,int diameter) {
    if(_model&&_model->account==bili::AccountState::SignedIn)bindAvatar(parent,_model->avatar,diameter);
}
void BiliBili::bindAvatar(lv_obj_t *parent,const char *url,int diameter) {
    if(!_experience.avatars||!parent||!url||!*url||diameter<1||!_worker||!_worker->covers)return;
    const size_t len=strnlen(url,bili::CoverStore::UrlCapacity);
    if(len>=bili::CoverStore::UrlCapacity)return;
    unsigned i=0;
    while(i<_portraitCount&&_portraits[i].canvas)++i;
    if(i==PortraitRows)return;
    auto *key=static_cast<char *>(heap_caps_malloc(len+1,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    if(!key)return;
    // A worker snapshot can replace the model before a pending UI rebuild.
    // Keep the rendered row's own URL, never the next occupant of its index.
    memcpy(key,url,len+1);
    auto &p=_portraits[i];
    if(i==_portraitCount)++_portraitCount;
    heap_caps_free(p.url);p.image.reset();
    p.url=key;p.size=diameter;p.canvas=lv_canvas_create(parent);
    lv_obj_set_style_radius(parent,LV_RADIUS_CIRCLE,0);
    lv_obj_set_style_clip_corner(parent,true,0);
    lv_obj_remove_flag(p.canvas,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(p.canvas,avatarDeleted,LV_EVENT_DELETE,&p);
    bili_cover_canvas_set(p.canvas,nullptr,&_placeholder);
    _coverDemand=-1;
}
void BiliBili::avatarDeleted(lv_event_t *e) {
    // A sheet may be dismissed without rebuilding the rest of the page.
    auto *p=static_cast<Portrait *>(lv_event_get_user_data(e));
    if(p&&p->canvas==lv_event_get_current_target(e))p->canvas=nullptr;
}
void BiliBili::detachAvatars() {
    for(unsigned i=0;i<_portraitCount;++i) {
        auto &p=_portraits[i];
        if(p.canvas){
            lv_obj_remove_event_cb_with_user_data(p.canvas,avatarDeleted,&p);
            bili_cover_canvas_set(p.canvas,nullptr,&_placeholder);
        }
        heap_caps_free(p.url);p=Portrait{};
    }
    _portraitCount=0;
}
unsigned BiliBili::updateAvatars(const char **urls,unsigned &count) {
    static_assert(PortraitRows+CoverRows<31);
    constexpr int side=bili::CoverImage::AvatarSize;
    unsigned mask=0;
    for(unsigned i=0;i<_portraitCount;++i) {
        auto &p=_portraits[i];
        if(!p.canvas||!_experience.avatars||!lv_obj_is_visible(lv_obj_get_parent(p.canvas))) {
            if(p.canvas&&p.image)bili_cover_canvas_set(p.canvas,nullptr,&_placeholder);
            p.image.reset();
            continue;
        }
        if(!p.image) {
            auto image=_worker->covers->copyAvatar(p.url);
            if(image&&image->avatar) {
                p.image=std::move(image);
                lv_canvas_set_buffer(p.canvas,const_cast<uint8_t *>(p.image->avatar),side,side,LV_COLOR_FORMAT_RGB565);
                lv_obj_set_size(p.canvas,side,side);
                lv_image_set_pivot(p.canvas,side/2,side/2);
                lv_image_set_scale(p.canvas,((p.size+1)*256+side-1)/side);
                lv_obj_center(p.canvas);
                lv_obj_remove_flag(p.canvas,LV_OBJ_FLAG_HIDDEN);
            }
        }
        // Bound visible network work, but keep filling later rows as soon
        // as earlier ones have their immutable leases (including duplicates).
        if(!p.image&&count<bili::CoverStore::AvatarLimit) {
            urls[count++]=p.url;
            mask|=1U<<(CoverRows+i);
        }
    }
    return mask;
}
// The outgoing screen keeps all of its decoder leases until both pages reach
// the edge. While moving, neither network snapshots nor row indices change.
void BiliBili::releaseOverlay(){
    if(_nextPanel){
        lv_obj_delete(_nextPanel);_nextPanel=nullptr;
    }
    _neighborBuilt=-1;
    for(auto &pic:_previewLeases)pic.reset();
}
void BiliBili::rememberFeed(){
    int ch=feedChannel();
    if(ch<0||_view!=_presentedView||!_model||_waitingFor||_model->busy||_model->error[0])return;
    auto &entry=_recentFeed[ch];
    if(_page!=1)return;
    const bool extra=_view==View::Extra;
    if(extra&&!extraCurrent())return;
    unsigned n=std::min<unsigned>(2,extra?_model->extra_count:_model->count);
    if(!n)return;
    entry=FeedPreview{};
    for(unsigned i=0;i<n;i++){
        const auto &v=_model->rows[i].video;
        const auto &item=_model->extra_items[i];
        copyText(entry.title[i],sizeof(entry.title[i]),extra?item.title:v.title);
        copyText(entry.author[i],sizeof(entry.author[i]),extra?item.author:v.author);
        if(!extra){
            entry.duration[i]=int(v.duration);
            entry.views[i]=v.views;entry.danmaku[i]=v.danmaku;
        }
        entry.cover[i]=_coverImages[i];
    }
    entry.at=lv_tick_get();
}
void BiliBili::prepareNeighbor(int to) {
    if(to==_neighborBuilt&&_nextPanel)return;
    releaseOverlay();
    _neighborBuilt=to;
    const int w=_width;
    _nextPanel=panel(_root,0,HeaderRow+TabsRow-_headerDy,w,
        _height-DockHeight-HeaderRow-TabsRow+_headerDy,0,dayMode()?0xf3f4f6:_palette.background);
    lv_obj_add_flag(_nextPanel,LV_OBJ_FLAG_CLICKABLE);bindSwipe(_nextPanel);
    const auto &entry=_recentFeed[to];
    const bool warm=entry.at&&lv_tick_elaps(entry.at)<90000;
    const auto fill=dayMode()?0xe7eaef:0x2c3241;
    const auto paper=dayMode()?0xffffff:_palette.surface;
    const bool grid=to==1;
    int top=0;
    if(to==2) {
        auto *s=panel(_nextPanel,0,0,w,80,0,_palette.background);
        const uint32_t colors[]={0xfb759e,0xffb431,0xff8843,0x47b1e8};
        const lv_image_dsc_t *icons[]={&bili_glyph_chart,&bili_glyph_calendar,&bili_glyph_fire,&bili_glyph_clock};
        const char *names[]={"排行榜","每周必看","入站必刷","番剧时间表"};
        for(int i=0;i<4;i++) {
            auto *dot=panel(s,37+114*i,6,40,40,20,colors[i]);
            lv_obj_center(glyph(dot,*icons[i],0xffffff));
            auto *l=feedLine(s,names[i],i*114,51,114,_palette.text,&hosino_font_16);
            lv_obj_set_style_text_align(l,LV_TEXT_ALIGN_CENTER,0);
        }
        top=92;
    }
    for(int i=0;i<(grid?4:3);++i){
        int x=grid?(i%2)*232:0, y=grid?6+(i/2)*211:top+102*i;
        auto *cell=panel(_nextPanel,x,y,grid?224:w,grid?203:101,grid?8:0,paper);
        int cw=grid?224:144,ch=grid?126:81;
        auto *thumb=panel(cell,grid?0:3,grid?0:8,cw,ch,6,fill);
        bool cached=warm&&i<2&&*entry.title[i];
        if(cached) {
            auto image=entry.cover[i].lock();
            if(image){
                _previewLeases[i]=image;
                auto *canvas=lv_canvas_create(thumb);
                lv_obj_remove_flag(canvas,LV_OBJ_FLAG_SCROLLABLE|LV_OBJ_FLAG_CLICKABLE);
                if(grid&&image->feed&&_experience.hdCovers) {
                    lv_canvas_set_buffer(canvas,const_cast<uint8_t *>(image->feed),224,126,LV_COLOR_FORMAT_RGB565);
                    lv_obj_set_size(canvas,224,126);
                }else{
                    bili_cover_canvas_set(canvas,image->pixels,&_placeholder);
                    lv_obj_set_size(canvas,128,72);lv_image_set_pivot(canvas,0,0);
                    lv_image_set_scale(canvas,cw*2);
                }
            }
            if(grid)coverFooter(thumb,cw,ch,entry.duration[i],entry.views[i],entry.danmaku[i]);
        }
        int tx=grid?8:158,ty=grid?131:7;
        if(cached) {
            feedLine(cell,entry.title[i],tx,ty,grid?208:w-165,_palette.text,bodyFont(),2);
            feedLine(cell,entry.author[i],tx,ty+47,grid?206:w-165,_palette.muted,bodyFont());
        }else{
            panel(cell,tx,ty+5,grid?198:246,15,5,fill);
            panel(cell,tx,ty+31,grid?112:158,11,4,fill);
        }
    }
}
void BiliBili::moveFeedLayers(int offset){
    if(!_body||!_feedMark||!_nextPanel)return;
    lv_obj_set_style_translate_x(_body,offset,0);
    lv_obj_set_x(_nextPanel,offset+_nearDirection*_width);
    lv_obj_set_style_translate_x(_feedMark,-offset*80*std::abs(_motionTarget-_motionOrigin)/_width,0);
}
void BiliBili::feedMotionStep(void *obj,int32_t offset){
    auto *o=static_cast<lv_obj_t *>(obj);
    auto *self=static_cast<BiliBili *>(lv_obj_get_user_data(o));
    if(!self||!self->_foreground||self->_body!=o||!self->_feedTransition)return;
    self->moveFeedLayers(offset);
    if(std::abs(offset)>=self->_width){
        self->_feedTransition=false;
        self->_rebuild=true;
        if(self->_timer)lv_timer_ready(self->_timer);
    }
}
void BiliBili::animateFeed(int target,int from,int to) {
    _motionOrigin=feedChannel();_motionTarget=target;_nearDirection=to<0?1:-1;
    hosino_ui_motion_stop(_body);hosino_ui_motion_stop(_feedMark);
    lv_anim_delete(_body,feedMotionStep);
    _feedTransition=true;_motionAt=lv_tick_get();
    prepareNeighbor(target);
    lv_obj_remove_flag(_nextPanel,LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_user_data(_body,this);
    moveFeedLayers(from);
    if(!_experience.animate){feedMotionStep(_body,to);return;}
    lv_anim_t a;lv_anim_init(&a);lv_anim_set_var(&a,_body);
    lv_anim_set_exec_cb(&a,feedMotionStep);lv_anim_set_values(&a,from,to);
    lv_anim_set_path_cb(&a,lv_anim_path_ease_out);
    lv_anim_set_duration(&a,85+std::abs(to-from)*95/_width);
    if(!lv_anim_start(&a))feedMotionStep(_body,to);
}
void BiliBili::stopFeedMotion() {
    if(_feedTransition&&_body)lv_anim_delete(_body,feedMotionStep);
    _feedTransition=false;
}
bool BiliBili::presentQuick(){
    if(_quickBase){_rebuild=false;return true;}
    if(!_body||!_model||!_root||_presentedView==View::Player)return false;
    // Keep the real page underneath the sheet. It remains read-only, with
    // the current canvas buffers pinned. No screen-sized bitmap is needed.
    _quickBase=_body;_presentedView=View::Quick;
    _body=lv_obj_create(_root);lv_obj_remove_style_all(_body);
    lv_obj_set_size(_body,_width,_height);lv_obj_set_pos(_body,0,0);
    lv_obj_remove_flag(_body,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(_body,LV_OBJ_FLAG_CLICKABLE);
    _rebuild=false;_pageSlide=0;
    renderQuickPanel();return true;
}

void BiliBili::dismissCardActions() {
    if(!_cardActions)return;
    auto *sheet=_cardActions;_cardActions=nullptr;_menuIndex=-1;
    lv_obj_delete(sheet);
}
void BiliBili::showCardActions(int index) {
    if(_view!=View::Home||_waitingFor||!_model||_model->busy||index<0||static_cast<unsigned>(index)>=_model->count)return;
    const auto &item=_model->rows[index].video;
    if(!*item.bvid)return;
    dismissCardActions();_menuIndex=index;
    auto *mask=_cardActions=feedKey(_root,0,0,_width,_height,Action::DismissCard);
    lv_obj_set_style_bg_color(mask,lv_color_hex(0x080914),0);lv_obj_set_style_bg_opa(mask,LV_OPA_40,0);
    lv_obj_set_style_radius(mask,0,0);
    auto *sheet=panel(mask,0,_height-199,_width,211,18,_palette.background);
    lv_obj_add_flag(sheet,LV_OBJ_FLAG_CLICKABLE);
    panel(sheet,(_width-40)/2,9,40,4,2,_palette.muted);
    feedLine(sheet,item.title,18,23,_width-36,_palette.text,bodyFont());
    const int cols=item.author_mid?3:2;
    const char *names[]={"稍后再看","手机打开","UP 主空间"};
    const Action actions[]={Action::CardLater,Action::CardShare,Action::CardAuthor};
    const lv_image_dsc_t *icons[]={&bili_glyph_clock,&bili_glyph_share,&bili_glyph_person};
    const uint32_t colors[]={0x48b1ed,0xfb7299,0xf6a649};
    for(int j=0;j<cols;j++){
        const int w=_width/cols;
        auto *key=feedKey(sheet,j*w,52,w,79,actions[j]);
        auto *dot=panel(key,(w-40)/2,4,40,40,20,colors[j]);
        lv_obj_center(glyph(dot,*icons[j],0xffffff));
        auto *title=feedLine(key,names[j],0,49,w,_palette.text,&hosino_font_16);
        lv_obj_set_style_text_align(title,LV_TEXT_ALIGN_CENTER,0);
    }
    button(sheet,"取消",17,140,_width-34,45,Action::DismissCard);
    quickSlide(sheet,178,192);
}
void BiliBili::paintOfflineList(){
    const auto &m=*_model;
    if(m.offline_page!=static_cast<unsigned>(_page)){label(_body,"请检查 TF 卡后点刷新",8,12,_width-16);return;}
    if(!m.offline_count){
        auto *circle=panel(_body,(_width-64)/2,52,64,64,32,dayMode()?0xe8f6ff:_palette.surface);
        lv_obj_center(glyph(circle,bili_glyph_download,0x35aceb));
        auto *l=feedLine(_body,"还没有缓存的视频",0,135,_width,_palette.text,&hosino_font_18);
        lv_obj_set_style_text_align(l,LV_TEXT_ALIGN_CENTER,0);
        auto *h=feedLine(_body,"在视频详情页点缓存，下载到 TF 卡",0,172,_width,_palette.muted,bodyFont());
        lv_obj_set_style_text_align(h,LV_TEXT_ALIGN_CENTER,0);
        auto *key=button(_body,"去首页看看",(_width-158)/2,219,158,44,Action::Home,0,true);
        lv_obj_set_style_radius(key,22,0);return;
    }
    for(unsigned i=0;i<m.offline_count;i++){
        const auto &v=m.offline_items[i];
        auto *key=feedKey(_body,0,i*92,_width,91,Action::OfflineSelect,i);
        auto *poster=panel(key,4,11,94,66,9,dayMode()?0xe1f2ff:0x293954);
        lv_obj_set_style_bg_grad_color(poster,lv_color_hex(dayMode()?0xfbe5ef:0x492838),0);
        lv_obj_set_style_bg_grad_dir(poster,LV_GRAD_DIR_VER,0);
        lv_obj_center(glyph(poster,bili_glyph_film,dayMode()?0x5096bd:0xebaccb));
        feedLine(key,v.title,111,8,_width-149,_palette.text,bodyFont(),2);
        char info[68];
        snprintf(info,sizeof(info),"%u:%02u   ·   %.1f MiB",unsigned(v.duration_seconds/60),unsigned(v.duration_seconds%60),double(v.file_bytes)/1048576);
        feedLine(key,info,111,58,_width-150,_palette.muted,&hosino_font_14);
        lv_obj_align(glyph(key,bili_glyph_arrow,_palette.muted),LV_ALIGN_RIGHT_MID,-3,0);
        panel(key,110,90,_width-110,1,0,dayMode()?0xe8ebef:_palette.surface);
    }
    pageControls(m.offline_count*92+4);
}
void BiliBili::paintSearch(){
    auto *query=feedKey(_body,4,6,_width-8,47,Action::SearchInput);
    lv_obj_set_style_bg_color(query,lv_color_hex(_palette.surface),0);
    lv_obj_set_style_bg_opa(query,LV_OPA_COVER,0);lv_obj_set_style_radius(query,24,0);
    lv_obj_align(glyph(query,bili_glyph_search,_palette.muted),LV_ALIGN_LEFT_MID,15,0);
    feedLine(query,"输入关键词或 BV 号",49,12,_width-139,_palette.muted,bodyFont());
    auto *go=feedLine(query,"搜索",_width-78,12,59,_palette.accent,&hosino_font_16);
    lv_obj_set_style_text_align(go,LV_TEXT_ALIGN_CENTER,0);
    const char *names[]={"热搜榜","搜索 UP 主","搜索番剧"};
    const lv_image_dsc_t *icons[]={&bili_glyph_fire,&bili_glyph_person,&bili_glyph_film};
    const uint32_t colors[]={0xff8057,0x29b5e7,0xfb7299};
    for(int i=0;i<3;i++){
        int w=_width/3;
        auto *key=feedKey(_body,w*i,62,w,58,i?Action::ExtraSearch:Action::HotSearch,int(i==1?ExtraKind::Creators:ExtraKind::Series));
        lv_obj_align(glyph(key,*icons[i],colors[i]),LV_ALIGN_LEFT_MID,16,0);
        auto *l=feedLine(key,names[i],0,0,w-51,_palette.text,bodyFont());lv_obj_align(l,LV_ALIGN_LEFT_MID,46,0);
    }
    panel(_body,0,121,_width,6,0,_palette.surface);
    if(!_watchPrefs||!_watchPrefs->searchCount()){
        auto *label=feedLine(_body,"暂无搜索记录",0,173,_width,_palette.muted,bodyFont());
        lv_obj_set_style_text_align(label,LV_TEXT_ALIGN_CENTER,0);return;
    }
    feedLine(_body,"最近搜索",8,145,_width-90,_palette.text,&hosino_font_18);
    auto *clear=feedKey(_body,_width-78,134,78,43,Action::ClearSearchHistory);
    lv_obj_center(feedLine(clear,"清除",0,0,LV_SIZE_CONTENT,_palette.muted,&hosino_font_14));
    for(unsigned i=0;i<_watchPrefs->searchCount();++i){
        const int w=(_width-18)/2;
        auto *key=feedKey(_body,4+(i%2)*(w+10),184+int(i/2)*52,w,43,Action::RecentSearch,i);
        lv_obj_set_style_bg_color(key,lv_color_hex(_palette.surface),0);
        lv_obj_set_style_bg_opa(key,LV_OPA_COVER,0);lv_obj_set_style_radius(key,22,0);
        lv_obj_align(glyph(key,bili_glyph_history,_palette.muted),LV_ALIGN_LEFT_MID,9,0);
        feedLine(key,_watchPrefs->searchAt(i),41,10,w-53,_palette.text,bodyFont());
    }
}
