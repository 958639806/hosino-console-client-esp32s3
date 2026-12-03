// SPDX-License-Identifier: Apache-2.0
#include "CloudMusic.hpp"
#include "CloudMusicGlyphScale.hpp"
#include "assets/CloudMusicIcons.hpp"
#include "esp_heap_caps.h"
#include "hosino_chat_fonts.h"
#include "hosino_ui_fonts.h"
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <new>

LV_IMAGE_DECLARE(cloud_music_icon);
namespace esp_brookesia::apps {
namespace {
using ncm::Op;
using ncm::WebAuthorization;
constexpr uint32_t Bg=0x131316, Surface=0x232326, Raised=0x39393f, Text=0xfffaf5, Muted=0xbcb6b6;
constexpr uint32_t Red=0xc83d48, Rose=0xffa499, Wine=0x40292e;
constexpr int Header=52;
constexpr const char *qualityNames[]={"标准","较高","极高","无损"};

lv_obj_t *glyph(lv_obj_t *parent,const lv_image_dsc_t &src,uint32_t tint) {
    auto *obj=lv_image_create(parent);
    lv_image_set_src(obj,&src);
    lv_obj_set_style_image_recolor(obj,lv_color_hex(tint),0);
    lv_obj_remove_flag(obj,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
    return obj;
}
void slideBody(void *object,int32_t x) { lv_obj_set_x(static_cast<lv_obj_t *>(object),x); }

const lv_font_t *bodyFont() {
    return &hosino_chat_font_16;
}
bool titleFallbackMetrics(const lv_font_t *,lv_font_glyph_dsc_t *out,uint32_t code,uint32_t next) {
    lv_font_glyph_dsc_t src{};
    if(!lv_font_get_glyph_dsc(bodyFont(),&src,code,next) || src.is_placeholder)return false;
    using ncm::glyph::to20;
    *out={};
    out->adv_w=to20(src.adv_w);
    out->ofs_x=to20(src.ofs_x);
    out->ofs_y=to20(src.ofs_y);
    out->box_w=to20(src.ofs_x+src.box_w)-out->ofs_x;
    out->box_h=to20(src.ofs_y+src.box_h)-out->ofs_y;
    out->format=LV_FONT_GLYPH_FORMAT_A8;
    out->gid.index=code;
    return true;
}

// Foreign lyrics often redraw the same enlarged glyphs on every scroll frame.
// Cache the A8 mask only. Colour, highlighting and glyph metrics stay with LVGL.
struct GlyphMask {
    uint32_t code;
    uint16_t stride,height;
    uint8_t bytes[640];
};
constexpr unsigned MaskCount=128;
GlyphMask *titleMasks=nullptr;
std::atomic_flag masksInUse=ATOMIC_FLAG_INIT;
bool copyGlyphMask(uint32_t code,lv_draw_buf_t *buf,unsigned height,bool store) {
    const auto stride=buf->header.stride;
    const size_t bytes=stride*height;
    if(!titleMasks || bytes>sizeof(GlyphMask::bytes) || bytes>buf->data_size ||
       masksInUse.test_and_set(std::memory_order_acquire))return false;
    auto &mask=titleMasks[(code^(code>>7))%MaskCount];
    const bool hit=mask.code==code && mask.stride==stride && mask.height==height;
    if(store){
        mask.code=code;mask.stride=stride;mask.height=height;
        memcpy(mask.bytes,buf->data,bytes);
    }else if(hit)memcpy(buf->data,mask.bytes,bytes);
    masksInUse.clear(std::memory_order_release);
    return hit;
}
const void *titleFallbackBitmap(lv_font_glyph_dsc_t *glyph,lv_draw_buf_t *output) {
    if(!output || !output->data || !glyph->box_w || !glyph->box_h)return nullptr;
    if(copyGlyphMask(glyph->gid.index,output,glyph->box_h,false)){
        lv_draw_buf_flush_cache(output,nullptr);
        return output;
    }
    lv_font_glyph_dsc_t src{};
    if(!lv_font_get_glyph_dsc(bodyFont(),&src,glyph->gid.index,0) || src.is_placeholder)return nullptr;
    // Decode with LVGL, including the original face's bit depth and packed row layout.
    auto small=*output;
    small.header.w=src.box_w;
    small.header.h=src.box_h;
    small.header.stride=lv_draw_buf_width_to_stride(src.box_w,LV_COLOR_FORMAT_A8);
    if(output->header.stride<small.header.stride || output->header.stride<glyph->box_w ||
       output->header.stride*glyph->box_h>output->data_size)return nullptr;
    const bool decoded=lv_font_get_glyph_bitmap(&src,&small)==&small;
    lv_font_glyph_release_draw_data(&src);
    if(!decoded)return nullptr;
    ncm::glyph::expandMask(output->data,src.box_w,src.box_h,small.header.stride,
                           glyph->box_w,glyph->box_h,output->header.stride);
    copyGlyphMask(glyph->gid.index,output,glyph->box_h,true);
    lv_draw_buf_flush_cache(output,nullptr);
    return output;
}

const lv_font_t *titleFont() {
    static const lv_font_t fallback=[] {
        lv_font_t f{};
        f.base_line=hosino_font_20.base_line;
        const auto *body=bodyFont();
        f.line_height=std::max<int>(hosino_font_20.line_height,
                                   f.base_line+ncm::glyph::to20(body->line_height-body->base_line));
        f.get_glyph_dsc=titleFallbackMetrics;
        f.get_glyph_bitmap=titleFallbackBitmap;
        return f;
    }();
    static const lv_font_t font=[] {
        auto f=hosino_font_20;
        f.line_height=fallback.line_height;
        f.fallback=&fallback;
        return f;
    }();
    return &font;
}
template<class F>
void eachLyricPart(const char *line,std::string &scratch,F visit) {
    for(int part=0;part<3 && *line;++part){
        const char *end=part<2?strchr(line,'\n'):nullptr;
        if(!end)end=line+strlen(line);
        const char *trim=end;
        while(trim>line && trim[-1]=='\r')--trim;
        if(trim>line){
            if(*trim){
                scratch.assign(line,trim);
                visit(part,scratch.c_str());
            }else visit(part,line);
        }
        if(!*end)break;
        line=end+1;
    }
}
lv_obj_t *box(lv_obj_t *p,int x,int y,int w,int h,int radius,uint32_t color) {
    auto *o=lv_obj_create(p);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o,x,y);
    lv_obj_set_size(o,w,h);
    lv_obj_set_style_radius(o,radius,0);
    lv_obj_set_style_bg_color(o,lv_color_hex(color),0);
    lv_obj_set_style_bg_opa(o,LV_OPA_COVER,0);
    lv_obj_remove_flag(o,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
    return o;
}
void centerText(lv_obj_t *o) { lv_obj_set_style_text_align(o,LV_TEXT_ALIGN_CENTER,0); }
void truncate(lv_obj_t *o,int height) {
    lv_obj_set_height(o,height);
    lv_label_set_long_mode(o,LV_LABEL_LONG_MODE_DOTS);
}
void disc(lv_obj_t *p,int x,int y,int size) {
    auto *outer=box(p,x,y,size,size,LV_RADIUS_CIRCLE,0x262329);
    for(int i=0;i<3;++i) {
        const int inset=3+i*size/12;
        auto *ring=box(outer,inset,inset,size-2*inset,size-2*inset,LV_RADIUS_CIRCLE,0x28262a);
        lv_obj_set_style_border_width(ring,1,0);
        lv_obj_set_style_border_color(ring,lv_color_hex(0x51484e),0);
    }
    const int hub=size*4/10, hole=std::max(4,size/14);
    box(outer,(size-hub)/2,(size-hub)/2,hub,hub,LV_RADIUS_CIRCLE,0xe25e64);
    box(outer,(size-hole)/2,(size-hole)/2,hole,hole,LV_RADIUS_CIRCLE,0x35252a);
}
bool sameRequest(const ncm::Command &a,const ncm::Command &b) {
    return a.op==b.op && a.id==b.id && a.value==b.value && a.personal==b.personal && !strcmp(a.query,b.query);
}
bool playerCommand(Op op) {
    return op==Op::Play || op==Op::PlayQueueIndex || op==Op::PlayRecentIndex ||
           op==Op::PlayOffline || op==Op::Skip || op==Op::Toggle || op==Op::CycleMode;
}
bool authCommand(Op op) {
    return op==Op::Account || op==Op::Qr || op==Op::CheckVerification || op==Op::Forget ||
           op==Op::WebQr || op==Op::WebCheck || op==Op::WebForget || op==Op::WebCancel;
}
const char *modeName(ncm::PlayMode mode) {
    if(mode==ncm::PlayMode::RepeatOne)return "单曲循环";
    if(mode==ncm::PlayMode::Shuffle)return "随机播放";
    return "顺序播放";
}
}

void CloudMusic::FreeViews::operator()(Views *v) const {
    if(v) { v->~Views();heap_caps_free(v); }
}
CloudMusic *CloudMusic::requestInstance() {
    static auto *app=new(std::nothrow) CloudMusic;
    return app;
}
CloudMusic::CloudMusic():App("网易云音乐",&cloud_music_icon,true,true,false) {}

bool CloudMusic::run() {
    model.reset(new(std::nothrow)ncm::State);
    auto *storage=heap_caps_malloc(sizeof(Views),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    views.reset(storage?new(storage) Views:nullptr);
    if(!model||!views)return false;
    titleMasks=static_cast<GlyphMask *>(heap_caps_calloc(MaskCount,sizeof(GlyphMask),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    visible=true; waiting=0; deferred=false; page=drawnPage=playerParent=Page::Menu;
    hint[0]=playerNotice[0]=0; confirmForget=false; dirty=true; libraryPage=offlinePage=transition=0;
    auto *screen=lv_screen_active();
    lv_obj_set_style_bg_color(screen,lv_color_hex(Bg),0);
    lv_obj_remove_flag(screen,LV_OBJ_FLAG_SCROLLABLE);
    auto &area=getVisualArea();
    w=lv_area_get_width(&area)-56;
    h=lv_area_get_height(&area)-34;
    root=box(screen,28,8,w,h,0,Bg);
    lv_obj_add_flag(root,LV_OBJ_FLAG_CLICKABLE);
    // LVGL selects the first non-bubbling ancestor as the gesture target.
    lv_obj_remove_flag(root,LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(root,event,LV_EVENT_GESTURE,this);
    if(!session||session->done.load())session=ncm::Session::start();
    draw();
    timer=lv_timer_create(tick,120,this);
    return timer!=nullptr;
}
bool CloudMusic::pause() {
    visible=false;
    if(body) { lv_anim_delete(body,slideBody);lv_obj_set_x(body,0); }
    if(session)session->stop.store(true);
    if(timer)lv_timer_pause(timer);
    return true;
}
bool CloudMusic::resume() {
    visible=true; waiting=0; deferred=false; playerParent=Page::Menu;
    go(Page::Menu);
    if(timer)lv_timer_resume(timer);
    return true;
}
bool CloudMusic::close() {
    // The shell takes its recent-app snapshot between close() and cleanResource().
    return pause();
}
bool CloudMusic::cleanResource() {
    pause();
    if(ime && lv_obj_is_valid(ime))lv_obj_delete(ime);
    if(root && lv_obj_is_valid(root))lv_obj_delete(root);
    releaseListCache();
    heap_caps_free(titleMasks);titleMasks=nullptr;
    lyricPane=nullptr;
    std::vector<LyricLayout>().swap(lyricLayout);
    std::vector<LyricSlot>().swap(lyricSlots);
    releaseArtwork();
    timer=nullptr; root=body=edit=ime=clockText=durationText=progress=nullptr;
    model.reset(); views.reset();
    return true;
}
CloudMusic::ListView *CloudMusic::listFor(ncm::Op op) {
    switch(op) {
    case Op::Library:return &views->library;
    case Op::Recent:return &views->recent;
    case Op::Queue:return &views->queue;
    case Op::Offline:return &views->offline;
    case Op::Playlist: case Op::Daily: case Op::Search:return &views->catalog;
    default:return nullptr;
    }
}
CloudMusic::ListView *CloudMusic::activeList() {
    switch(page) {
    case Page::Lists:return &views->library;
    case Page::Results:return &views->catalog;
    case Page::Recent:return &views->recent;
    case Page::Queue:return &views->queue;
    case Page::Offline:return &views->offline;
    default:return nullptr;
    }
}
void CloudMusic::go(Page p) {
    if(page!=p && (p==Page::Lyrics || page==Page::Lyrics))lyricHeld=lyricBrowsing=false;
    if(body && drawnPage==page) {
        if(auto *view=activeList();view&&view->ready)view->scroll=lv_obj_get_scroll_y(body);
        if(page==Page::Search && edit)strlcpy(query,lv_textarea_get_text(edit),sizeof(query));
    }
    if(deferred && (listFor(pending.op)||pending.op==Op::Account||pending.op==Op::Qr||pending.op==Op::WebQr))deferred=false;
    if(p!=page)transition=(p==Page::Menu || page==Page::Lyrics)?-1:1;
    page=p; dirty=true; confirmForget=false; hint[0]=0;
    // Run after the input callback returns, before the next 120 ms status poll.
    if(timer)lv_timer_ready(timer);
}
bool CloudMusic::back() {
    Page dest=Page::Menu;
    switch(page) {
    case Page::Menu:return notifyCoreClosed();
    case Page::Qr:dest=Page::Account;break;
    case Page::WebAccess:dest=webParent;break;
    case Page::WebQr:
        go(Page::WebAccess);send({Op::WebCancel});return true;
    case Page::Volume:case Page::Queue:case Page::Lyrics:case Page::Quality:dest=Page::Player;break;
    case Page::Downloads:dest=downloadsParent;break;
    case Page::Offline:dest=offlineParent;break;
    case Page::Recent:dest=recentParent;break;
    case Page::Player:dest=playerParent;break;
    case Page::Results:dest=catalogParent;break;
    case Page::Account:dest=accountParent;break;
    default:break;
    }
    go(dest);
    if(activeList())load(Load::Return);
    return true;
}
lv_obj_t *CloudMusic::text(lv_obj_t *p,const char *v,int x,int y,int width,const lv_font_t *f,uint32_t ink) {
    auto *o=lv_label_create(p);
    lv_label_set_text(o,v);
    lv_obj_set_style_text_font(o,f?f:bodyFont(),0);
    lv_obj_set_style_text_color(o,lv_color_hex(ink),0);
    lv_obj_set_width(o,width); lv_obj_set_pos(o,x,y);
    lv_obj_remove_flag(o,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
    return o;
}
lv_obj_t *CloudMusic::button(lv_obj_t *p,int x,int y,int width,int height,Action a,int index,uint32_t color,int radius) {
    auto *o=lv_button_create(p);
    lv_obj_set_pos(o,x,y); lv_obj_set_size(o,width,height);
    lv_obj_set_style_bg_color(o,lv_color_hex(color),0);
    lv_obj_set_style_radius(o,radius,0);
    lv_obj_set_style_bg_opa(o,LV_OPA_COVER,0);
    lv_obj_set_style_shadow_width(o,0,0); lv_obj_set_style_pad_all(o,0,0); lv_obj_set_style_border_width(o,0,0);
    lv_obj_set_style_transform_width(o,0,LV_STATE_PRESSED);
    lv_obj_set_style_transform_height(o,0,LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(o,lv_color_lighten(lv_color_hex(color),40),LV_STATE_PRESSED);
    lv_obj_remove_flag(o,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(o,LV_OBJ_FLAG_GESTURE_BUBBLE);
    const uintptr_t id=(uintptr_t(a)<<16)|uint16_t(index);
    lv_obj_set_user_data(o,reinterpret_cast<void *>(id));
    lv_obj_add_event_cb(o,event,LV_EVENT_CLICKED,this);
    return o;
}
lv_obj_t *CloudMusic::key(lv_obj_t *p,const char *v,int x,int y,int width,int height,Action a,int index,bool hot,const lv_font_t *font) {
    auto *o=button(p,x,y,width,height,a,index,hot?Red:Surface,std::min(15,height/2));
    auto *label=text(o,v,0,0,width-8,font,Text);
    lv_label_set_long_mode(label,LV_LABEL_LONG_MODE_CLIP); centerText(label); lv_obj_center(label);
    return o;
}
void CloudMusic::tile(lv_obj_t *p,const char *title,const char *icon,int x,int y,int width,int height,Action a,int index,uint32_t badge,uint32_t ink) {
    auto *o=button(p,x,y,width,height,a,index,Surface,15);
    lv_obj_set_style_border_width(o,1,0);
    lv_obj_set_style_border_color(o,lv_color_hex(0x333237),0);
    const int size=std::clamp(height-12,28,42);
    auto *well=box(o,10,(height-size)/2,size,size,LV_RADIUS_CIRCLE,badge);
    const lv_image_dsc_t *asset=nullptr;
    switch(a) {
    case Recent:asset=&music_glyph::Recent;break;
    case Library:asset=&music_glyph::Library;break;
    case Search:asset=&music_glyph::Search;break;
    case Chart:case ChartPick:asset=&music_glyph::Charts;break;
    case Daily:asset=&music_glyph::Daily;break;
    case Offline:asset=&music_glyph::Offline;break;
    case Downloads:asset=&music_glyph::Downloads;break;
    default:break;
    }
    if(asset)lv_obj_center(glyph(well,*asset,ink));
    else {
        auto *s=text(well,icon,0,0,size,&lv_font_montserrat_20,ink);
        centerText(s);lv_obj_center(s);
    }
    auto *name=text(o,title,0,0,width-size-28,height>=64?titleFont():bodyFont(),Text);
    lv_obj_align(name,LV_ALIGN_LEFT_MID,size+18,0);lv_label_set_long_mode(name,LV_LABEL_LONG_MODE_CLIP);
}
void CloudMusic::shortcut(lv_obj_t *p,const char *title,int x,int y,int width,int height,Action a) {
    const auto &asset=a==Menu?music_glyph::Library:a==Lyrics?music_glyph::Lyrics:
                      a==Downloads?music_glyph::Downloads:music_glyph::Queue;
    auto *o=button(p,x,y,width,height,a,0,Bg,12);
    lv_obj_align(glyph(o,asset,Rose),LV_ALIGN_TOP_MID,0,2);
    auto *name=text(o,title,0,0,width,nullptr,Text);
    centerText(name);lv_obj_align(name,LV_ALIGN_BOTTOM_MID,0,-1);
}
void CloudMusic::event(lv_event_t *e) {
    auto *s=static_cast<CloudMusic *>(lv_event_get_user_data(e));
    if(!s||!s->visible||s->drawnPage!=s->page)return;
    if(lv_event_get_code(e)==LV_EVENT_GESTURE) {
        auto *input=lv_indev_active();
        if(!input)return;
        const auto dir=lv_indev_get_gesture_dir(input);
        if(dir!=LV_DIR_LEFT && dir!=LV_DIR_RIGHT)return;
        if(s->page==Page::Player) {
            lv_indev_wait_release(input);
            s->select(dir==LV_DIR_LEFT?Lyrics:Menu,0);
        } else if(s->page==Page::Menu && dir==LV_DIR_LEFT && s->model->current.id) {
            lv_indev_wait_release(input);s->select(ReturnPlayer,0);
        } else if(dir==LV_DIR_RIGHT && s->page!=Page::Menu && s->page!=Page::Search) {
            lv_indev_wait_release(input);s->back();
        }
        return;
    }
    auto *o=static_cast<lv_obj_t *>(lv_event_get_current_target(e));
    uintptr_t id=reinterpret_cast<uintptr_t>(lv_obj_get_user_data(o));
    s->select(Action(id>>16),int16_t(id));
}

bool CloudMusic::send(ncm::Command c) {
    if(waiting) {
        if((listFor(c.op)||c.op==Op::Account) && sameRequest(flight,c))return true;
        if(!deferred || listFor(pending.op) || pending.op==Op::Account) {
            pending=c; deferred=true;
            return true;
        }
        strlcpy(hint,"请稍候再试",sizeof(hint)); dirty=true;
        return false;
    }
    c.serial=++serial;
    if(!session||!session->send(c)) {
        strlcpy(hint,"操作未提交，请重试",sizeof(hint)); dirty=true;
        return false;
    }
    waiting=c.serial; flight=c; hint[0]=0;
    return true;
}
void CloudMusic::load(Load policy) {
    auto *view=activeList();
    if(!view)return;
    ncm::Command cmd;
    if(page==Page::Results)cmd=list;
    else if(page==Page::Lists) { cmd.op=Op::Library;cmd.value=libraryPage; }
    else if(page==Page::Offline) { cmd.op=Op::Offline;cmd.value=offlinePage; }
    else cmd.op=page==Page::Queue?Op::Queue:Op::Recent;
    if(!sameRequest(view->request,cmd)) {
        view->request=cmd; view->scroll=0; view->ready=false;
        view->more=false;view->count=0;view->notice[0]=0;
    }
    const bool local=cmd.op==Op::Queue || cmd.op==Op::Recent || cmd.op==Op::Offline;
    const bool personal=cmd.personal || cmd.op==Op::Library || cmd.op==Op::Daily;
    const bool expired=lv_tick_elaps(view->fetchedAt)>=(personal?60000U:120000U);
    const bool recheck=policy==Load::Open && (local || !view->count || expired);
    if(policy==Load::Reload || (recheck && (!view->count || (personal && expired))))view->ready=false;
    if(!view->ready || recheck)send(cmd);
    dirty=true;
    if(timer)lv_timer_ready(timer);
}
void CloudMusic::completed() {
    auto *view=listFor(flight.op);
    if(view && sameRequest(view->request,flight)) {
        const unsigned count=std::min(model->count,ncm::PageSize);
        const bool changed=!view->ready || view->count!=count || view->more!=model->more ||
            (!count && strcmp(view->notice,model->notice)) ||
            !std::equal(view->items,view->items+count,model->items,[](const ncm::Item &a,const ncm::Item &b){
                return a.id==b.id && a.duration==b.duration && !strcmp(a.name,b.name) && !strcmp(a.by,b.by);
            });
        view->count=count;
        std::copy_n(model->items,view->count,view->items);
        view->ready=true; view->more=model->more;view->fetchedAt=lv_tick_get();
        strlcpy(view->notice,model->notice,sizeof(view->notice));
        if(changed && (view==activeList() || (page==Page::Menu && flight.op==Op::Recent)))dirty=true;
    }
    if(playerCommand(flight.op)) {
        strlcpy(playerNotice,model->notice,sizeof(playerNotice));
        if(flight.op==Op::Play || flight.op==Op::PlayRecentIndex || flight.op==Op::PlayOffline)views->queue.ready=false;
    }
    if((page==Page::Player && playerCommand(flight.op)) ||
       (page==Page::Lyrics && flight.op==Op::SongDetails && !lyricPane) ||
       (page==Page::Volume && flight.op==Op::Volume) ||
       (page==Page::Quality && flight.op==Op::Quality) ||
       (page==Page::Downloads && (flight.op==Op::Download || flight.op==Op::CancelDownload)) ||
       ((page==Page::WebQr || page==Page::Qr || page==Page::WebAccess || page==Page::Account) && authCommand(flight.op)))
        dirty=true;
    waiting=0;
    if(deferred) {
        auto next=pending; deferred=false;
        send(next);
    }
    if(auto *active=activeList();!waiting && active && !active->ready)load(Load::Return);
}
void CloudMusic::select(Action a,int index) {
    ncm::Command c;
    switch(a) {
    case Back:back();return;
    case Menu:go(Page::Menu);return;
    case ReturnPlayer:
        if(model->current.id){playerParent=Page::Menu;go(Page::Player);}
        else select(Recent,0);
        return;
    case FollowLyric:
        if(page==Page::Lyrics && lyricPane){
            lyricBrowsing=lyricHeld=false;
            updateLyricHeader();
            lv_obj_scroll_to_y(lyricPane,lyricTargetY(),LV_ANIM_ON);
        }
        return;
    case Lyrics:
        go(Page::Lyrics);
        if(model->current.id && (!model->details || model->detailsId!=model->current.id)) {
            c.op=Op::SongDetails;c.id=model->current.id;send(c);
        }
        return;
    case Offline:
        if(page!=Page::Offline)offlineParent=page;
        offlinePage=0;go(Page::Offline);load();return;
    case Quality:go(Page::Quality);return;
    case SetQuality:
        if(index<0 || index>3)return;
        c.op=Op::Quality;c.value=index;send(c);return;
    case Downloads:
        downloadSelection=model->downloading || (page==Page::Menu && model->downloadSong.id)?
                          model->downloadSong:model->current;
        downloadsParent=page;go(Page::Downloads);return;
    case DownloadRow:{
        auto *view=activeList();
        if(page!=Page::Results || !view || !view->ready || index<0 || unsigned(index)>=view->count)return;
        downloadSelection=view->items[index];downloadsParent=page;go(Page::Downloads);
        if(model->downloading) {
            if(model->downloadSong.id!=downloadSelection.id)strlcpy(hint,"请先等待当前下载完成",sizeof(hint));
            downloadSelection=model->downloadSong;
            return;
        }
        c.op=Op::Download;c.id=downloadSelection.id;c.downloadSong=downloadSelection;
        send(c);return;
    }
    case Download:
        if(!downloadSelection.id||model->downloading)return;
        c.op=Op::Download;c.id=downloadSelection.id;c.downloadSong=downloadSelection;send(c);dirty=true;return;
    case CancelDownload:send({Op::CancelDownload});dirty=true;return;
    case Volume:go(Page::Volume);return;
    case Search:go(Page::Search);return;
    case Chart:go(Page::Charts);return;
    case ChartPick:
        list={Op::Playlist};list.id=index?3778678:19723756;
        strlcpy(listName,index?"热歌榜":"飙升榜",sizeof(listName));
        catalogParent=Page::Charts; go(Page::Results);load();return;
    case Submit:
        if(!edit||!*lv_textarea_get_text(edit))return;
        strlcpy(query,lv_textarea_get_text(edit),sizeof(query)); list={Op::Search};
        strlcpy(list.query,query,sizeof(list.query));strlcpy(listName,"搜索结果",sizeof(listName));
        catalogParent=Page::Search;go(Page::Results);load();return;
    case Daily:
        list={Op::Daily};strlcpy(listName,"每日推荐",sizeof(listName));
        catalogParent=page;go(Page::Results);load();return;
    case Library:
        libraryPage=0;go(Page::Lists);load();return;
    case Recent:recentParent=page;go(Page::Recent);load();return;
    case Queue:go(Page::Queue);load();return;
    case Account:
        if(page!=Page::Account)accountParent=page;
        go(Page::Account);send({Op::Account});return;
    case WebAccess:
        webParent=page;
        go(Page::WebAccess);
        send({Op::WebCheck});
        return;
    case WebLogin:
        if(page!=Page::WebAccess && page!=Page::WebQr)return;
        if((waiting && flight.op==Op::WebQr)||(deferred && pending.op==Op::WebQr))return;
        go(Page::WebQr);send({Op::WebQr});return;
    case WebCheck:send({Op::WebCheck});dirty=true;return;
    case WebForget:
        if(confirmForget){send({Op::WebForget,model->user});confirmForget=false;}else confirmForget=true;
        dirty=true;return;
    case Login:
        go(Page::Qr);
        if(!model->qr[0]&&!model->needsVerification)send({Op::Qr});
        return;
    case CheckVerification:send({Op::CheckVerification});dirty=true;return;
    case Forget:
        if(confirmForget){send({Op::Forget});confirmForget=false;}
        else confirmForget=true;
        dirty=true;return;
    case Retry:load(Load::Reload);return;
    case Row: {
        auto *view=activeList();
        if(!view||!view->ready||index<0||unsigned(index)>=view->count)return;
        const auto &item=view->items[index];
        if(page==Page::Lists) {
            list={Op::Playlist};list.personal=true;list.id=item.id;
            strlcpy(listName,item.name,sizeof(listName));
            catalogParent=Page::Lists;go(Page::Results);load();return;
        }
        if(page==Page::Recent||page==Page::Queue||page==Page::Offline) {
            c.op=page==Page::Recent?Op::PlayRecentIndex:page==Page::Offline?Op::PlayOffline:Op::PlayQueueIndex;
            c.value=index;
        } else {
            c=view->request;
            c.sourceOp=c.op; c.sourceId=c.id; c.op=Op::Play;
        }
        c.id=item.id;
        const auto source=page;
        if(send(c)) {
            if(source!=Page::Queue)playerParent=source;
            if(c.op!=Op::PlayQueueIndex)views->queue.ready=false;
            playerNotice[0]=0;go(Page::Player);
        }
        return;
    }
    case PagePrev:case PageNext: {
        auto *view=activeList();
        if(!view||!view->ready)return;
        const int step=a==PageNext?1:-1;
        if((step>0 && !view->more)||(step<0 && view->request.value<=0))return;
        if(page==Page::Lists)libraryPage+=step;
        else if(page==Page::Results)list.value+=step;
        else if(page==Page::Offline)offlinePage+=step;
        else return;
        load();return;
    }
    case Toggle:
        if(!model->current.id)select(Recent,0);
        else send({Op::Toggle});
        return;
    case Prev:case Next:c.op=Op::Skip;c.value=a==Next?1:-1;break;
    case Quieter:case Louder:c.op=Op::Volume;c.value=a==Louder?5:-5;break;
    case Mode:c.op=Op::CycleMode;break;
    }
    send(c);
}
void CloudMusic::tick(lv_timer_t *t) {
    auto *s=static_cast<CloudMusic *>(lv_timer_get_user_data(t));
    if(!s->visible||!s->model)return;
    if(s->session&&s->session->done.load()) {
        s->session=ncm::Session::start();
        for(auto *v:{&s->views->catalog,&s->views->library,&s->views->recent,&s->views->queue,&s->views->offline})v->ready=false;
        s->waiting=0; s->deferred=false; s->playerNotice[0]=0; s->dirty=true;
        if(s->activeList())s->load();
    }
    if(!s->session){if(s->dirty)s->draw();return;}
    auto &m=*s->model;
    const auto oldState=m.playback;
    const auto oldSong=m.current.id,oldUser=m.user;
    const auto oldPosition=m.position;
    const auto *previousDetails=m.details.get();
    const size_t oldCreditSize=m.downloadCredit.size();
    const bool wasDownloading=m.downloading,wasOffline=m.offlinePlayback;
    const unsigned oldBitrate=m.actualBitrate,oldQuality=m.quality;
    char previousDownload[sizeof(m.downloadStatus)];
    strlcpy(previousDownload,m.downloadStatus,sizeof(previousDownload));
    const bool hadQr=m.qr[0],hadSession=m.hasSession,neededVerification=m.needsVerification,wasTrial=m.trial;
    const auto oldQrRevision=m.qrRevision;
    const bool oldWebQr=m.webQr;
    const auto oldWebAuthorization=m.webAuthorization;
    char oldWebStatus[sizeof(m.webStatus)];
    if(s->page==Page::WebQr || s->page==Page::WebAccess)strlcpy(oldWebStatus,m.webStatus,sizeof(oldWebStatus));
    else oldWebStatus[0]=0;
    const auto scans=m.authorizedScans;
    char previousStatus[sizeof(m.authStatus)];
    strlcpy(previousStatus,m.authStatus,sizeof(previousStatus));
    if(s->session->read(m)) {
        if(oldUser!=m.user) {
            s->confirmForget=false;
            s->views->library.ready=false;
            if(s->list.personal||s->list.op==Op::Daily)s->views->catalog.ready=false;
        }
        if(s->waiting&&m.completed==s->waiting)s->completed();
        // The worker records a track only after decoded playback advances.
        if(m.playback==HOSINO_MEDIA_PLAYING && m.position>0 &&
           (oldSong!=m.current.id || oldState!=HOSINO_MEDIA_PLAYING || !oldPosition)) {
            s->views->recent.ready=false;
            if(s->page==Page::Recent) {
                // A completed Recent snapshot may have been captured just before pollPlayer().
                if(s->waiting && s->flight.op==Op::Recent && !s->deferred) {
                    s->pending={Op::Recent};s->deferred=true;
                }else s->load();
            }
        }
        if(s->page==Page::WebQr && !m.webQr && (oldWebQr || (!s->waiting && !s->deferred)))s->go(Page::WebAccess);
        if(s->page==Page::Qr && scans!=m.authorizedScans && m.authorizedScans)s->go(Page::Account);
        if((s->page==Page::WebQr||s->page==Page::WebAccess) &&
           (oldWebQr!=m.webQr||oldWebAuthorization!=m.webAuthorization||
            hadQr!=bool(m.qr[0])||oldQrRevision!=m.qrRevision||neededVerification!=m.needsVerification||oldUser!=m.user||
            strcmp(oldWebStatus,m.webStatus)))s->dirty=true;
        if((s->page==Page::Qr||s->page==Page::Account) &&
           (hadQr!=bool(m.qr[0])||oldQrRevision!=m.qrRevision||hadSession!=m.hasSession||neededVerification!=m.needsVerification||
            oldUser!=m.user||strcmp(previousStatus,m.authStatus)))s->dirty=true;
        if(oldSong!=m.current.id || oldState!=m.playback) {
            if(oldSong!=m.current.id)s->playerNotice[0]=0;
            if(m.playback==HOSINO_MEDIA_ERROR && m.notice[0])strlcpy(s->playerNotice,m.notice,sizeof(s->playerNotice));
            if(s->page==Page::Player || s->page==Page::Menu || (s->activeList() && s->page!=Page::Lists) ||
               ((s->page==Page::Lyrics || s->page==Page::Downloads) && oldSong!=m.current.id))s->dirty=true;
        }
        if((s->page==Page::Player||s->page==Page::Menu||s->page==Page::Lyrics||s->page==Page::Downloads) &&
           previousDetails!=m.details.get())s->dirty=true;
        if((s->page==Page::Player||s->page==Page::Quality||s->page==Page::Downloads) &&
           (wasTrial!=m.trial||oldBitrate!=m.actualBitrate||wasOffline!=m.offlinePlayback||oldQuality!=m.quality))s->dirty=true;
        if(wasDownloading && !m.downloading) {
            s->views->offline.ready=false;
            if(s->page==Page::Offline)s->load(Load::Reload);
        }
        if(s->page==Page::Downloads && (oldCreditSize!=m.downloadCredit.size() || wasDownloading!=m.downloading ||
           (!m.downloading && strcmp(previousDownload,m.downloadStatus))))s->dirty=true;
    }
    if(s->dirty)s->draw();
    else if(s->listCachePending)s->cacheList();
    else if(s->page==Page::Player)s->updateTime();
    else if(s->page==Page::Lyrics)s->updateLyrics();
    else if(s->page==Page::Downloads)s->updateDownload();
}
void CloudMusic::updateTime() {
    if(!clockText||!durationText||!progress)return;
    const auto p=model->position/1000,d=model->playDurationMs/1000;
    if(p!=shownPositionSec){
        lv_label_set_text_fmt(clockText,"%u:%02u",unsigned(p/60),unsigned(p%60));
        shownPositionSec=p;
    }
    if(d!=shownDurationSec){
        if(d)lv_label_set_text_fmt(durationText,"%u:%02u",unsigned(d/60),unsigned(d%60));
        else lv_label_set_text(durationText,"--:--");
        shownDurationSec=d;
    }
    const uint64_t width=w-24;
    const int filled=model->playDurationMs?int(std::min(width,width*model->position/model->playDurationMs)):0;
    lv_bar_set_value(progress,filled,LV_ANIM_OFF);
    if(meter && model->playback==HOSINO_MEDIA_PLAYING) {
        const unsigned beat=lv_tick_get()/240;
        if(lastBeat!=beat) {
            lastBeat=beat;
            lv_obj_invalidate(meter);
        }
    }
}

void CloudMusic::drawHome(int height) {
    constexpr int gap=8,mini=58;
    const auto &m=*model;
    const bool hasSong=m.current.id!=0;
    const int shelf=height-(hasSong?mini+gap:0);
    const int recentH=std::clamp(shelf/4,52,72), toolsH=std::clamp(shelf/3,62,102);
    const int hero=shelf-toolsH-recentH-2*gap;
    auto *daily=button(body,0,0,w,hero,Daily,0,0x953644,18);
    const int discSize=std::min({hero-12,w/3,128});
    disc(daily,w-discSize-17,(hero-discSize)/2,discSize);
    const int titleWidth=w-discSize-51, firstLine=(hero-57)/2;
    lv_obj_set_pos(glyph(daily,music_glyph::Daily,Text),18,firstLine);
    const time_t today=time(nullptr);
    struct tm local{};
    if(today>1609459200 && localtime_r(&today,&local)) {
        char date[32];
        snprintf(date,sizeof(date),"%d月%d日",local.tm_mon+1,local.tm_mday);
        text(daily,date,49,firstLine+1,titleWidth-31,nullptr,0xffdad7);
    }
    truncate(text(daily,"每日推荐",18,firstLine+30,titleWidth,titleFont(),Text),27);

    static const struct {
        const char *title;
        Action action;
        const lv_image_dsc_t *image;
        uint32_t color;
    } tools[]={
        {"排行榜",Chart,&music_glyph::Charts,0xd5c6ff},
        {"我的歌单",Library,&music_glyph::Library,Rose},
        {"离线音乐",Offline,&music_glyph::Offline,0xb9d6ad},
        {"下载管理",Downloads,&music_glyph::Downloads,0xbed4ee}
    };
    const int toolsY=hero+gap;
    for(int i=0;i<4;++i) {
        const int x=i*w/4, width=(i+1)*w/4-x;
        auto *tool=button(body,x,toolsY,width,toolsH,tools[i].action,0,Bg,12);
        const int iconY=(toolsH-58)/2;
        auto *well=box(tool,(width-36)/2,iconY,36,36,LV_RADIUS_CIRCLE,Surface);
        lv_obj_center(glyph(well,*tools[i].image,tools[i].color));
        auto *name=text(tool,tools[i].title,0,iconY+39,width,nullptr,Text);
        centerText(name);truncate(name,22);
    }

    auto *recent=button(body,0,shelf-recentH,w,recentH,Recent,0,Surface,14);
    lv_obj_align(glyph(recent,music_glyph::Recent,Rose),LV_ALIGN_LEFT_MID,14,0);
    const auto &history=views->recent;
    const bool hasHistory=history.ready && history.count && history.items[0].name[0];
    const int recentX=51,recentW=w-recentX-40, recentY=(recentH-(hasHistory?47:27))/2;
    truncate(text(recent,"最近播放",recentX,recentY,recentW,titleFont(),Text),27);
    if(hasHistory)truncate(text(recent,history.items[0].name,recentX,recentY+27,recentW,nullptr,Muted),20);
    auto *arrow=text(recent,LV_SYMBOL_RIGHT,0,0,16,&lv_font_montserrat_14,Muted);
    lv_obj_align(arrow,LV_ALIGN_RIGHT_MID,-12,0);
    if(!hasSong)return;

    const int toggleW=58, miniY=height-mini;
    auto *now=button(body,0,miniY,w-toggleW-5,mini,ReturnPlayer,0,0x33292d,16);
    const int side=mini-12;
    auto *art=box(now,6,6,side,side,7,Surface);
    drawArtwork(art,side);
    const int tx=side+17,tw=w-toggleW-tx-20;
    auto *song=text(now,m.current.name,tx,6,tw,titleFont(),Text);
    truncate(song,26);
    auto *by=text(now,m.current.by,tx,32,tw,nullptr,Muted);
    truncate(by,22);
    const bool playing=m.playback==HOSINO_MEDIA_PLAYING;
    key(body,playing?LV_SYMBOL_PAUSE:LV_SYMBOL_PLAY,w-toggleW,miniY,toggleW,mini,Toggle,0,true,&lv_font_montserrat_22);
}
void CloudMusic::releaseArtwork() {
    if(coverDescriptor.data)lv_image_cache_drop(&coverDescriptor);
    coverDescriptor={};
    displayedDetails.reset();
}
void CloudMusic::drawArtwork(lv_obj_t *parent,int size) {
    const auto &detail=model->details;
    if(!detail || detail->id!=model->current.id || !detail->cover) {
        disc(parent,0,0,size);
        return;
    }
    displayedDetails=detail;
    constexpr int side=ncm::SongDetails::CoverSize;
    coverDescriptor.header.magic=LV_IMAGE_HEADER_MAGIC;
    coverDescriptor.header.cf=LV_COLOR_FORMAT_RGB565;
    coverDescriptor.header.w=coverDescriptor.header.h=side;
    coverDescriptor.header.stride=side*2;
    coverDescriptor.data_size=side*side*2;
    coverDescriptor.data=detail->cover.get();
    auto *art=lv_image_create(parent);
    lv_image_set_src(art,&coverDescriptor);
    lv_obj_remove_flag(art,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
    if(size!=side)lv_image_set_scale(art,size*LV_SCALE_NONE/side);
    lv_obj_center(art);
}
void CloudMusic::drawPlayer(int height) {
    const auto &m=*model;
    const bool hasSong=m.current.id!=0, playing=m.playback==HOSINO_MEDIA_PLAYING;
    const int dockHeight=50, dockY=height-dockHeight;
    const int playSize=64, controlsY=dockY-11-playSize, barY=controlsY-37;
    const int sleeveH=barY-13, artSize=std::clamp(sleeveH-20,76,128);
    const int artX=12, artY=(sleeveH-artSize)/2, copyX=artX+artSize+19;
    const int copyW=w-copyX-10;
    auto *sleeve=button(body,0,0,w,sleeveH,Lyrics,0,0x2a2428,18);
    const bool covered=hasSong && m.details && m.details->id==m.current.id && m.details->cover;
    auto *art=box(sleeve,artX,artY,artSize,artSize,10,covered?Raised:Wine);
    lv_obj_set_style_clip_corner(art,true,0);
    if(covered)drawArtwork(art,artSize);
    else {
        const int inset=7;
        disc(art,inset,inset,artSize-2*inset);
    }

    const char *state=playing?"正在播放":
                      m.playback==HOSINO_MEDIA_OPENING?(m.offlinePlayback?"正在打开文件…":
                          m.actualBitrate?"正在缓冲音频…":"正在获取音源…"):
                      m.playback==HOSINO_MEDIA_PAUSED?"已暂停":
                      m.playback==HOSINO_MEDIA_ERROR?"播放失败":
                      m.playback==HOSINO_MEDIA_FINISHED?"播放结束":"播放";
    char stream[80]{};
    if(hasSong) {
        const char *origin=m.trial?"试听片段 ":m.offlinePlayback?"TF 离线 ":"";
        if(m.actualBitrate)snprintf(stream,sizeof(stream),"%s%s  %u kbps",origin,m.format,unsigned(m.actualBitrate/1000));
        else snprintf(stream,sizeof(stream),"%s%s",origin,m.format);
    }
    const bool showWebLogin=m.playback==HOSINO_MEDIA_ERROR && m.webLoginNeeded &&
        (m.webAuthorization==WebAuthorization::Missing || m.webAuthorization==WebAuthorization::Expired);
    const char *detail=showWebLogin?"":hint[0]?hint:m.playback==HOSINO_MEDIA_ERROR && m.notice[0]?
                       m.notice:playerNotice[0]?playerNotice:stream;
    auto *song=text(sleeve,hasSong?m.current.name:"尚未选择歌曲",copyX,0,copyW,titleFont(),Text);
    lv_obj_set_style_text_line_space(song,0,0);
    lv_obj_update_layout(song);
    const int titleH=std::min<int>(lv_obj_get_height(song),sleeveH>=143?52:28);
    truncate(song,titleH);
    const int stateH=hasSong?27:0, detailH=*detail?24:0;
    const int stateY=std::max(4,(sleeveH-stateH-titleH-5-22-detailH)/2);
    if(playing) {
        meter=box(sleeve,copyX,stateY+3,18,16,0,Surface);
        lv_obj_set_style_bg_opa(meter,LV_OPA_TRANSP,0);
        lastBeat=lv_tick_get()/240;
        lv_obj_add_event_cb(meter,[](lv_event_t *e){
            constexpr int heights[]={5,9,15,11,7,13,8,4};
            const auto phase=*static_cast<const unsigned *>(lv_event_get_user_data(e));
            lv_area_t bounds;
            lv_obj_get_coords(static_cast<lv_obj_t *>(lv_event_get_current_target(e)),&bounds);
            lv_draw_rect_dsc_t ink;
            lv_draw_rect_dsc_init(&ink);
            ink.bg_color=lv_color_hex(Rose);
            ink.radius=1;
            auto *layer=lv_event_get_layer(e);
            for(unsigned i=0;i<4;++i){
                const int x=bounds.x1+int(i)*5;
                const int height=heights[(phase+i*3)%8];
                lv_area_t bar{x,bounds.y2-height+1,x+2,bounds.y2};
                lv_draw_rect(layer,&ink,&bar);
            }
        },LV_EVENT_DRAW_MAIN,&lastBeat);
    }
    if(hasSong)text(sleeve,state,copyX+(playing?26:0),stateY,copyW-(playing?26:0),nullptr,Rose);
    lv_obj_set_y(song,stateY+stateH);
    const int byY=stateY+stateH+titleH+5;
    auto *artist=text(sleeve,hasSong?m.current.by:"点击播放，打开最近播放",copyX,byY,copyW,nullptr,Muted);
    truncate(artist,22);
    if(*detail)truncate(text(sleeve,detail,copyX,byY+24,copyW,nullptr,Rose),22);

    if(showWebLogin){
        key(body,"授权网页播放",12,barY-6,w-24,40,WebAccess,0,true);
    }else{
        progress=lv_bar_create(body);lv_obj_set_pos(progress,12,barY);lv_obj_set_size(progress,w-24,5);
        lv_bar_set_range(progress,0,w-24);
        lv_obj_set_style_bg_color(progress,lv_color_hex(Raised),LV_PART_MAIN);
        lv_obj_set_style_bg_opa(progress,LV_OPA_COVER,LV_PART_MAIN);
        lv_obj_set_style_bg_color(progress,lv_color_hex(Rose),LV_PART_INDICATOR);
        clockText=text(body,"",12,barY+9,76,&lv_font_montserrat_14,Muted);
        durationText=text(body,"",w-88,barY+9,76,&lv_font_montserrat_14,Muted);
        lv_obj_set_style_text_align(durationText,LV_TEXT_ALIGN_RIGHT,0);
        shownPositionSec=shownDurationSec=UINT32_MAX;
        updateTime();
    }

    const int center=w/2, wing=std::min(88,(w-178)/2), nav=52, keyY=controlsY+(playSize-nav)/2;
    const int prevX=(wing+center-playSize/2-nav)/2;
    auto *mode=button(body,0,keyY,wing,nav,Mode,0,Bg,14);
    auto *modeText=text(mode,modeName(m.mode),0,0,wing,nullptr,Muted);
    centerText(modeText);lv_obj_center(modeText);
    auto *prev=key(body,LV_SYMBOL_PREV,prevX,keyY,nav,nav,Prev,0,false,&lv_font_montserrat_20);
    auto *next=key(body,LV_SYMBOL_NEXT,w-prevX-nav,keyY,nav,nav,Next,0,false,&lv_font_montserrat_20);
    if(!hasSong) {
        for(auto *skip:{prev,next}) {
            lv_obj_set_style_bg_color(skip,lv_color_hex(Surface),LV_STATE_DISABLED);
            lv_obj_set_style_opa(skip,LV_OPA_50,LV_STATE_DISABLED);
            lv_obj_add_state(skip,LV_STATE_DISABLED);
        }
    }
    auto *play=button(body,center-playSize/2,controlsY,playSize,playSize,Toggle,0,Red,LV_RADIUS_CIRCLE);
    auto *mark=text(play,playing?LV_SYMBOL_PAUSE:LV_SYMBOL_PLAY,0,0,40,&lv_font_montserrat_22,Text);
    centerText(mark);lv_obj_align(mark,LV_ALIGN_CENTER,playing?0:2,0);
    auto *quality=button(body,w-wing,keyY,wing,nav,Quality,0,Bg,14);
    lv_obj_align(glyph(quality,music_glyph::Quality,Rose),LV_ALIGN_LEFT_MID,7,0);
    auto *qName=text(quality,"音质",0,0,wing-35,nullptr,Text);
    lv_obj_align(qName,LV_ALIGN_LEFT_MID,35,0);

    box(body,10,dockY-5,w-20,1,0,Raised);
    const int cell=w/4;
    shortcut(body,"曲库",0,dockY,cell,dockHeight,Menu);
    shortcut(body,"歌词",cell,dockY,cell,dockHeight,Lyrics);
    shortcut(body,"下载",2*cell,dockY,cell,dockHeight,Downloads);
    shortcut(body,"队列",3*cell,dockY,w-3*cell,dockHeight,Queue);
}
void CloudMusic::drawLyrics(int height) {
    const auto &m=*model;
    activeLyric=-2;
    if(!m.current.id || !m.details || m.details->id!=m.current.id || m.details->lyrics.empty()) {
        const bool loading=(waiting&&flight.op==Op::SongDetails)||(deferred&&pending.op==Op::SongDetails);
        const char *message=!m.current.id?"播放后查看歌词":loading?"正在读取歌词…":"暂无歌词";
        centerText(text(body,message,12,height/2-16,w-24,nullptr,Muted));
        if(m.current.id && !loading && (!m.details || m.details->id!=m.current.id))
            key(body,"重新读取",(w-134)/2,height/2+24,134,44,Lyrics);
        return;
    }
    const auto &lines=m.details->lyrics;
    if(lyricSong!=m.current.id){lyricBrowsing=lyricHeld=false;lyricSong=m.current.id;}
    const bool reuse=!lyricLayout.empty() && measuredLyrics.lock()==m.details &&
                     measuredWidth==w && lyricViewport==height;
    boundFirst=-1;
    lyricViewport=height;
    lyricPane=box(body,0,0,w,lyricViewport,0,Bg);
    lv_obj_add_flag(lyricPane,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE|LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_remove_flag(lyricPane,LV_OBJ_FLAG_SCROLL_ELASTIC|LV_OBJ_FLAG_SCROLL_CHAIN_VER);
    lv_obj_set_scroll_dir(lyricPane,LV_DIR_VER);
    lv_obj_set_scrollbar_mode(lyricPane,LV_SCROLLBAR_MODE_OFF);

    lyricLead=lines.front().ms>0?1:0;
    if(!reuse){
        lyricLayout.assign(lines.size()+lyricLead,LyricLayout{});
        std::string scratch;
        int bottom=0;
        for(size_t i=0;i<lyricLayout.size();++i){
            auto &row=lyricLayout[i];
            const char *line=int(i)<lyricLead?"前奏":lines[i-lyricLead].text.c_str();
            int used=0;
            eachLyricPart(line,scratch,[&](int part,const char *value){
                auto *font=part==0?titleFont():bodyFont();
                lv_point_t size{};
                lv_text_get_size(&size,value,font,0,0,w-32,LV_TEXT_FLAG_NONE);
                row.partHeights[part]=std::max<int>(size.y,lv_font_get_line_height(font));
                used+=(used?4:0)+row.partHeights[part];
            });
            row.height=std::max(48,used+16);
            row.top=i==0?std::max(0,(lyricViewport-row.height)/2):bottom;
            bottom=row.top+row.height;
        }
        measuredLyrics=m.details;
        measuredWidth=w;
    }
    const auto &last=lyricLayout.back();
    const int bottom=last.top+last.height+std::max(0,(lyricViewport-last.height)/2);
    box(lyricPane,0,bottom-1,1,1,0,Bg);
    // A long song has hundreds of time groups. Only create widgets for the viewport.
    lyricSlots.resize(std::min(lyricLayout.size(),size_t((lyricViewport+47)/48+1)));
    for(auto &slot:lyricSlots){
        slot.row=box(lyricPane,4,0,w-8,48,12,Wine);
        lv_obj_set_style_bg_opa(slot.row,LV_OPA_TRANSP,0);
        lv_obj_add_flag(slot.row,LV_OBJ_FLAG_HIDDEN);
        for(int j=0;j<3;++j){
            slot.part[j]=text(slot.row,"",12,0,w-32,j==0?titleFont():bodyFont(),Muted);
            lv_obj_set_style_text_line_space(slot.part[j],0,0);
            centerText(slot.part[j]);
        }
    }
    for(auto code:{LV_EVENT_PRESSED,LV_EVENT_RELEASED,LV_EVENT_PRESS_LOST,LV_EVENT_SCROLL})
        lv_obj_add_event_cb(lyricPane,lyricScrollEvent,code,this);
    lv_obj_update_layout(lyricPane);
    if(lyricBrowsing)lv_obj_scroll_to_y(lyricPane,lyricBrowseY,LV_ANIM_OFF);
    updateLyrics();
    bindLyricRows();
    updateLyricHeader();
}

void CloudMusic::updateLyricHeader() {
    if(!lyricFollow)return;
    const bool showing=!lv_obj_has_flag(lyricFollow,LV_OBJ_FLAG_HIDDEN);
    if(showing!=lyricBrowsing){
        if(lyricBrowsing)lv_obj_remove_flag(lyricFollow,LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(lyricFollow,LV_OBJ_FLAG_HIDDEN);
        const int width=w-58-(lyricBrowsing?100:6);
        lv_obj_set_width(lyricTitle,width);
        lv_obj_set_width(lyricArtist,width);
    }
    if(!lyricBrowsing){
        if(lyricPreview!=-2)lv_label_set_text(lyricArtist,model->current.by);
        lyricPreview=-2;
        return;
    }
    if(lyricLayout.empty() || !model->details)return;
    const int center=lyricBrowseY+lyricViewport/2;
    auto it=std::upper_bound(lyricLayout.begin(),lyricLayout.end(),center,
        [](int y,const LyricLayout &row){return y<row.top;});
    const int index=std::max(0,int(it-lyricLayout.begin())-1)-lyricLead;
    if(index==lyricPreview)return;
    lyricPreview=index;
    const unsigned sec=index<0?0:model->details->lyrics[index].ms/1000;
    lv_label_set_text_fmt(lyricArtist,"歌词位置  %u:%02u",sec/60,sec%60);
}

int CloudMusic::lyricTargetY() const {
    if(lyricLayout.empty())return 0;
    int i=std::clamp(activeLyric+lyricLead,0,int(lyricLayout.size())-1);
    const auto &row=lyricLayout[i];
    return std::max(0,row.top-std::max(0,(lyricViewport-row.height)/2));
}

void CloudMusic::bindLyricRows() {
    if(!lyricPane || lyricSlots.empty() || !model->details)return;
    const int y=lv_obj_get_scroll_y(lyricPane);
    auto first=std::lower_bound(lyricLayout.begin(),lyricLayout.end(),y,
        [](const LyricLayout &row,int top){return row.top+row.height<=top;});
    const int start=int(first-lyricLayout.begin());
    if(start==boundFirst && activeLyric==boundActive)return;
    boundFirst=start;
    boundActive=activeLyric;
    std::string scratch;
    for(int i=start;i<start+int(lyricSlots.size());++i){
        // Stable slot mapping keeps rows that are still visible intact during a drag.
        auto &slot=lyricSlots[i%lyricSlots.size()];
        if(i>=int(lyricLayout.size())){
            if(slot.index>=0){lv_obj_add_flag(slot.row,LV_OBJ_FLAG_HIDDEN);slot.index=-1;}
            continue;
        }
        const auto &row=lyricLayout[i];
        const bool active=i==activeLyric+lyricLead;
        if(slot.index!=i){
            if(slot.index<0)lv_obj_remove_flag(slot.row,LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_y(slot.row,row.top);
            lv_obj_set_height(slot.row,row.height-2);
            int block=0;
            for(int j=0;j<3;++j) {
                const int ph=row.partHeights[j];
                if(ph)block+=(block?4:0)+ph;
                else lv_obj_add_flag(slot.part[j],LV_OBJ_FLAG_HIDDEN);
            }
            int lineY=(row.height-2-block)/2;
            const char *line=i<lyricLead?"前奏":model->details->lyrics[i-lyricLead].text.c_str();
            eachLyricPart(line,scratch,[&](int part,const char *value){
                auto *label=slot.part[part];
                lv_label_set_text(label,value);
                lv_obj_set_y(label,lineY);
                lv_obj_set_height(label,row.partHeights[part]);
                lv_obj_remove_flag(label,LV_OBJ_FLAG_HIDDEN);
                lineY+=row.partHeights[part]+4;
            });
        }
        if(slot.index<0 || slot.highlighted!=active){
            lv_obj_set_style_bg_opa(slot.row,active?LV_OPA_COVER:LV_OPA_TRANSP,0);
            for(int j=0;j<3;++j){
                const uint32_t ink=active?(j==0?Text:j==1?Rose:0xe7d6c2):(j==0?0xd4cdcf:j==1?0xad989a:Muted);
                lv_obj_set_style_text_color(slot.part[j],lv_color_hex(ink),0);
            }
        }
        slot.index=i;slot.highlighted=active;
    }
}

void CloudMusic::lyricScrollEvent(lv_event_t *e) {
    auto *s=static_cast<CloudMusic *>(lv_event_get_user_data(e));
    if(!s->visible || !s->lyricPane || s->page!=Page::Lyrics ||
       lv_event_get_current_target(e)!=s->lyricPane)return;
    switch(lv_event_get_code(e)){
    case LV_EVENT_PRESSED:
        lv_obj_stop_scroll_anim(s->lyricPane);
        s->lyricBrowsing=s->lyricHeld=true;
        s->lyricBrowseY=lv_obj_get_scroll_y(s->lyricPane);
        s->lyricLastTouch=lv_tick_get();
        s->updateLyricHeader();
        break;
    case LV_EVENT_RELEASED:case LV_EVENT_PRESS_LOST:
        s->lyricHeld=false;
        s->lyricLastTouch=lv_tick_get();
        break;
    case LV_EVENT_SCROLL:
        if(s->lyricBrowsing){
            s->lyricBrowseY=lv_obj_get_scroll_y(s->lyricPane);
            s->lyricLastTouch=lv_tick_get();
            s->updateLyricHeader();
        }
        s->bindLyricRows();
        break;
    default:break;
    }
}

void CloudMusic::updateLyrics() {
    if(!lyricPane || lyricLayout.empty() || !model->details || model->details->id!=model->current.id)return;
    const auto &lines=model->details->lyrics;
    const uint64_t position=uint64_t(model->position)+model->trialStartMs;
    auto next=std::upper_bound(lines.begin(),lines.end(),position,
        [](uint64_t ms,const ncm::LyricLine &line){return ms<line.ms;});
    const int current=int(next-lines.begin())-1;
    const bool initial=activeLyric==-2,changed=activeLyric!=current;
    activeLyric=current;
    const bool resume=lyricBrowsing && !lyricHeld && lv_tick_elaps(lyricLastTouch)>=4000;
    if(resume){lyricBrowsing=false;updateLyricHeader();}
    if(!lyricBrowsing && (changed || resume))
        lv_obj_scroll_to_y(lyricPane,lyricTargetY(),initial?LV_ANIM_OFF:LV_ANIM_ON);
    if(changed)bindLyricRows();
}
void CloudMusic::drawDownloads(int height) {
    const auto &m=*model;
    auto *well=box(body,0,0,w,106,17,Surface);
    auto *badge=box(well,12,10,38,38,LV_RADIUS_CIRCLE,Wine);
    lv_obj_center(glyph(badge,music_glyph::Downloads,Rose));
    const auto &target=m.downloading?m.downloadSong:downloadSelection;
    const bool selectedOffline=target.id && m.offlinePlayback && target.id==m.current.id && downloadsParent!=Page::Results;
    auto *song=text(well,target.id?target.name:"尚未选择歌曲",60,17,w-74,titleFont(),Text);
    truncate(song,29);
    downloadLabel=text(well,"",14,49,w-28,nullptr,Muted);
    truncate(downloadLabel,44);
    downloadBar=lv_bar_create(well);lv_obj_set_pos(downloadBar,14,93);lv_obj_set_size(downloadBar,w-28,4);
    lv_obj_set_style_bg_color(downloadBar,lv_color_hex(Raised),LV_PART_MAIN);
    lv_obj_set_style_bg_color(downloadBar,lv_color_hex(Rose),LV_PART_INDICATOR);
    updateDownload();
    if(m.downloading)key(body,"取消下载",0,116,w,46,CancelDownload);
    else if(downloadsParent==Page::Results && m.downloadSong.id==target.id && m.downloadPercent==100)
        key(body,"返回歌曲列表",0,116,w,46,Back);
    else if(target.id && !selectedOffline)key(body,"下载这首歌",0,116,w,46,Download,0,true);
    else if(!target.id)key(body,"去曲库选歌",0,116,w,46,Menu);
    else key(body,"返回播放",0,116,w,46,ReturnPlayer);
    tile(body,"TF 卡离线音乐",nullptr,0,171,w,56,Offline,0,0x39362c,0xd6c79a);
    int y=241;
    const auto &credit=(selectedOffline && m.details && m.details->id==target.id && !m.details->credit.empty())
                        ?m.details->credit:m.downloadCredit;
    if(!credit.empty() && (m.downloadSong.id==target.id || selectedOffline)) {
        text(body,"歌曲来源",10,y,w-20,nullptr,Rose);
        auto *source=text(body,credit.c_str(),10,y+26,w-20,nullptr,Text);
        lv_label_set_long_mode(source,LV_LABEL_LONG_MODE_WRAP);
        lv_obj_update_layout(source);y+=lv_obj_get_height(source)+43;
    }
    if(height>=260)text(body,"可将 MP3、FLAC 复制到 TF 卡的 Music 文件夹。",10,y,w-20,nullptr,Muted);
}
void CloudMusic::updateDownload() {
    if(!downloadLabel || !downloadBar)return;
    const auto &m=*model;
    char status[180];
    const auto &target=m.downloading?m.downloadSong:downloadSelection;
    const bool same=target.id && target.id==m.downloadSong.id;
    const char *message=hint[0]?hint:same && m.downloadStatus[0]?m.downloadStatus:
                        m.offlinePlayback && m.current.id==target.id?"正在播放 TF 卡音乐":"歌曲将保存到 TF 卡";
    if(m.downloading && m.downloadPercent>=0)
        snprintf(status,sizeof(status),"%s   %d%%",message,m.downloadPercent);
    else strlcpy(status,message,sizeof(status));
    if(strcmp(lv_label_get_text(downloadLabel),status))lv_label_set_text(downloadLabel,status);
    lv_bar_set_value(downloadBar,same?std::clamp(int(m.downloadPercent),0,100):0,LV_ANIM_OFF);
}
void CloudMusic::drawQuality() {
    const auto &m=*model;
    for(int i=0;i<4;++i) {
        const bool selected=unsigned(i)==m.quality;
        auto *row=button(body,0,i*54,w,50,SetQuality,i,selected?Wine:Surface,12);
        for(int level=0;level<4;++level) {
            const int barH=6+level*4;
            box(row,15+level*6,33-barH,4,barH,1,level<=i?(selected?Rose:Muted):Raised);
        }
        auto *name=text(row,qualityNames[i],48,0,w-96,nullptr,Text);
        lv_obj_align(name,LV_ALIGN_LEFT_MID,54,0);
        if(selected) {
            auto *check=text(row,LV_SYMBOL_OK,0,0,25,&lv_font_montserrat_20,Rose);
            lv_obj_align(check,LV_ALIGN_RIGHT_MID,-13,0);
        }
    }
    text(body,"重新点播或下载时使用所选音质。",12,227,w-24,nullptr,Muted);
    char stream[120]{};
    if(m.actualBitrate)snprintf(stream,sizeof(stream),"当前音频   %s   %u kbps%s",m.format,unsigned(m.actualBitrate/1000),m.trial?"   试听片段":"");
    else if(m.format[0])snprintf(stream,sizeof(stream),"当前音频   %s%s",m.format,m.trial?"   试听片段":"");
    if(hint[0] || stream[0]) {
        auto *info=box(body,0,261,w,45,12,Surface);
        auto *line=text(info,hint[0]?hint:stream,0,0,w-24,nullptr,Rose);
        lv_obj_align(line,LV_ALIGN_LEFT_MID,12,0);
    }
}
void CloudMusic::drawList() {
    auto &view=*activeList();
    if(!view.ready || !view.count) {
        const bool loading=!view.ready && ((waiting && sameRequest(view.request,flight)) ||
                                           (deferred && sameRequest(view.request,pending)));
        const auto *symbol=page==Page::Lists?LV_SYMBOL_DIRECTORY:page==Page::Recent?LV_SYMBOL_REFRESH:
                           page==Page::Offline?LV_SYMBOL_SD_CARD:LV_SYMBOL_LIST;
        auto *well=box(body,(w-58)/2,23,58,58,19,Surface);
        auto *icon=text(well,symbol,0,0,58,&lv_font_montserrat_22,Rose);centerText(icon);lv_obj_center(icon);
        const char *message=hint[0]?hint:loading?"正在读取…":view.notice;
        if(!*message)message=page==Page::Recent?"暂无播放记录":page==Page::Queue?"队列为空":
                            page==Page::Offline?"TF 卡中暂无离线歌曲":"暂无内容";
        auto *caption=text(body,message,14,96,w-28,nullptr,Text);centerText(caption);
        if(!loading) {
            if(page==Page::Recent) {
                const int cell=(w-8)/2;
                key(body,"浏览曲库",0,158,cell,46,Menu);
                key(body,"每日推荐",cell+8,158,w-cell-8,46,Daily,0,true);
            } else if(page==Page::Queue)key(body,"返回曲库",(w-152)/2,158,152,46,Menu);
            else if(page==Page::Offline) {
                key(body,"重新读取",(w-152)/2,158,152,46,Retry);
                centerText(text(body,"可将 MP3、FLAC 复制到 TF 卡的 Music 文件夹。",10,218,w-20,nullptr,Muted));
            }
            else {
                const bool needsAccount=(page==Page::Lists||list.op==Op::Daily||list.personal)&&!model->user;
                if(needsAccount) {
                    const int cell=(w-8)/2;
                    key(body,"重新读取",0,158,cell,46,Retry);
                    key(body,"去登录",cell+8,158,w-cell-8,46,Account,0,true);
                } else key(body,"重新读取",(w-152)/2,158,152,46,Retry);
            }
        }
    }
    const bool folders=page==Page::Lists, paginate=view.request.value>0 || (view.ready&&view.more);
    if(paginate) {
        const int footer=48;
        lv_obj_set_height(body,h-Header-footer-6);
        if(view.request.value>0)key(root,"上一页",0,h-footer,94,footer,PagePrev);
        if(view.ready&&view.more)key(root,"下一页",w-94,h-footer,94,footer,PageNext);
        char number[32];
        snprintf(number,sizeof(number),"第 %d 页",view.request.value+1);
        auto *p=text(root,number,100,h-footer+13,w-200,nullptr,Muted);centerText(p);
    }
    if(!view.ready||!view.count)return;
    const bool downloadable=page==Page::Results;
    constexpr int rowH=54,step=57,dock=54;
    listSheet=box(body,0,0,w,(view.count-1)*step+rowH,0,Bg);
    int y=0;
    for(unsigned i=0;i<view.count;++i) {
        const auto &item=view.items[i];
        const bool current=!folders && item.id==model->current.id;
        const int rowWidth=downloadable?w-dock-4:w;
        auto *row=button(listSheet,0,y,rowWidth,rowH,Row,i,current?Wine:0x202023,9);
        int nameX=10;
        if(current || folders || page==Page::Queue) {
            if(folders) {
                auto *icon=glyph(row,music_glyph::Library,0xc4a17f);
                lv_obj_align(icon,LV_ALIGN_LEFT_MID,8,0);
            }else if(current) {
                const char *symbol=model->playback==HOSINO_MEDIA_PLAYING?LV_SYMBOL_VOLUME_MAX:LV_SYMBOL_AUDIO;
                auto *icon=text(row,symbol,0,0,23,&lv_font_montserrat_20,0xee9978);
                lv_obj_align(icon,LV_ALIGN_LEFT_MID,8,0);
            }else {
                char order[16];
                snprintf(order,sizeof(order),"%u",i+1);
                auto *number=text(row,order,0,0,23,&lv_font_montserrat_14,0xb19a83);
                centerText(number);lv_obj_align(number,LV_ALIGN_LEFT_MID,9,0);
            }
            nameX=40;
        }
        const bool hasDuration=!folders && item.duration;
        const int right=hasDuration?53:downloadable?7:30,nameWidth=rowWidth-nameX-right;
        auto *name=text(row,item.name,nameX,item.by[0]?3:15,nameWidth,nullptr,current?Rose:Text);
        truncate(name,23);
        if(item.by[0])truncate(text(row,item.by,nameX,28,nameWidth,nullptr,Muted),21);
        if(downloadable) {
            auto *download=button(listSheet,w-dock,y,dock,rowH,DownloadRow,i,Surface,12);
            lv_obj_center(glyph(download,music_glyph::Downloads,Rose));
        }
        if(hasDuration || !downloadable) {
            char duration[24];
            if(hasDuration) {
                const auto seconds=item.duration/1000;
                snprintf(duration,sizeof(duration),"%u:%02u",unsigned(seconds/60),unsigned(seconds%60));
            }
            auto *tail=text(row,hasDuration?duration:LV_SYMBOL_RIGHT,0,0,right-5,&lv_font_montserrat_14,0xc0a78f);
            lv_obj_set_style_text_align(tail,LV_TEXT_ALIGN_RIGHT,0);lv_obj_align(tail,LV_ALIGN_RIGHT_MID,-8,0);
        }
        y+=step;
    }
    lv_obj_update_layout(body);
    listCachePending=lv_obj_get_scroll_bottom(body)>0 && view.count>4;
    lv_obj_scroll_to_y(body,view.scroll,LV_ANIM_OFF);
    lv_obj_add_event_cb(body,[](lv_event_t *e){
        auto *app=static_cast<CloudMusic *>(lv_event_get_user_data(e));
        auto *container=static_cast<lv_obj_t *>(lv_event_get_current_target(e));
        if(app->visible && app->views && container==app->body && app->page==app->drawnPage) {
            if(auto *list=app->activeList();list && list->ready)list->scroll=lv_obj_get_scroll_y(container);
        }
    },LV_EVENT_SCROLL,this);
}
void CloudMusic::releaseListCache() {
    if(listPixels.data) {
        lv_image_cache_drop(&listPixels);
        heap_caps_free(listPixels.unaligned_data);
        listPixels={};
    }
    listSheet=nullptr;
    listCachePending=false;
}
void CloudMusic::cacheList() {
    if(!listSheet || lv_obj_is_scrolling(body) || lv_anim_get(body,slideBody))return;
    auto *touch=lv_indev_get_next(nullptr);
    while(touch) {
        if(lv_indev_get_state(touch)==LV_INDEV_STATE_PRESSED)return;
        touch=lv_indev_get_next(touch);
    }
    listCachePending=false;
    const auto width=lv_obj_get_width(listSheet),height=lv_obj_get_height(listSheet);
    const auto stride=lv_draw_buf_width_to_stride(width,LV_COLOR_FORMAT_RGB565);
    const size_t bytes=stride*height;
    constexpr auto caps=MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT;
    if(!bytes || bytes>640U*1024U || heap_caps_get_free_size(caps)<bytes+1024U*1024U)return;
    auto *pixels=heap_caps_aligned_alloc(32,bytes,caps);
    if(!pixels)return;
    if(lv_draw_buf_init(&listPixels,width,height,LV_COLOR_FORMAT_RGB565,stride,pixels,bytes)!=LV_RESULT_OK ||
       lv_snapshot_take_to_draw_buf(listSheet,LV_COLOR_FORMAT_RGB565,&listPixels)!=LV_RESULT_OK) {
        heap_caps_free(pixels);listPixels={};return;
    }
    lv_obj_set_style_bg_image_src(listSheet,&listPixels,0);
    // Keep the real row and download buttons above the cached text for hit
    // testing, keyboard focus, gestures and immediate press feedback.
    for(unsigned i=0;i<lv_obj_get_child_count(listSheet);++i) {
        auto *button=lv_obj_get_child(listSheet,i);
        lv_obj_set_style_bg_opa(button,LV_OPA_TRANSP,0);
        lv_obj_set_style_bg_opa(button,LV_OPA_30,LV_STATE_PRESSED);
        lv_obj_set_style_bg_color(button,lv_color_hex(Rose),LV_STATE_PRESSED);
        for(unsigned j=0;j<lv_obj_get_child_count(button);++j)
            lv_obj_set_style_opa_layered(lv_obj_get_child(button,j),LV_OPA_TRANSP,0);
    }
}
void CloudMusic::draw() {
    if(!root||!model||!views)return;
    dirty=false; drawnPage=page;
    lyricFollow=lyricTitle=lyricArtist=nullptr;
    lyricPreview=-2;
    body=edit=clockText=durationText=progress=nullptr;
    downloadLabel=downloadBar=nullptr;
    meter=nullptr;
    if(lyricPane && lyricHeld){lyricHeld=false;lyricLastTouch=lv_tick_get();}
    lyricPane=nullptr;
    lyricSlots.clear();
    if(ime){lv_obj_delete(ime);ime=nullptr;}
    lv_obj_clean(root);
    releaseListCache();
    releaseArtwork();
    const auto &m=*model;
    const char *title="";
    switch(page) {
    case Page::Menu:title="网易云音乐";break;
    case Page::Charts:title="排行榜";break;
    case Page::Player:title="播放器";break;
    case Page::Lyrics:title="同步歌词";break;
    case Page::Offline:title="TF 卡离线音乐";break;
    case Page::Downloads:title="下载管理";break;
    case Page::Quality:title="播放音质";break;
    case Page::Queue:title="播放队列";break;
    case Page::Recent:title="最近播放";break;
    case Page::Results:title=listName;break;
    case Page::Lists:title="我的歌单";break;
    case Page::Search:title="搜索歌曲";break;
    case Page::Volume:title="音量";break;
    case Page::Qr:title=m.needsVerification?"安全验证":"扫码登录";break;
    case Page::WebAccess:title="网页播放授权";break;
    case Page::WebQr:title=m.webQr&&m.needsVerification?"安全验证":"网页播放扫码";break;
    case Page::Account:title="我的账号";break;
    }
    if(page!=Page::Menu)key(root,LV_SYMBOL_LEFT,0,0,48,44,Back,0,false,&lv_font_montserrat_20);
    if(page==Page::Menu) {
        truncate(text(root,title,6,8,w-169,titleFont(),Text),32);
        auto *search=button(root,w-149,0,82,44,Search,0,Surface,18);
        lv_obj_align(glyph(search,music_glyph::Search,Rose),LV_ALIGN_LEFT_MID,7,0);
        auto *name=text(search,"搜索",34,0,44,nullptr,Text);
        lv_obj_align(name,LV_ALIGN_LEFT_MID,35,0);
        key(root,"账号",w-60,0,60,44,Account);
    }else if(page==Page::Lyrics){
        lyricTitle=text(root,m.current.id?m.current.name:title,58,0,w-64,titleFont(),Text);
        truncate(lyricTitle,27);
        lyricArtist=text(root,m.current.by,58,26,w-64,nullptr,Muted);
        truncate(lyricArtist,22);
        lyricFollow=key(root,"回到当前",w-94,0,94,44,FollowLyric,0,true);
        lv_obj_add_flag(lyricFollow,LV_OBJ_FLAG_HIDDEN);
    }else{
        const int inset=page==Page::Search?74:54;
        auto *heading=text(root,title,inset,8,w-2*inset,titleFont(),Text);
        centerText(heading);truncate(heading,32);
    }
    if(page==Page::Player)key(root,LV_SYMBOL_VOLUME_MAX,w-52,0,52,42,Volume,0,false,&lv_font_montserrat_20);
    if(page==Page::Search)key(root,"搜索",w-66,0,66,42,Submit,0,true);
    body=lv_obj_create(root);lv_obj_remove_style_all(body);
    const int bh=h-Header;
    lv_obj_set_pos(body,0,Header);lv_obj_set_size(body,w,bh);lv_obj_set_scroll_dir(body,LV_DIR_VER);
    lv_obj_add_flag(body,LV_OBJ_FLAG_GESTURE_BUBBLE);
    if(page==Page::Player || page==Page::Menu || page==Page::Lyrics)
        lv_obj_remove_flag(body,LV_OBJ_FLAG_SCROLLABLE);
    if(transition) {
        lv_anim_t anim;lv_anim_init(&anim);
        lv_anim_set_var(&anim,body);lv_anim_set_exec_cb(&anim,slideBody);
        lv_anim_set_values(&anim,transition*26,0);lv_anim_set_duration(&anim,170);
        lv_anim_set_path_cb(&anim,lv_anim_path_ease_out);lv_anim_start(&anim);
        transition=0;
    }
    if(!session){text(body,"内存不足，请关闭再重开",8,24,w-16,nullptr,Text);return;}
    if(page==Page::Menu) { drawHome(bh);return; }
    if(page==Page::Player) { drawPlayer(bh);return; }
    if(page==Page::Lyrics) { drawLyrics(bh);return; }
    if(page==Page::Downloads) { drawDownloads(bh);return; }
    if(page==Page::Quality) { drawQuality();return; }
    if(activeList()) { drawList();return; }
    if(page==Page::Charts) {
        tile(body,"飙升榜",LV_SYMBOL_UP,0,0,w,68,ChartPick,0,0x45323a,Rose);
        tile(body,"热歌榜",LV_SYMBOL_AUDIO,0,76,w,68,ChartPick,1,0x45342e,0xffba96);
        return;
    }
    if(page==Page::Search) {
        edit=lv_textarea_create(body);lv_obj_set_pos(edit,0,0);lv_obj_set_size(edit,w,44);lv_textarea_set_one_line(edit,true);
        lv_textarea_set_max_length(edit,30);lv_textarea_set_placeholder_text(edit,"歌名或歌手");lv_textarea_set_text(edit,query);
        lv_obj_set_style_text_font(edit,bodyFont(),0);
        lv_obj_set_style_bg_color(edit,lv_color_hex(Surface),0);lv_obj_set_style_text_color(edit,lv_color_hex(Text),0);
        auto *kbd=lv_keyboard_create(body);lv_obj_set_align(kbd,LV_ALIGN_TOP_LEFT);lv_obj_set_pos(kbd,0,92);
        lv_obj_set_size(kbd,w,std::max(92,bh-96));lv_keyboard_set_textarea(kbd,edit);
        lv_obj_set_style_text_font(kbd,bodyFont(),LV_PART_ITEMS);
#if LV_USE_IME_PINYIN
        ime=lv_ime_pinyin_create(body);lv_ime_pinyin_set_keyboard(ime,kbd);lv_ime_pinyin_set_mode(ime,LV_IME_PINYIN_MODE_K26);
        auto *cand=lv_ime_pinyin_get_cand_panel(ime);lv_obj_set_align(cand,LV_ALIGN_TOP_LEFT);
        lv_obj_set_pos(cand,0,47);lv_obj_set_size(cand,w,40);lv_obj_set_style_text_font(cand,bodyFont(),LV_PART_ITEMS);
#endif
        return;
    }
    const bool authBusy=(waiting&&authCommand(flight.op))||(deferred&&authCommand(pending.op));
    if(page==Page::WebAccess){
        const char *intro="网页播放授权保存在已配对的北京服务器。扫码后，手表将此账号的授权发送到服务器，用于向网易请求在线播放。";
        auto *copy=text(body,intro,8,6,w-16,nullptr,Text);
        lv_obj_update_layout(copy);
        int y=lv_obj_get_height(copy)+20;
        auto *status=text(body,hint[0]?hint:authBusy?"正在核对授权…":m.webStatus[0]?m.webStatus:"待核对服务器授权",
                          8,y,w-16,nullptr,Muted);
        lv_obj_update_layout(status);y+=lv_obj_get_height(status)+15;
        if(authBusy)return;
        if(m.webAuthorization==WebAuthorization::Ready && m.user)
            key(body,confirmForget?"确认解除此账号授权":"解除服务器授权",0,y,w,46,WebForget);
        else if(m.user && (m.webAuthorization==WebAuthorization::Missing || m.webAuthorization==WebAuthorization::Expired))
            key(body,"扫码授权网页播放",0,y,w,50,WebLogin,0,true);
        else{
            key(body,"重试验证",0,y,w,46,WebCheck,0,true);
            if(!m.user)key(body,"我的账号",0,y+52,w,46,Account);
        }
        return;
    }
    if(page==Page::Qr || page==Page::WebQr) {
        const bool web=page==Page::WebQr,show=web==m.webQr;
        const bool verification=show && m.needsVerification;
        int captionY=10;
        if(show && m.qr[0]) {
            const int size=std::min({220,w-16,bh-(verification?122:64)});
            auto *qr=lv_qrcode_create(body);lv_qrcode_set_size(qr,size);lv_qrcode_set_dark_color(qr,lv_color_black());lv_qrcode_set_light_color(qr,lv_color_white());
            lv_qrcode_set_quiet_zone(qr,true);
            lv_obj_set_size(qr,size,size);lv_obj_set_pos(qr,(w-size)/2,6);
            if(lv_qrcode_update(qr,m.qr,strlen(m.qr))==LV_RESULT_OK)captionY=size+16;
            else{lv_obj_delete(qr);text(body,"链接无法显示为二维码",0,0,w,nullptr,Muted);captionY=32;}
        }
        auto *caption=text(body,hint[0]?hint:authBusy?(verification?"正在查询验证结果…":"正在获取二维码…"):
                           web?m.webStatus:m.authStatus,
                           4,captionY,w-8,nullptr,Text);centerText(caption);
        if(!authBusy) {
            if(verification)key(body,"查询验证结果",0,captionY+64,w,44,CheckVerification,0,true);
            else if(!show || !m.qr[0])key(body,"重新获取",0,captionY+64,w,44,web?WebLogin:Login);
        }
        lv_obj_update_layout(body);
        return;
    }
    if(page==Page::Account) {
        text(body,m.user?m.nickname:m.hasSession?"已收到登录凭据":authBusy?"正在检查登录…":"尚未登录",8,8,w-16,titleFont(),Text);
        const char *status=hint[0]?hint:m.authStatus;
        if(*status)text(body,status,8,44,w-16,nullptr,Muted);
        if(!authBusy) {
            if(m.user) {
                key(body,"我的歌单",0,108,w,50,Library,0,true);
                if(m.official)key(body,"网页播放授权",0,166,w,46,WebAccess);
                const char *logout=m.official?(confirmForget?"确认退出服务器账号":"退出服务器账号"):(confirmForget?"确认移除本机登录":"移除本机登录");
                key(body,logout,0,m.official?220:166,w,46,Forget);
            }else if(m.hasSession) {
                key(body,"刷新账号",0,108,w,50,Account,0,true);key(body,"重新扫码",0,166,w,46,Login);
            }else key(body,"手机扫码登录",0,108,w,50,Login,0,true);
        }
        return;
    }
    if(page==Page::Volume) {
        char val[32];snprintf(val,sizeof(val),"%d%%",m.volume);
        centerText(text(body,val,0,30,w,&lv_font_montserrat_22,Text));
        key(body,"音量 −",0,86,(w-8)/2,52,Quieter);
        key(body,"音量 +",(w+8)/2,86,(w-8)/2,52,Louder);
        if(hint[0]||m.notice[0])centerText(text(body,hint[0]?hint:m.notice,0,156,w,nullptr,Muted));
    }
}
}
