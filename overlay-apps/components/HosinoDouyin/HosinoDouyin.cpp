// SPDX-License-Identifier: Apache-2.0
#include "HosinoDouyin.hpp"
#include "dy_control.hpp"
#include "dy_media.h"
#include "dy_keyboard.h"
#include "DyIcons.h"
#include "src/misc/cache/instance/lv_image_cache.h"
#include "dy_library.hpp"
#include "hosino_buttons.h"
#include "hosino_ui_fonts.h"
#include "hosino_chat_fonts.h"
#include "bsp/display.h"
#include "bsp_board_extra.h"
#include "esp_heap_caps.h"
#include "esp_attr.h"
#include "esp_log.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <new>

namespace esp_brookesia::apps {
namespace {
using namespace dy;
constexpr uint32_t Pink=0xff365c, Cyan=0x41e4db, White=0xfafafa, Dim=0xb9bac4, Panel=0x1d1e25;
constexpr const char *names[]={"推荐","关注","精选","搜索","收藏","历史","作者作品","评论","热门"};
constexpr const char *modes[]={"均衡","流畅","清晰"};
enum Action {Menu=1,Search,Star,Comments,Author,Details,Replay,Hide,Next,Prev,Toggle,CloseSheet,
             More,Earlier,Reload,Clear,Confirm,Auto,Share,Like,Quick,Work,Later,Mine,Sort,Input,ResumePref,Sleep,ContinueLast,EraseTerms,
             Channel=40,Quality=60,Library=65,PastTerm=70,Topic=80,TimerChoice=90,Select=100,PickLocal=120,DeleteRow=140,
             WatchRecords=170,AccountReload,AccountBack,AccountNext,AccountDetail,AccountTab=180,AccountPick=190,
             NavHome=203,NavDiscover,NavQuick,NavRecords,NavProfile,NavLater};
constexpr int minutes[]={5,10,15,30,60,0};
constexpr const char *topics[]={"旅行","美食","音乐","萌宠","科技","运动"};
uint32_t serialCounter;
const lv_image_dsc_t *tile(){
    // Both planes must be readable when the desktop scales the 64px tile.
    alignas(16) static EXT_RAM_BSS_ATTR uint8_t buf[64*64*3];
    static const auto image=[]{
        auto note=[](int x,int y){
            int a=x-24,b=y-43,c=x-47,d=y-9;
            int r=a*a+b*b,arc=c*c+d*d;
            return (r<132&&r>21&&(y>=38||x<=27))||
                   (x>=28&&x<=35&&y>=11&&y<=44)||
                   (x>=30&&x<=48&&y>=10&&arc>=80&&arc<=285);
        };
        for(int y=0;y<64;y++)for(int x=0;x<64;x++){
            auto i=y*64+x;
            int a=std::max(0,std::max(15-x,x-48)),b=std::max(0,std::max(15-y,y-48));
            uint16_t c=note(x,y)?0xffff:note(x+3,y+2)?0x2ffb:note(x-3,y-2)?0xf94a:0x0842;
            buf[2*i]=c;buf[2*i+1]=c>>8;buf[8192+i]=a*a+b*b>225?0:255;
        }
        lv_image_dsc_t img{};img.header.magic=LV_IMAGE_HEADER_MAGIC;
        img.header.cf=LV_COLOR_FORMAT_RGB565A8;img.header.w=img.header.h=64;
        img.header.stride=128;img.data_size=sizeof(buf);img.data=buf;return img;
    }();
    return &image;
}
lv_obj_t *box(lv_obj_t *p,int x,int y,int w,int h,uint32_t bg,int radius=0){
    auto *o=lv_obj_create(p);lv_obj_remove_style_all(o);lv_obj_set_pos(o,x,y);lv_obj_set_size(o,w,h);
    lv_obj_remove_flag(o,LV_OBJ_FLAG_SCROLLABLE|LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(o,lv_color_hex(bg),0);lv_obj_set_style_bg_opa(o,LV_OPA_COVER,0);
    lv_obj_set_style_radius(o,radius,0);return o;
}
lv_obj_t *text(lv_obj_t *p,const char *s,int x,int y,int w,uint32_t color=White,const lv_font_t *font=&hosino_font_16){
    auto *o=lv_label_create(p);lv_label_set_text(o,s);lv_obj_set_pos(o,x,y);lv_obj_set_width(o,w);
    lv_obj_set_style_text_color(o,lv_color_hex(color),0);lv_obj_set_style_text_font(o,font,0);
    lv_label_set_long_mode(o,LV_LABEL_LONG_DOT);lv_obj_set_height(o,font->line_height+3);
    lv_obj_remove_flag(o,LV_OBJ_FLAG_CLICKABLE);return o;
}
void visible(lv_obj_t *o,bool show){if(show)lv_obj_remove_flag(o,LV_OBJ_FLAG_HIDDEN);else lv_obj_add_flag(o,LV_OBJ_FLAG_HIDDEN);}
void copy(char *out,size_t n,const char *in){snprintf(out,n,"%s",in?in:"");}
void clockText(char *s,size_t len,uint32_t ms){
    snprintf(s,len,"%u:%02u",unsigned(ms/60000),unsigned(ms/1000%60));
}
lv_obj_t *glyph(lv_obj_t *parent,const lv_image_dsc_t &src,uint32_t color){
    auto *i=lv_image_create(parent);lv_image_set_src(i,&src);
    lv_obj_set_style_image_recolor(i,lv_color_hex(color),0);
    lv_obj_set_style_image_recolor_opa(i,LV_OPA_COVER,0);
    lv_obj_remove_flag(i,LV_OBJ_FLAG_CLICKABLE);
    return i;
}
void centerText(lv_obj_t *o){lv_obj_set_style_text_align(o,LV_TEXT_ALIGN_CENTER,0);}
// Cheap animation, driven by the existing UI timer. No independent callback
// keeps a pointer to the screen after Brookesia has closed it.
int eased(int from,int to,int now,int duration){
    if(now>=duration)return to;
    const int left=duration-now;
    return to+(from-to)*left*left/(duration*duration);
}
}

struct HosinoDouyin::View {
    HosinoDouyin *owner{};
    lv_timer_t *timer{};
    lv_obj_t *root{},*canvas{},*side{},*toast{},*toastLabel{},*loading{},*loadingText{},*loadingHelp{};
    lv_obj_t *sheet{},*kbd{},*progress{},*track{},*time{},*pauseSign{},*saveText{},*saveIcon{};
    lv_obj_t *author{},*caption{},*commentList{};
    lv_obj_t *viewport{},*incoming{},*peekTag{};
    lv_obj_t *peekGlyph{},*loaderDots[2]{},*peekDots[2]{};
    lv_obj_t *meter{},*meterBar{},*meterFill{},*meterText{};
    lv_obj_t *meterName{},*meterIcon{};
    int width=480,height=432,index=0,count=0,offset=0,failures=0,volume=45;
    bool foreground=false,playing=false,paused=false,autoNext=true,more=false,waiting=false;
    bool pausedForSheet=false,keys=false,clean=false,loadingFeed=false,showList=false;
    bool down=false,firstFrame=false,commentWait=false,markWait=false,layoutWide=false;
    bool suppressClick=false,parked=false;
    int pictureW=240,pictureH=426,dragOffset=0,peekDirection=0,settleFrom=0,settleTo=0;
    int settleMs=0,commitDirection=0,lastDot=-1,lastMeter=-1;
    uint32_t settleAt=0,downAt=0,meterAt=0;
    bool moving=false,commitQueued=false,cardWaiting=false,slowNotice=false;
    int startX=0,startY=0,gesture=0,initial=0,pendingVol=-1;
    uint32_t serial=0,toastAt=0,lastTime=~0u,frameStart=0,seekTo=0,priorPos=0,extraId=0;
    Tab tab=Tab::Hot;
    Profile quality=Profile::Standard;
    Item clips[16]{};
    Model model{};
    char query[104]{};
    bool pauseOnReady=false;
#include "dy_chrome.inc"
#include "dy_account.inc"
#include "dy_transitions.inc"
    Sheet timerOrigin=Sheet::None;
    uint32_t startPosition=0;

