// SPDX-License-Identifier: Apache-2.0
#include "BiliBili.hpp"
#include "BiliClient.hpp"
#include "BiliCoverUi.h"
#include "BiliIcons.h"
#include "hosino_utf8.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include "bsp/display.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "hosino_ui_fonts.h"
#include "hosino_chat_fonts.h"
#include "hosino_ui_motion.h"
#include "video_rgb565_scale.h"

namespace esp_brookesia::apps {
namespace {
constexpr uint32_t PlayerMenuMs=3000, PlayerDoubleTapMs=280;
constexpr int PlayerDoubleTapDistance=32;
void copyText(char *to,size_t size,const char *from) { hs_utf8_copy(to,size,from?from:"",from?strlen(from):0); }
const lv_font_t *bodyFont() { return &hosino_chat_font_16; }
lv_obj_t *glyph(lv_obj_t *parent,const lv_image_dsc_t &source,uint32_t tint) {
    auto *image=lv_image_create(parent);
    lv_image_set_src(image,&source);
    lv_obj_set_style_image_recolor(image,lv_color_hex(tint),0);
    lv_obj_remove_flag(image,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
    return image;
}
lv_obj_t *panel(lv_obj_t *parent,int x,int y,int w,int h,int radius,uint32_t color) {
    auto *area=lv_obj_create(parent);
    lv_obj_remove_style_all(area);
    lv_obj_set_pos(area,x,y);
    lv_obj_set_size(area,w,h);
    lv_obj_set_style_radius(area,radius,0);
    lv_obj_set_style_bg_color(area,lv_color_hex(color),0);
    lv_obj_set_style_bg_opa(area,LV_OPA_COVER,0);
    lv_obj_remove_flag(area,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
    return area;
}
using bili::ExtraKind;
using bili::Interaction;
const char *extraTitle(ExtraKind kind) {
    switch(kind) {
        case ExtraKind::Weekly: return "每周必看";
        case ExtraKind::MustWatch: return "入站必刷";
        case ExtraKind::CategoryRanking: return "分区视频";
        case ExtraKind::Creators: return "搜索 UP 主";
        case ExtraKind::Series: return "搜索番剧";
        case ExtraKind::SeriesDetail: return "番剧详情";
        case ExtraKind::NotificationReply: return "回复我的";
        case ExtraKind::NotificationMention: return "提到我的";
        case ExtraKind::NotificationLike: return "收到的赞";
        case ExtraKind::NotificationSystem: return "系统通知";
        case ExtraKind::Following: return "关注列表";
        case ExtraKind::Followers: return "粉丝列表";
        case ExtraKind::Dynamics: return "图文动态";
        case ExtraKind::DynamicDetail: return "动态详情";
        case ExtraKind::Article: return "专栏";
        case ExtraKind::LiveRecommended: return "推荐直播";
        case ExtraKind::LiveFollowing: return "关注的直播";
        case ExtraKind::LiveRoom: return "直播间";
        case ExtraKind::Suggestions: return "搜索联想";
        default: return "更多发现";
    }
}
const char *interactionTitle(Interaction interaction) {
    switch(interaction) {
        case Interaction::Like: return "点赞";
        case Interaction::Unlike: return "取消点赞";
        case Interaction::Coin: return "投 1 枚硬币";
        case Interaction::Triple: return "一键三连";
        case Interaction::Follow: return "关注 UP 主";
        case Interaction::Unfollow: return "取消关注";
        case Interaction::DynamicLike: return "点赞动态";
        case Interaction::DynamicUnlike: return "取消动态赞";
        case Interaction::DynamicPost: return "发布动态";
        case Interaction::DynamicRepost: return "转发动态";
        default: return "操作";
    }
}
bool notificationKind(ExtraKind kind) { return kind>=ExtraKind::NotificationReply&&kind<=ExtraKind::NotificationSystem; }
bool liveListKind(ExtraKind kind) { return kind==ExtraKind::LiveRecommended||kind==ExtraKind::LiveFollowing; }
static constexpr const char *Emotes[]={"[doge]","[笑哭]","[点赞]","[给心心]"};
bool trustedPicture(const char *url) {
    if(!url||strpbrk(url,"?#\\\r\n")||strstr(url,"..")) return false;
    for(const char *prefix:{"https://i0.hdslb.com/bfs/","https://i1.hdslb.com/bfs/","https://i2.hdslb.com/bfs/"})
        if(!strncmp(url,prefix,strlen(prefix))&&url[strlen(prefix)]) return true;
    return false;
}
bool reached(uint32_t now,uint32_t deadline) { return static_cast<int32_t>(now-deadline)>=0; }
void updateText(lv_obj_t *label,const char *value) {
    if(label&&strcmp(lv_label_get_text(label),value)) lv_label_set_text(label,value);
}
// HOST_NOTICE_BOUNDARY_BEGIN
static bool shouldClearOldNotice(const char *visible,const char *previousModelError) {
    if(!previousModelError[0]||strcmp(visible,previousModelError)) return false;
    /* These four explicit action-success notices share Model.error for legacy
     * compatibility. A later successful request must not erase their feedback. */
    static const char *success[]={"设置已保存，返回后刷新首页","已退出B站登录","已从收藏夹移除","已添加到收藏夹",
                                  "已加入稍后再看","已从稍后再看移除","评论已发布","操作已确认","已保存到 TF 卡，可离线播放"};
    for(size_t i=0;i<sizeof(success)/sizeof(success[0]);++i) if(!strcmp(visible,success[i])) return false;
    return true;
}
// HOST_NOTICE_BOUNDARY_END
// HOST_PRESENTATION_BOUNDARY_BEGIN
static bool pointerBusy() {
    for(lv_indev_t *input=lv_indev_get_next(nullptr);input;input=lv_indev_get_next(input))
        if(lv_indev_get_type(input)==LV_INDEV_TYPE_POINTER &&
                (lv_indev_get_state(input)==LV_INDEV_STATE_PRESSED||lv_indev_get_scroll_obj(input))) return true;
    return false;
}
static bool presentationBusy(lv_obj_t *body) { return pointerBusy()||(body&&lv_obj_is_scrolling(body)); }
static bool mayApplySnapshot(bool pressed,bool playerPage) { return !pressed||playerPage; }
static bool mayRebuild(bool pressed) { return !pressed; }
// HOST_PRESENTATION_BOUNDARY_END
const lv_font_t *withFallback(const lv_font_t *font) {
    return font?font:bodyFont();
}
}
BiliBili *BiliBili::_instance=nullptr;
struct BiliBili::FitBuffer {
    hosino_video_rgb565_scratch_t rows;
    uint8_t *pixels;
    size_t capacity;
};
BiliBili *BiliBili::requestInstance(bool status,bool navigation) {
    if(!_instance) _instance=new(std::nothrow) BiliBili(status,navigation);
    return _instance;
}
BiliBili::BiliBili(bool status,bool navigation):App("哔哩哔哩",&bili_icon,true,status,navigation) {}
BiliBili::~BiliBili() {
    close();
    if(_watchPrefs) { _watchPrefs->~BiliWatchPrefs(); heap_caps_free(_watchPrefs); }
    heap_caps_free(_model);
}
void BiliBili::setMediaHooks(const BiliMediaHooks &hooks) { if(!_worker||_worker->done.load()) _hooks=hooks; }
bool BiliBili::init() { return true; }
bool BiliBili::deinit() { return close(); }
bool BiliBili::cleanResource() { return close(); }
bool BiliBili::ensureWorker() {
    if(!_model) {
        void *raw=heap_caps_calloc(1,sizeof(bili::Model),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
        if(!raw) return false;
        _model=new(raw) bili::Model;
    }
    if(_worker&&_worker->stop.load()) {
        if(!_worker->done.load()) { showNotice("正在结束上次播放，请稍候"); return false; }
        _worker.reset();
    }
    if(!_worker) {
        // A new worker restarts its revision counter. Force the first snapshot
        // even when reopening the app with an old model of the same revision.
        _model->revision=UINT32_MAX;
        _worker=bili::Worker::create(_hooks);
    }
    return static_cast<bool>(_worker);
}
bool BiliBili::run() {
    resetPlayerCommands(0);
    _vodSaveSerial=0;
    _foreground=true; _view=View::Home; _revision=0; _rebuild=true; _page=1; _loaded=false; _waitingFor=0;
    _pageSlide=0;
    _trailSize=0; _returnScroll=-1; _folder=_authorMid=_resumeCid=0; _resumePosition=0; _detailBvid[0]=0;
    _extraKind=ExtraKind::None; _extraRef[0]=_extraQuery[0]=_extraLink[0]=0;
    _requestedVolume=_pendingBrightness=_pendingVolume=_lastBrightness=-1;
    _volumeSerial=0; _rotation=0; _videoScale=HOSINO_VIDEO_FIT; _levelNext=lv_tick_get();
    (void)_smallScreen.load();
    _palette=bili::BiliSmallScreenPrefs::palette(_smallScreen.theme());
    if(_smallScreen.landing()==bili::BiliLanding::Discover) _view=View::Discover;
    else if(_smallScreen.landing()==bili::BiliLanding::Profile) _view=View::Profile;
    if(!_watchPrefs) {
        void *memory=heap_caps_malloc(sizeof(bili::BiliWatchPrefs),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
        if(memory) {
            _watchPrefs=new(memory) bili::BiliWatchPrefs;
            (void)_watchPrefs->load(); _danmakuStyle=_watchPrefs->danmakuStyle();
        }
    }
    auto *screen=lv_screen_active(); lv_obj_set_style_bg_color(screen,lv_color_hex(_palette.background),0);
    lv_obj_remove_flag(screen,LV_OBJ_FLAG_SCROLLABLE);
    const auto &area=getVisualArea();
    _playerWidth=lv_area_get_width(&area);
    _width=std::max(1,_playerWidth-56);
    _height=std::max(1,static_cast<int>(lv_area_get_height(&area))-40);
    _root=lv_obj_create(screen); lv_obj_remove_style_all(_root);
    lv_obj_set_pos(_root,28,8); lv_obj_set_size(_root,_width,_height);
    lv_obj_remove_flag(_root,LV_OBJ_FLAG_SCROLLABLE);
    if(!ensureWorker()) copyText(_noticeText,sizeof(_noticeText),"应用内存不足，或上次播放仍在退出");
    else _worker->foreground.store(true);
    render();
    _timer=lv_timer_create(tick,50,this);
    if(_timer&&hosino_buttons_init()==ESP_OK) {
        (void)_shortcuts.load();
        _buttonTimer=lv_timer_create(pollKeys,20,this);
        hosino_buttons_set_active(_buttonTimer!=nullptr);
    }
    return _timer!=nullptr;
}
bool BiliBili::pause() {
    _vodSaveSerial=0;
    if(_foreground&&playbackPage()) recordProgress(false);
    if(_view==View::Search&&_edit) copyText(_query,sizeof(_query),lv_textarea_get_text(_edit));
    if(_view==View::ExtraSearch&&_edit) copyText(_extraQuery,sizeof(_extraQuery),lv_textarea_get_text(_edit));
    if(_view==View::ActivityComposer&&_edit) copyText(_activityDraft,sizeof(_activityDraft),lv_textarea_get_text(_edit));
    if(_view==View::CommentComposer&&_edit) copyText(_commentDraft,sizeof(_commentDraft),lv_textarea_get_text(_edit));
    if(_commentSerial) { _commentSerial=0; _commentUnverified=true; }
    if(_interactionSerial) { _interactionSerial=0; _interactionUnverified=true; }
    _speech.cancel(); _pageSwipe.cancel(); _suppressPageClick=false;
    _pageSlide=0;
    if(_body&&lv_obj_is_valid(_body)) hosino_ui_motion_stop(_body);
    if(_waitingFor) { _waitingFor=0; _view=View::Home; _trailSize=0; _page=1; }
    _foreground=false;
    if(_worker) _worker->offline_cancel.store(true);
    _sleepMinutes=0;
    if(_buttonTimer) { lv_timer_pause(_buttonTimer); hosino_buttons_set_active(false); }
    closePlayerInfo();
    hosino_player_gesture_cancel(&_playerGesture);
    resetPlayerCommands(0);
    _pendingBrightness=_pendingVolume=-1;
    _requestedVolume=-1; _volumeSerial=0;
    _lastBrightness=-1;
    _danmakuBatch.reset(); clearDanmakuLanes();
    if(_timer) lv_timer_pause(_timer);
    detachCanvas();
    detachCovers();
    if(_worker) { _worker->foreground.store(false); _worker->frames.store(false); }
    return true;
}
bool BiliBili::resume() {
    _foreground=true;
    if(_worker) _worker->foreground.store(true);
    while(playbackPage()) {
        if(!returnPage(false)) { _view=View::Home; break; }
    }
    if(_buttonTimer) { hosino_buttons_set_active(true); lv_timer_resume(_buttonTimer); }
    _rebuild=true;
    if(_view==View::Home||_view==View::Profile) refresh();
    if(_timer) { lv_timer_resume(_timer); lv_timer_ready(_timer); }
    return true;
}
bool BiliBili::close() {
    pause();
    if(_worker) { _worker->stop.store(true); _worker->frames.store(false); }
    // Brookesia owns and deletes timers created in run().
    _timer=_buttonTimer=nullptr; _root=_body=_notice=_canvas=_edit=_tokenEdit=_keyboard=_ime=nullptr;
    _time=_progress=_playLabel=_playerControls=nullptr;
    _qualityLabel=_fitLabel=_rotationLabel=_danmakuLabel=nullptr;
    _levelHud=_levelText=_levelBar=nullptr;
    for(auto &lane:_danmakuLanes) lane={};
    return true;
}
bool BiliBili::back() {
    if(_view==View::Home&&!_trailSize) return notifyCoreClosed();
    action(Action::Back,0); return true;
}
void BiliBili::detachCanvas() {
    if(_canvas&&lv_obj_is_valid(_canvas)) {
        if(_framePresenter) _framePresenter(_canvas,nullptr);
        lv_canvas_set_buffer(_canvas,&_placeholder,1,1,LV_COLOR_FORMAT_RGB565);
    }
    _sourcePixels=nullptr;
    _sourceWidth=_sourceHeight=_canvasWidth=_canvasHeight=0;
    if(_fitBuffer) {
        heap_caps_free(_fitBuffer->pixels);
        heap_caps_free(_fitBuffer);
        _fitBuffer=nullptr;
    }
    _fitMemoryFailed=false;
    if(_worker&&xSemaphoreTake(_worker->mutex,pdMS_TO_TICKS(10))==pdTRUE) {
        _worker->displayed=-1; _worker->pending=-1; xSemaphoreGive(_worker->mutex);
    }
}
void BiliBili::detachCovers() {
    _coverDemand=-1;
    if(_worker&&_worker->covers) _worker->covers->disable();
    for(unsigned i=0;i<CoverRows;++i) {
        if(_coverCanvases[i]) bili_cover_canvas_set(_coverCanvases[i],nullptr,&_placeholder);
        // No LVGL object may still reference these pixels when the last lease
        // is dropped. The worker only ever replaces unpinned cache entries.
        _coverImages[i].reset();
        _coverCards[i]=_coverCanvases[i]=_coverHints[i]=nullptr;
    }
}
void BiliBili::coverUi() {
    if(!_worker||!_worker->covers) return;
    const bool extra=_view==View::Extra||_view==View::ExtraImage;
    const bool list=_view==_presentedView&&(isVideoList(_view)||extra);
    if(!list||!_body||!_model||_waitingFor) {
        if(_coverDemand>=0) _worker->covers->disable();
        _coverDemand=-1;
        return;
    }
    static_assert(bili::CoverImage::Width==BILI_COVER_WIDTH&&bili::CoverImage::Height==BILI_COVER_HEIGHT);
    const char *wanted[6]{};
    unsigned count=0;
    int demand=0;
    lv_area_t body;lv_obj_get_coords(_body,&body);
    for(unsigned i=0;i<CoverRows;++i) {
        if(!_coverCanvases[i]) continue;
        lv_area_t card;lv_obj_get_coords(_coverCards[i],&card);
        const char *url=extra?extraCover(i):i<_model->count?_model->rows[i].video.cover:"";
        const bool visible=bili_cover_row_visible(&card,&body);
        if(!visible||!url[0]) {
            if(_coverImages[i]) {
                bili_cover_canvas_set(_coverCanvases[i],nullptr,&_placeholder);
                _coverImages[i].reset();
                lv_obj_remove_flag(_coverHints[i],LV_OBJ_FLAG_HIDDEN);
            }
            continue;
        }
        if(count<6) { wanted[count++]=url; demand|=1<<i; }
        // The thumbnail is immutable for the lifetime of this row.
        if(_coverImages[i]) continue;
        auto image=_worker->covers->copy(url);
        if(image&&image!=_coverImages[i]) {
            // Keep the old lease until after the canvas has the new pixels.
            bili_cover_canvas_set(_coverCanvases[i],image->pixels,&_placeholder);
            _coverImages[i]=std::move(image);
            lv_obj_add_flag(_coverHints[i],LV_OBJ_FLAG_HIDDEN);
        }
    }
    if(demand!=_coverDemand && _worker->covers->desired(wanted,count)) _coverDemand=demand;
}
bool BiliBili::send(bili::Command &cmd) {
    cmd.serial=++_nextSerial;
    if(!_worker||!_worker->submit(cmd)) { showNotice("操作仍在处理中，请稍候再试"); return false; }
    if(cmd.op==bili::Op::Play||cmd.op==bili::Op::OfflinePlay||cmd.op==bili::Op::PlayLive)
        resetPlayerCommands(cmd.serial);
    if(cmd.op==bili::Op::Stop) resetPlayerCommands(0);
    if(bili::isVideoPage(cmd.op)||cmd.op==bili::Op::Detail||cmd.op==bili::Op::Me||cmd.op==bili::Op::Folders||
       cmd.op==bili::Op::Qr||cmd.op==bili::Op::Logout||cmd.op==bili::Op::Comments||cmd.op==bili::Op::CommentReplies||cmd.op==bili::Op::Author||
       cmd.op==bili::Op::HotSearch||cmd.op==bili::Op::AnimeSchedule||cmd.op==bili::Op::Extra||cmd.op==bili::Op::OfflineList) {
        _waitingFor=cmd.serial; _rebuild=true;
    }
    return true;
}
void BiliBili::showNotice(const char *message) {
    const bool wasVisible=_noticeText[0]!=0;
    copyText(_noticeText,sizeof(_noticeText),message);
    if(_presentedView==View::Player) _playerNoticeUntil=_noticeText[0]?lv_tick_get()+3000:0;
    if(_notice&&lv_obj_is_valid(_notice)) {
        lv_label_set_text(_notice,_noticeText);
        if(wasVisible!=(_noticeText[0]!=0)) sizeBrowseBody();
    }
}
void BiliBili::sizeBrowseBody() {
    if(!_body||_presentedView==View::Player) return;
    const bool tabs=_presentedView==View::Home||_presentedView==View::Discover||_presentedView==View::Profile;
    const int top=_compactBody?40:46;
    const int bottom=(tabs?50:4)+(_noticeText[0]?26:0);
    lv_obj_set_y(_body,top);
    lv_obj_set_height(_body,std::max(1,_height-top-bottom));
}
lv_obj_t *BiliBili::label(lv_obj_t *parent,const char *message,int x,int y,int width,const lv_font_t *font) {
    auto *object=lv_label_create(parent); lv_label_set_text(object,message);
    lv_obj_set_pos(object,x,y); lv_obj_set_width(object,width);
    lv_obj_set_style_text_font(object,withFallback(font),0);
    lv_obj_set_style_text_color(object,lv_color_hex(_palette.text),0);
    return object;
}
lv_obj_t *BiliBili::button(lv_obj_t *parent,const char *message,int x,int y,int width,int height,Action a,int value,bool accent) {
    auto *object=lv_button_create(parent); lv_obj_set_pos(object,x,y); lv_obj_set_size(object,width,height);
    lv_obj_set_style_radius(object,12,0); lv_obj_set_style_bg_color(object,lv_color_hex(accent?_palette.accent:_palette.surface),0);
    lv_obj_set_style_border_width(object,0,0); lv_obj_set_style_pad_all(object,6,0);
    lv_obj_set_style_shadow_width(object,0,0);
    lv_obj_set_user_data(object,reinterpret_cast<void *>((static_cast<uintptr_t>(a)<<16)|(static_cast<uint16_t>(value))));
    lv_obj_add_event_cb(object,event,LV_EVENT_CLICKED,this);
    if(parent==_body&&(_view==View::Home||_view==View::Discover||_view==View::Profile))
        for(const auto code:{LV_EVENT_PRESSED,LV_EVENT_RELEASED,LV_EVENT_PRESS_LOST}) lv_obj_add_event_cb(object,pageTouch,code,this);
    if(!message) return object;
    auto *title=label(object,message,0,0,width-12); lv_label_set_long_mode(title,LV_LABEL_LONG_MODE_DOTS);
    if(accent) lv_obj_set_style_text_color(title,lv_color_hex(_palette.background),0);
    lv_obj_center(title); lv_obj_set_style_text_align(title,LV_TEXT_ALIGN_CENTER,0);
    return object;
}
lv_obj_t *BiliBili::iconButton(lv_obj_t *parent,const lv_image_dsc_t &source,const char *caption,int x,int y,int w,int h,
                               Action action,int value,IconLayout layout,bool accent) {
    const bool tab=layout==IconLayout::Tab;
    auto *key=button(parent,layout==IconLayout::Symbol?nullptr:caption,x,y,w,h,action,value,accent&&!tab);
    lv_obj_set_style_pad_all(key,0,0);
    const uint32_t ink=tab?(accent?_palette.accent:_palette.muted):accent?_palette.background:_palette.accent;
    if(tab) lv_obj_set_style_bg_opa(key,LV_OPA_TRANSP,0);
    auto *mark=glyph(key,source,ink);
    if(layout==IconLayout::Symbol) {
        lv_obj_center(mark);
        return key;
    }
    auto *title=lv_obj_get_child(key,0);
    if(tab) {
        lv_obj_set_style_text_color(title,lv_color_hex(ink),0);
        lv_obj_set_width(title,LV_SIZE_CONTENT);
        lv_obj_move_to_index(mark,0);
        lv_obj_set_flex_flow(key,LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(key,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(key,7,0);
    } else if(layout==IconLayout::Tile) {
        lv_obj_align(mark,LV_ALIGN_TOP_MID,0,6);
        lv_obj_set_width(title,w-4);
        lv_obj_align(title,LV_ALIGN_BOTTOM_MID,0,-4);
    } else {
        lv_obj_align(mark,LV_ALIGN_LEFT_MID,12,0);
        lv_obj_set_width(title,w-54);
        lv_obj_set_height(title,lv_font_get_line_height(lv_obj_get_style_text_font(title,LV_PART_MAIN))+2);
        lv_obj_set_style_text_align(title,LV_TEXT_ALIGN_LEFT,0);
        lv_obj_align(title,LV_ALIGN_LEFT_MID,44,0);
    }
    return key;
}
void BiliBili::event(lv_event_t *e) {
    auto *self=static_cast<BiliBili *>(lv_event_get_user_data(e));
    if(!self||!self->_foreground) return;
    if(self->_suppressPageClick) { self->_suppressPageClick=false; return; }
    auto *target=static_cast<lv_obj_t *>(lv_event_get_target(e));
    if(self->_presentedView==View::Player&&self->_playerControls) {
        self->_chromeUntil=lv_tick_get()+PlayerMenuMs;
    }
    const uintptr_t code=reinterpret_cast<uintptr_t>(lv_obj_get_user_data(target));
    const auto action=static_cast<Action>(code>>16);
    self->action(action,static_cast<int16_t>(code&0xffff));
}
void BiliBili::pageTouch(lv_event_t *event) {
    auto *self=static_cast<BiliBili *>(lv_event_get_user_data(event));
    if(!self||!self->_foreground) return;
    const auto code=lv_event_get_code(event);
    if(code==LV_EVENT_PRESS_LOST) { self->_pageSwipe.cancel(); return; }
    auto *input=lv_event_get_indev(event);
    if(!input) return;
    lv_point_t point{}; lv_indev_get_point(input,&point);
    if(code==LV_EVENT_PRESSED) {
        self->_suppressPageClick=false;
        auto *display=lv_obj_get_display(self->_root);
        self->_pageSwipe.begin(point.x,point.y,lv_display_get_horizontal_resolution(display),lv_display_get_vertical_resolution(display));
        return;
    }
    const auto action=self->_pageSwipe.end(point.x,point.y);
    using Swipe=bili::BiliPageSwipeAction;
    if(action==Swipe::None) return;
    self->_suppressPageClick=true;
    if(action==Swipe::OpenMenu) { self->open(View::WearMenu); return; }
    const auto current=self->_view;
    const View tabs[]={View::Home,View::Discover,View::Profile};
    const int index=current==View::Home?0:current==View::Discover?1:2;
    self->selectTab(tabs[(index+(action==Swipe::NextTab?1:2))%3]);
}
void BiliBili::playerTouch(lv_event_t *e) {
    auto *self=static_cast<BiliBili *>(lv_event_get_user_data(e));
    if(!self||!self->_foreground||self->_view!=View::Player||!self->_model) return;
    const auto eventCode=lv_event_get_code(e);
    if(eventCode==LV_EVENT_PRESS_LOST) {
        self->_seekPreview=false;
        self->_playerTapPending=false;
        hosino_player_gesture_cancel(&self->_playerGesture);
        return;
    }
    auto *input=lv_event_get_indev(e);
    if(!input) return;
    lv_point_t point{};
    lv_indev_get_point(input,&point);
    auto *target=static_cast<lv_obj_t *>(lv_event_get_target(e));
    const uint32_t now=lv_tick_get();
    if(eventCode==LV_EVENT_PRESSED) {
        lv_area_t bounds;
        lv_obj_get_coords(target,&bounds);
        const int split=bounds.x1+lv_area_get_width(&bounds)/2;
        const int bottom=lv_display_get_vertical_resolution(lv_obj_get_display(target))-24;
        const int screenWidth=lv_display_get_horizontal_resolution(lv_obj_get_display(target));
        if(point.x<24||point.x>=screenWidth-24||point.y<24||point.y>=bottom) {
            self->_playerTapPending=false;
            hosino_player_gesture_cancel(&self->_playerGesture);
            return;
        }
        const int brightness=self->_pendingBrightness>=0?self->_pendingBrightness:
                              self->_lastBrightness>=0?self->_lastBrightness:bsp_display_brightness_get();
        const int volume=self->_requestedVolume>=0?self->_requestedVolume:self->_model->volume;
        const auto &model=*self->_model;
        const bool seekable=self->canSeek();
        const double origin=self->_seekTarget>=0?self->_seekTarget:model.position;
        self->_seekOrigin=seekable?std::clamp(origin,0.0,model.duration):0;
        self->_seekDuration=seekable?model.duration:0;
        self->_seekPreview=false;
        const int width=lv_area_get_width(&bounds);
        hosino_player_gesture_begin(&self->_playerGesture,point.x,point.y,split,bottom,
                                  std::max(120,static_cast<int>(lv_area_get_height(&bounds))*2/3),brightness,volume,
                                  seekable?width:0);
        return;
    }
    const auto update=hosino_player_gesture_move(&self->_playerGesture,point.x,point.y);
    if(self->_playerGesture.phase!=HOSINO_GESTURE_PENDING) self->_playerTapPending=false;
    if(update.target!=HOSINO_GESTURE_NONE) {
        self->_levelUntil=now+900;
        char value[36];
        int bar=update.value;
        if(update.target==HOSINO_GESTURE_SEEK) {
            const double span=std::min(120.0,self->_seekDuration);
            self->_seekPreviewPosition=std::clamp(self->_seekOrigin+update.value*span/std::max(1,self->_playerWidth),
                                                 0.0,std::max(0.0,self->_seekDuration-0.1));
            self->_seekPreview=true;
            const int seconds=static_cast<int>(self->_seekPreviewPosition);
            snprintf(value,sizeof(value),"跳至 %d:%02d",seconds/60,seconds%60);
            bar=static_cast<int>(100*self->_seekPreviewPosition/self->_seekDuration);
        } else {
            if(update.changed) {
                if(update.target==HOSINO_GESTURE_BRIGHTNESS) self->_pendingBrightness=update.value;
                else self->_pendingVolume=self->_requestedVolume=update.value;
            }
            snprintf(value,sizeof(value),"%s %d%%",update.target==HOSINO_GESTURE_BRIGHTNESS?"亮度":"音量",update.value);
        }
        updateText(self->_levelText,value);
        lv_bar_set_value(self->_levelBar,bar,LV_ANIM_OFF);
        lv_obj_remove_flag(self->_levelHud,LV_OBJ_FLAG_HIDDEN);
    }
    if(eventCode!=LV_EVENT_RELEASED) return;
    const bool seek=self->_seekPreview&&std::abs(self->_seekPreviewPosition-self->_seekOrigin)>=0.25;
    self->_seekPreview=false;
    const bool tap=hosino_player_gesture_release(&self->_playerGesture);
    if(seek&&self->seekTo(self->_seekPreviewPosition)) {
        ESP_LOGI("bili_controls","SWIPE_SEEK from_ms=%lld target_ms=%lld",
                 static_cast<long long>(self->_seekOrigin*1000),static_cast<long long>(self->_seekPreviewPosition*1000));
    }
    if(tap) self->handlePlayerTap(point,now);
}
void BiliBili::handlePlayerTap(lv_point_t point,uint32_t now) {
    if(!_playerControls) return;
    if(!lv_obj_has_flag(_playerControls,LV_OBJ_FLAG_HIDDEN)) {
        togglePlayerMenu();
    } else if(_playerTapPending && now-_playerTapAt<=PlayerDoubleTapMs &&
              std::abs(point.x-_playerTapPoint.x)<=PlayerDoubleTapDistance &&
              std::abs(point.y-_playerTapPoint.y)<=PlayerDoubleTapDistance) {
        _playerTapPending=false;
        if(_model && (_model->playing||_model->paused)) action(Action::Pause,0);
    } else if(_playerTapPending) {
        togglePlayerMenu();
    } else {
        _playerTapPending=true;
        _playerTapAt=now;
        _playerTapPoint=point;
    }
}
void BiliBili::togglePlayerMenu() {
    _playerTapPending=false;
    if(!_playerControls) return;
    closePlayerInfo();
    const bool show=lv_obj_has_flag(_playerControls,LV_OBJ_FLAG_HIDDEN);
    if(show) {
        lv_obj_remove_flag(_playerControls,LV_OBJ_FLAG_HIDDEN);
        _chromeUntil=lv_tick_get()+PlayerMenuMs;
    } else lv_obj_add_flag(_playerControls,LV_OBJ_FLAG_HIDDEN);
    ESP_LOGI("bili_controls","MENU visible=%d",int(show));
}
void BiliBili::closePlayerInfo() {
    if(!_playerInfo) return;
    lv_obj_delete(_playerInfo);
    _playerInfo=nullptr;
    if(_canvas) lv_obj_invalidate(_canvas);
}
void BiliBili::togglePlayerInfo() {
    if(_playerInfo) { closePlayerInfo(); return; }
    if(!_body||!_model||!_playbackSerial||_model->playback_serial!=_playbackSerial) return;
    const auto &m=*_model;
    const bool live=m.media_source==bili::MediaSource::Live;
    const bool offline=m.media_source==bili::MediaSource::Offline;
    _playerTapPending=false;
    if(_playerControls) lv_obj_add_flag(_playerControls,LV_OBJ_FLAG_HIDDEN);
    if(_canvas&&_framePresenter) _framePresenter(_canvas,nullptr);
    _playerInfo=lv_obj_create(_body);
    lv_obj_set_size(_playerInfo,lv_pct(88),LV_SIZE_CONTENT);
    lv_obj_set_style_max_height(_playerInfo,lv_pct(80),0);
    lv_obj_center(_playerInfo);
    lv_obj_set_style_bg_color(_playerInfo,lv_color_hex(_palette.surface),0);
    lv_obj_set_style_bg_opa(_playerInfo,LV_OPA_90,0);
    lv_obj_set_style_radius(_playerInfo,12,0);
    lv_obj_set_style_pad_all(_playerInfo,12,0);
    lv_obj_set_style_pad_row(_playerInfo,5,0);
    lv_obj_set_flex_flow(_playerInfo,LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(_playerInfo,LV_DIR_VER);
    const auto addLine=[&](const char *value) {
        if(!value[0]) return;
        auto *line=label(_playerInfo,value,0,0,lv_pct(100));
        lv_label_set_long_mode(line,LV_LABEL_LONG_WRAP);
    };
    char row[128];
    addLine(offline?_offlineTitle:live?"直播信息":m.selected.title);
    if(live) snprintf(row,sizeof(row),"直播间 %llu",static_cast<unsigned long long>(m.live_room));
    else snprintf(row,sizeof(row),"%s · %s",offline?_offlineBvid:m.selected.bvid,offline?"离线缓存":"在线播放");
    addLine(row);
    if(!live&&std::isfinite(m.duration)&&m.duration>0) {
        const unsigned sec=static_cast<unsigned>(m.duration);
        snprintf(row,sizeof(row),"时长 %u:%02u:%02u",sec/3600,sec/60%60,sec%60); addLine(row);
    }
    if(_sourceWidth&&_sourceHeight) {
        snprintf(row,sizeof(row),"画面 %u × %u",unsigned(_sourceWidth),unsigned(_sourceHeight)); addLine(row);
    }
    addLine(offline?"格式 AVI / MJPEG · 乐鑫解码":"视频 MJPEG · 乐鑫解码");
    if(offline) {
        addLine(m.offline_media_path);
        for(unsigned i=0;i<m.offline_count;++i) {
            const auto &item=m.offline_items[i];
            if(item.cid!=_offlineCid||strcmp(item.bvid,_offlineBvid)||!item.file_bytes) continue;
            snprintf(row,sizeof(row),"文件大小 %lu B",static_cast<unsigned long>(item.file_bytes)); addLine(row);
            if(m.duration>0) {
                snprintf(row,sizeof(row),"平均总码率 %.0f kbps",item.file_bytes*0.008/m.duration); addLine(row);
            }
            break;
        }
    } else if(!live) {
        if(m.vod.video_kbps) snprintf(row,sizeof(row),"目标视频码率 %u kbps",unsigned(m.vod.video_kbps));
        else snprintf(row,sizeof(row),"目标视频码率 自动");
        addLine(row);
        if(m.vod_support==bili::VodSupport::Available) {
            snprintf(row,sizeof(row),"目标 %u FPS · 音频 %u kbps",unsigned(m.vod.frame_rate),unsigned(m.vod.audio_kbps)); addLine(row);
        }
    }
}
void BiliBili::tick(lv_timer_t *timer) {
    auto *self=static_cast<BiliBili *>(lv_timer_get_user_data(timer));
    if(!self||!self->_foreground) return;
    if(!self->_worker||self->_worker->stop.load()) self->ensureWorker();
    if(self->_view==View::Player && self->_presentedView==View::Player) {
        self->presentPendingFrame();
        if(lv_tick_elaps(self->_lastPlayerUi)<50) return;
        self->_lastPlayerUi=lv_tick_get();
    }
    const auto oldVod=self->_model?self->_model->vod:bili::VodSettings{};
    const auto oldVodSupport=self->_model?self->_model->vod_support:bili::VodSupport::Unknown;
    const auto oldOfflineSupport=self->_model?self->_model->offline_support:bili::VodSupport::Unknown;
    const bool oldShowsVod=self->_view==View::Options&&self->showsVodOptions();
    const auto oldMedia=self->_model?self->_model->media_state:HOSINO_MEDIA_IDLE;
    char previousModelError[sizeof(self->_noticeText)]{};
    if(self->_model) copyText(previousModelError,sizeof(previousModelError),self->_model->error);
    const bool pressed=presentationBusy(self->_body);
    /* Buttons carry row indices into the PRESENTED model. Keep the model and
     * its widgets together until release; merely delaying lv_obj_clean would
     * let an old visible card select a new row at that index. Player has no
     * indexed cards and keeps its clock/volume/progress snapshots live. */
    if(self->_worker&&self->_model&&mayApplySnapshot(pressed,self->_view==View::Player&&self->_presentedView==View::Player)&&self->_worker->copy(*self->_model)) {
        const auto &m=*self->_model;
        if(self->_playbackSerial&&self->_playbackSerial==m.playback_serial&&self->_seekTarget<0&&
           oldMedia!=HOSINO_MEDIA_FINISHED&&m.media_state==HOSINO_MEDIA_FINISHED&&
           self->playbackPage()) {
            self->recordProgress(true);
            if(self->_autoNextPart&&(!self->_sleepMinutes||!reached(lv_tick_get(),self->_sleepUntil))) self->playFollowingPart();
        }
        if(self->_waitingFor&&m.completed_serial>=self->_waitingFor) { self->_waitingFor=0; self->_rebuild=true; }
        if(self->_vodSaveSerial&&m.completed_serial>=self->_vodSaveSerial) {
            self->_vodSaveSerial=0;
            if(self->_view==View::Options) {
                self->_rebuild=true;
                if(!m.error[0]&&m.vod==self->_vodDraft) self->showNotice("已保存点播设置");
            }
        }
        if(self->_commentSerial&&m.comment_serial==self->_commentSerial&&m.completed_serial>=self->_commentSerial) {
            self->_commentSerial=0; self->_rebuild=true;
            if(m.comment_result==bili::CommentResult::Published) {
                self->_commentDraft[0]=0; self->_commentUnverified=false;
                if(self->_view==View::CommentComposer) self->returnPage();
                else if(self->_view==View::Comments||self->_view==View::CommentThread) self->refresh();
            } else self->_commentUnverified=m.comment_result==bili::CommentResult::Unverified;
        }
        if(self->_interactionSerial&&m.interaction_serial==self->_interactionSerial&&m.completed_serial>=self->_interactionSerial) {
            self->_interactionSerial=0; self->_rebuild=true;
            self->_interactionUnverified=m.interaction_result==bili::CommentResult::Unverified;
            if(m.interaction_result==bili::CommentResult::Published) {
                self->_activityDraft[0]=0;
                if(self->_view==View::InteractionConfirm||self->_view==View::ActivityComposer) self->returnPage();
            }
        }
        if(m.revision!=self->_revision) {
            self->_revision=m.revision;
            if(self->_view==View::OfflineOptions&&oldOfflineSupport!=m.offline_support) self->_rebuild=true;
            if(self->_view==View::Options&&(oldVod!=m.vod||oldVodSupport!=m.vod_support||oldShowsVod!=self->showsVodOptions())) {
                if(self->_vodDraft==oldVod) self->_vodDraft=m.vod;
                self->_rebuild=true;
            }
            if(m.error[0]) self->showNotice(m.error);
            else if(shouldClearOldNotice(self->_noticeText,previousModelError)) self->showNotice("");
            if(!m.busy) {
                if(self->_view!=View::Player&&self->_view!=View::Options&&self->_view!=View::OfflineOptions&&self->_view!=View::DanmakuOptions&&
                   self->_view!=View::Settings&&self->_view!=View::Search&&self->_view!=View::ExtraSearch&&
                   self->_view!=View::CommentComposer&&self->_view!=View::ActivityComposer) {
                    // A completed QR poll updates only its status. Preserve the QR
                    // and touch targets until the login state actually changes.
                    if(self->_view==View::Login&&m.account==bili::AccountState::SignedIn) {
                        self->showNotice("");
                        self->selectTab(View::Profile);
                    } else if(self->_view==View::Login&&m.qr_url[0]&&!strcmp(self->_qrRendered,m.qr_url)) {
                        if(!m.error[0]) self->showNotice(!strcmp(m.qr_status,"scanned")?"已扫码，请在手机B站确认":"请用手机B站扫码");
                    } else {
                        if(self->_view==View::Login&&!m.error[0]&&!strcmp(m.qr_status,"expired")) self->showNotice("");
                        self->_rebuild=true;
                    }
                }
            }
            if(self->_view==View::OfflineProgress) self->_rebuild=true;
        }
        if(m.ready&&!self->_loaded) { self->_loaded=true; if(m.configured) self->refresh(); }
        if(m.ready&&!m.configured&&self->_view==View::Home) {
            self->_view=View::Settings; self->_pageSlide=0; self->_rebuild=true;
        }
        if(self->_view==View::Login&&!self->_waitingFor&&m.qr_url[0]&&strcmp(m.qr_status,"expired")&&!m.busy&&reached(lv_tick_get(),self->_qrNext)) {
            bili::Command cmd; cmd.op=bili::Op::PollQr;
            if(self->send(cmd)) self->_qrNext=lv_tick_get()+3000;
        }
    }
    if(self->_rebuild&&mayRebuild(pressed)) self->render();
    self->coverUi();
    if(self->_sleepMinutes&&reached(lv_tick_get(),self->_sleepUntil)&&self->_model) {
        if((!self->_model->playing&&self->_model->media_state!=HOSINO_MEDIA_OPENING)||self->_model->paused) {
            self->_sleepMinutes=0; self->_rebuild=true;
        }
        else {
            bili::Command pause; pause.op=bili::Op::Pause;
            if(self->send(pause)) {
                self->_sleepMinutes=0; self->_rebuild=true;
                self->showNotice("已定时暂停");
            } else self->_sleepUntil=lv_tick_get()+200;
        }
    }
    self->servicePlayerCommands();
    self->applyPlayerLevel(lv_tick_get());
    if(self->_view==View::Player) self->playerUi();
    self->updateSpeech();
    if(self->_headerTitle&&self->_body&&isVideoList(self->_view)) {
        const auto compact=self->_topbarScroll.update(lv_obj_get_scroll_y(self->_body));
        if(compact!=self->_compactBody) {
            self->_compactBody=compact;
            self->sizeBrowseBody();
        }
    }
}
void BiliBili::pollKeys(lv_timer_t *timer) {
    auto *self=static_cast<BiliBili *>(lv_timer_get_user_data(timer));
    if(!self||!self->_foreground) return;
    hosino_buttons_poll(lv_tick_get());
    hosino_button_event_t event;
    if(pointerBusy()||!hosino_buttons_take_event(&event)) return;
    if(self->_view!=self->_presentedView) return;
    if(self->_view==View::Player) {
        self->_playerTapPending=false;
        switch(event.button) {
            case HOSINO_BUTTON_BOOT: self->togglePlayerInfo(); break;
            case HOSINO_BUTTON_POWER: self->action(Action::Pause,0); break;
            case HOSINO_BUTTON_USER: self->togglePlayerMenu(); break;
        }
        return;
    }
    if(self->_view==View::Shortcuts||self->_view==View::KeyActions) {
        char notice[72];
        snprintf(notice,sizeof(notice),"%s · %s",bili::BiliKeyShortcuts::buttonCaption(event.button),
                 bili::BiliKeyShortcuts::caption(self->_shortcuts.action(event.button)));
        self->showNotice(notice);
        return;
    }
    if(self->_view==View::CommentComposer&&self->_shortcuts.action(event.button)!=bili::BiliKeyAction::Back) return;
    switch(self->_shortcuts.action(event.button)) {
        case bili::BiliKeyAction::Back: self->back(); break;
        case bili::BiliKeyAction::PlayPause:
            if(self->_view==View::Detail) self->action(Action::Play,0);
            else if(self->_view==View::OfflineItem) self->action(Action::OfflinePlay,0);
            else self->showNotice("请先选择要播放的视频");
            break;
        case bili::BiliKeyAction::QuickMenu:
            if(self->_view==View::WearMenu) self->returnPage(false,true);
            else if(self->playbackPage()) self->back();
            else if(self->_view==View::OfflineProgress && self->_model &&
                    (self->_model->offline_state==bili::OfflineState::Preparing ||
                     self->_model->offline_state==bili::OfflineState::Transferring))
                self->showNotice("下载完成后可打开快捷菜单");
            else self->open(View::WearMenu);
            break;
        case bili::BiliKeyAction::Search:
            if(!self->playbackPage()) { self->selectTab(View::Discover); self->action(Action::Search,0); }
            break;
        case bili::BiliKeyAction::Danmaku:
        case bili::BiliKeyAction::Rotate:
            self->showNotice("此操作可在播放菜单中使用");
            break;
        default: break;
    }
}
bool BiliBili::allowsPageSlide(View view) {
    switch(view) {
        case View::Player: case View::Options: case View::OfflineOptions: case View::DanmakuOptions: case View::OfflineProgress:
        case View::Settings: case View::Search: case View::ExtraSearch:
        case View::CommentComposer: case View::ActivityComposer:
            return false;
        default:
            return true;
    }
}
void BiliBili::navigate(View view,int slideDirection) {
    _pageSlide=allowsPageSlide(_view)&&allowsPageSlide(view)&&!playbackPage()?slideDirection:0;
    if(_view==View::Player&&view!=View::Options) detachCanvas();
    if(_view==View::Player&&view!=View::Player) {
        _playerTapPending=false;
        closePlayerInfo();
        applyPlayerLevel(lv_tick_get());
        hosino_player_gesture_cancel(&_playerGesture);
        _seekPreview=false;
    }
    if(view!=_view) detachCovers();
    if(_view==View::OfflineProgress&&view!=_view&&_worker) _worker->offline_cancel.store(true);
    if(view!=_view) { _speech.cancel(); _topbarScroll.reset(); }
    _view=view; _rebuild=true; _returnScroll=-1;
}
bool BiliBili::open(View view,bool nested) {
    if(view==_view&&!nested) return false;
    if(_trailSize==sizeof(_trail)/sizeof(_trail[0])) { showNotice("浏览层级已满，请先返回一页"); return false; }
    auto &page=_trail[_trailSize++];
    page={_view,_page,_folder,_authorMid,_resumeCid,_resumePosition,{}};
    if(_body&&_view==_presentedView&&!_waitingFor&&(isVideoList(_view)||_view==View::Folders))
        page.scrollY=std::max<int32_t>(0,lv_obj_get_scroll_y(_body));
    copyText(page.bvid,sizeof(page.bvid),_detailBvid);
    page.extraKind=_extraKind; page.extraVariant=_extraVariant;
    copyText(page.extraRef,sizeof(page.extraRef),_extraRef);
    copyText(page.extraQuery,sizeof(page.extraQuery),_extraQuery);
    _page=1;
    navigate(view,1);
    return true;
}
void BiliBili::selectTab(View view) {
    const bool backwards=view==View::Home||(_view==View::Profile&&view==View::Discover);
    const int slideDirection=view==_view?0:(backwards?-1:1);
    _trailSize=0; _page=1; _folder=_authorMid=_resumeCid=0; _resumePosition=0;
    _waitingFor=0;
    _detailBvid[0]=0;
    _extraLink[0]=0;
    navigate(view,slideDirection);
    refresh();
}
bool BiliBili::returnPage(bool reload,bool slide) {
    if(!_trailSize) return false;
    const auto &page=_trail[--_trailSize];
    _waitingFor=0;
    _page=page.page; _folder=page.folder; _authorMid=page.author; _resumeCid=page.resumeCid; _resumePosition=page.resumePosition;
    copyText(_detailBvid,sizeof(_detailBvid),page.bvid);
    _extraKind=page.extraKind; _extraVariant=page.extraVariant;
    copyText(_extraRef,sizeof(_extraRef),page.extraRef);
    copyText(_extraQuery,sizeof(_extraQuery),page.extraQuery);
    navigate(page.view,slide?-1:0);
    _returnScroll=page.scrollY;
    if(reload&&!(page.view==View::Detail&&_model&&!strcmp(_detailBvid,_model->selected.bvid))) refresh();
    return true;
}
bool BiliBili::playbackPage() const {
    if(_view==View::Player) return true;
    for(unsigned i=0;i<_trailSize;++i) if(_trail[i].view==View::Player) return true;
    return false;
}
bool BiliBili::showsVodOptions() const {
    return _model&&(!playbackPage()||(_playbackSerial&&_playbackSerial==_model->playback_serial&&
                                    _model->media_source==bili::MediaSource::Video));
}
bool BiliBili::isVideoList(View view) {
    switch(view) {
        case View::Home: case View::Videos: case View::Popular: case View::Ranking: case View::Dynamics: case View::History:
        case View::WatchLater: case View::Related: case View::AuthorVideos: return true;
        default: return false;
    }
}
void BiliBili::refresh(bool force) {
    bili::Command cmd; cmd.page=_page; cmd.force_refresh=force;
    switch(_view) {
        case View::Home: cmd.op=bili::Op::Feed; break;
        case View::Videos: cmd.op=_folder?bili::Op::Favorites:bili::Op::Search; break;
        case View::Profile: cmd.op=bili::Op::Me; break;
        case View::Detail: cmd.op=bili::Op::Detail; break;
        case View::Folders: case View::FavoritePick: cmd.op=bili::Op::Folders; break;
        case View::Popular: cmd.op=bili::Op::Popular; break;
        case View::Ranking: cmd.op=bili::Op::Ranking; break;
        case View::HotSearch: cmd.op=bili::Op::HotSearch; break;
        case View::AnimeSchedule: cmd.op=bili::Op::AnimeSchedule; break;
        case View::Dynamics: cmd.op=bili::Op::Dynamics; break;
        case View::History: cmd.op=bili::Op::History; break;
        case View::WatchLater: cmd.op=bili::Op::WatchLater; break;
        case View::Related: cmd.op=bili::Op::Related; break;
        case View::Comments: cmd.op=bili::Op::Comments; break;
        case View::CommentThread: cmd.op=bili::Op::CommentReplies; break;
        case View::Author: cmd.op=bili::Op::Author; break;
        case View::AuthorVideos: cmd.op=bili::Op::AuthorVideos; break;
        case View::Extra: cmd.op=bili::Op::Extra; break;
        case View::Offline: cmd.op=bili::Op::OfflineList; break;
        default: return;
    }
    cmd.folder=_folder; cmd.author_mid=_authorMid;
    copyText(cmd.text,sizeof(cmd.text),_query);
    copyText(cmd.bvid,sizeof(cmd.bvid),_detailBvid);
    if(cmd.op==bili::Op::CommentReplies) copyText(cmd.root_id,sizeof(cmd.root_id),_threadRoot);
    if(cmd.op==bili::Op::Comments) cmd.value=_commentSort;
    if(cmd.op==bili::Op::Extra) {
        cmd.extra_kind=_extraKind; cmd.value=_extraVariant;
        copyText(cmd.extra_ref,sizeof(cmd.extra_ref),_extraRef);
        copyText(cmd.text,sizeof(cmd.text),_extraQuery);
    }
    send(cmd);
}
void BiliBili::render() {
    if(!mayRebuild(presentationBusy(_body))) { _rebuild=true; return; }
    if(!_root||!_foreground) return;
    const int slideDirection=_pageSlide;
    _pageSlide=0;
    const bool restoreScroll=_body&&_view==_presentedView&&_page==_presentedPage&&_folder==_presentedFolder;
    const int32_t scrollX=restoreScroll?lv_obj_get_scroll_x(_body):0;
    const int32_t scrollY=restoreScroll?lv_obj_get_scroll_y(_body):0;
    _presentedView=_view;_presentedPage=_page;_presentedFolder=_folder;
    _rebuild=false; detachCanvas(); detachCovers();
    _playerTapPending=_playerTerminal=false;
    closePlayerInfo();
    // The IME owns its keyboard and candidate panel.
    if(_ime) { lv_obj_delete(_ime); _ime=nullptr; _keyboard=nullptr; }
    lv_obj_clean(_root); _canvas=_edit=_tokenEdit=_keyboard=_body=_notice=nullptr;
    _time=_progress=_playLabel=_playerControls=nullptr;
    _qualityLabel=_fitLabel=_rotationLabel=_danmakuLabel=nullptr;
    _speechLabel=_headerTitle=nullptr; _compactBody=false;
    _suppressPageClick=false;
    _levelHud=_levelText=_levelBar=nullptr;
    for(auto &lane:_danmakuLanes) lane={};
    _danmakuBatch.reset();
    _canvasWidth=_canvasHeight=0;
    const bool playerPage=_view==View::Player;
    if(_timer) lv_timer_set_period(_timer,playerPage?16:50);
    const bool tabs=_view==View::Home||_view==View::Discover||_view==View::Profile;
    const int headerInset=playerPage?(_playerWidth-_width)/2:0;
    lv_obj_set_x(_root,playerPage?0:28);
    lv_obj_set_width(_root,playerPage?_playerWidth:_width);
    const bool refreshHeader=_view==View::Home||_view==View::Profile;
    if(!playerPage&&_view!=View::Home)
        iconButton(_root,refreshHeader?bili_glyph_refresh:bili_glyph_back,nullptr,headerInset,0,46,40,
                   refreshHeader?Action::Refresh:Action::Back,0,IconLayout::Symbol);
    const char *title="哔哩哔哩";
    switch(_view) {
    case View::Home:title="推荐";break; case View::Discover:title="发现";break;
    case View::Videos:title=_folder?"收藏视频":"搜索结果";break;
    case View::Detail:title="视频详情";break; case View::Profile:title="我的";break;
    case View::Folders:title="收藏夹";break; case View::FavoritePick:title="收藏到…";break;
    case View::Login:title="扫码登录";break; case View::Settings:title="桥接设置";break;
    case View::Search:title="全键拼音搜索";break; case View::Player:title="正在播放";break;
    case View::Options:title="播放设置";break;
    case View::Popular:title="热门";break; case View::Ranking:title="排行榜";break; case View::Dynamics:title="关注动态";break;
    case View::History:title="观看历史";break; case View::WatchLater:title="稍后再看";break;
    case View::Related:title="相关视频";break; case View::Comments:title="评论";break;
    case View::CommentThread:title="楼中楼";break;
    case View::CommentComposer:title=_draftRoot[0]?"回复评论":"发表评论";break;
    case View::DanmakuOptions:title="弹幕样式";break;
    case View::Author:title="UP 主空间";break; case View::AuthorVideos:title="UP 主投稿";break;
    case View::Share:title=_shareSeason?"番剧链接":"分享视频";break;
    case View::Shortcuts:title="普通页按键";break;
    case View::KeyActions:title=bili::BiliKeyShortcuts::buttonCaption(_editingKey);break;
    case View::SearchStart:title="搜索";break; case View::LocalHistory:title="本机续播";break;
    case View::HotSearch:title="热搜榜";break; case View::AnimeSchedule:title="番剧时间表";break;
    case View::Extra:title=extraTitle(_extraKind);break;
    case View::ExtraHub:title="更多发现";break;
    case View::ExtraSearch:title=extraTitle(_extraKind);break;
    case View::ExtraImage:title="图片";break;
    case View::ExtraText:title=_extraTitle;break;
    case View::InteractionConfirm:title="确认操作";break;
    case View::ActivityComposer:title=interactionTitle(_interaction);break;
    case View::Offline:title="TF 离线视频";break;
    case View::OfflineItem:title="离线视频";break;
    case View::OfflineOptions:title="下载设置";break;
    case View::OfflineProgress:title="离线下载";break;
    case View::WearMenu:title="快捷菜单";break;
    case View::WearSettings:title="小屏设置";break;
    }
    if(_view==View::Home) {
        auto *brand=glyph(_root,bili_glyph_tv,_palette.accent);
        lv_obj_set_pos(brand,3,8);
        _headerTitle=label(_root,"哔哩哔哩",34,7,84,&hosino_font_20);
        lv_obj_set_style_text_color(_headerTitle,lv_color_hex(_palette.accent),0);
        iconButton(_root,bili_glyph_search,"搜索视频",126,0,_width-178,40,Action::Search);
        iconButton(_root,bili_glyph_refresh,nullptr,_width-46,0,46,40,Action::Refresh,0,IconLayout::Symbol);
    } else if(!playerPage) {
        _headerTitle=label(_root,title,82,7,_width-164,&hosino_font_20);
        lv_obj_set_style_text_align(_headerTitle,LV_TEXT_ALIGN_CENTER,0);
        lv_obj_set_height(_headerTitle,30);
        lv_label_set_long_mode(_headerTitle,LV_LABEL_LONG_MODE_DOTS);
    }
    if(_view==View::Discover) iconButton(_root,bili_glyph_search,nullptr,_width-46,0,46,40,Action::Search,0,IconLayout::Symbol);
    else if(_view==View::Profile) button(_root,"连接",_width-70,0,70,38,Action::Settings);
    else if(_view==View::Settings) button(_root,"保存",_width-70,0,70,38,Action::Save,0,true);
    else if(_view==View::OfflineOptions) button(_root,"下载",_width-76,0,76,38,Action::OfflineConfirm,0,true);
    else if(_view==View::Options&&showsVodOptions()) {
        const bool changed=_vodDraft!=_model->vod;
        auto *apply=button(_root,_vodSaveSerial?"保存中":"应用",_width-76,0,76,38,Action::ApplyVod,0,changed);
        if(_vodSaveSerial||!changed) lv_obj_add_state(apply,LV_STATE_DISABLED);
    }
    else if(_view==View::Search||_view==View::ExtraSearch) button(_root,"搜索",_width-70,0,70,38,Action::Query,0,true);
    else if(_view==View::CommentComposer) {
        if(_commentSerial) label(_root,"发送中",_width-74,10,74,&hosino_font_14);
        else button(_root,_commentUnverified?"已核对":"发送",_width-80,0,80,38,
                    _commentUnverified?Action::ResolveComment:Action::SendComment,0,true);
    }
    else if(_view==View::ActivityComposer) {
        if(_interactionSerial) label(_root,"发送中",_width-74,10,74,&hosino_font_14);
        else button(_root,_interactionUnverified?"已核对":"下一步",_width-80,0,80,38,
                    _interactionUnverified?Action::InteractionResolve:Action::InteractionAsk,static_cast<int>(_interaction),true);
    }
    else if((_view!=View::Home&&isVideoList(_view))||_view==View::Folders||_view==View::FavoritePick||_view==View::Detail||_view==View::Comments||_view==View::CommentThread||_view==View::Author||
            _view==View::HotSearch||_view==View::AnimeSchedule||_view==View::Extra||_view==View::Offline)
        iconButton(_root,bili_glyph_refresh,nullptr,_width-46,0,46,40,Action::Refresh,0,IconLayout::Symbol);
    if(tabs) {
        auto *bar=panel(_root,0,_height-46,_width,46,16,_palette.surface);
        const char *labels[]={"推荐","发现","我的"};
        const lv_image_dsc_t *icons[]={&bili_glyph_tv,&bili_glyph_compass,&bili_glyph_person};
        const View views[]={View::Home,View::Discover,View::Profile};
        const Action actions[]={Action::Home,Action::Discover,Action::Profile};
        for(int i=0;i<3;++i) {
            const int x=_width*i/3, w=_width*(i+1)/3-x;
            iconButton(bar,*icons[i],labels[i],x,0,w,46,actions[i],0,IconLayout::Tab,_view==views[i]);
            if(_view==views[i]) panel(bar,x+(w-24)/2,1,24,3,2,_palette.accent);
        }
    }
    if(!playerPage) {
        _notice=label(_root,_noticeText,headerInset,_height-(tabs?72:26),_width,&hosino_font_14);
        lv_obj_set_style_text_color(_notice,lv_color_hex(_palette.muted),0); lv_obj_set_height(_notice,24);
        lv_label_set_long_mode(_notice,LV_LABEL_LONG_MODE_DOTS);
    }
    _body=lv_obj_create(_root); lv_obj_remove_style_all(_body);
    lv_obj_set_pos(_body,0,playerPage?0:46);
    lv_obj_set_size(_body,playerPage?_playerWidth:_width,playerPage?playerPictureHeight():1);
    if(!playerPage) sizeBrowseBody();
    lv_obj_set_scroll_dir(_body,LV_DIR_VER); lv_obj_set_style_pad_bottom(_body,playerPage?0:10,0);
    if(tabs) {
        lv_obj_add_flag(_body,LV_OBJ_FLAG_CLICKABLE);
        for(const auto code:{LV_EVENT_PRESSED,LV_EVENT_RELEASED,LV_EVENT_PRESS_LOST}) lv_obj_add_event_cb(_body,pageTouch,code,this);
    }
    // Only the content moves. The header, tabs, and system edge stay fixed.
    if(slideDirection>0&&_view==View::WearMenu) hosino_ui_motion_lift_in(_body);
    else if(slideDirection) hosino_ui_motion_slide_in(_body,slideDirection);
    if(!_model) { label(_body,"内存不足，请先关闭其他应用",0,20,_width); return; }
    const auto &m=*_model;
    if(_waitingFor&&_view!=View::Player&&_view!=View::Options&&_view!=View::Search&&_view!=View::ExtraSearch&&_view!=View::Settings) {
        label(_body,_view==View::Profile?"正在查询服务器登录状态…":"正在读取…",0,20,_width); return;
    }
    if(isVideoList(_view)||_view==View::Folders||_view==View::FavoritePick) {
        int y=0;
        if(!m.ready) label(_body,"正在加载连接配置…",0,y,_width);
        else if(!m.count) label(_body,m.busy?"正在读取…":"暂无内容",0,y,_width);
        else for(unsigned i=0;i<m.count;++i) {
            const auto &row=m.rows[i];
            const bool folder=_view==View::Folders||_view==View::FavoritePick;
            auto *card=button(_body,row.video.title,0,y,_width,folder?76:BILI_COVER_ROW_HEIGHT,folder?Action::PickFolder:Action::Select,i);
            auto *name=lv_obj_get_child(card,0);
            if(folder) {
                lv_obj_set_style_pad_all(card,0,0);
                auto *mark=glyph(card,bili_glyph_folder,_palette.accent);
                lv_obj_align(mark,LV_ALIGN_LEFT_MID,14,0);
                lv_obj_align(name,LV_ALIGN_TOP_LEFT,52,12);
                lv_obj_set_size(name,_width-74,28);
                lv_obj_set_style_text_align(name,LV_TEXT_ALIGN_LEFT,0);
            } else {
                _coverCards[i]=card;
                bili_cover_row_widgets(card,name,_width,&_placeholder,&_coverCanvases[i],&_coverHints[i]);
                const int duration=static_cast<int>(row.video.duration);
                if(duration>0) {
                    char stamp[24];
                    if(duration>=3600) snprintf(stamp,sizeof(stamp),"%d:%02d:%02d",duration/3600,duration/60%60,duration%60);
                    else snprintf(stamp,sizeof(stamp),"%d:%02d",duration/60,duration%60);
                    auto *badge=label(lv_obj_get_parent(_coverCanvases[i]),stamp,0,0,LV_SIZE_CONTENT,&lv_font_montserrat_14);
                    lv_obj_set_style_pad_hor(badge,4,0);
                    lv_obj_set_style_radius(badge,3,0);
                    lv_obj_set_style_bg_color(badge,lv_color_hex(0x15151d),0);
                    lv_obj_set_style_bg_opa(badge,LV_OPA_COVER,0);
                    lv_obj_set_style_text_color(badge,lv_color_white(),0);
                    lv_obj_align(badge,LV_ALIGN_BOTTOM_RIGHT,-3,-3);
                    lv_obj_remove_flag(badge,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
                }
            }
            char subtitle[144];
            if(folder) snprintf(subtitle,sizeof(subtitle),"%u 个视频",row.count);
            else if(_view==View::History&&row.video.resume_seconds>0) {
                const int seconds=static_cast<int>(row.video.resume_seconds);
                snprintf(subtitle,sizeof(subtitle),"%s · 看到 %d:%02d",row.video.author,seconds/60,seconds%60);
            } else copyText(subtitle,sizeof(subtitle),row.video.author);
            auto *sub=label(card,subtitle,folder?52:148,folder?45:55,folder?_width-74:_width-156,&hosino_font_14);
            lv_obj_set_style_text_color(sub,lv_color_hex(_palette.muted),0);
            lv_obj_set_height(sub,22);lv_label_set_long_mode(sub,LV_LABEL_LONG_MODE_DOTS);
            lv_obj_remove_flag(sub,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
            y+=folder?84:BILI_COVER_ROW_STEP;
        }
        pageControls(m.count?y:52);
    } else if(_view==View::Discover) {
        renderDiscover();
    } else if(_view==View::ExtraHub) {
        renderExtraHub();
    } else if(_view==View::Extra) {
        renderExtras();
    } else if(_view==View::ExtraImage) {
        renderExtraImage();
    } else if(_view==View::ExtraText) {
        auto *content=label(_body,_extraText,0,8,_width);
        lv_label_set_long_mode(content,LV_LABEL_LONG_MODE_WRAP);
        lv_obj_update_layout(content);
        if(_extraBvid[0]) button(_body,"打开相关视频",0,lv_obj_get_height(content)+24,_width,46,Action::ExtraRelated,2);
    } else if(_view==View::WearMenu||_view==View::WearSettings) {
        renderWearMenu(_view==View::WearSettings);
    } else if(_view==View::Offline||_view==View::OfflineItem||_view==View::OfflineProgress) {
        renderOffline();
    } else if(_view==View::InteractionConfirm) {
        label(_body,interactionTitle(_interaction),6,10,_width-12,&hosino_font_20);
        label(_body,_interactionBvid[0]?_interactionBvid:_interactionRef,6,48,_width-12);
        int y=100;
        if((_interaction==Interaction::DynamicPost||_interaction==Interaction::DynamicRepost)&&_activityDraft[0]) {
            auto *draft=label(_body,_activityDraft,6,y,_width-12);
            lv_label_set_long_mode(draft,LV_LABEL_LONG_MODE_WRAP); lv_obj_update_layout(draft);
            y+=lv_obj_get_height(draft)+14;
        }
        if(_interactionSerial) label(_body,"正在提交…",6,y+12,_width-12);
        else button(_body,_interactionUnverified?"已在手机核对":"确认提交",0,y,_width,52,
                    _interactionUnverified?Action::InteractionResolve:Action::InteractionSend,0,true);
    } else if(_view==View::Detail) {
        if(!m.selected.bvid[0]||strcmp(m.selected.bvid,_detailBvid)) { label(_body,"正在获取视频详情…",0,20,_width); return; }
        auto *name=label(_body,m.selected.title,0,0,_width,&hosino_font_20); lv_label_set_long_mode(name,LV_LABEL_LONG_MODE_WRAP);
        lv_obj_update_layout(name); int y=lv_obj_get_height(name)+12;
        if(m.selected.author_mid) { iconButton(_body,bili_glyph_person,m.selected.author,0,y,_width,42,Action::Author); y+=48; }
        else { label(_body,m.selected.author,0,y,_width); y+=30; }
        if(m.selected_views) {
            char views[64]; snprintf(views,sizeof(views),"%llu 次播放",static_cast<unsigned long long>(m.selected_views));
            auto *meta=label(_body,views,0,y,_width,&hosino_font_14);
            lv_obj_set_style_text_color(meta,lv_color_hex(_palette.muted),0); y+=26;
        }
        const int cell=(_width-8)/2;
        char play[48]="播放";
        if(_resumePosition>0) {
            const int seconds=static_cast<int>(_resumePosition);
            snprintf(play,sizeof(play),"继续 %d:%02d",seconds/60,seconds%60);
        }
        iconButton(_body,bili_glyph_play,play,0,y,_resumePosition>0?cell:_width,50,Action::Play,0,IconLayout::Row,true);
        if(_resumePosition>0) button(_body,"从头播放",cell+8,y,cell,50,Action::PlayFromStart);
        y+=60;
        const int step=(_width+4)/4;
        iconButton(_body,bili_glyph_chat,"评论",0,y,step-4,56,Action::Comments,0,IconLayout::Tile);
        iconButton(_body,bili_glyph_film,"相关视频",step,y,step-4,56,Action::Related,0,IconLayout::Tile);
        iconButton(_body,bili_glyph_folder,"收藏",step*2,y,step-4,56,Action::Favorite,0,IconLayout::Tile);
        iconButton(_body,bili_glyph_share,"分享",step*3,y,_width-step*3,56,Action::Share,0,IconLayout::Tile);
        y+=64;
        if(m.interactions) {
            constexpr Interaction actions[]={Interaction::Like,Interaction::Coin,Interaction::Triple,Interaction::Unlike};
            int shown=0;
            for(auto action:actions) if(m.interactions&bili::interactionBit(action)) {
                button(_body,interactionTitle(action),shown%2*(cell+8),y+shown/2*50,cell,44,Action::InteractionAsk,static_cast<int>(action));
                ++shown;
            }
            y+=(shown+1)/2*50;
        }
        if(m.selected.cid) { button(_body,"下载到 TF 卡",0,y,_width,44,Action::OfflineStart); y+=52; }
        {
            const bool fromLater=_trailSize&&_trail[_trailSize-1].view==View::WatchLater;
            button(_body,fromLater?"从稍后再看移除":"稍后再看",0,y,_width,44,
                   fromLater?Action::WatchLaterRemove:Action::WatchLaterAdd); y+=52;
        }
        if(_folder) { button(_body,"从当前收藏夹移除",0,y,_width,42,Action::Remove); y+=52; }
        for(unsigned i=0;i<m.part_count;++i) { char line[168]; snprintf(line,sizeof(line),"P%u  %s",i+1,m.parts[i].title); button(_body,line,0,y,_width,46,Action::Part,i); y+=54; }
        if(m.selected_description[0]) {
            auto *description=label(_body,m.selected_description,0,y+8,_width);
            lv_label_set_long_mode(description,LV_LABEL_LONG_MODE_WRAP);
        }
    } else if(_view==View::Profile) {
        int y=0;
        const int cell=(_width-8)/2;
        if(!_loaded||!m.ready||m.account==bili::AccountState::Unknown) {
            const char *message=!_loaded||!m.ready?"正在读取连接配置…":
                                m.configured?"登录状态待确认，点左上角刷新":"请点右上角「连接」配置服务器";
            label(_body,message,0,8,_width); y+=62;
        } else if(bili::canRequestQr(m.account)) {
            const bool reauthorize=m.account==bili::AccountState::Reauthorize;
            if(reauthorize) {
                label(_body,"服务器登录凭据无效",0,y,_width); y+=38;
            }
            button(_body,reauthorize?"重新扫码授权":"使用手机B站扫码",0,y,_width,50,Action::Login,0,true); y+=64;
        } else {
            auto *identity=panel(_body,0,0,_width,70,14,_palette.surface);
            auto *avatar=panel(identity,12,13,44,44,22,_palette.accent);
            lv_obj_center(glyph(avatar,bili_glyph_person,_palette.background));
            auto *nick=label(identity,m.name,68,6,_width-80,&hosino_font_20);
            lv_obj_set_height(nick,29); lv_label_set_long_mode(nick,LV_LABEL_LONG_MODE_DOTS);
            char line[180]; snprintf(line,sizeof(line),"LV%d · 硬币 %.1f%s%s",m.level,m.coins,m.vip[0]?" · ":"",m.vip);
            auto *stats=label(identity,line,68,41,_width-80,&hosino_font_14);
            lv_obj_set_height(stats,21); lv_label_set_long_mode(stats,LV_LABEL_LONG_MODE_DOTS);
            lv_obj_set_style_text_color(stats,lv_color_hex(_palette.muted),0);
            y=78;
            const int step=(_width+4)/4;
            iconButton(_body,bili_glyph_folder,"收藏夹",0,y,step-4,58,Action::Folders,0,IconLayout::Tile);
            iconButton(_body,bili_glyph_history,"观看历史",step,y,step-4,58,Action::History,0,IconLayout::Tile);
            iconButton(_body,bili_glyph_clock,"稍后再看",step*2,y,step-4,58,Action::WatchLater,0,IconLayout::Tile);
            iconButton(_body,bili_glyph_pulse,"关注动态",step*3,y,_width-step*3,58,Action::Dynamics,0,IconLayout::Tile);
            y+=66;
            iconButton(_body,bili_glyph_chat,"消息中心",0,y,cell,46,Action::ExtraOpen,static_cast<int>(ExtraKind::NotificationReply));
            iconButton(_body,bili_glyph_pulse,"图文动态",cell+8,y,cell,46,Action::ExtraOpen,static_cast<int>(ExtraKind::Dynamics)); y+=54;
            if(m.mid) {
                button(_body,"我的关注",0,y,cell,46,Action::ExtraOpen,static_cast<int>(ExtraKind::Following));
                button(_body,"我的粉丝",cell+8,y,cell,46,Action::ExtraOpen,static_cast<int>(ExtraKind::Followers)); y+=54;
            }
        }
        iconButton(_body,bili_glyph_history,"本机续播",0,y,cell,46,Action::LocalHistory);
        iconButton(_body,bili_glyph_download,"离线缓存",cell+8,y,cell,46,Action::OfflineOpen); y+=54;
        iconButton(_body,bili_glyph_keys,"普通页按键",0,y,cell,46,Action::Shortcuts);
        iconButton(_body,bili_glyph_play,"播放设置",cell+8,y,cell,46,Action::Options); y+=54;
        iconButton(_body,bili_glyph_sliders,"小屏设置",0,y,cell,46,Action::WearSettings);
        iconButton(_body,bili_glyph_grid,"快捷菜单",cell+8,y,cell,46,Action::WearMenu); y+=54;
        if(_loaded&&m.account==bili::AccountState::SignedIn) button(_body,"退出登录",0,y,_width,44,Action::Logout);
    } else if(_view==View::Comments||_view==View::CommentThread) {
        renderComments();
    } else if(_view==View::DanmakuOptions) {
        renderDanmakuOptions();
    } else if(_view==View::Author) {
        if(m.author_mid!=_authorMid) { label(_body,"请刷新 UP 主资料",0,12,_width); return; }
        auto *name=label(_body,m.author_name,0,6,_width,&hosino_font_20);
        lv_obj_update_layout(name);
        auto *bio=label(_body,m.author_description,0,lv_obj_get_height(name)+18,_width);
        lv_label_set_long_mode(bio,LV_LABEL_LONG_MODE_WRAP);
        lv_obj_update_layout(bio);
        int y=lv_obj_get_y(bio)+lv_obj_get_height(bio)+18;
        button(_body,"查看投稿",0,y,_width,48,Action::AuthorVideos,0,true); y+=56;
        const int cell=(_width-8)/2;
        button(_body,"关注列表",0,y,cell,46,Action::ExtraOpen,static_cast<int>(ExtraKind::Following));
        button(_body,"粉丝列表",cell+8,y,cell,46,Action::ExtraOpen,static_cast<int>(ExtraKind::Followers)); y+=54;
        if(m.interactions&bili::interactionBit(Interaction::Follow)) {
            button(_body,"关注",0,y,cell,46,Action::InteractionAsk,static_cast<int>(Interaction::Follow));
            button(_body,"取消关注",cell+8,y,cell,46,Action::InteractionAsk,static_cast<int>(Interaction::Unfollow));
        }
    } else if(_view==View::Share) {
#if LV_USE_QRCODE
        char url[384];
        if(_extraLink[0]) copyText(url,sizeof(url),_extraLink);
        else if(_shareSeason) snprintf(url,sizeof(url),"https://www.bilibili.com/bangumi/play/ss%llu",static_cast<unsigned long long>(_shareSeason));
        else snprintf(url,sizeof(url),"https://www.bilibili.com/video/%s",_detailBvid);
        const int size=std::min(216,std::max(100,_height-140));
        auto *qr=lv_qrcode_create(_body);
        lv_qrcode_set_size(qr,size);
        lv_qrcode_set_dark_color(qr,lv_color_black()); lv_qrcode_set_light_color(qr,lv_color_white());
        lv_obj_set_pos(qr,(_width-size)/2,8);
        if(lv_qrcode_update(qr,url,strlen(url))==LV_RESULT_OK) label(_body,"用手机扫码打开",0,size+28,_width);
#endif
    } else if(_view==View::Shortcuts) {
        renderShortcuts();
    } else if(_view==View::KeyActions) {
        renderKeyActions();
    } else if(_view==View::SearchStart) {
        renderSearchStart();
    } else if(_view==View::LocalHistory) {
        renderLocalHistory();
    } else if(_view==View::HotSearch||_view==View::AnimeSchedule) {
        renderCatalog(_view==View::AnimeSchedule);
    } else if(_view==View::Login) {
#if LV_USE_QRCODE
        if(m.qr_url[0]) {
            copyText(_qrRendered,sizeof(_qrRendered),m.qr_url);
            auto *qr=lv_qrcode_create(_body); const int size=std::min(224,std::max(80,_height-160));
            lv_qrcode_set_size(qr,size); lv_qrcode_set_dark_color(qr,lv_color_hex(0x000000)); lv_qrcode_set_light_color(qr,lv_color_hex(0xffffff));
            lv_obj_set_pos(qr,(_width-size)/2,0);
            if(lv_qrcode_update(qr,m.qr_url,strlen(m.qr_url))!=LV_RESULT_OK) showNotice("二维码过长，无法显示；请刷新");
            button(_body,"刷新二维码",0,size+12,_width,42,Action::Login);
        } else if(!strcmp(m.qr_status,"expired")) {
            label(_body,"二维码已失效",0,12,_width);
            if(bili::canRequestQr(m.account)) button(_body,"重新申请二维码",0,52,_width,44,Action::Login);
            else button(_body,"检查登录状态",0,52,_width,44,Action::Profile);
        } else {
            label(_body,"未取得登录二维码",0,12,_width);
            button(_body,"重新申请",0,52,_width,44,Action::Login);
        }
#else
        label(_body,"固件未启用二维码组件",0,20,_width);
#endif
    } else if(_view==View::Settings||_view==View::Search||_view==View::ExtraSearch||_view==View::CommentComposer||_view==View::ActivityComposer) {
        const bool settings=_view==View::Settings;
        const bool activity=_view==View::ActivityComposer;
        const bool composing=_view==View::CommentComposer||activity;
        const bool draftPending=activity?_interactionSerial!=0:_commentSerial!=0;
        const int editHeight=composing?86:44;
        _edit=lv_textarea_create(_body); lv_obj_set_pos(_edit,0,0); lv_obj_set_size(_edit,_width,editHeight);
        lv_textarea_set_one_line(_edit,!composing); lv_textarea_set_max_length(_edit,settings?240:composing?384:255);
        lv_obj_set_style_text_font(_edit,bodyFont(),0);
        char placeholder[100]="写评论";
        if(composing&&_draftAuthor[0]) snprintf(placeholder,sizeof(placeholder),"回复 %s",_draftAuthor);
        if(activity) copyText(placeholder,sizeof(placeholder),"输入动态内容");
        lv_textarea_set_placeholder_text(_edit,settings?"https://域名/bili":composing?placeholder:"输入拼音，点候选字后搜索");
        lv_textarea_set_text(_edit,settings?m.base:activity?_activityDraft:composing?_commentDraft:_view==View::ExtraSearch?_extraQuery:_query);
        if(settings) {
            _tokenEdit=lv_textarea_create(_body); lv_obj_set_pos(_tokenEdit,0,48); lv_obj_set_size(_tokenEdit,_width,44);
            lv_textarea_set_one_line(_tokenEdit,true); lv_textarea_set_password_mode(_tokenEdit,true); lv_textarea_set_max_length(_tokenEdit,192);
            lv_textarea_set_placeholder_text(_tokenEdit,m.token_present?"已保存令牌；留空则保留":"设备令牌（不是B站密码）");
            lv_obj_set_style_text_font(_tokenEdit,bodyFont(),0);
        }
        _keyboard=lv_keyboard_create(_body); lv_obj_set_align(_keyboard,LV_ALIGN_TOP_LEFT);
        const int keyboardY=settings?100:editHeight+92+(composing&&_showEmotes?38:0);
        lv_obj_set_pos(_keyboard,0,keyboardY); lv_obj_set_size(_keyboard,_width,std::max(100,_height-78-keyboardY));
        lv_obj_set_style_pad_all(_keyboard,0,0); lv_obj_set_style_pad_gap(_keyboard,2,0);
        lv_obj_set_style_text_font(_keyboard,bodyFont(),LV_PART_ITEMS); lv_keyboard_set_textarea(_keyboard,_edit);
        if(composing&&draftPending) {
            lv_obj_add_state(_edit,LV_STATE_DISABLED);
            lv_obj_add_state(_keyboard,LV_STATE_DISABLED);
        }
        if(settings) {
            // Focus events switch the same keyboard between URL and masked token.
            lv_obj_add_event_cb(_edit,[](lv_event_t *e){auto *self=static_cast<BiliBili *>(lv_event_get_user_data(e));lv_keyboard_set_textarea(self->_keyboard,self->_edit);},LV_EVENT_FOCUSED,this);
            lv_obj_add_event_cb(_tokenEdit,[](lv_event_t *e){auto *self=static_cast<BiliBili *>(lv_event_get_user_data(e));lv_keyboard_set_textarea(self->_keyboard,self->_tokenEdit);},LV_EVENT_FOCUSED,this);
        } else {
            if(!composing||!draftPending)
                button(_body,_keyboardMode?"切换拼音":"切换英文",_width-100,editHeight+4,100,34,Action::Keyboard);
            if(!composing&&_view==View::Search) button(_body,"清空",_width-160,48,52,34,Action::ClearSearch);
            if(!draftPending) {
                _speechLabel=lv_obj_get_child(button(_body,"语音输入",0,editHeight+46,116,36,Action::Speech),0);
                if(composing) button(_body,_showEmotes?"收起表情":"表情",124,editHeight+46,96,36,Action::EmotePanel);
                else button(_body,"搜索联想",124,editHeight+46,116,36,Action::ExtraSearch,static_cast<int>(ExtraKind::Suggestions));
                if(composing&&_showEmotes) {
                    const int width=(_width-15)/4;
                    for(int i=0;i<4;++i) button(_body,Emotes[i],i*(width+5),editHeight+85,width,34,Action::InsertEmote,i);
                }
            }
#if LV_USE_IME_PINYIN
            if(!_keyboardMode&&(!composing||!_commentSerial)) {
                _ime=lv_ime_pinyin_create(_body); lv_obj_set_style_text_font(_ime,bodyFont(),0);
                lv_ime_pinyin_set_keyboard(_ime,_keyboard); lv_ime_pinyin_set_mode(_ime,LV_IME_PINYIN_MODE_K26);
                auto *panel=lv_ime_pinyin_get_cand_panel(_ime); lv_obj_set_align(panel,LV_ALIGN_TOP_LEFT);
                lv_obj_set_pos(panel,0,editHeight+4); lv_obj_set_size(panel,_width-(composing?108:170),40);
                lv_obj_set_style_text_font(panel,bodyFont(),LV_PART_ITEMS);
            }
#endif
        }
    } else if(_view==View::Player) {
        renderPlayer();
    } else if(_view==View::OfflineOptions) {
        renderFormatOptions(_offlineDraft,true);
    } else if(_view==View::Options) {
        int y=0;
        if(showsVodOptions()) {
            y=renderFormatOptions(_vodDraft,false);
            if(m.vod_support!=bili::VodSupport::Available) {
                const char *message=m.vod_support==bili::VodSupport::Legacy?
                    "旧版桥接按画质固定帧率（标清 20、清晰 15 FPS），音频为 353 kbps。所选帧率和音频码率会保留。":
                    "等待确认桥接能力。未确认时按画质使用默认帧率和 353 kbps 音频。";
                auto *note=label(_body,message,0,y,_width,&hosino_font_14);
                lv_obj_update_layout(note);
                y+=lv_obj_get_height(note)+12;
            }
        }
        button(_body,_autoNextPart?"连播分P：开":"连播分P：关",0,y,_width,46,Action::AutoNextPart);
        button(_body,"弹幕样式",0,y+54,_width,46,Action::DanmakuOptions);
        if(_trailSize&&_trail[_trailSize-1].view==View::Player) {
            char timer[64];
            if(_sleepMinutes) snprintf(timer,sizeof(timer),"定时暂停：%d 分钟",_sleepMinutes);
            else copyText(timer,sizeof(timer),"定时暂停：关");
            button(_body,timer,0,y+108,_width,46,Action::SleepTimer);
        }
    }
    if(_returnScroll>=0||restoreScroll) {
        lv_obj_update_layout(_body);
        lv_obj_scroll_to(_body,scrollX,_returnScroll>=0?_returnScroll:scrollY,LV_ANIM_OFF);
        _returnScroll=-1;
    }
}
int BiliBili::renderFormatOptions(const bili::VodSettings &draft,bool offline) {
    int y=0;
    if(offline) {
        auto *name=label(_body,_offlineTitle,0,y,_width,&hosino_font_14);
        lv_label_set_long_mode(name,LV_LABEL_LONG_MODE_DOTS);
        y+=28;
    }
    const int half=(_width-8)/2;
    label(_body,offline?"下载画质":"点播分辨率（长边上限）",0,y,_width); y+=30;
    button(_body,"标清 320",0,y,half,42,Action::Quality,0,!draft.profile);
    button(_body,"清晰 480",half+8,y,half,42,Action::Quality,1,draft.profile);
    y+=54;
    auto choices=[&](const char *title,const auto &values,int selected,Action action) {
        label(_body,title,0,y,_width); y+=30;
        const int cell=(_width-16)/3;
        int i=0;
        for(int value:values) {
            char name[16];
            if(value) snprintf(name,sizeof(name),"%d",value);
            else copyText(name,sizeof(name),"自动");
            button(_body,name,(i%3)*(cell+8),y+(i/3)*48,cell,42,action,value,selected==value);
            ++i;
        }
        y+=((i+2)/3)*48+6;
    };
    const bool extended=!offline||_model->offline_support==bili::VodSupport::Available;
    if(extended) choices("帧率（FPS）",bili::VodFrameRates,draft.frame_rate,Action::FrameRate);
    choices("视频码率（kbps）",bili::VodVideoRates,draft.video_kbps,Action::Rate);
    if(extended) choices("音频码率（kbps）",bili::VodAudioRates,draft.audio_kbps,Action::AudioRate);
    else {
        const char *message=_model->offline_support==bili::VodSupport::Legacy?
            "当前桥接的离线格式为 15 FPS、353 kbps 音频。":"尚未确认桥接能力，下载将使用 15 FPS、353 kbps 音频。";
        auto *note=label(_body,message,0,y,_width,&hosino_font_14);
        lv_obj_update_layout(note); y+=lv_obj_get_height(note)+8;
    }
    return y;
}
void BiliBili::pageControls(int y) {
    const auto &m=*_model;
    char page[40]; snprintf(page,sizeof(page),"第 %u 页",m.page);
    auto *text=label(_body,page,90,y+10,_width-180,&hosino_font_14);
    lv_obj_set_style_text_align(text,LV_TEXT_ALIGN_CENTER,0);
    if(_page>1) button(_body,"上一页",0,y,82,42,Action::Previous);
    if(m.more) button(_body,"下一页",_width-82,y,82,42,Action::Next);
}
void BiliBili::renderDiscover() {
    const int cell=(_width-8)/2;
    const int step=(_width+6)/3;
    iconButton(_body,bili_glyph_fire,"全站热门",0,0,step-6,62,Action::Popular,0,IconLayout::Tile);
    iconButton(_body,bili_glyph_chart,"排行榜",step,0,step-6,62,Action::Ranking,0,IconLayout::Tile);
    iconButton(_body,bili_glyph_tv,"直播",step*2,0,_width-step*2,62,Action::ExtraOpen,
               static_cast<int>(ExtraKind::LiveRecommended),IconLayout::Tile);
    iconButton(_body,bili_glyph_search,"热搜榜",0,70,cell,46,Action::HotSearch);
    iconButton(_body,bili_glyph_calendar,"番剧时间表",cell+8,70,cell,46,Action::AnimeSchedule);
    iconButton(_body,bili_glyph_pulse,"关注动态",0,124,cell,46,Action::Dynamics);
    iconButton(_body,bili_glyph_grid,"更多发现",cell+8,124,cell,46,Action::ExtraHub);
    iconButton(_body,bili_glyph_history,"观看历史",0,178,cell,46,Action::History);
    iconButton(_body,bili_glyph_folder,"收藏夹",cell+8,178,cell,46,Action::Folders);
    iconButton(_body,bili_glyph_bookmark,"稍后再看",0,232,cell,46,Action::WatchLater);
    iconButton(_body,bili_glyph_play,"本机续播",cell+8,232,cell,46,Action::LocalHistory);
    iconButton(_body,bili_glyph_keys,"普通页按键",0,286,cell,46,Action::Shortcuts);
}
void BiliBili::renderExtraHub() {
    const int cell=(_width-8)/2;
    constexpr ExtraKind kinds[]={ExtraKind::Weekly,ExtraKind::MustWatch,ExtraKind::CategoryRanking,ExtraKind::Dynamics,
                                 ExtraKind::LiveRecommended,ExtraKind::LiveFollowing,ExtraKind::NotificationReply};
    for(unsigned i=0;i<sizeof(kinds)/sizeof(kinds[0]);++i) {
        const char *name=kinds[i]==ExtraKind::NotificationReply?"消息中心":extraTitle(kinds[i]);
        button(_body,name,(cell+8)*(i%2),i/2*60,cell,50,Action::ExtraOpen,static_cast<int>(kinds[i]));
    }
    button(_body,"TF 离线",cell+8,180,cell,50,Action::OfflineOpen);
}
bool BiliBili::openExtra(ExtraKind kind,const char *reference,int variant) {
    const bool inGroup=_view==View::Extra&&((notificationKind(_extraKind)&&notificationKind(kind))||
         (liveListKind(_extraKind)&&liveListKind(kind))||(_extraKind==ExtraKind::CategoryRanking&&kind==_extraKind));
    if(!inGroup&&!open(View::Extra,true)) return false;
    _extraKind=kind; _extraVariant=variant; _page=1;
    copyText(_extraRef,sizeof(_extraRef),reference);
    refresh(); _rebuild=true;
    return true;
}
bool BiliBili::extraCurrent() const {
    return _model&&_model->extra_kind==_extraKind&&_model->extra_page==static_cast<unsigned>(_page)&&
        _model->extra_variant==static_cast<unsigned>(_extraVariant)&&!strcmp(_model->extra_ref,_extraRef)&&
        !strcmp(_model->extra_query,_extraQuery);
}
const char *BiliBili::extraCover(unsigned index) const {
    if(_view==View::ExtraImage) return index==0?_extraImage:"";
    return extraCurrent()&&index<_model->extra_count?_model->extra_items[index].cover:"";
}
void BiliBili::renderExtras() {
    const auto &m=*_model;
    const int cell=(_width-8)/2;
    int y=0;
    if(notificationKind(_extraKind)) {
        constexpr ExtraKind kinds[]={ExtraKind::NotificationReply,ExtraKind::NotificationMention,
                                     ExtraKind::NotificationLike,ExtraKind::NotificationSystem};
        const int width=(_width-18)/4;
        for(int i=0;i<4;++i) button(_body,extraTitle(kinds[i]),i*(width+6),0,width,44,
                                    Action::ExtraOpen,static_cast<int>(kinds[i]),_extraKind==kinds[i]);
        y+=54;
    } else if(liveListKind(_extraKind)) {
        button(_body,"推荐",0,0,cell,44,Action::ExtraOpen,static_cast<int>(ExtraKind::LiveRecommended),_extraKind==ExtraKind::LiveRecommended);
        button(_body,"关注",cell+8,0,cell,44,Action::ExtraOpen,static_cast<int>(ExtraKind::LiveFollowing),_extraKind==ExtraKind::LiveFollowing);
        y+=54;
    } else if(_extraKind==ExtraKind::CategoryRanking) {
        const int width=(_width-16)/3;
        const int ids[]={1,3,4,36,95,160};
        const char *names[]={"动画","音乐","游戏","知识","科技","生活"};
        for(int i=0;i<6;++i) button(_body,names[i],(width+8)*(i%3),i/3*50,width,44,Action::ExtraRelated,ids[i],_extraVariant==ids[i]);
        y+=102;
    } else if(_extraKind==ExtraKind::Dynamics&&(m.interactions&bili::interactionBit(Interaction::DynamicPost))) {
        button(_body,"发布动态",0,y,_width,44,Action::ActivityCompose,0,true); y+=54;
    }
    if(!extraCurrent()) { label(_body,"点刷新加载此页",0,y+12,_width); return; }
    const bool detail=_extraKind==ExtraKind::DynamicDetail||_extraKind==ExtraKind::Article||
                      _extraKind==ExtraKind::SeriesDetail||_extraKind==ExtraKind::LiveRoom;
    if(detail&&m.extra_count) {
        const auto &item=m.extra_items[0];
        auto *title=label(_body,item.title,0,y+4,_width,&hosino_font_20);
        lv_label_set_long_mode(title,LV_LABEL_LONG_MODE_WRAP);
        lv_obj_update_layout(title); y+=lv_obj_get_height(title)+12;
        if(item.author[0]) {
            label(_body,item.author,0,y,_width,&hosino_font_14); y+=28;
        }
        if(_extraKind==ExtraKind::LiveRoom) {
            label(_body,item.active?"直播中":"当前未开播",0,y,_width); y+=38;
            if(item.active&&m.live_playback) {
                button(_body,"播放直播",0,y,_width,48,Action::ExtraPlayLive,0,true); y+=56;
            }
            button(_body,"扫码打开直播间",0,y,_width,48,Action::ExtraRelated,1); y+=56;
        }
        if(m.extra_document[0]) {
            if(_extraKind==ExtraKind::Article) { label(_body,"专栏摘要",0,y,_width,&hosino_font_14); y+=26; }
            auto *body=label(_body,m.extra_document,0,y,_width);
            lv_label_set_long_mode(body,LV_LABEL_LONG_MODE_WRAP);
            lv_obj_update_layout(body); y+=lv_obj_get_height(body)+12;
        }
        unsigned imageCount=0;
        const int imageWidth=(_width-18)/4;
        for(unsigned i=0;i<4;++i) if(trustedPicture(m.extra_images[i])) {
            char name[24]; snprintf(name,sizeof(name),"图片 %u",i+1);
            button(_body,name,imageCount++*(imageWidth+6),y,imageWidth,42,Action::ExtraImage,i);
        }
        if(imageCount) y+=54;
        if(_extraKind==ExtraKind::Article||_extraKind==ExtraKind::SeriesDetail) {
            button(_body,"扫码打开原页",0,y,_width,44,Action::ExtraRelated,1); y+=52;
        }
        if(_extraKind==ExtraKind::DynamicDetail) {
            if(item.bvid[0]) { button(_body,"关联视频",0,y,_width,44,Action::ExtraRelated,2); y+=52; }
            if(item.article_id) { button(_body,"阅读专栏",0,y,_width,44,Action::ExtraRelated,3); y+=52; }
            if(m.extra_original[0]) { button(_body,"查看原动态",0,y,_width,44,Action::ExtraRelated,4); y+=52; }
            if(item.mid) { button(_body,"作者空间",0,y,_width,44,Action::ExtraRelated,5); y+=52; }
            const auto like=item.active?Interaction::DynamicUnlike:Interaction::DynamicLike;
            if(m.interactions&bili::interactionBit(like)) {
                button(_body,interactionTitle(like),0,y,cell,44,Action::InteractionAsk,static_cast<int>(like));
            }
            if(m.interactions&bili::interactionBit(Interaction::DynamicRepost))
                button(_body,"转发动态",cell+8,y,cell,44,Action::ActivityCompose,1);
        }
        if(_extraKind!=ExtraKind::SeriesDetail) return;
    }
    if(!m.extra_count) { label(_body,"暂无内容",0,y+12,_width); y+=45; }
    for(unsigned i=detail?1U:0U;i<m.extra_count;++i) {
        const auto &item=m.extra_items[i];
        const bool cover=item.cover[0];
        const int height=cover?BILI_COVER_ROW_HEIGHT:92;
        auto *card=button(_body,item.title[0]?item.title:item.text,0,y,_width,height,Action::ExtraSelect,i);
        auto *name=lv_obj_get_child(card,0);
        if(cover) {
            _coverCards[i]=card;
            bili_cover_row_widgets(card,name,_width,&_placeholder,&_coverCanvases[i],&_coverHints[i]);
        } else {
            lv_obj_set_align(name,LV_ALIGN_TOP_LEFT); lv_obj_set_pos(name,5,4);
            lv_obj_set_style_text_align(name,LV_TEXT_ALIGN_LEFT,0);
        }
        const int x=cover?148:8;
        auto *excerpt=label(card,item.text[0]?item.text:item.author,x,cover?58:36,_width-x-12,&hosino_font_14);
        lv_obj_set_height(excerpt,cover?24:40);
        lv_label_set_long_mode(excerpt,LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_style_text_color(excerpt,lv_color_hex(_palette.muted),0);
        lv_obj_remove_flag(excerpt,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
        y+=height+8;
    }
    if(!detail&&_extraKind!=ExtraKind::Suggestions) pageControls(y);
}
void BiliBili::renderExtraImage() {
    if(!trustedPicture(_extraImage)) { label(_body,"这张图片暂时无法打开",0,12,_width); return; }
    const int cell=(_width-8)/2;
    const int y=BILI_COVER_HEIGHT*_imageZoom+25;
    _coverCards[0]=_body;
    _coverHints[0]=label(_body,"正在读取预览…",0,20,_width);
    auto *canvas=lv_canvas_create(_body);
    _coverCanvases[0]=canvas;
    lv_obj_remove_flag(canvas,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
    bili_cover_canvas_set(canvas,nullptr,&_placeholder);
    lv_obj_set_size(canvas,BILI_COVER_WIDTH,BILI_COVER_HEIGHT);
    lv_image_set_pivot(canvas,BILI_COVER_WIDTH/2,BILI_COVER_HEIGHT/2);
    lv_image_set_scale(canvas,_imageZoom*256);
    lv_obj_align(canvas,LV_ALIGN_TOP_MID,0,8+(BILI_COVER_HEIGHT*(_imageZoom-1))/2);
    button(_body,_imageZoom==3?"缩小预览":"放大预览",0,y,cell,44,Action::ExtraZoom);
    button(_body,"扫码看原图",cell+8,y,cell,44,Action::ExtraRelated,1);
}
void BiliBili::renderOffline() {
    const auto &m=*_model;
    if(_view==View::OfflineProgress) {
        auto *name=label(_body,_offlineTitle,0,8,_width,&hosino_font_20);
        lv_label_set_long_mode(name,LV_LABEL_LONG_MODE_DOTS);
        char progress[148]{};
        if(m.offline_state==bili::OfflineState::Preparing)
            snprintf(progress,sizeof(progress),"服务器转码 %u / %u 秒",static_cast<unsigned>(m.offline_progress_seconds),
                     static_cast<unsigned>(m.offline_duration_seconds));
        else if(m.offline_state==bili::OfflineState::Transferring) snprintf(progress,sizeof(progress),"下载到 TF 卡 %.1f / %.1f MiB",m.offline_written/1048576.0,m.offline_total/1048576.0);
        else if(m.offline_state==bili::OfflineState::Saved) copyText(progress,sizeof(progress),"已离线保存");
        else if(m.offline_state==bili::OfflineState::Cancelled) copyText(progress,sizeof(progress),"已取消");
        else if(m.offline_state==bili::OfflineState::Failed) copyText(progress,sizeof(progress),m.error[0]?m.error:"离线下载未完成");
        else copyText(progress,sizeof(progress),"等待开始…");
        auto *state=label(_body,progress,0,48,_width);
        lv_label_set_long_mode(state,LV_LABEL_LONG_MODE_WRAP);
        const bool active=m.offline_state==bili::OfflineState::Preparing||m.offline_state==bili::OfflineState::Transferring;
        if(active) button(_body,"取消下载",0,106,_width,48,Action::OfflineCancel);
        else button(_body,"打开离线库",0,106,_width,48,Action::OfflineOpen);
        return;
    }
    if(_view==View::OfflineItem) {
        auto *name=label(_body,_offlineTitle,0,8,_width,&hosino_font_20);
        lv_label_set_long_mode(name,LV_LABEL_LONG_MODE_WRAP);
        lv_obj_update_layout(name);
        int y=lv_obj_get_height(name)+25;
        if(auto cover=_worker?_worker->copyOfflineCover(_offlineBvid,_offlineCid):nullptr) {
            auto *canvas=lv_canvas_create(_body);
            _coverCanvases[0]=canvas; _coverImages[0]=cover;
            lv_obj_set_pos(canvas,(_width-BILI_COVER_WIDTH)/2,y);
            lv_obj_remove_flag(canvas,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
            bili_cover_canvas_set(canvas,cover->pixels,&_placeholder);
            y+=BILI_COVER_HEIGHT+12;
        }
        button(_body,"离线播放",0,y,_width,50,Action::OfflinePlay,0,true);
        button(_body,_offlineDeleteArmed?"确认删除文件":"删除离线文件",0,y+64,_width,48,Action::OfflineRemove);
        return;
    }
    if(m.offline_page!=static_cast<unsigned>(_page)) { label(_body,"请检查 TF 卡后点刷新",0,12,_width); return; }
    if(!m.offline_count) label(_body,"暂无离线视频",0,12,_width);
    for(unsigned i=0;i<m.offline_count;++i)
        button(_body,m.offline_items[i].title,0,i*56,_width,49,Action::OfflineSelect,i);
    pageControls(m.offline_count?m.offline_count*56:56);
}
void BiliBili::renderWearMenu(bool settings) {
    using Prefs=bili::BiliSmallScreenPrefs;
    int y=0;
    if(settings) {
        char line[64];
        snprintf(line,sizeof(line),"主题 · %s",Prefs::themeCaption(_smallScreen.theme()));
        button(_body,line,0,y,_width,46,Action::WearTheme); y+=54;
        snprintf(line,sizeof(line),"默认打开 · %s",Prefs::landingCaption(_smallScreen.landing()));
        button(_body,line,0,y,_width,46,Action::WearLanding); y+=54;
        button(_body,"保存小屏设置",0,y,_width,48,Action::WearSave,0,true); y+=58;
        label(_body,"菜单顺序",0,y+8,_width); y+=44;
    }
    for(unsigned i=0;i<Prefs::MenuCount;++i) {
        const auto item=_smallScreen.menuAt(i);
        if(settings) {
            label(_body,Prefs::menuCaption(item),10,y+11,_width-110);
            if(i) button(_body,"上移",_width-84,y,84,40,Action::WearMenuMove,i);
        } else button(_body,Prefs::menuCaption(item),0,y,_width,46,Action::WearMenuPick,static_cast<int>(item));
        y+=settings?44:54;
    }
    if(!settings) button(_body,"小屏设置",0,y,_width,46,Action::WearSettings);
}
void BiliBili::updateSpeech() {
    if(!_speechLabel||!_edit) return;
    const auto state=_speech.poll();
    using State=BiliSpeech::State;
    const char *caption=state==State::Recording?"结束录音":state==State::Recognizing?"识别中…":state==State::Ready?"待填入":
                        state==State::Connecting||state==State::Preparing?"准备语音…":"语音输入";
    updateText(_speechLabel,caption);
    if(state==State::Error&&strcmp(_noticeText,_speech.message())) showNotice(_speech.message());
    if(state==State::Ready) {
        char text[385]{};
        const char *draft=lv_textarea_get_text(_edit);
        const size_t limit=(_view==View::CommentComposer||_view==View::ActivityComposer)?sizeof(_commentDraft):sizeof(_query);
        const size_t used=strlen(draft);
        if(used>=limit||!_speech.take(text,limit-used)) {
            constexpr char notice[]="语音已识别，请缩短原文字以便填入";
            if(strcmp(_noticeText,notice)) showNotice(notice);
            return;
        }
        lv_textarea_set_cursor_pos(_edit,LV_TEXTAREA_CURSOR_LAST);
        lv_textarea_add_text(_edit,text);
        showNotice("识别文字已填入，可继续编辑");
    }
}
void BiliBili::confirmInteraction(Interaction interaction,const char *bvid,const char *reference) {
    if(!_model||!(_model->interactions&bili::interactionBit(interaction))||_interactionSerial) return;
    const bool same=_interaction==interaction&&!strcmp(_interactionBvid,bvid?bvid:"")&&!strcmp(_interactionRef,reference?reference:"");
    if(!open(View::InteractionConfirm)) return;
    _interaction=interaction;
    copyText(_interactionBvid,sizeof(_interactionBvid),bvid);
    copyText(_interactionRef,sizeof(_interactionRef),reference);
    if(!same) _interactionUnverified=false;
}
void BiliBili::renderShortcuts() {
    const int cell=(_width-12)/2;
    constexpr hosino_button_id_t order[]={HOSINO_BUTTON_BOOT,HOSINO_BUTTON_POWER,HOSINO_BUTTON_USER};
    for(int i=0;i<3;++i) {
        const auto id=order[i];
        label(_body,bili::BiliKeyShortcuts::buttonCaption(id),0,i*64+15,cell);
        button(_body,bili::BiliKeyShortcuts::caption(_shortcuts.action(id)),cell+12,i*64,cell,50,Action::MapKey,static_cast<int>(id));
    }
    button(_body,"恢复默认",0,198,cell,48,Action::ResetKeys);
    button(_body,"保存快捷键",cell+12,198,cell,48,Action::SaveKeys,0,true);
    label(_body,"播放页固定按键",0,260,_width);
    label(_body,"左键 视频信息   中键 暂停／继续   右键 播放菜单",0,292,_width);
}
void BiliBili::renderKeyActions() {
    using Key=bili::BiliKeyAction;
    const Key actions[]={Key::Back,Key::PlayPause,Key::QuickMenu,Key::Search,Key::Disabled};
    int y=0;
    for(Key value:actions) {
        button(_body,bili::BiliKeyShortcuts::caption(value),0,y,_width,48,Action::SetKey,static_cast<int>(value),value==_shortcuts.action(_editingKey));
        y+=54;
    }
}
void BiliBili::renderSearchStart() {
    const int cell=(_width-8)/2;
    button(_body,"输入关键词 / BV",0,0,cell,54,Action::SearchInput,0,true);
    button(_body,"热搜榜",cell+8,0,cell,54,Action::HotSearch);
    button(_body,"搜索 UP 主",0,64,cell,48,Action::ExtraSearch,static_cast<int>(ExtraKind::Creators));
    button(_body,"搜索番剧",cell+8,64,cell,48,Action::ExtraSearch,static_cast<int>(ExtraKind::Series));
    if(!_watchPrefs||!_watchPrefs->searchCount()) return;
    label(_body,"最近搜索",0,130,_width-90);
    button(_body,"清除",_width-86,124,86,36,Action::ClearSearchHistory);
    for(unsigned i=0;i<_watchPrefs->searchCount();++i)
        button(_body,_watchPrefs->searchAt(i),0,170+i*52,_width,44,Action::RecentSearch,i);
}
void BiliBili::renderCatalog(bool schedule) {
    const auto &m=*_model;
    if(!m.catalog_count) { label(_body,schedule?"暂无更新排期":"暂无热搜",0,14,_width); return; }
    for(unsigned i=0;i<m.catalog_count;++i) {
        const auto &item=m.catalog[i];
        const int height=schedule?72:49;
        auto *card=button(_body,item.title,0,i*(height+6),_width,height,schedule?Action::SeasonShare:Action::CatalogSearch,i);
        if(!schedule) continue;
        auto *title=lv_obj_get_child(card,0);
        lv_obj_set_align(title,LV_ALIGN_TOP_LEFT); lv_obj_set_pos(title,4,3);
        lv_obj_set_style_text_align(title,LV_TEXT_ALIGN_LEFT,0);
        char detail[160];
        snprintf(detail,sizeof(detail),"%s %s · %s%s",item.airdate,item.airtime,item.detail,item.published?" · 已更新":"");
        auto *info=label(card,detail,4,35,_width-20,&hosino_font_14);
        lv_label_set_long_mode(info,LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_style_text_color(info,lv_color_hex(_palette.muted),0);
    }
}
void BiliBili::renderLocalHistory() {
    if(!_watchPrefs||!_watchPrefs->bookmarkCount()) { label(_body,"暂无本机观看进度",0,12,_width); return; }
    for(unsigned i=0;i<_watchPrefs->bookmarkCount();++i) {
        const auto *bookmark=_watchPrefs->bookmarkAt(i);
        if(!bookmark) continue;
        char title[144];
        snprintf(title,sizeof(title),"%u:%02u · %s",static_cast<unsigned>(bookmark->seconds/60),
                 static_cast<unsigned>(bookmark->seconds%60),bookmark->title[0]?bookmark->title:bookmark->bvid);
        button(_body,title,0,i*55,_width,48,Action::LocalSelect,i);
    }
}
void BiliBili::recordProgress(bool finished) {
    if(!_watchPrefs||!_model) return;
    const auto &m=*_model;
    if(m.media_source!=bili::MediaSource::Video) return;
    if(!_detailBvid[0]||strcmp(_detailBvid,m.selected.bvid)||!m.selected.cid||!std::isfinite(m.position)) return;
    const bool ended=finished||m.media_state==HOSINO_MEDIA_FINISHED;
    if(!ended&&((!m.playing&&!m.paused)||m.position<5||m.position>86400)) return;
    (void)_watchPrefs->rememberPlayback(m.selected.bvid,m.selected.cid,
                                       ended?0:static_cast<uint32_t>(m.position),m.selected.title);
}
void BiliBili::playFollowingPart() {
    const auto &m=*_model;
    if(m.media_source!=bili::MediaSource::Video) return;
    for(unsigned i=0;i+1<m.part_count;++i) {
        if(m.parts[i].cid!=m.selected.cid||!m.parts[i+1].cid) continue;
        bili::Command next; next.op=bili::Op::Play; next.cid=m.parts[i+1].cid;
        copyText(next.bvid,sizeof(next.bvid),m.selected.bvid);
        if(send(next)) showNotice("正在播放下一分P");
        break;
    }
}
void BiliBili::renderComments() {
    const auto &m=*_model;
    const bool thread=_view==View::CommentThread;
    int y=0;
    if(thread) {
        char author[104]; snprintf(author,sizeof(author),"楼主 · %s",_threadAuthor);
        auto *name=label(_body,author,0,4,_width,&hosino_font_20);
        lv_label_set_long_mode(name,LV_LABEL_LONG_MODE_DOTS);
        auto *message=label(_body,_threadMessage,0,35,_width);
        lv_label_set_long_mode(message,LV_LABEL_LONG_MODE_WRAP);
        lv_obj_update_layout(message);
        y=lv_obj_get_height(message)+50;
    } else if(m.watch_extras) {
        const int cell=(_width-8)/2;
        button(_body,"热门评论",0,y,cell,40,Action::CommentSort,0,!_commentSort);
        button(_body,"最新评论",cell+8,y,cell,40,Action::CommentSort,1,_commentSort);
        y+=50;
    }
    if(m.comment_publish) {
        button(_body,thread?"回复楼主":"发表评论",0,y,_width,46,Action::ComposeComment,0,true);
        y+=56;
    }
    if(!commentPageCurrent()) { label(_body,"点刷新加载评论",0,y+12,_width); return; }
    for(unsigned i=0;i<m.comment_count;++i) {
        const auto &comment=m.comments[i];
        auto *card=lv_obj_create(_body);
        lv_obj_remove_style_all(card); lv_obj_set_pos(card,0,y);
        lv_obj_set_size(card,_width,LV_SIZE_CONTENT);
        lv_obj_set_style_bg_color(card,lv_color_hex(_palette.surface),0);
        lv_obj_set_style_bg_opa(card,LV_OPA_COVER,0);
        lv_obj_set_style_radius(card,12,0);
        lv_obj_set_style_pad_bottom(card,10,0);
        lv_obj_remove_flag(card,LV_OBJ_FLAG_SCROLLABLE|LV_OBJ_FLAG_CLICKABLE);
        auto *author=label(card,comment.author,12,8,_width-136,&hosino_font_14);
        lv_label_set_long_mode(author,LV_LABEL_LONG_MODE_DOTS);
        char counts[56]; snprintf(counts,sizeof(counts),"%u 赞 · %u 回复",comment.likes,comment.replies);
        auto *meta=label(card,counts,_width-126,8,114,&hosino_font_14);
        lv_obj_set_style_text_color(meta,lv_color_hex(_palette.muted),0);
        lv_obj_set_style_text_align(meta,LV_TEXT_ALIGN_RIGHT,0);
        auto *message=label(card,comment.message,12,34,_width-24);
        lv_label_set_long_mode(message,LV_LABEL_LONG_MODE_WRAP);
        lv_obj_update_layout(message);
        int bottom=lv_obj_get_height(message)+42;
        int imageCount=0;
        const int width=(_width-42)/4;
        for(unsigned j=0;j<4;++j) if(trustedPicture(comment.images[j])) {
            char name[24]; snprintf(name,sizeof(name),"图片 %u",j+1);
            button(card,name,12+imageCount++*(width+6),bottom,width,32,Action::ExtraImage,16+i*4+j);
        }
        if(imageCount) bottom+=39;
        if(comment.id[0]&&(!thread||m.comment_publish)&&(comment.replies||m.comment_publish)) {
            char entry[64]="回复";
            if(!thread) {
                if(comment.replies) snprintf(entry,sizeof(entry),"查看 %u 条回复",comment.replies);
                else copyText(entry,sizeof(entry),"查看与回复");
            }
            button(card,entry,12,bottom,152,38,
                   thread?Action::ReplyToComment:Action::OpenCommentThread,i);
        }
        lv_obj_update_layout(card);
        y+=lv_obj_get_height(card)+8;
    }
    if(!m.comment_count) { label(_body,thread?"暂无回复":"暂无评论",0,y+12,_width); y+=48; }
    pageControls(y);
}
bool BiliBili::commentPageCurrent() const {
    if(!_model||!_detailBvid[0]||(_view!=View::Comments&&_view!=View::CommentThread)) return false;
    return _model->comments_page==static_cast<unsigned>(_page)&&!strcmp(_model->comments_bvid,_detailBvid)&&
           !strcmp(_model->comments_root,_view==View::CommentThread?_threadRoot:"")&&
           (_view!=View::Comments||_model->comment_sort==_commentSort);
}
void BiliBili::openCommentComposer(const char *root,const char *parent,const char *author) {
    if(!_model||!_model->comment_publish||_commentSerial) return;
    const bool same=!strcmp(_draftBvid,_detailBvid)&&!strcmp(_draftRoot,root)&&!strcmp(_draftParent,parent);
    if(!open(View::CommentComposer)) return;
    if(!same) { _commentDraft[0]=0; _commentUnverified=false; }
    copyText(_draftBvid,sizeof(_draftBvid),_detailBvid);
    copyText(_draftRoot,sizeof(_draftRoot),root);
    copyText(_draftParent,sizeof(_draftParent),parent);
    copyText(_draftAuthor,sizeof(_draftAuthor),author);
}
const lv_font_t *BiliBili::danmakuFont() const {
    if(_danmakuStyle.size==0) return withFallback(&hosino_font_14);
    if(_danmakuStyle.size==2) return withFallback(&hosino_font_20);
    return bodyFont();
}
void BiliBili::renderDanmakuOptions() {
    const char *sizes[]={"小","中","大"};
    const char *contrasts[]={"淡","适中","清晰"};
    const char *speeds[]={"慢","标准","快"};
    char settings[4][50];
    snprintf(settings[0],sizeof(settings[0]),"密度 · %u 行",static_cast<unsigned>(_danmakuStyle.lanes));
    snprintf(settings[1],sizeof(settings[1]),"字号 · %s",sizes[_danmakuStyle.size]);
    snprintf(settings[2],sizeof(settings[2]),"透明度 · %s",contrasts[_danmakuStyle.contrast]);
    snprintf(settings[3],sizeof(settings[3]),"滚动 · %s",speeds[_danmakuStyle.speed]);
    auto *sample=label(_body,"弹幕预览",12,12,_width-24,danmakuFont());
    const lv_opa_t opacity[]={LV_OPA_60,LV_OPA_80,LV_OPA_COVER};
    lv_obj_set_style_text_opa(sample,opacity[_danmakuStyle.contrast],0);
    const int cell=(_width-8)/2;
    for(int i=0;i<4;++i) button(_body,settings[i],(cell+8)*(i%2),60+(i/2)*58,cell,48,Action::DanmakuStyle,i);
    button(_body,"保存样式",0,180,_width,48,Action::SaveDanmakuStyle,0,true);
}
int BiliBili::playerPictureHeight() const {
    // The menu, level HUD and progress preview share the same fixed strip.
    // Showing them never changes the decoder or the current picture size.
    return std::max(1,_height-68);
}
const char *BiliBili::scaleCaption() const {
    if(_videoScale==HOSINO_VIDEO_FIT) return "缩放·适应";
    if(_videoScale==HOSINO_VIDEO_FILL) return "缩放·填充";
    return "缩放·原寸";
}
void BiliBili::renderPlayer() {
    lv_obj_remove_flag(_body,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(_body,LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    lv_obj_set_style_bg_color(_body,lv_color_black(),0);
    lv_obj_set_style_bg_opa(_body,LV_OPA_COVER,0);
    _canvas=lv_canvas_create(_body);
    lv_canvas_set_buffer(_canvas,&_placeholder,1,1,LV_COLOR_FORMAT_RGB565);
    lv_obj_center(_canvas);
    lv_obj_remove_flag(_canvas,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);

    // Labels are clipped by the playback area. The full-area touch target
    // sits above them and below the controls, even while the controls are hidden.
    const lv_opa_t opacity[]={LV_OPA_60,LV_OPA_80,LV_OPA_COVER};
    for(unsigned i=0;i<_danmakuStyle.lanes;++i) {
        auto &lane=_danmakuLanes[i];
        lane.label=label(_body,"",0,0,LV_SIZE_CONTENT,danmakuFont());
        lv_obj_set_style_text_opa(lane.label,opacity[_danmakuStyle.contrast],0);
        lv_obj_set_style_bg_color(lane.label,lv_color_black(),0);
        lv_obj_set_style_bg_opa(lane.label,LV_OPA_60,0);
        lv_obj_set_style_radius(lane.label,5,0);
        lv_obj_set_style_pad_hor(lane.label,5,0);
        lv_label_set_long_mode(lane.label,LV_LABEL_LONG_MODE_DOTS);
        lv_obj_remove_flag(lane.label,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(lane.label,LV_OBJ_FLAG_HIDDEN);
    }
    auto *touch=lv_obj_create(_body);
    lv_obj_remove_style_all(touch);
    lv_obj_set_size(touch,lv_pct(100),lv_pct(100));
    lv_obj_remove_flag(touch,LV_OBJ_FLAG_SCROLLABLE|LV_OBJ_FLAG_SCROLL_CHAIN|LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_flag(touch,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_PRESS_LOCK);
    for(const auto code:{LV_EVENT_PRESSED,LV_EVENT_PRESSING,LV_EVENT_RELEASED,LV_EVENT_PRESS_LOST})
        lv_obj_add_event_cb(touch,playerTouch,code,this);

    _levelHud=lv_obj_create(_root);
    lv_obj_remove_style_all(_levelHud);
    lv_obj_set_size(_levelHud,148,26);
    lv_obj_set_pos(_levelHud,(_playerWidth-_width)/2,playerPictureHeight());
    lv_obj_set_style_bg_color(_levelHud,lv_color_hex(_palette.surface),0);
    lv_obj_set_style_bg_opa(_levelHud,LV_OPA_90,0);
    lv_obj_set_style_radius(_levelHud,14,0);
    lv_obj_remove_flag(_levelHud,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
    _levelText=label(_levelHud,"",0,0,148,&hosino_font_14);
    lv_obj_set_style_text_align(_levelText,LV_TEXT_ALIGN_CENTER,0);
    _levelBar=lv_bar_create(_levelHud);
    lv_obj_set_size(_levelBar,116,3);
    lv_obj_align(_levelBar,LV_ALIGN_BOTTOM_MID,0,-1);
    lv_bar_set_range(_levelBar,0,100);
    lv_obj_set_style_bg_color(_levelBar,lv_color_hex(_palette.accent),LV_PART_INDICATOR);
    lv_obj_remove_flag(_levelBar,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(_levelHud,LV_OBJ_FLAG_HIDDEN);

    _playerControls=lv_obj_create(_root);
    lv_obj_remove_style_all(_playerControls);
    lv_obj_remove_flag(_playerControls,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(_playerControls,_width,_height-playerPictureHeight());
    lv_obj_set_pos(_playerControls,(_playerWidth-_width)/2,playerPictureHeight());
    lv_obj_set_style_bg_color(_playerControls,lv_color_hex(_palette.background),0);
    lv_obj_set_style_bg_opa(_playerControls,LV_OPA_90,0);
    lv_obj_set_style_radius(_playerControls,14,0);
    _progress=lv_slider_create(_playerControls);
    lv_obj_set_pos(_progress,12,12);
    lv_obj_set_size(_progress,128,6);
    lv_obj_set_ext_click_area(_progress,9);
    lv_obj_set_style_bg_color(_progress,lv_color_hex(_palette.accent),LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(_progress,lv_color_hex(_palette.accent),LV_PART_KNOB);
    lv_slider_set_range(_progress,0,1000);
    lv_obj_set_user_data(_progress,reinterpret_cast<void *>(static_cast<uintptr_t>(Action::Seek)<<16));
    lv_obj_add_event_cb(_progress,event,LV_EVENT_RELEASED,this);
    _time=label(_playerControls,"正在准备播放…",155,4,_width-162,&hosino_font_14);
    lv_label_set_long_mode(_time,LV_LABEL_LONG_MODE_DOTS);
    constexpr int Gap=3;
    constexpr int Count=6;
    // Leave the scale button enough space for its mode in Chinese.
    const int room=_width-Gap*(Count-1);
    const int units[Count]={50,57,92,51,70,69};
    constexpr int Total=50+57+92+51+70+69;
    const char *titles[Count]={"返回","暂停",scaleCaption(),"旋转","弹幕关","画质"};
    const Action actions[Count]={Action::Back,Action::Pause,Action::Fit,Action::Rotate,Action::Danmaku,Action::Options};
    lv_obj_t **labels[Count]={nullptr,&_playLabel,&_fitLabel,&_rotationLabel,&_danmakuLabel,&_qualityLabel};
    int used=0;
    for(int i=0;i<Count;++i) {
        const int x=room*used/Total;
        used+=units[i];
        const int width=room*used/Total-x;
        auto *item=button(_playerControls,titles[i],x+Gap*i,28,width,40,actions[i],0,i==1);
        if(labels[i]) *labels[i]=lv_obj_get_child(item,0);
    }
    lv_obj_move_to_index(_levelHud,-1);
    if(_rotation) {
        char text[20]; snprintf(text,sizeof(text),"%d°",_rotation*90); updateText(_rotationLabel,text);
    }
    _chromeUntil=lv_tick_get()+PlayerMenuMs;
}
void BiliBili::schedulePendingFrame() {
    auto *app=_instance;
    if(app && app->_foreground && app->_timer && app->_view==View::Player &&
       app->_presentedView==View::Player && app->_worker && app->_model &&
       app->_playbackSerial && app->_model->playback_serial==app->_playbackSerial &&
       app->_worker->pending.load(std::memory_order_relaxed)>=0) lv_timer_ready(app->_timer);
}
void BiliBili::presentPendingFrame() {
    if(!_worker||!_model||!_canvas||_presentedView!=View::Player) return;
    if(!_playbackSerial||_model->playback_serial!=_playbackSerial||xSemaphoreTake(_worker->mutex,0)!=pdTRUE) return;
    const int index=_worker->pending;
    if(index<0) {
        xSemaphoreGive(_worker->mutex);
        return;
    }
    // Only the GUI changes displayed. The decoder may now fill the other slot
    // while the GUI presents this one. No LVGL refresh can interleave here.
    _worker->displayed=index; _worker->pending=-1;
    _sourcePixels=_worker->pixels[index];
    _sourceWidth=_worker->width[index];
    _sourceHeight=_worker->height[index];
    xSemaphoreGive(_worker->mutex);
    presentCurrentFrame(false);
}
void BiliBili::playerUi() {
    if(!_worker||!_model||!_canvas||_presentedView!=View::Player) return;
    const uint32_t now=lv_tick_get();
    const auto &m=*_model;
    const bool current=_playbackSerial&&m.playback_serial==_playbackSerial;
    const bool live=m.media_source==bili::MediaSource::Live;
    const bool failed=current&&m.media_state==HOSINO_MEDIA_ERROR;
    const bool ended=current&&m.media_state==HOSINO_MEDIA_FINISHED;
    const bool dragging=_progress&&lv_slider_is_dragged(_progress);
    const double position=dragging?m.duration*lv_slider_get_value(_progress)/1000.0:
                          _seekPreview?_seekPreviewPosition:_seekTarget>=0?_seekTarget:m.position;
    if(_playerNoticeUntil&&!reached(now,_playerNoticeUntil)&&_noticeText[0]) updateText(_time,_noticeText);
    else if(!current) updateText(_time,"正在准备播放…");
    else if(failed) updateText(_time,m.error[0]?m.error:"播放失败，请重试");
    else if(_time&&live) updateText(_time,m.paused?"直播 · 已暂停":m.playing?"直播中":"正在连接直播…");
    else if(_time) {
        const int p=static_cast<int>(position),d=static_cast<int>(m.duration);
        const char *note=_seekTarget>=0?" · 正在跳转":m.danmaku_status==bili::DanmakuStatus::Loading?" · 正在加载弹幕":
                         m.media_state==HOSINO_MEDIA_OPENING?" · 服务器准备中":"";
        char status[96]; snprintf(status,sizeof(status),"%d:%02d / %d:%02d%s",p/60,p%60,d/60,d%60,note);
        updateText(_time,status);
    }
    if(_progress) {
        if(!canSeek()) lv_obj_add_state(_progress,LV_STATE_DISABLED);
        else lv_obj_remove_state(_progress,LV_STATE_DISABLED);
    }
    if(current&&_progress&&m.duration>0&&!dragging) {
        lv_slider_set_value(_progress,std::clamp(static_cast<int>(1000*position/m.duration),0,1000),LV_ANIM_OFF);
    }
    updateText(_playLabel,!current?"准备中":failed?"重试":ended?"重播":m.paused?"继续":"暂停");
    updateText(_qualityLabel,live?"标清":m.media_source==bili::MediaSource::Offline?"离线":m.vod.profile?"清晰":"标清");
    if(_levelHud&&_playerGesture.phase!=HOSINO_GESTURE_ACTIVE&&reached(now,_levelUntil)) lv_obj_add_flag(_levelHud,LV_OBJ_FLAG_HIDDEN);
    updatePlayerMenu(now,current,failed||ended,presentationBusy(_body));
    if(current) updateDanmaku(now);
}
void BiliBili::updatePlayerMenu(uint32_t now,bool current,bool terminal,bool busy) {
    if(!_playerControls) return;
    if(terminal&&!_playerTerminal) {
        lv_obj_remove_flag(_playerControls,LV_OBJ_FLAG_HIDDEN);
        _chromeUntil=now+PlayerMenuMs;
        _playerTapPending=false;
    }
    _playerTerminal=terminal;
    if(_playerTapPending && now-_playerTapAt>=PlayerDoubleTapMs && !busy) togglePlayerMenu();
    if(busy) _chromeUntil=now+PlayerMenuMs;
    else if(current&&reached(now,_chromeUntil)) lv_obj_add_flag(_playerControls,LV_OBJ_FLAG_HIDDEN);
}
bool BiliBili::seekTo(double position) {
    if(!canSeek()||!std::isfinite(position)) return false;
    _seekTarget=std::clamp(position,0.0,std::max(0.0,_model->duration-0.1));
    _seekQueued=true;
    _seekChangedAt=lv_tick_get();
    _chromeUntil=_seekChangedAt+PlayerMenuMs;
    servicePlayerCommands();
    return true;
}
bool BiliBili::canSeek() const {
    if(!_model||!_playbackSerial||_model->playback_serial!=_playbackSerial) return false;
    const auto &m=*_model;
    return m.media_source!=bili::MediaSource::Live&&m.media_state!=HOSINO_MEDIA_ERROR&&
           (m.playing||m.paused||m.media_state==HOSINO_MEDIA_OPENING||m.media_state==HOSINO_MEDIA_FINISHED)&&
           std::isfinite(m.duration)&&m.duration>0&&std::isfinite(m.position);
}
void BiliBili::resetPlayerCommands(uint32_t playbackSerial) {
    _playbackSerial=playbackSerial;
    _playerTapPending=false;
    _seekSerial=_controlSerial=0;
    _seekTarget=-1;
    _seekQueued=_seekPreview=_toggleAfterSeek=false;
    hosino_player_gesture_cancel(&_playerGesture);
}
void BiliBili::servicePlayerCommands() {
    if(!_playbackSerial||!_model||!_worker||_model->playback_serial!=_playbackSerial) return;
    const auto &m=*_model;
    if(_controlSerial&&m.completed_serial>=_controlSerial) _controlSerial=0;
    if(m.media_state==HOSINO_MEDIA_ERROR) {
        _seekQueued=_seekPreview=_toggleAfterSeek=false;
        _seekSerial=0; _seekTarget=-1;
        return;
    }
    if(_seekSerial&&m.seek_serial==_seekSerial) {
        _seekSerial=0;
        if(!_seekQueued) _seekTarget=-1;
    }
    if(_seekSerial||_controlSerial||(!_seekQueued&&!_toggleAfterSeek)) return;
    // A playing VOD seek creates a new server encoder. Let a quick correction
    // replace the pending target before committing to the first encoder.
    constexpr uint32_t OnlineSeekSettleMs=300;
    if(_seekQueued && m.media_source==bili::MediaSource::Video && !m.paused &&
       lv_tick_elaps(_seekChangedAt)<OnlineSeekSettleMs) return;
    // Keep only the most recent drag. A full worker queue is retried on the
    // next UI tick. A tap on Continue waits for the new position to settle.
    bili::Command cmd;
    cmd.op=_seekQueued?bili::Op::Seek:bili::Op::Pause;
    cmd.playback_serial=_playbackSerial;
    cmd.position=_seekQueued?_seekTarget:0;
    cmd.serial=_nextSerial+1;
    if(!_worker->submit(cmd)) return;
    _nextSerial=cmd.serial;
    if(_seekQueued) {
        _seekSerial=cmd.serial;
        _seekQueued=false;
    } else {
        _controlSerial=cmd.serial;
        _toggleAfterSeek=false;
    }
}
bool BiliBili::scaleFitFrame(uint16_t &width,uint16_t &height) {
    hosino_video_rgb565_plan_t plan;
    if(_fitMemoryFailed || !hosino_video_rgb565_plan(_videoScale,width,height,
            _playerWidth,playerPictureHeight(),&plan) ||
            plan.scale_256<=256 || plan.scale_256>1024 || plan.width>HOSINO_VIDEO_RGB565_MAX_WIDTH) return false;
    const size_t stride=lv_draw_buf_width_to_stride(plan.width,LV_COLOR_FORMAT_RGB565);
    const size_t bytes=stride*plan.height;
    if(!_fitBuffer) _fitBuffer=static_cast<FitBuffer *>(
        heap_caps_calloc(1,sizeof(FitBuffer),MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT));
    if(_fitBuffer && bytes>_fitBuffer->capacity) {
        auto *next=static_cast<uint8_t *>(heap_caps_aligned_alloc(std::max(16,(int)LV_DRAW_BUF_ALIGN),
                                      bytes,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
        if(next) {
            if(_fitBuffer->pixels) {
                // LVGL may still reference the previous fit image.
                if(_framePresenter) _framePresenter(_canvas,nullptr);
                lv_canvas_set_buffer(_canvas,&_placeholder,1,1,LV_COLOR_FORMAT_RGB565);
                _canvasWidth=_canvasHeight=0;
                heap_caps_free(_fitBuffer->pixels);
            }
            _fitBuffer->pixels=next;
            _fitBuffer->capacity=bytes;
        }
    }
    if(!_fitBuffer || bytes>_fitBuffer->capacity) {
        _fitMemoryFailed=true;
        ESP_LOGW("bili_video","Fit buffer unavailable, using LVGL scale (%u bytes)",(unsigned)bytes);
        return false;
    }
    if(!hosino_video_rgb565_copy(&plan,_sourcePixels,(size_t)width*height*2,width*2U,
                                 _fitBuffer->pixels,bytes,stride,&_fitBuffer->rows)) return false;
    width=plan.width;
    height=plan.height;
    return true;
}

void BiliBili::presentCurrentFrame(bool refreshLayout) {
    if(!_canvas||!_sourcePixels||!_sourceWidth||!_sourceHeight) return;
    uint16_t bufferWidth=_sourceWidth,bufferHeight=_sourceHeight;
    const bool small=std::max(bufferWidth,bufferHeight)<=320 && std::min(bufferWidth,bufferHeight)<=180;
    const bool preScaled=!_rotation && _videoScale!=HOSINO_VIDEO_ORIGINAL &&
        (small||_videoScale==HOSINO_VIDEO_FILL) && scaleFitFrame(bufferWidth,bufferHeight);
    const bool sideways=_rotation%2;
    const int width=sideways?bufferHeight:bufferWidth;
    const int height=sideways?bufferWidth:bufferHeight;
    const int scale=preScaled?LV_SCALE_NONE:std::min<uint32_t>(1024,
        hosino_video_scale_256(_videoScale,width,height,_playerWidth,playerPictureHeight()));
    auto *pixels=preScaled?_fitBuffer->pixels:_sourcePixels;
    refreshLayout=refreshLayout||bufferWidth!=_canvasWidth||bufferHeight!=_canvasHeight;
    // LVGL and this presentation run on the GUI thread. The TE presenter copies
    // synchronously into its own snapshot and verifies that no overlay covers it.
    if(!refreshLayout && _framePresenter && _rotation==0 && scale==LV_SCALE_NONE &&
            width<=_playerWidth && height<=playerPictureHeight() && !_playerInfo &&
            std::none_of(std::begin(_danmakuLanes),std::end(_danmakuLanes),[](const auto &lane){return lane.active;}) &&
            _framePresenter(_canvas,pixels)) return;
    lv_canvas_set_buffer(_canvas,pixels,bufferWidth,bufferHeight,LV_COLOR_FORMAT_RGB565);
    if(refreshLayout) {
        _canvasWidth=bufferWidth; _canvasHeight=bufferHeight;
        _canvasTop=std::max(0,(playerPictureHeight()-height*scale/256)/2);
        lv_obj_set_size(_canvas,bufferWidth,bufferHeight);
        lv_image_set_pivot(_canvas,bufferWidth/2,bufferHeight/2);
        lv_image_set_rotation(_canvas,_rotation*900);
        lv_image_set_scale(_canvas,scale);
        lv_obj_center(_canvas);
        ESP_LOGI("bili_video","Canvas source=%ux%u buffer=%ux%u fit_copy=%d rotation=%u",
                 _sourceWidth,_sourceHeight,bufferWidth,bufferHeight,preScaled,(unsigned)_rotation*90);
    }
}
void BiliBili::applyPlayerLevel(uint32_t now) {
    if(_model&&_volumeSerial&&_model->completed_serial>=_volumeSerial&&_pendingVolume<0) {
        _requestedVolume=-1; _volumeSerial=0;
    }
    if((_pendingBrightness<0&&_pendingVolume<0)||!reached(now,_levelNext)) return;
    _levelNext=now+150;
    if(_pendingBrightness>=0) {
        if(_pendingBrightness!=_lastBrightness) {
            const esp_err_t result=bsp_display_brightness_set(_pendingBrightness);
            if(result==ESP_OK) _lastBrightness=_pendingBrightness;
            ESP_LOGI("bili_controls","BRIGHTNESS value=%d result=0x%x",_pendingBrightness,static_cast<unsigned>(result));
        }
        _pendingBrightness=-1;
    }
    if(_pendingVolume>=0&&_worker) {
        bili::Command command;
        command.op=bili::Op::Volume; command.value=_pendingVolume; command.serial=++_nextSerial;
        // A full queue may be finishing a media request. Keep only the latest
        // slider value and retry it without delaying the touch callbacks.
        if(_worker->submit(command)) {
            _volumeSerial=command.serial;
            ESP_LOGI("bili_controls","VOLUME requested=%d",_pendingVolume);
            _pendingVolume=-1;
        }
    }
}
void BiliBili::clearDanmakuLanes() {
    for(auto &lane:_danmakuLanes) {
        if(lane.active&&lane.label&&lv_obj_is_valid(lane.label)) lv_obj_add_flag(lane.label,LV_OBJ_FLAG_HIDDEN);
        lane.active=false;
    }
}
void BiliBili::updateDanmaku(uint32_t now) {
    const auto &m=*_model;
    using Status=bili::DanmakuStatus;
    updateText(_danmakuLabel,m.danmaku_status==Status::Loading?"弹幕…":
                             m.danmaku_status==Status::Ready?"弹幕开":
                             m.danmaku_status==Status::Empty?"无弹幕":
                             m.danmaku_status==Status::Unavailable?"弹幕×":"弹幕关");
    if(!m.danmaku_enabled||m.danmaku_status!=Status::Ready||(!m.playing&&!m.paused)) {
        _danmakuBatch.reset(); clearDanmakuLanes(); return;
    }
    std::shared_ptr<const bili::DanmakuBatch> batch;
    if(!_worker->copyDanmaku(batch)) batch=_danmakuBatch;
    const auto cid=m.media_source==bili::MediaSource::Offline?m.offline_media_cid:m.selected.cid;
    if(!batch||batch->cid!=cid||!std::isfinite(m.position)) {
        _danmakuBatch.reset(); clearDanmakuLanes(); return;
    }
    const uint32_t sampled=static_cast<uint32_t>(std::clamp(m.position,0.0,86400.0)*1000);
    const bool newTimeline=batch!=_danmakuBatch;
    if(newTimeline||sampled!=_mediaPosition) { _mediaPosition=sampled; _mediaTick=now; }
    const uint32_t position=sampled+(m.paused?0:std::min<uint32_t>(now-_mediaTick,250));
    constexpr uint32_t Grace=500;
    const int traverseMs[]={7800,5200,3600};
    const int traverse=traverseMs[_danmakuStyle.speed];
    if(newTimeline||position+Grace<_danmakuPosition||position>_danmakuPosition+1500) {
        clearDanmakuLanes();
        _danmakuBatch=batch;
        _danmakuNext=0;
    }
    _danmakuPosition=position;
    for(auto &lane:_danmakuLanes) {
        if(lane.active&&position>=lane.start+static_cast<uint32_t>(traverse)) {
            lv_obj_add_flag(lane.label,LV_OBJ_FLAG_HIDDEN); lane.active=false;
        }
    }
    while(_danmakuNext<batch->count&&batch->items[_danmakuNext].time_ms+Grace<position) ++_danmakuNext;
    for(unsigned i=0;i<_danmakuStyle.lanes;++i) {
        auto &lane=_danmakuLanes[i];
        if(!lane.label) continue;
        if(!lane.active&&!m.paused&&_danmakuNext<batch->count&&batch->items[_danmakuNext].time_ms<=position) {
            const auto &item=batch->items[_danmakuNext++];
            lv_point_t size{};
            lv_text_get_size(&size,item.text,danmakuFont(),0,0,LV_COORD_MAX,LV_TEXT_FLAG_NONE);
            lane.width=std::min(_playerWidth-12,static_cast<int>(size.x)+10);
            lane.start=item.time_ms; lane.active=true;
            lv_obj_set_width(lane.label,lane.width);
            lv_label_set_text(lane.label,item.text);
            lv_obj_remove_flag(lane.label,LV_OBJ_FLAG_HIDDEN);
        }
        if(lane.active) {
            const int elapsed=position>=lane.start?static_cast<int>(position-lane.start):0;
            lv_obj_set_pos(lane.label,_playerWidth-(_playerWidth+lane.width)*elapsed/traverse,
                           _canvasTop+8+static_cast<int>(i)*(danmakuFont()->line_height+8));
        }
    }
}
void BiliBili::action(Action a,int value) {
    if(!_model) return;
    bili::Command cmd; const auto &m=*_model;
    switch(a) {
    case Action::Back:
        if(_view==View::Home&&!_trailSize) { notifyCoreClosed(); return; }
        if(_view==View::CommentComposer&&_edit) {
            copyText(_commentDraft,sizeof(_commentDraft),lv_textarea_get_text(_edit));
            if(_commentSerial) { returnPage(false); break; }
        }
        if(_view==View::Player) {
            cmd.op=bili::Op::Stop; if(!send(cmd)) break;
            _sleepMinutes=0; recordProgress(false);
        }
        if(_view==View::OfflineProgress&&_worker) _worker->offline_cancel.store(true);
        if(_view==View::ActivityComposer&&_edit) copyText(_activityDraft,sizeof(_activityDraft),lv_textarea_get_text(_edit));
        if(_view==View::InteractionConfirm&&_interactionSerial) { showNotice("正在提交，请稍候"); break; }
        if(_view==View::Share) _extraLink[0]=0;
        if(!returnPage(true,true)) selectTab(View::Home);
        break;
    case Action::Home: selectTab(View::Home); break;
    case Action::Discover: selectTab(View::Discover); break;
    case Action::Profile: selectTab(View::Profile); break;
    case Action::Refresh: _page=1; refresh(true); break;
    case Action::Search: open(View::SearchStart); break;
    case Action::SearchInput: open(View::Search); break;
    case Action::ExtraSearch: {
        const auto kind=static_cast<ExtraKind>(value);
        if(kind==ExtraKind::Suggestions&&_edit) {
            const char *valueText=lv_textarea_get_text(_edit);
            if(!valueText||!valueText[0]||strlen(valueText)>=sizeof(_extraQuery)) { showNotice("请输入搜索词"); break; }
            if(_view==View::Search) copyText(_query,sizeof(_query),valueText);
            copyText(_extraQuery,sizeof(_extraQuery),valueText);
            openExtra(kind);
        } else if((kind==ExtraKind::Creators||kind==ExtraKind::Series)&&open(View::ExtraSearch)) {
            _extraKind=kind; _extraQuery[0]=0;
        }
        break;
    }
    case Action::Settings: open(View::Settings); break;
    case Action::Popular: if(open(View::Popular)) refresh(); break;
    case Action::Ranking: if(open(View::Ranking)) refresh(); break;
    case Action::HotSearch: if(open(View::HotSearch)) refresh(); break;
    case Action::AnimeSchedule: if(open(View::AnimeSchedule)) refresh(); break;
    case Action::Dynamics: if(open(View::Dynamics)) refresh(); break;
    case Action::History: if(open(View::History)) refresh(); break;
    case Action::WatchLater: if(open(View::WatchLater)) refresh(); break;
    case Action::Related: if(open(View::Related)) refresh(); break;
    case Action::Comments: if(open(View::Comments)) refresh(); break;
    case Action::CommentSort:
        if(_view==View::Comments&&!_waitingFor) { _commentSort=value!=0; _page=1; refresh(); }
        break;
    case Action::ExtraHub: open(View::ExtraHub); break;
    case Action::ExtraOpen: {
        if(value<=static_cast<int>(ExtraKind::None)||value>static_cast<int>(ExtraKind::Suggestions)) break;
        const auto kind=static_cast<ExtraKind>(value);
        char reference[25]{};
        if(kind==ExtraKind::Following||kind==ExtraKind::Followers) {
            const uint64_t mid=_view==View::Author?_authorMid:m.mid;
            if(!mid) { showNotice("请先登录或打开 UP 主空间"); break; }
            snprintf(reference,sizeof(reference),"%llu",static_cast<unsigned long long>(mid));
        }
        openExtra(kind,reference,kind==ExtraKind::CategoryRanking?1:0);
        break;
    }
    case Action::ExtraSelect: {
        if(_view!=View::Extra||!extraCurrent()||value<0||static_cast<unsigned>(value)>=m.extra_count) break;
        const auto &item=m.extra_items[value];
        if(liveListKind(_extraKind)&&item.id[0]) openExtra(ExtraKind::LiveRoom,item.id);
        else if(_extraKind==ExtraKind::Dynamics&&item.id[0]) openExtra(ExtraKind::DynamicDetail,item.id);
        else if(_extraKind==ExtraKind::Series&&item.id[0]) openExtra(ExtraKind::SeriesDetail,item.id);
        else if(_extraKind==ExtraKind::Suggestions&&item.text[0]&&open(View::Videos)) {
            copyText(_query,sizeof(_query),item.text); _folder=0; refresh();
        } else if((_extraKind==ExtraKind::Creators||_extraKind==ExtraKind::Following||_extraKind==ExtraKind::Followers)&&item.mid) {
            if(open(View::Author)) { _authorMid=item.mid; refresh(); }
        } else if(notificationKind(_extraKind)&&open(View::ExtraText)) {
            copyText(_extraTitle,sizeof(_extraTitle),item.title[0]?item.title:"消息");
            copyText(_extraText,sizeof(_extraText),item.text);
            copyText(_extraBvid,sizeof(_extraBvid),item.bvid);
        } else if(item.bvid[0]&&open(View::Detail)) {
            copyText(_detailBvid,sizeof(_detailBvid),item.bvid); _resumeCid=item.cid; _resumePosition=0; refresh();
        }
        break;
    }
    case Action::ExtraRelated: {
        if(_view==View::ExtraText&&value==2&&_extraBvid[0]&&open(View::Detail)) {
            copyText(_detailBvid,sizeof(_detailBvid),_extraBvid); _resumeCid=0; _resumePosition=0; refresh(); break;
        }
        if(_view==View::ExtraImage&&value==1&&trustedPicture(_extraImage)&&open(View::Share)) {
            copyText(_extraLink,sizeof(_extraLink),_extraImage); break;
        }
        if(_view!=View::Extra||!extraCurrent()) break;
        if(_extraKind==ExtraKind::CategoryRanking) { openExtra(_extraKind,nullptr,value); break; }
        if(!m.extra_count) break;
        const auto &item=m.extra_items[0];
        if(value==1&&(_extraKind==ExtraKind::LiveRoom||_extraKind==ExtraKind::Article||_extraKind==ExtraKind::SeriesDetail)) {
            const char *base=_extraKind==ExtraKind::LiveRoom?"https://live.bilibili.com/":
                             _extraKind==ExtraKind::Article?"https://www.bilibili.com/read/cv":"https://www.bilibili.com/bangumi/play/ss";
            if(open(View::Share)) snprintf(_extraLink,sizeof(_extraLink),"%s%s",base,_extraRef);
        } else if(value==2&&item.bvid[0]&&open(View::Detail)) {
            copyText(_detailBvid,sizeof(_detailBvid),item.bvid); _resumeCid=item.cid; _resumePosition=0; refresh();
        } else if(value==3&&item.article_id) {
            char ref[25]; snprintf(ref,sizeof(ref),"%llu",static_cast<unsigned long long>(item.article_id));
            openExtra(ExtraKind::Article,ref);
        } else if(value==4&&m.extra_original[0]) openExtra(ExtraKind::DynamicDetail,m.extra_original);
        else if(value==5&&item.mid&&open(View::Author)) { _authorMid=item.mid; refresh(); }
        break;
    }
    case Action::ExtraImage: {
        const char *url=nullptr;
        if(_view==View::Extra&&extraCurrent()&&value>=0&&value<4) url=m.extra_images[value];
        if((_view==View::Comments||_view==View::CommentThread)&&commentPageCurrent()&&value>=16&&
           static_cast<unsigned>((value-16)/4)<m.comment_count) url=m.comments[(value-16)/4].images[(value-16)%4];
        if(trustedPicture(url)&&open(View::ExtraImage)) { copyText(_extraImage,sizeof(_extraImage),url); _imageZoom=2; }
        break;
    }
    case Action::ExtraZoom:
        if(_view==View::ExtraImage) { _imageZoom=_imageZoom==2?3:2; _rebuild=true; }
        break;
    case Action::ExtraPlayLive:
        if(_view==View::Extra&&_extraKind==ExtraKind::LiveRoom&&extraCurrent()&&m.live_playback&&m.extra_count&&m.extra_items[0].active&&
           _trailSize<sizeof(_trail)/sizeof(_trail[0])) {
            cmd.op=bili::Op::PlayLive; copyText(cmd.extra_ref,sizeof(cmd.extra_ref),_extraRef);
            if(send(cmd)) open(View::Player);
        }
        break;
    case Action::ActivityCompose: {
        if(_view!=View::Extra||!extraCurrent()||_interactionSerial) break;
        const auto kind=value?Interaction::DynamicRepost:Interaction::DynamicPost;
        if(!(m.interactions&bili::interactionBit(kind))) break;
        char ref[25]{};
        if(value) copyText(ref,sizeof(ref),_extraRef);
        const bool same=_interaction==kind&&!strcmp(_interactionRef,ref);
        if(open(View::ActivityComposer)) {
            _interaction=kind; _interactionBvid[0]=0; copyText(_interactionRef,sizeof(_interactionRef),ref);
            if(!same) { _activityDraft[0]=0; _interactionUnverified=false; }
        }
        break;
    }
    case Action::InteractionAsk:
        if(value<0||value>=static_cast<int>(Interaction::Count)) break;
        if(_view==View::Detail&&!strcmp(_detailBvid,m.selected.bvid)) {
            confirmInteraction(static_cast<Interaction>(value),_detailBvid,nullptr);
        } else if(_view==View::Author&&_authorMid&&_authorMid==m.author_mid) {
            char ref[25]; snprintf(ref,sizeof(ref),"%llu",static_cast<unsigned long long>(_authorMid));
            confirmInteraction(static_cast<Interaction>(value),nullptr,ref);
        } else if(_view==View::Extra&&_extraKind==ExtraKind::DynamicDetail&&extraCurrent()) {
            confirmInteraction(static_cast<Interaction>(value),nullptr,_extraRef);
        } else if(_view==View::ActivityComposer&&_edit) {
            const char *draft=lv_textarea_get_text(_edit);
            if(!draft||(!draft[0]&&_interaction==Interaction::DynamicPost)||strlen(draft)>=sizeof(_activityDraft)) { showNotice("请填写有效动态内容"); break; }
            copyText(_activityDraft,sizeof(_activityDraft),draft);
            open(View::InteractionConfirm);
        }
        break;
    case Action::InteractionSend:
        if(_view==View::InteractionConfirm&&!_interactionSerial&&!_interactionUnverified&&(m.interactions&bili::interactionBit(_interaction))) {
            cmd.op=bili::Op::Interaction; cmd.value=static_cast<int>(_interaction);
            copyText(cmd.bvid,sizeof(cmd.bvid),_interactionBvid);
            if(_interaction==Interaction::Follow||_interaction==Interaction::Unfollow) cmd.author_mid=strtoull(_interactionRef,nullptr,10);
            else copyText(cmd.extra_ref,sizeof(cmd.extra_ref),_interactionRef);
            if(_interaction==Interaction::DynamicPost||_interaction==Interaction::DynamicRepost) copyText(cmd.text,sizeof(cmd.text),_activityDraft);
            if(send(cmd)) { _interactionSerial=cmd.serial; _rebuild=true; }
        }
        break;
    case Action::InteractionResolve:
        if(_interactionUnverified&&!_interactionSerial) { _interactionUnverified=false; _rebuild=true; }
        break;
    case Action::OfflineOpen:
        if(open(View::Offline)) refresh();
        break;
    case Action::OfflineStart:
        if(_view==View::Detail&&!strcmp(_detailBvid,m.selected.bvid)&&m.selected.cid&&_worker&&open(View::OfflineOptions)) {
            _offlineDraft=m.vod; _offlineCid=m.selected.cid;
            copyText(_offlineBvid,sizeof(_offlineBvid),_detailBvid);
            copyText(_offlineTitle,sizeof(_offlineTitle),m.selected.title);
            if(m.configured&&m.offline_support==bili::VodSupport::Unknown) {
                cmd.op=bili::Op::CheckCapabilities; send(cmd);
            }
        }
        break;
    case Action::OfflineConfirm:
        if(_view!=View::OfflineOptions||!_worker||!_offlineCid) break;
        cmd.op=bili::Op::OfflineDownload; cmd.cid=_offlineCid; cmd.vod=_offlineDraft;
        copyText(cmd.bvid,sizeof(cmd.bvid),_offlineBvid);
        if(m.offline_support!=bili::VodSupport::Available) { cmd.vod.frame_rate=15; cmd.vod.audio_kbps=353; }
        if(send(cmd)) navigate(View::OfflineProgress,0);
        break;
    case Action::OfflineCancel:
        if(_view==View::OfflineProgress&&_worker) { _worker->offline_cancel.store(true); showNotice("正在取消…"); }
        break;
    case Action::OfflineSelect:
        if(_view==View::Offline&&m.offline_page==static_cast<unsigned>(_page)&&value>=0&&static_cast<unsigned>(value)<m.offline_count&&open(View::OfflineItem)) {
            const auto &item=m.offline_items[value];
            copyText(_offlineBvid,sizeof(_offlineBvid),item.bvid); copyText(_offlineTitle,sizeof(_offlineTitle),item.title);
            _offlineCid=item.cid; _offlineSeconds=item.duration_seconds; _offlineDeleteArmed=false;
            cmd.op=bili::Op::OfflinePreview; cmd.cid=_offlineCid;
            copyText(cmd.bvid,sizeof(cmd.bvid),_offlineBvid); send(cmd);
        }
        break;
    case Action::OfflinePlay:
        if(_view==View::OfflineItem&&_offlineCid&&_trailSize<sizeof(_trail)/sizeof(_trail[0])) {
            cmd.op=bili::Op::OfflinePlay; cmd.cid=_offlineCid; cmd.position=_offlineSeconds;
            copyText(cmd.bvid,sizeof(cmd.bvid),_offlineBvid);
            if(send(cmd)) open(View::Player);
        }
        break;
    case Action::OfflineRemove:
        if(_view==View::OfflineItem&&_offlineCid) {
            if(!_offlineDeleteArmed) { _offlineDeleteArmed=true; _rebuild=true; break; }
            cmd.op=bili::Op::OfflineRemove; cmd.cid=_offlineCid;
            cmd.page=_trailSize?_trail[_trailSize-1].page:1;
            copyText(cmd.bvid,sizeof(cmd.bvid),_offlineBvid);
            if(send(cmd)) returnPage(false);
        }
        break;
    case Action::OpenCommentThread:
        if(_view==View::Comments&&commentPageCurrent()&&value>=0&&static_cast<unsigned>(value)<m.comment_count) {
            const auto &comment=m.comments[value];
            if(comment.id[0]&&open(View::CommentThread)) {
                copyText(_threadRoot,sizeof(_threadRoot),comment.id);
                copyText(_threadAuthor,sizeof(_threadAuthor),comment.author);
                copyText(_threadMessage,sizeof(_threadMessage),comment.message);
                refresh();
            }
        }
        break;
    case Action::ComposeComment:
        if(_view==View::Comments) openCommentComposer("","","");
        else if(_view==View::CommentThread) openCommentComposer(_threadRoot,_threadRoot,_threadAuthor);
        break;
    case Action::ReplyToComment:
        if(_view==View::CommentThread&&commentPageCurrent()&&value>=0&&static_cast<unsigned>(value)<m.comment_count&&m.comments[value].id[0])
            openCommentComposer(_threadRoot,m.comments[value].id,m.comments[value].author);
        break;
    case Action::SendComment:
        if(_view==View::CommentComposer&&_edit&&m.comment_publish&&!_commentSerial&&!_commentUnverified) {
            const char *draft=lv_textarea_get_text(_edit);
            if(!draft||!draft[strspn(draft," \t\r\n")]) { showNotice("请输入评论"); break; }
            if(strlen(draft)>=sizeof(cmd.text)) { showNotice("评论太长，请缩短后再发"); break; }
            copyText(_commentDraft,sizeof(_commentDraft),draft);
            cmd.op=bili::Op::CommentWrite;
            copyText(cmd.bvid,sizeof(cmd.bvid),_draftBvid);
            copyText(cmd.root_id,sizeof(cmd.root_id),_draftRoot);
            copyText(cmd.parent_id,sizeof(cmd.parent_id),_draftParent);
            copyText(cmd.text,sizeof(cmd.text),_commentDraft);
            _speech.cancel();
            if(send(cmd)) { _commentSerial=cmd.serial; _rebuild=true; showNotice("正在发送评论…"); }
        }
        break;
    case Action::ResolveComment:
        if(_view==View::CommentComposer&&_edit&&_commentUnverified) {
            copyText(_commentDraft,sizeof(_commentDraft),lv_textarea_get_text(_edit));
            _commentUnverified=false; _rebuild=true; showNotice("已解锁发送，草稿已保留");
        }
        break;
    case Action::Author:
        if(m.selected.author_mid&&open(View::Author)) { _authorMid=m.selected.author_mid; refresh(); }
        break;
    case Action::AuthorVideos: if(open(View::AuthorVideos)) refresh(); break;
    case Action::Share:
        if(_detailBvid[0]&&open(View::Share)) { _extraLink[0]=0; _shareSeason=0; }
        break;
    case Action::SeasonShare:
        if(_view==View::AnimeSchedule&&value>=0&&static_cast<unsigned>(value)<m.catalog_count&&m.catalog[value].season) {
            char season[25]; snprintf(season,sizeof(season),"%llu",static_cast<unsigned long long>(m.catalog[value].season));
            openExtra(ExtraKind::SeriesDetail,season);
        }
        break;
    case Action::CatalogSearch:
        if(_view==View::HotSearch&&value>=0&&static_cast<unsigned>(value)<m.catalog_count&&open(View::Videos)) {
            copyText(_query,sizeof(_query),m.catalog[value].detail);
            if(_watchPrefs) (void)_watchPrefs->rememberSearch(_query);
            _folder=0; refresh();
        }
        break;
    case Action::Shortcuts: open(View::Shortcuts); break;
    case Action::LocalHistory: open(View::LocalHistory); break;
    case Action::LocalSelect:
        if(_watchPrefs&&value>=0) {
            const auto *bookmark=_watchPrefs->bookmarkAt(value);
            if(bookmark&&open(View::Detail)) {
                _folder=0; _resumeCid=bookmark->cid; _resumePosition=bookmark->seconds;
                copyText(_detailBvid,sizeof(_detailBvid),bookmark->bvid); refresh();
            }
        }
        break;
    case Action::MapKey:
        if(_view==View::Shortcuts&&value>=0&&value<3&&open(View::KeyActions)) _editingKey=static_cast<hosino_button_id_t>(value);
        break;
    case Action::SetKey:
        if(_view==View::KeyActions&&value>=0&&value<static_cast<int>(bili::BiliKeyAction::Count)) {
            _shortcuts.set(_editingKey,static_cast<bili::BiliKeyAction>(value));
            returnPage(false,true);
        }
        break;
    case Action::ResetKeys:
        if(_view==View::Shortcuts) { _shortcuts.reset(); _rebuild=true; }
        break;
    case Action::SaveKeys:
        if(_view==View::Shortcuts) showNotice(_shortcuts.save()==ESP_OK?"已保存快捷键":"保存快捷键失败");
        break;
    case Action::Save:
        if(!_edit||!_tokenEdit) break;
        cmd.op=bili::Op::Configure; copyText(cmd.text,sizeof(cmd.text),lv_textarea_get_text(_edit)); copyText(cmd.token,sizeof(cmd.token),lv_textarea_get_text(_tokenEdit));
        if(send(cmd)) { lv_textarea_set_text(_tokenEdit,""); showNotice("正在验证并保存连接设置…"); } memset(cmd.token,0,sizeof(cmd.token)); break;
    case Action::Query:
        if(!_edit) break;
        if(_view==View::ExtraSearch) {
            const char *query=lv_textarea_get_text(_edit);
            if(!query[0]||strlen(query)>=sizeof(_extraQuery)) { showNotice("输入搜索词后再试"); break; }
            copyText(_extraQuery,sizeof(_extraQuery),query);
            openExtra(_extraKind);
            break;
        }
        copyText(_query,sizeof(_query),lv_textarea_get_text(_edit));
        if(!_query[0]) break;
        if(_watchPrefs) (void)_watchPrefs->rememberSearch(_query);
        if(open(View::Videos)) { _folder=0; refresh(); }
        break;
    case Action::RecentSearch:
        if(_watchPrefs&&value>=0) {
            const char *term=_watchPrefs->searchAt(value);
            if(term&&open(View::Videos)) {
                copyText(_query,sizeof(_query),term);
                (void)_watchPrefs->rememberSearch(_query);
                _folder=0; refresh();
            }
        }
        break;
    case Action::ClearSearchHistory:
        if(_watchPrefs&&_watchPrefs->clearSearches()==ESP_OK) { _query[0]=0; _rebuild=true; }
        else showNotice("清除搜索记录失败");
        break;
    case Action::ClearSearch:
        if(_view==View::Search&&_edit) { _query[0]=0; lv_textarea_set_text(_edit,""); }
        break;
    case Action::Keyboard:
        if(_edit) {
            if(_view==View::CommentComposer) copyText(_commentDraft,sizeof(_commentDraft),lv_textarea_get_text(_edit));
            else if(_view==View::ActivityComposer) copyText(_activityDraft,sizeof(_activityDraft),lv_textarea_get_text(_edit));
            else if(_view==View::ExtraSearch) copyText(_extraQuery,sizeof(_extraQuery),lv_textarea_get_text(_edit));
            else copyText(_query,sizeof(_query),lv_textarea_get_text(_edit));
        }
        _keyboardMode=1-_keyboardMode; _rebuild=true; break;
    case Action::EmotePanel:
        if(_edit&&(_view==View::CommentComposer||_view==View::ActivityComposer)&&!_commentSerial&&!_interactionSerial) {
            if(_view==View::CommentComposer) copyText(_commentDraft,sizeof(_commentDraft),lv_textarea_get_text(_edit));
            else copyText(_activityDraft,sizeof(_activityDraft),lv_textarea_get_text(_edit));
            _showEmotes=!_showEmotes; _rebuild=true;
        }
        break;
    case Action::InsertEmote:
        if(_edit&&(_view==View::CommentComposer||_view==View::ActivityComposer)&&!_commentSerial&&!_interactionSerial&&value>=0&&value<4)
            lv_textarea_add_text(_edit,Emotes[value]);
        break;
    case Action::Speech:
        if(_speechLabel&&_edit&&!_commentSerial&&!_interactionSerial) {
            const auto state=_speech.poll();
            if(state==BiliSpeech::State::Recording) _speech.finish();
            else if(state==BiliSpeech::State::Idle||state==BiliSpeech::State::Error) {
                if(!_speech.start()) showNotice(_speech.message());
            }
        }
        break;
    case Action::WearMenu: open(View::WearMenu); break;
    case Action::WearSettings: open(View::WearSettings); break;
    case Action::WearMenuPick:
        if(_view==View::WearMenu) switch(static_cast<bili::BiliMenuItem>(value)) {
            case bili::BiliMenuItem::Recommended: selectTab(View::Home); break;
            case bili::BiliMenuItem::Discover: selectTab(View::Discover); break;
            case bili::BiliMenuItem::Profile: selectTab(View::Profile); break;
            case bili::BiliMenuItem::Search: open(View::SearchStart); break;
            case bili::BiliMenuItem::Offline: if(open(View::Offline)) refresh(); break;
            case bili::BiliMenuItem::History: if(open(View::History)) refresh(); break;
            case bili::BiliMenuItem::Settings: open(View::WearSettings); break;
            default: break;
        }
        break;
    case Action::WearTheme:
        if(_view==View::WearSettings&&_smallScreen.setTheme(static_cast<bili::BiliTheme>((static_cast<unsigned>(_smallScreen.theme())+1)%3))) {
            _palette=bili::BiliSmallScreenPrefs::palette(_smallScreen.theme());
            lv_obj_set_style_bg_color(lv_screen_active(),lv_color_hex(_palette.background),0);
            _rebuild=true;
        }
        break;
    case Action::WearLanding:
        if(_view==View::WearSettings&&_smallScreen.setLanding(static_cast<bili::BiliLanding>((static_cast<unsigned>(_smallScreen.landing())+1)%3))) _rebuild=true;
        break;
    case Action::WearMenuMove:
        if(_view==View::WearSettings&&value>0&&_smallScreen.moveMenuUp(value)) _rebuild=true;
        break;
    case Action::WearSave:
        if(_view==View::WearSettings) showNotice(_smallScreen.save()==ESP_OK?"已保存小屏设置":"保存失败");
        break;
    case Action::Previous: if(!_waitingFor&&_page>1) { --_page; refresh(); } break;
    case Action::Next: if(!_waitingFor&&m.more) { ++_page; refresh(); } break;
    case Action::Select: {
        if(value<0||static_cast<unsigned>(value)>=m.count) break;
        const auto &video=m.rows[value].video;
        const View origin=_view;
        if(!video.bvid[0]||!open(View::Detail)) break;
        if(origin!=View::Videos) _folder=0;
        _resumePosition=origin==View::History?video.resume_seconds:0;
        _resumeCid=_resumePosition>0?video.cid:0;
        if(!_resumePosition&&_watchPrefs) {
            const auto *bookmark=_watchPrefs->bookmark(video.bvid);
            if(bookmark) { _resumeCid=bookmark->cid; _resumePosition=bookmark->seconds; }
        }
        copyText(_detailBvid,sizeof(_detailBvid),video.bvid);
        if(video.author_mid) _authorMid=video.author_mid;
        refresh();
        break;
    }
    case Action::Play: case Action::PlayFromStart:
        if(_view!=View::Detail||!_detailBvid[0]||strcmp(_detailBvid,m.selected.bvid)||_trailSize>=sizeof(_trail)/sizeof(_trail[0])) break;
        cmd.op=bili::Op::Play;copyText(cmd.bvid,sizeof(cmd.bvid),m.selected.bvid);
        cmd.cid=_resumeCid?_resumeCid:m.selected.cid;
        cmd.position=a==Action::Play?_resumePosition:0;
        if(send(cmd)) { _rotation=0; _videoScale=HOSINO_VIDEO_FIT; open(View::Player); }
        break;
    case Action::Part:
        if(_view!=View::Detail||value<0||static_cast<unsigned>(value)>=m.part_count||_trailSize>=sizeof(_trail)/sizeof(_trail[0])) break;
        cmd.op=bili::Op::Play;copyText(cmd.bvid,sizeof(cmd.bvid),m.selected.bvid);
        cmd.cid=m.parts[value].cid;
        if(send(cmd)) { _rotation=0; _videoScale=HOSINO_VIDEO_FIT; open(View::Player); }
        break;
    case Action::Login:
        if(_waitingFor||!bili::canRequestQr(m.account)) break;
        if(_view==View::Login||open(View::Login)) { cmd.op=bili::Op::Qr; if(send(cmd)) _qrNext=lv_tick_get()+3000; }
        break;
    case Action::Logout: if(!_waitingFor&&m.account==bili::AccountState::SignedIn) { cmd.op=bili::Op::Logout; send(cmd); } break;
    case Action::Folders: if(open(View::Folders)) refresh(); break;
    case Action::Favorite: if(open(View::FavoritePick)) refresh(); break;
    case Action::WatchLaterAdd: case Action::WatchLaterRemove:
        if(_view!=View::Detail||!_detailBvid[0]) break;
        cmd.op=bili::Op::WatchLaterWrite; cmd.value=a==Action::WatchLaterRemove;
        copyText(cmd.bvid,sizeof(cmd.bvid),_detailBvid);
        send(cmd);
        break;
    case Action::Remove:
        if(!_folder) break;
        cmd.op=bili::Op::Favorite; cmd.folder=_folder; cmd.value=1; copyText(cmd.bvid,sizeof(cmd.bvid),m.selected.bvid);
        if(send(cmd)) showNotice("已请求从当前收藏夹移除；请检查服务端结果");
        break;
    case Action::PickFolder:
        if(value<0||static_cast<unsigned>(value)>=m.count) break;
        if(_presentedView==View::FavoritePick) {
            cmd.op=bili::Op::Favorite; cmd.folder=m.rows[value].folder; copyText(cmd.bvid,sizeof(cmd.bvid),m.selected.bvid);
            if(send(cmd)) { returnPage(false,true); showNotice("正在添加收藏…"); }
        } else if(open(View::Videos)) { _folder=m.rows[value].folder; refresh(); }
        break;
    case Action::Pause:
        if(!_playbackSerial||m.playback_serial!=_playbackSerial||_controlSerial||_toggleAfterSeek) break;
        _chromeUntil=lv_tick_get()+PlayerMenuMs;
        if((m.media_state==HOSINO_MEDIA_ERROR||m.media_state==HOSINO_MEDIA_FINISHED)&&_seekTarget<0) {
            cmd.op=bili::Op::Retry; cmd.playback_serial=_playbackSerial;
            if(send(cmd)) _controlSerial=cmd.serial;
        } else if(m.playing||m.paused||m.media_state==HOSINO_MEDIA_OPENING||_seekTarget>=0) {
            _toggleAfterSeek=true;
            servicePlayerCommands();
        }
        break;
    case Action::Seek:
        if(_progress) seekTo(m.duration*lv_slider_get_value(_progress)/1000.0);
        break;
    case Action::Options:
        if(open(View::Options)) {
            if(!_vodSaveSerial) _vodDraft=m.vod;
            if(showsVodOptions()&&!playbackPage()&&m.configured&&m.vod_support==bili::VodSupport::Unknown) {
                cmd.op=bili::Op::CheckCapabilities; send(cmd);
            }
        }
        break;
    case Action::DanmakuOptions: open(View::DanmakuOptions); break;
    case Action::DanmakuStyle:
        if(_view!=View::DanmakuOptions) break;
        if(value==0) _danmakuStyle.lanes=_danmakuStyle.lanes%3+1;
        else if(value==1) _danmakuStyle.size=(_danmakuStyle.size+1)%3;
        else if(value==2) _danmakuStyle.contrast=(_danmakuStyle.contrast+1)%3;
        else if(value==3) _danmakuStyle.speed=(_danmakuStyle.speed+1)%3;
        _rebuild=true;
        break;
    case Action::SaveDanmakuStyle:
        if(_view==View::DanmakuOptions&&_watchPrefs)
            showNotice(_watchPrefs->saveDanmakuStyle(_danmakuStyle)==ESP_OK?"已保存弹幕样式":"保存弹幕样式失败");
        break;
    case Action::AutoNextPart: _autoNextPart=!_autoNextPart; _rebuild=true; break;
    case Action::SleepTimer:
        if(_view==View::Options&&_trailSize&&_trail[_trailSize-1].view==View::Player) {
            _sleepMinutes=_sleepMinutes==0?15:_sleepMinutes==15?30:_sleepMinutes==30?60:0;
            _sleepUntil=lv_tick_get()+static_cast<uint32_t>(_sleepMinutes)*60000;
            _rebuild=true;
        }
        break;
    case Action::Quality: case Action::FrameRate: case Action::Rate: case Action::AudioRate: {
        const bool offline=_view==View::OfflineOptions;
        if(!offline&&(_view!=View::Options||!showsVodOptions()||_vodSaveSerial)) break;
        if(offline&&(a==Action::FrameRate||a==Action::AudioRate)&&m.offline_support!=bili::VodSupport::Available) break;
        auto &draft=offline?_offlineDraft:_vodDraft;
        if(a==Action::Quality) draft.profile=value;
        else if(a==Action::FrameRate) draft.frame_rate=value;
        else if(a==Action::Rate) draft.video_kbps=value;
        else draft.audio_kbps=value;
        _rebuild=true;
        break;
    }
    case Action::ApplyVod:
        if(_view!=View::Options||!showsVodOptions()||_vodSaveSerial||_vodDraft==m.vod) break;
        cmd.op=bili::Op::ApplyVod; cmd.vod=_vodDraft; cmd.playback_serial=playbackPage()?_playbackSerial:0;
        if(send(cmd)) { _vodSaveSerial=cmd.serial; _rebuild=true; }
        break;
    case Action::Fit:
        _videoScale=_videoScale==HOSINO_VIDEO_FIT?HOSINO_VIDEO_ORIGINAL:
                    _videoScale==HOSINO_VIDEO_ORIGINAL?HOSINO_VIDEO_FILL:HOSINO_VIDEO_FIT;
        updateText(_fitLabel,scaleCaption());
        presentCurrentFrame(true);
        break;
    case Action::Rotate: {
        _rotation=(_rotation+1)%4;
        char text[20]; snprintf(text,sizeof(text),"%d°",_rotation*90);
        updateText(_rotationLabel,_rotation?text:"旋转");
        presentCurrentFrame(true);
        ESP_LOGI("bili_controls","ROTATE degrees=%d",_rotation*90);
        break;
    }
    case Action::Danmaku:
        if(m.media_source==bili::MediaSource::Live) { showNotice("直播弹幕暂不可用"); break; }
        if(m.danmaku_status==bili::DanmakuStatus::Loading||m.busy) break;
        cmd.op=bili::Op::Danmaku;
        cmd.value=!m.danmaku_enabled||m.danmaku_status==bili::DanmakuStatus::Unavailable;
        if(send(cmd)&&!cmd.value) clearDanmakuLanes();
        break;
    default: break;
    }
}
} // namespace esp_brookesia::apps