    lv_obj_t *button(lv_obj_t *parent,int x,int y,int w,int h,const char *label,int action,uint32_t color=Panel){
        auto *o=box(parent,x,y,w,h,color,14);
        lv_obj_add_flag(o,LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_bg_color(o,lv_color_hex(0x484852),LV_STATE_PRESSED);
        lv_obj_set_user_data(o,reinterpret_cast<void *>(static_cast<intptr_t>(action)));
        if(label&&*label){auto *l=text(o,label,0,0,w-4);lv_obj_set_style_text_align(l,LV_TEXT_ALIGN_CENTER,0);lv_obj_center(l);}
        if(parent==side){
            lv_obj_add_flag(o,LV_OBJ_FLAG_PRESS_LOCK);
            for(auto event:{LV_EVENT_PRESSED,LV_EVENT_PRESSING,LV_EVENT_RELEASED,LV_EVENT_PRESS_LOST})
                lv_obj_add_event_cb(o,touch,event,this);
        }
        lv_obj_add_event_cb(o,[](lv_event_t *e){
            auto *v=static_cast<View *>(lv_event_get_user_data(e));
            auto *target=static_cast<lv_obj_t *>(lv_event_get_current_target(e));
            if(v->foreground&&!(lv_obj_get_parent(target)==v->side&&v->suppressClick)&&
               !(v->kind==Sheet::Hub&&v->drawerSwiped))
                v->act(static_cast<int>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(target))));
        },LV_EVENT_CLICKED,this);
        return o;
    }
    void notify(const char *s){
        lv_label_set_text(toastLabel,s);visible(toast,true);lv_obj_move_foreground(toast);toastAt=lv_tick_get();
    }
    void status(const char *s,const char *hint){
        if(cardWaiting){visible(incoming,false);cardWaiting=false;}
        visible(loading,true);lv_label_set_text(loadingText,s);lv_label_set_text(loadingHelp,hint);
        const bool splash=loadingFeed&&waiting&&!count;
        visible(loadingBrand,splash);
        visible(loadingHelp,!splash);
        lv_obj_set_height(loading,splash?145:106);
        lv_obj_align(loading,LV_ALIGN_TOP_MID,0,feedHeight()/2-(splash?70:53));
        lv_obj_set_style_bg_opa(loading,splash?LV_OPA_TRANSP:LV_OPA_90,0);
        lv_obj_set_y(loadingText,splash?86:19);
        lv_obj_set_height(loadingText,45);lv_obj_set_y(loadingHelp,65);
        lv_obj_set_style_text_font(loadingText,&hosino_font_16,0);
        for(auto *dot:loaderDots){lv_obj_set_y(dot,120);visible(dot,splash);}
        waitAt=lv_tick_get();lastDot=-99;
    }
    void hud(const char *name,int n,int limit,const char *value,const char *icon){
        if(lastMeter!=n||lv_obj_has_flag(meter,LV_OBJ_FLAG_HIDDEN)){
            lv_label_set_text(meterText,value);lv_label_set_text(meterName,name);
            lv_label_set_text(meterIcon,icon);
            lv_obj_set_width(meterFill,std::clamp(int((int64_t)n*222/std::max(limit,1)),1,222));
            lastMeter=n;
        }
        visible(meter,true);meterAt=lv_tick_get();
    }
    bool atPageEnd() const {
        return activeShelf<0&&index+1==count&&(more||tab==Tab::Recommend||tab==Tab::Hot||tab==Tab::Picks||tab==Tab::Following);
    }
    void setupPeek(int dir){
        if(dir==peekDirection)return;
        peekDirection=dir;
        const bool batch=dir>0&&atPageEnd();
        const int target=(index+count+dir)%count;
        prepareArt(target,batch,false);
    }
    void place(int dy){
        const int travel=frameHeight+2;
        dragOffset=std::clamp(dy,-travel,travel);
        if(!moving){
            finishBlend();moving=true;visible(pauseSign,false);visible(meter,false);visible(toast,false);
            lv_obj_invalidate(canvas);
        }
        if(dragOffset)setupPeek(dragOffset<0?1:-1);
        lv_obj_set_y(canvas,dragOffset);
        lv_obj_set_y(incoming,dragOffset+peekDirection*travel);
        visible(incoming,dragOffset!=0);
    }
    void resetMotion(){
        if(moving){
            lv_obj_set_y(canvas,0);visible(incoming,false);lv_obj_invalidate(viewport);
            visible(pauseSign,playing&&paused&&!sheet&&!kbd);
        }
        moving=commitQueued=false;dragOffset=settleMs=peekDirection=commitDirection=0;
    }
    uint32_t adjacentSeek(int next){
        return (activeShelf>=0||tab==Tab::Saved||tab==Tab::History)?resumeAt(next):0;
    }
    void settle(bool commit){
        if(!moving)return;
        if(dragOffset==0){resetMotion();return;}
        commitDirection=commit?peekDirection:0;
        settleFrom=dragOffset;settleTo=commit?-commitDirection*(frameHeight+2):0;
        int remaining=settleTo>settleFrom?settleTo-settleFrom:settleFrom-settleTo;
        // Shorter travel after a long drag. Decode requests still go out on
        // release, even when a slow panel has not flushed the previous frame.
        settleAt=lv_tick_get();settleMs=commit?std::clamp(54+remaining*59/frameHeight,62,111):94;
        // Start opening immediately. The displayed frame is owned by the
        // GUI and can stay attached until it slides beyond the viewport.
        if(commit&&!(commitDirection>0&&atPageEnd())){
            const int next=(index+count+commitDirection)%count;
            commitQueued=sendPlay(next,adjacentSeek(next));
        }
    }
    void tickMotion(){
        if(!settleMs)return;
        int elapsed=int(lv_tick_elaps(settleAt));
        if(elapsed<settleMs){place(eased(settleFrom,settleTo,elapsed,settleMs));return;}
        const int dir=commitDirection;
        const bool queued=commitQueued;
        resetMotion();
        if(dir){
            failures=0;
            if(queued){
                play((index+count+dir)%count,startPosition,true);
            }
            else advance(dir);
        }
    }
    void resetVideo(){
        finishBlend();pendingTap=longHeld=pauseOnReady=false;lastRemember=~0u;
        visible(burst,false);resetMotion();visible(meter,false);
        cardWaiting=false;visible(incoming,false);
        parked=false;slowNotice=false;
        down=false;firstFrame=false;waiting=true;playing=false;paused=false;commentWait=false;markWait=false;
        dy_media_detach(canvas);visible(canvas,false);visible(pauseSign,false);visible(toast,false);
        lv_obj_set_width(progress,1);lv_label_set_text(time,"--:--");lastTime=~0u;
    }
    void init(){
        root=lv_screen_active();lv_obj_remove_style_all(root);lv_obj_remove_flag(root,LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_style_bg_color(root,lv_color_hex(0x050506),0);lv_obj_set_style_bg_opa(root,LV_OPA_COVER,0);
        leftWash=box(root,0,0,120,height,0x121118);
        rightWash=box(root,width-120,0,120,height,0x111017);
        makeWash();viewport=box(root,0,0,width,height,0x050506);
        canvas=lv_canvas_create(viewport);lv_obj_remove_flag(canvas,LV_OBJ_FLAG_CLICKABLE);visible(canvas,false);
        makeIncoming();
        // Touch handling lives on the background. A full-size transparent widget
        // above the video would prevent the TE presenter from using direct writes.
        lv_obj_add_flag(root,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_PRESS_LOCK);
        for(auto event:{LV_EVENT_PRESSED,LV_EVENT_PRESSING,LV_EVENT_RELEASED,LV_EVENT_PRESS_LOST})
            lv_obj_add_event_cb(root,touch,event,this);
        side=box(root,0,0,width,height,0);
        lv_obj_set_style_bg_opa(side,LV_OPA_TRANSP,0);
        makeChrome();
        loading=box(root,0,0,266,145,0x16171e,20);
        loadingBrand=box(loading,95,1,76,76,0x090a0c,22);
        auto *logo=lv_image_create(loadingBrand);lv_image_set_src(logo,tile());lv_obj_center(logo);
        lv_obj_remove_flag(logo,LV_OBJ_FLAG_CLICKABLE);visible(loadingBrand,false);
        for(int i=0;i<2;i++)loaderDots[i]=box(loading,121+i*15,120,12,12,i?Pink:Cyan,6);
        loadingText=middle(loading,"正在加载",9,86,248,White);
        loadingHelp=middle(loading,"",9,67,248,Dim,&hosino_font_14);
        pauseSign=box(root,width/2-31,height/2-31,62,62,0x19191e,31);
        lv_obj_set_style_bg_opa(pauseSign,185,0);
        auto *arrow=text(pauseSign,LV_SYMBOL_PLAY,0,0,62,White,&lv_font_montserrat_20);
        lv_obj_set_style_text_align(arrow,LV_TEXT_ALIGN_CENTER,0);lv_obj_center(arrow);visible(pauseSign,false);
        toast=box(root,(width-278)/2,height-104,278,43,0x202127,16);
        toastLabel=text(toast,"",0,0,264);lv_obj_set_style_text_align(toastLabel,LV_TEXT_ALIGN_CENTER,0);lv_obj_center(toastLabel);
        visible(toast,false);
        meter=box(root,width/2-130,height/2-42,260,84,0x1b1b22,20);
        meterIcon=text(meter,LV_SYMBOL_PLAY,19,17,30,White,&lv_font_montserrat_20);
        meterName=text(meter,"",54,18,68,White);
        meterText=text(meter,"",108,18,133,White);
        lv_obj_set_style_text_align(meterText,LV_TEXT_ALIGN_RIGHT,0);
        meterBar=box(meter,19,53,222,6,0x43444d,3);
        meterFill=box(meterBar,0,0,1,6,Pink,3);visible(meter,false);
        restoreVideoBounds();
        keys=hosino_buttons_init()==ESP_OK;
        volume=std::clamp(bsp_extra_codec_volume_get(),0,100);
    }
    void choose(Tab t,bool fresh=false,const char *term=nullptr,int page=0){
        fromAccount=restoreClip=false;
        remember();dismiss(false);resetVideo();activeShelf=-1;clean=false;visible(side,true);
        listAt=lv_tick_get();awaitingList=true;
        tab=t;offset=page;pictureW=240;pictureH=426;restoreVideoBounds();
        lv_obj_set_style_bg_opa(viewport,LV_OPA_TRANSP,0);
        layout(false);controls(false);
        if(term!=query)copy(query,sizeof(query),term);
        count=0;index=0;failures=0;more=false;loadingFeed=true;
        showList=t==Tab::Search||t==Tab::History||t==Tab::Saved||t==Tab::Author;
        lv_label_set_text(tabLabel,names[int(tab)]);lv_label_set_text(positionText,"");
        lv_label_set_text(author,"");lv_label_set_text(caption,"");saved(false);liked();
        status("正在加载","点左上角切换频道");
        Command c{};c.op=Op::Feed;c.serial=serial=++serialCounter;c.tab=t;c.offset=offset;c.refresh=fresh;c.profile=quality;
        copy(c.query,sizeof(c.query),query);
        if(!dy::send(c)){waiting=false;status("服务未启动","点画面重试");}
        if(t==Tab::Search)searchPending(waiting?nullptr:"服务未启动");
    }
    bool sendPlay(int which,uint32_t seek){
        requestAt=lv_tick_get();
        Command c{};c.op=Op::Play;c.tab=tab;c.profile=quality;c.serial=serial=++serialCounter;
        c.seek=seek;startPosition=seek;copy(c.id,sizeof(c.id),clips[which].id);
        if(which+1<count)copy(c.next,sizeof(c.next),clips[which+1].id);
        return dy::send(c);
    }
    void play(int which,uint32_t seek=0,bool queued=false){
        if(!count)return;
        restoreClip=false;
        remember();dismiss(false);resetVideo();loadingFeed=false;index=std::clamp(which,0,count-1);
        metadata();
        lv_obj_set_style_bg_opa(viewport,LV_OPA_COVER,0);
        waitForClip(index);
        if(seek)lv_label_set_text(peekTag,"正在跳转");
        if(!queued&&!sendPlay(index,seek)){waiting=false;status("播放服务未启动","点画面重试");}
    }
    void advance(int delta){
        if(!count){if(!waiting)choose(tab,true,query,offset);return;}
        failures=0;
        if(delta>0&&atPageEnd()){
            if(more){choose(tab,false,query,offset+count);return;}
            if(tab==Tab::Recommend||tab==Tab::Hot||tab==Tab::Picks||tab==Tab::Following){
                choose(tab,true,query);return;
            }
        }
        const int next=(index+count+delta)%count;
        play(next,adjacentSeek(next));
    }
#include "dy_sheets.inc"
    void share(){
        if(!count)return;
        open(Sheet::Share,"手机打开");
        char url[86];snprintf(url,sizeof(url),"https://www.douyin.com/video/%s",clips[index].id);
        auto *card=box(sheet,(width-218)/2,81,218,218,0xffffff,15);
        auto *qr=lv_qrcode_create(card);
        if(qr){
            lv_qrcode_set_size(qr,178);
            lv_qrcode_set_dark_color(qr,lv_color_black());lv_qrcode_set_light_color(qr,lv_color_white());
            if(lv_qrcode_update(qr,url,strlen(url))!=LV_RESULT_OK)visible(card,false);
            lv_obj_center(qr);
        }else visible(card,false);
        auto *name=text(sheet,clips[index].title,30,318,width-60,White,&hosino_chat_font_16);
        lv_obj_set_height(name,50);lv_obj_set_style_text_align(name,LV_TEXT_ALIGN_CENTER,0);
        auto *id=text(sheet,clips[index].id,24,376,width-48,Dim);lv_obj_set_style_text_align(id,LV_TEXT_ALIGN_CENTER,0);
    }
#include "dy_lists.inc"
    static void touch(lv_event_t *e){
        auto &v=*static_cast<View *>(lv_event_get_user_data(e));
        if(!v.foreground||v.kbd||!lv_indev_active())return;
        lv_point_t p{};lv_indev_get_point(lv_indev_active(),&p);lv_area_t a;lv_obj_get_coords(v.root,&a);
        const int x=p.x-a.x1,y=p.y-a.y1;
        auto code=lv_event_get_code(e);
        if(v.sheet){
            if(v.kind==Sheet::Comments&&lv_event_get_current_target(e)==v.root){
                if(code==LV_EVENT_PRESSED){
                    v.previewPressed=y<v.height/2&&!v.closingPanel;
                    v.startX=x;v.startY=y;
                }else if(code==LV_EVENT_PRESS_LOST)v.previewPressed=false;
                else if(v.previewPressed){
                    int dx=x-v.startX,dy=y-v.startY;
                    if(dx*dx+dy*dy>18*18)v.previewPressed=false;
                    if(v.previewPressed&&code==LV_EVENT_RELEASED)v.closePanel();
                }
            }
            return;
        }
        if(code==LV_EVENT_PRESS_LOST){
            v.down=false;v.suppressClick=true;
            if(v.moving&&!v.settleMs)v.settle(false);
            return;
        }
        if(code==LV_EVENT_PRESSED){
            // Finish the previous snap before taking ownership of the next
            // press. tickMotion consumes an already queued play exactly once.
            if(v.settleMs){v.settleAt=lv_tick_get()-v.settleMs;v.tickMotion();}
            v.suppressClick=false;v.longHeld=false;
            v.down=y<v.height-20;v.startX=x;v.startY=y;v.gesture=0;v.downAt=lv_tick_get();v.lastMeter=-1;
            if(!v.parked)v.priorPos=v.model.position;
            v.initial=x<v.width/2?bsp_display_brightness_get():v.volume;return;
        }
        if(!v.down||v.longHeld)return;
        int dx=x-v.startX,dy=y-v.startY,ax=dx>=0?dx:-dx,ay=dy>=0?dy:-dy;
        const int vertical=v.startX<64?3:v.startX>=v.width-64?4:1;
        if(!v.gesture&&std::max(ax,ay)>=8){
            v.pendingTap=false;
            v.gesture=ax>ay?2:vertical;
            v.suppressClick=true;
        }else if(v.gesture==2&&ay>=20&&ay*4>=ax*5){
            // A thumb often describes a hook. A short horizontal lead must
            // not turn a much longer vertical flick into a seek on release.
            v.gesture=vertical;visible(v.meter,false);v.lastMeter=-1;
        }else if(v.gesture==1&&ax>=24&&ax*2>=ay*3){
            v.resetMotion();v.gesture=2;
        }
        if(!v.gesture&&lv_event_get_current_target(e)==v.root&&v.count&&lv_tick_elaps(v.downAt)>=490){
            v.longHeld=v.suppressClick=true;v.down=v.pendingTap=false;v.quick();return;
        }
        if(v.gesture==1&&v.firstFrame&&v.playing&&v.count){
            v.place(dy);
        }else if(v.gesture==2&&v.playing){
            int ms=int(v.model.current.ms);
            int target=int(v.priorPos)+dx*std::min(ms,90000)/v.width;
            v.seekTo=std::clamp(target,0,std::max(0,ms-550));
            char t[16],d[16],value[36];clockText(t,sizeof(t),v.seekTo);clockText(d,sizeof(d),ms);
            snprintf(value,sizeof(value),"%s / %s",t,d);
            v.hud("进度",v.seekTo,ms,value,dx>0?LV_SYMBOL_NEXT:LV_SYMBOL_PREV);
        }else if(v.gesture>=3){
            int val=std::clamp(v.initial-dy*100/260,v.gesture==3?5:0,100);
            if(val!=v.lastMeter){
                if(v.gesture==3)bsp_display_brightness_set(val);else{v.volume=val;dy::volume(val);}
            }
            char t[14];snprintf(t,sizeof(t),"%d%%",val);
            v.hud(v.gesture==3?"亮度":"音量",val,100,t,v.gesture==3?LV_SYMBOL_IMAGE:val?LV_SYMBOL_VOLUME_MAX:LV_SYMBOL_MUTE);
        }
        if(code!=LV_EVENT_RELEASED)return;
        v.down=false;
        if(v.gesture==1){
            const bool commit=ay>=56||(ay>=34&&lv_tick_elaps(v.downAt)<=265);
            if(v.moving)v.settle(commit);
            else if(commit)v.advance(dy<0?1:-1);
        }
        else if(v.gesture==2&&v.playing&&ax>=32)v.play(v.index,v.seekTo);
        else if(!v.gesture&&lv_event_get_current_target(e)==v.root){
            if(!v.playing||v.clean||v.parked){v.act(Toggle);return;}
            if(v.pendingTap&&lv_tick_elaps(v.tapAt)<=295&&(x-v.tapX)*(x-v.tapX)+(y-v.tapY)*(y-v.tapY)<76*76){
                v.pendingTap=false;v.like(true,x,y);
            }else{
                v.tapAt=lv_tick_get();v.tapX=x;v.tapY=y;v.pendingTap=true;
            }
        }
    }
    void result(){
        if(model.serial!=serial)return;
        if(accountBusy){accountResult();return;}
        if(commentWait&&commentList&&model.reply==extraId&&model.tab==Tab::Comments&&(model.count||*model.message)){
            commentWait=false;drawComments();
        }
        if(model.state==dy::Status::Error){
            if(kind==Sheet::Comments)dismiss(false);
            const bool empty=strstr(model.message,"没有")||strstr(model.message,"一批");
            if(loadingFeed&&(tab==Tab::Hot||tab==Tab::Recommend)&&empty&&!kbd&&!sheet){
                choose(tab==Tab::Hot?Tab::Picks:Tab::Hot);notify("本批暂不可用，已切换频道");return;
            }
            if(!fromAccount&&!loadingFeed&&waiting&&count>1&&index+1<count&&failures<3&&!kbd&&!sheet){
                ++failures;play(index+1);notify("该视频暂不可播，已跳过");return;
            }
            waiting=false;playing=false;dy_media_detach(canvas);visible(canvas,false);
            status(model.message,"轻点重试，或上滑切换");
            if(loadingFeed&&tab==Tab::Search&&!sheet&&!kbd)searchPending(model.message);
            return;
        }
        if(model.state==dy::Status::Listed&&loadingFeed){
            ESP_LOGI("dy","feed_ready serial=%lu tab=%d ms=%lu items=%d",(unsigned long)serial,int(tab),
                     (unsigned long)lv_tick_elaps(listAt),model.count);
            if(showList)awaitingList=false;
            loadingFeed=false;waiting=false;count=model.count;more=model.more;
            for(int i=0;i<count;i++)clips[i]=model.rows[i];
            if(!count){status("这里还没有作品","点击频道切换");if(!sheet&&!kbd)listing();return;}
            if(!sheet&&!kbd){if(showList)listing();else play(0);}
            return;
        }
        if(model.state==dy::Status::Finished&&playing){
            if(kind==Sheet::Comments){
                if(!finishedBehindPanel)remember(true);
                finishedBehindPanel=true;return;
            }
            remember(true);playing=false;if(autoNext)advance(1);else play(index);return;
        }
        if(model.state!=dy::Status::Playing&&model.state!=dy::Status::Paused)return;
        if(!playing){
            failures=0;playing=true;waiting=false;frameStart=lv_tick_get();
            clips[index]=model.current;clips[index].saved=model.saved;metadata();
            if(sheet||kbd)hold();
        }
        if(markWait&&model.reply==extraId&&*model.message){
            markWait=false;clips[index].saved=model.saved;saved(model.saved);notify(model.message);
        }
        if(firstFrame&&model.position/3000!=lastRemember){remember();lastRemember=model.position/3000;}
        visible(pauseSign,paused&&!sheet&&!kbd);
        if(model.position/500!=lastTime){
            lastTime=model.position/500;
            char t[16],d[16];clockText(t,sizeof(t),model.position);clockText(d,sizeof(d),model.current.ms);
            if(fittedFeed&&strlen(t)+strlen(d)>9)lv_label_set_text(time,t);
            else lv_label_set_text_fmt(time,"%s/%s",t,d);
            int w=width-30;
            lv_obj_set_width(progress,std::clamp(int((uint64_t)w*model.position/std::max<uint32_t>(1,model.current.ms)),1,w));
        }
    }
    void poll(){
        if(!foreground)return;
        feedback();playPref();tickPanel();accountTick();
        if(moving){
            tickMotion();
            if(moving)return;
        }
        if(keys){
            hosino_buttons_poll(lv_tick_get());hosino_button_event_t k;
            while(hosino_buttons_take_event(&k)){
                if(searchWait){if(k.button==HOSINO_BUTTON_BOOT)searchPage();continue;}
                if(sheet||kbd){
                    if(k.button==HOSINO_BUTTON_BOOT)goBack();
                    else if(kind==Sheet::Comments&&k.button==HOSINO_BUTTON_POWER&&!finishedBehindPanel&&!closingPanel){
                        paused=!paused;dy::pause(paused);
                    }
                    continue;
                }
                if(k.button==HOSINO_BUTTON_POWER&&clean&&playing){paused=!paused;dy::pause(paused);visible(pauseSign,paused);}
                else if(k.button==HOSINO_BUTTON_BOOT&&!clean&&(fromAccount||tab==Tab::Search))listing();
                else act(k.button==HOSINO_BUTTON_POWER?Toggle:k.button==HOSINO_BUTTON_BOOT?Prev:Next);
            }
        }
        if(dy::snapshot(model))result();
        const bool preview=kind==Sheet::Comments;
        if(playing&&(!sheet||preview)&&!kbd&&model.serial==serial&&!finishedBehindPanel){
            // Keep the full-rate direct path for native 16:9 and limit software
            // downscaling to 15 Hz while reading. Audio timing stays independent.
            const int viewH=preview?previewHeight():feedHeight();
            const bool throttle=preview&&pictureH>viewH&&lv_tick_elaps(previewAt)<64;
            if(!throttle&&dy_media_present(canvas,width,viewH)){
                if(preview)previewAt=lv_tick_get();
                if(!firstFrame){
                    firstFrame=true;visible(canvas,true);hideWait();
                    ESP_LOGI("dy","first_frame serial=%lu tab=%d play_ms=%lu media_ms=%lu list_to_frame_ms=%lu",
                        (unsigned long)serial,int(tab),(unsigned long)lv_tick_elaps(requestAt),
                        (unsigned long)lv_tick_elaps(frameStart),awaitingList?(unsigned long)lv_tick_elaps(listAt):0UL);
                    awaitingList=false;
                    const auto *image=lv_canvas_get_draw_buf(canvas);
                    if(image){
                        pictureW=std::min(width,int(image->header.w));
                        pictureH=std::min(height,int(image->header.h));
                        // Fitting replaces the canvas buffer. Take the colour
                        // field and library thumbnail from the source first.
                        sampleFrame(image);restoreVideoBounds();
                        layout(pictureW>260);startBlend();
                        if(pauseOnReady){pauseOnReady=false;paused=true;dy::pause(true);visible(pauseSign,true);}
                        else if(model.position<1000&&library::position(currentId())<1000)library::remember(clips[index],model.position);
                    }
                }
            }else if(!cardWaiting&&!firstFrame&&!slowNotice&&lv_tick_elaps(frameStart)>6500){
                slowNotice=true;status("正在缓冲","可上滑切换");
            }
        }
        if(lv_tick_elaps(toastAt)>1650)visible(toast,false);
        if(lv_tick_elaps(meterAt)>620)visible(meter,false);
        tickVisuals();
    }
};

HosinoDouyin::HosinoDouyin():App("抖音",tile(),true,true,false){}
HosinoDouyin *HosinoDouyin::requestInstance(){static auto *p=new(std::nothrow) HosinoDouyin;return p;}
HosinoDouyin::~HosinoDouyin(){close();}
bool HosinoDouyin::run(){
    if(ui)return resume();
    auto *mem=heap_caps_calloc(1,sizeof(View),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);if(!mem)return false;
    ui=new(mem)View;ui->owner=this;
    ui->width=lv_area_get_width(&getVisualArea());ui->height=lv_area_get_height(&getVisualArea());
    library::init();ui->init();ui->playPref();ui->foreground=true;
    ui->timer=lv_timer_create([](lv_timer_t *t){static_cast<View *>(lv_timer_get_user_data(t))->poll();},16,ui);
    if(!ui->timer){close();return false;}
    if(ui->keys)hosino_buttons_set_active(true);
    if(dy::start())ui->choose(Tab::Hot);else ui->status("启动失败","请关闭其他应用后重试");
    return true;
}
bool HosinoDouyin::pause(){
    if(ui&&ui->foreground){
        if(ui->kind==View::Sheet::Comments){
            if(ui->finishedBehindPanel){ui->playing=false;ui->priorPos=0;}
            ui->dismiss(false);
        }
        ui->remember();library::flush();ui->pendingTap=false;ui->foreground=false;if(ui->keys)hosino_buttons_set_active(false);
        if(ui->timer)lv_timer_pause(ui->timer);
        if(ui->commitQueued&&ui->count){
            ui->index=(ui->index+ui->count+ui->commitDirection)%ui->count;
            ui->priorPos=ui->startPosition;ui->playing=false;ui->paused=false;
        }else if(ui->playing)ui->priorPos=ui->model.position;
        ui->finishBlend();ui->resetMotion();
        if(ui->kind==View::Sheet::Account&&ui->playing)ui->accountInterruptPlayback();
        if(ui->playing&&(ui->sheet||ui->kbd)&&ui->pausedForSheet){
            ui->restoreClip=true;ui->restorePaused=false;
        }
        ui->parked=ui->parked||(ui->playing&&ui->paused&&!ui->pausedForSheet);
        ui->down=false;
        dy_media_detach(ui->canvas);dy::shutdown();
    }return true;
}
bool HosinoDouyin::resume(){
    if(!ui)return run();
    if(ui->foreground)return true;
    ui->foreground=true;if(ui->keys)hosino_buttons_set_active(true);
    if(ui->timer)lv_timer_resume(ui->timer);
    if(!dy::start()){ui->status("启动失败","请稍后重试");return true;}
    if(ui->searchWait){ui->searchPage();return true;}
    if(ui->kind==View::Sheet::Account){
        ui->playing=false;
        ui->accountInfo={};ui->triedAccountInfo=false;
        ui->accountLoad(ui->accountTab,ui->accountOffset,false);
        return true;
    }
    if(ui->parked||ui->sheet||ui->kbd){
        ui->playing=false;ui->serial=++serialCounter;ui->waiting=false;
        if(ui->parked){
            visible(ui->canvas,false);ui->status("已暂停","轻点继续播放");
            visible(ui->pauseSign,false);
        }
    }else if(ui->count)ui->play(ui->index,ui->priorPos);
    else ui->choose(ui->tab,false,ui->query,ui->offset);
    return true;
}
bool HosinoDouyin::back(){
    if(ui&&ui->moving)return true;
    if(ui&&ui->searchWait){ui->searchPage();return true;}
    if(ui&&(ui->sheet||ui->kbd)){ui->goBack();return true;}
    if(ui&&ui->clean){ui->cleanMode(false);return true;}
    if(ui&&ui->fromAccount){ui->accountHome(true);return true;}
    if(ui&&ui->tab==Tab::Search&&ui->count){ui->listing();return true;}
    return notifyCoreClosed();
}
bool HosinoDouyin::close(){
    if(!ui)return true;
    pause();
    // The paused timer is released by Brookesia using its original callback and user data.
    ui->timer=nullptr;
    if(ui->root&&lv_obj_is_valid(ui->root))lv_obj_remove_event_cb_with_user_data(ui->root,View::touch,ui);
    if(ui->searchWait&&lv_obj_is_valid(ui->searchWait))lv_obj_delete(ui->searchWait);
    if(ui->sheet&&lv_obj_is_valid(ui->sheet))lv_obj_delete(ui->sheet);
    lv_image_cache_drop(&ui->washDesc);
    ui->releaseThumbs();library::shutdown();
    ui->~View();heap_caps_free(ui);ui=nullptr;return true;
}
bool HosinoDouyin::deinit(){return close();}
bool HosinoDouyin::cleanResource(){return close();}
} // namespace esp_brookesia::apps
