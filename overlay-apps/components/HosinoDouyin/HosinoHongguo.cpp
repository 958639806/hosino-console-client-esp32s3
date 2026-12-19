// SPDX-License-Identifier: Apache-2.0
#include "HosinoHongguo.hpp"
#include "dy_control.hpp"
#include "DyIcons.h"
#include "hg_journal.hpp"
#include "dy_keyboard.h"
#include "dy_media.h"
#include "BiliIcons.h"
#include "hosino_buttons.h"
#include "hosino_ui_fonts.h"
#include "hosino_chat_fonts.h"
#include "bsp/display.h"
#include "bsp_board_extra.h"
#include "esp_heap_caps.h"
#include "esp_attr.h"
#include <algorithm>
#include <new>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace esp_brookesia::apps {
namespace {
using namespace dy;
constexpr uint32_t Red=0xff7221, Ink=0x201e22, Gray=0x77757f, Paper=0xffffff,
                   Tint=0xffefe2, Fog=0xf5f5f7, Night=0x161719, Light=0xcac9d0;
constexpr Tab genres[]={Tab::Hot,Tab::New,Tab::Real,Tab::Comic,Tab::Ai,Tab::Prestige,Tab::Local};
constexpr const char *quality[]={"均衡","流畅","清晰"};
constexpr int W=480,H=432,Page=EpisodePageSize;

enum Sheet { NoPanel,SelectPanel,NotesPanel,OptionsPanel };

enum Mode { Shelf, Detail, Player, AccountPage };
enum Action { Return=1, Search, Theatre, Saved, Recent, PrevPage, NextPage, Retry, Follow, MainPlay,
              PrevEp, NextEp, Quality, Pause, Episodes, More, Earlier, ReadIntro, AccountHome, AccountAction, Recheck, Guide,
              PanelClose, PanelSize, GoFeed, GoMine, Options, Like, Notes, Enlarge, StartShow, Clean, AutoNext, WriteNote, OpenTitle, Blank, RetryFeed,
              Genre=40, Card=60, Episode=80, Channel=120, QualityPick=130, NotePick=140, NoteRemove=160, ConfirmDelete=175, CancelDelete };
uint32_t tickets=0x80000000u;
const lv_image_dsc_t *logo(){
    alignas(16) static EXT_RAM_BSS_ATTR uint8_t data[64*64*3];
    static const auto img=[]{
        for(int y=0;y<64;y++)for(int x=0;x<64;x++){
            int i=y*64+x,a=std::max(0,std::max(15-x,x-48)),b=std::max(0,std::max(15-y,y-48));
            int u=x-32,v=y-36;
            bool fruit=u*u*17+v*v*20<7500;
            bool seed=x>=27&&x<=42&&std::abs(v)*3<=(42-x)*2;
            bool leaf=(x+y-45)*(x+y-45)*3+(x-y-25)*(x-y-25)<112&&y<=16;
            unsigned rgb=fruit||leaf?0xffff:0xf9a7;
            if(seed)rgb=0xf9a7;
            data[2*i]=rgb;data[2*i+1]=rgb>>8;data[8192+i]=a*a+b*b<=225?255:0;
        }
        lv_image_dsc_t d{};d.header.magic=LV_IMAGE_HEADER_MAGIC;d.header.cf=LV_COLOR_FORMAT_RGB565A8;
        d.header.w=d.header.h=64;d.header.stride=128;d.data=data;d.data_size=sizeof(data);return d;
    }();return &img;
}
lv_obj_t *box(lv_obj_t *p,int x,int y,int w,int h,uint32_t bg,int radius=0){
    auto *v=lv_obj_create(p);lv_obj_remove_style_all(v);lv_obj_set_pos(v,x,y);lv_obj_set_size(v,w,h);
    lv_obj_remove_flag(v,LV_OBJ_FLAG_SCROLLABLE|LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_radius(v,radius,0);lv_obj_set_style_bg_color(v,lv_color_hex(bg),0);
    lv_obj_set_style_bg_opa(v,LV_OPA_COVER,0);return v;
}
lv_obj_t *label(lv_obj_t *p,const char *s,int x,int y,int w,uint32_t ink=Ink,
                const lv_font_t *font=&hosino_font_16,bool center=false){
    auto *l=lv_label_create(p);lv_obj_set_style_text_font(l,font,0);
    lv_obj_set_style_text_color(l,lv_color_hex(ink),0);lv_obj_set_pos(l,x,y);
    lv_obj_set_size(l,w,font->line_height+2);lv_label_set_long_mode(l,LV_LABEL_LONG_DOT);
    lv_label_set_text(l,s);if(center)lv_obj_set_style_text_align(l,LV_TEXT_ALIGN_CENTER,0);
    lv_obj_remove_flag(l,LV_OBJ_FLAG_CLICKABLE);return l;
}
lv_obj_t *icon(lv_obj_t *p,const lv_image_dsc_t &im,uint32_t color,int x,int y){
    auto *o=lv_image_create(p);lv_image_set_src(o,&im);lv_obj_set_pos(o,x,y);
    lv_obj_set_style_image_recolor(o,lv_color_hex(color),0);
    lv_obj_set_style_image_recolor_opa(o,LV_OPA_COVER,0);lv_obj_remove_flag(o,LV_OBJ_FLAG_CLICKABLE);return o;
}
void show(lv_obj_t *o,bool yes){if(!o)return;if(yes)lv_obj_remove_flag(o,LV_OBJ_FLAG_HIDDEN);else lv_obj_add_flag(o,LV_OBJ_FLAG_HIDDEN);}
void gradient(lv_obj_t *o,uint32_t bottom){lv_obj_set_style_bg_grad_color(o,lv_color_hex(bottom),0);lv_obj_set_style_bg_grad_dir(o,LV_GRAD_DIR_VER,0);}
void copyTo(char *dst,size_t size,const char *in){snprintf(dst,size,"%s",in?in:"");}
void duration(char *out,size_t size,uint32_t ms){snprintf(out,size,"%u:%02u",unsigned(ms/60000),unsigned(ms/1000%60));}
}
struct HosinoHongguo::View {
    HosinoHongguo *owner{};
    lv_obj_t *root{},*list{},*keyboard{},*canvas{},*status{},*followBtn{},*followText{},*note{},*pop{};
    lv_obj_t *poster[6]{},*bar{},*timerText{},*message{},*controls{},*pauseMark{};
    uint8_t *pixels[6]{};
    lv_timer_t *clock{};
    Mode mode=Shelf;
    enum Hub { HomeFeed,TheatreHub,RankHub,FollowHub,MineHub,SearchHub };
    Hub hub=HomeFeed;
    int feedChannel=3;
    bool inFeed=false,resolving=false,awaitCover=false,expandOnReady=false;
    bool autoNext=true,clean=false,backToFeed=false,journalReady=false,localWait=false;
    uint32_t coverAt=0,markAt=0;
    int launchSlot=0,swipeDir=0;
    bool episodeRechecked=false;
    Sheet panel=NoPanel;
    lv_obj_t *sheet{},*pane{},*picture{},*stack{},*slotBadge{},*heartIcon{},*saveIcon{},*saveText{},*navLayer{};
    lv_obj_t *incoming{},*loadingCover{},*dragPage{},*stamp{};
    int pictureW=0,pictureH=0,panelHeight=0,sheetStart=0,removeNote=-1;
    bool compactPanel=true,dragPanel=false,insideBody=false,writingNote=false,restorePlay=false;
    HgNote notes[12]{},draft{};
    int notesCount=0;
    int motionFrom=0,motionTo=0,motionType=0,motionAction=0;
    uint32_t motionAt=0;
    int moveY=0,moveX=0;

    void bindGesture(lv_obj_t *o){
        lv_obj_add_flag(o,LV_OBJ_FLAG_PRESS_LOCK);
        for(auto ev:{LV_EVENT_PRESSED,LV_EVENT_PRESSING,LV_EVENT_RELEASED,LV_EVENT_PRESS_LOST})
            lv_obj_add_event_cb(o,touch,ev,this);
    }
    bool accountFromDetail=false, accountPolling=false,checkingAccount=false;
    bool qrLogin=true;
    Op accountOp=Op::Account;
    uint8_t loginBits[LoginQrBytes]{};
    uint16_t *loginImage{};
    lv_obj_t *qrCanvas{};
    void discardQr(){
        if(loginImage){
            volatile uint16_t *data=loginImage;
            for(int i=0;i<LoginQrSize*LoginQrSize;i++)data[i]=0;
            heap_caps_free(loginImage);loginImage=nullptr;
        }
        memset(loginBits,0,sizeof(loginBits));qrCanvas=nullptr;
    }
    bool loadQr(){
        if(!model.qrReady||!copyLoginQr(ticket,loginBits,sizeof(loginBits)))return false;
        if(!loginImage)loginImage=static_cast<uint16_t *>(heap_caps_malloc(LoginQrSize*LoginQrSize*2,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
        if(loginImage){
            for(int n=0;n<LoginQrSize*LoginQrSize;n++)loginImage[n]=loginBits[n/8]&(128>>(n%8))?0:0xffff;
        }
        memset(loginBits,0,sizeof(loginBits));return loginImage!=nullptr;
    }
    char login[24]{};
    int webCount=-1,mobileCount=-1;
    Catalogue catalogue=Catalogue::Unknown;
    uint32_t lastCheck=0;
    lv_obj_t *hudName{},*hudValue{},*hudFill{},*hud{},*busyDot{};
    uint32_t hudAt=0;
    Tab tab=Tab::Hot;
    Profile profile=Profile::Standard;
    Item cards[6]{},series{},episodes[Page]{};
    Model model{};
    uint32_t ticket=0,reply=0,notifyAt=0,position=0,ms=0,startPos=0,resumeMs=0,lastDraw=~0u,requested=0;
    uint16_t resumeEpisode=0;
    int category=0,pageOffset=0,epOffset=0,count=0,ecount=0,selected=0,current=0,scroll=0,volume=40;
    int dx0=0,dy0=0,gesture=0,initial=0,autoIndex=-1,afterMark=0;
    bool active=false,hasKeys=false,waiting=false,error=false,more=false,epMore=false;
    bool markPending=false,playing=false,paused=false,first=false,down=false,dirty=false,restored=false;
    bool suppress=false,restorePage=false,refilling=false;
    uint32_t checkpoint=0;
    char query[104]{},intro[736]{},failure[112]{};
    lv_obj_t *key(lv_obj_t *p,int x,int y,int w,int h,int action,const char *s="",uint32_t bg=Paper,
                  uint32_t fg=Ink,int radius=12,const lv_font_t *font=&hosino_font_16){
        auto *b=box(p,x,y,w,h,bg,radius);
        lv_obj_add_flag(b,LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_bg_color(b,lv_color_hex(bg==Red?0xce2734:bg==Night?0x26262e:0xffdede),LV_STATE_PRESSED);
        bindGesture(b);
        lv_obj_set_user_data(b,reinterpret_cast<void *>(static_cast<intptr_t>(action)));
        lv_obj_add_event_cb(b,[](lv_event_t *e){
            auto *v=static_cast<View *>(lv_event_get_user_data(e));
            auto *b=static_cast<lv_obj_t *>(lv_event_get_current_target(e));
            int id=static_cast<int>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(b)));
            if(v->active&&(!v->suppress||v->pop)&&!v->motionType)v->act(id);
        },LV_EVENT_CLICKED,this);
        if(*s){auto *l=label(b,s,0,0,w-4,fg,font,true);lv_obj_center(l);}
        return b;
    }
    void freePosters(){for(auto &p:pixels){heap_caps_free(p);p=nullptr;}}
    void clear(){
        if(canvas)dy_media_detach(canvas);
        choiceRow=-1;resumeChoice=false;
        resetEpisodePanel();
        headNav=sheet=pane=picture=stack=slotBadge=heartIcon=saveIcon=saveText=navLayer=nullptr;
        incoming=loadingCover=dragPage=stamp=nullptr;
        panel=NoPanel;motionType=0;moveX=moveY=swipeDir=0;dragPanel=false;
        writingNote=restorePlay=clean=false;removeNote=-1;
        pictureW=pictureH=0;
        lv_obj_clean(root);discardQr();lv_obj_set_style_bg_color(root,lv_color_hex(mode==Player?Night:Paper),0);
        canvas=status=keyboard=list=followBtn=followText=note=pop=bar=timerText=message=controls=pauseMark=nullptr;
        hudName=hudValue=hudFill=hud=busyDot=nullptr;
        for(auto &o:poster)o=nullptr;
        down=first=false;lastDraw=~0u;
    }
    void meter(const char *name,int value,int limit,const char *right){
        if(!hud){
            hud=box(root,103,171,274,87,0x222227,20);
            hudName=label(hud,"",20,16,92,Paper,&hosino_font_18);
            hudValue=label(hud,"",102,18,150,Paper,&lv_font_montserrat_16);
            lv_obj_set_style_text_align(hudValue,LV_TEXT_ALIGN_RIGHT,0);
            auto *track=box(hud,20,55,234,7,0x545259,4);
            hudFill=box(track,0,0,1,7,Red,4);
        }
        lv_label_set_text(hudName,name);lv_label_set_text(hudValue,right);
        lv_obj_set_width(hudFill,std::clamp(int(234LL*value/std::max(1,limit)),1,234));
        show(hud,true);hudAt=lv_tick_get();
    }
    void toast(const char *s){
        if(!note){note=box(root,75,314,330,43,0x29282e,22);
            auto *l=label(note,s,0,0,310,Paper,&hosino_chat_font_16,true);lv_obj_center(l);}
        else lv_label_set_text(lv_obj_get_child(note,0),s);
        show(note,true);lv_obj_move_foreground(note);notifyAt=lv_tick_get();
    }
    void navigation(){
        const bool dark=hub==HomeFeed&&mode!=AccountPage;
        const int selectedNav=mode==AccountPage?3:hub==HomeFeed?0:hub==TheatreHub?1:hub==FollowHub?2:3;
        auto *dock=navLayer=box(root,0,374,W,58,dark?0x191a1d:Paper);
        box(dock,0,0,W,1,dark?0x28292c:0xededef);
        const char *caption[]={"首页","剧场","追更","我的"};
        int ids[]={GoFeed,Theatre,Saved,GoMine};
        for(int i=0;i<4;++i){
            bool on=i==selectedNav;
            auto *k=key(dock,16+i*112,2,112,47,ids[i],"",dark?0x191a1d:Paper);
            lv_obj_set_style_bg_color(k,lv_color_hex(dark?0x2e2e32:Tint),LV_STATE_PRESSED);
            auto *t=label(k,caption[i],0,0,109,on?(dark?Paper:Ink):(dark?0xa5a5ad:Gray),on?&hosino_font_20:&hosino_font_18,true);
            lv_obj_align(t,LV_ALIGN_CENTER,0,-1);
            if(on)box(k,46,42,20,3,dark?Paper:Red,2);
        }
    }

    void banner(int h=108){
        auto *top=box(root,0,0,W,h,0xffded6);gradient(top,Paper);
    }
    void backKey(bool dark=false){
        auto *k=key(root,13,4,58,46,Return,"",dark?Night:Paper);
        lv_obj_set_style_bg_opa(k,LV_OPA_TRANSP,0);
        lv_obj_center(icon(k,bili_glyph_back,dark?Paper:Ink,0,0));
    }
#include "hg_shelf.inc"
#include "hg_feed.inc"
#include "hg_panels.inc"

    bool post(Command &c){
        c.drama=true;c.serial=ticket=++tickets;markPending=refilling=false;afterMark=0;
        waiting=dy::send(c);requested=lv_tick_get();error=!waiting;
        if(error)copyTo(failure,sizeof(failure),"服务未启动，请重试");
        return waiting;
    }
    void stop(){
        Command c{};c.op=Op::Stop;c.drama=true;c.serial=ticket=++tickets;dy::send(c);
        playing=paused=waiting=markPending=false;
    }
    void shelf(Tab target,int offset=0,bool refresh=false){
        if(mode==Player)remember();
        more=false;resolving=awaitCover=expandOnReady=inFeed=backToFeed=false;
        localWait=false;episodeTarget={};
        accountPolling=false;accountFromDetail=false;
        clear();freePosters();tab=target;count=scroll=0;selected=0;pageOffset=std::max(offset,0);dirty=refilling=false;
        Command c{};c.op=Op::Feed;c.tab=tab;c.offset=pageOffset;c.refresh=refresh;
        if(tab==Tab::Search)copyTo(c.query,sizeof(c.query),query);
        post(c);drawShelf();
    }
    void failureBox(lv_obj_t *on){
        label(on,failure,15,98,450,Ink,&hosino_chat_font_16,true);
        key(on,154,152,172,46,Retry,"重新加载",Red,Paper,23);
    }
    void detail(int offset,int autoplay=-1,bool locateResume=false,bool refresh=false,
                const EpisodeTarget *target=nullptr){
        if(mode==Player){remember();stop();}
        resolving=awaitCover=expandOnReady=false;inFeed=false;
        episodeRechecked=refresh;
        episodeTarget=target?*target:EpisodeTarget{};
        mode=Detail;epOffset=std::max(0,offset);ecount=0;epMore=false;autoIndex=autoplay;playing=paused=false;
        Command c{};c.op=Op::Feed;c.tab=Tab::Episodes;c.offset=epOffset;c.refresh=refresh;
        if(episodeTarget.number)c.requestId=episodeTarget.number;
        else if(locateResume)c.requestId=resumeEpisode;
        copyTo(c.query,sizeof(c.query),series.id);post(c);drawDetail();
    }
    void lookupEpisode(uint16_t number,uint32_t seek,const Item *row=nullptr){
        EpisodeTarget target{};
        target.number=number;target.seek=seek;target.play=true;
        if(row)copyTo(target.vid,sizeof(target.vid),row->vid);
        detail(row?epOffset:0,-1,false,row!=nullptr,&target);
    }
    // A failed check may have returned a perfectly valid *different* page.
    // Preserve the user's exact target even if it isn't in that page.
    bool pendingEpisode()const{
        return mode==Detail&&episodeTarget.play&&episodeTarget.number;
    }
    void checkOnWatch(){
        if(waiting||(mode!=Player&&mode!=Detail))return;
        if(pendingEpisode()){
            const auto again=episodeTarget;
            detail(epOffset,-1,false,true,&again);
        }else if(mode==Player&&current>=0&&current<ecount){
            const auto &ep=episodes[current];
            const uint32_t seek=ep.preview?(ep.number==resumeEpisode?resumeMs:0):position;
            lookupEpisode(ep.number,seek,&ep);
        }else if(mode==Detail)detail(epOffset,-1,false,true);
    }
    void prepareSeries(const Item &it,int index){
        if(mode==Shelf&&list)scroll=lv_obj_get_scroll_y(list);
        selected=index;series=it;intro[0]=0;webCount=mobileCount=-1;catalogue=Catalogue::Unknown;
        episodeTab=1;episodeStep=Page;
        episodeTarget={};episodeRechecked=false;autoIndex=-1;
        current=ecount=epOffset=0;epMore=false;
        loadProgress(series.id,resumeEpisode,resumeMs);
    }
    void openCard(int i){
        if(i<0||i>=count)return;
        prepareSeries(cards[i],i);detail(0,-1,true);
    }
    void openCloud(int i){
        if(!isCloudShelf()||i<0||i>=count)return;
        if(!logged()){myPage();return;}
        prepareSeries(cards[i],i);
        // Never seek into a phone episode with the watch's local position.
        resumeEpisode=cards[i].number;
        resumeMs=tab==Tab::CloudHistory?cards[i].ms:0;
        detail(0,-3,true);
    }
    void finishCloud(){
        if(!logged()||!isCloudShelf()||selected<0||selected>=count||
           strcmp(cards[selected].id,series.id)){
            resumeMs=0;drawDetail();toast("请刷新账号记录");return;
        }
        const auto &row=cards[selected];
        // A clamped website history entry may retain the original number
        // but no trustworthy media ID/time. Show its catalogue, never guess.
        if(!row.vid[0]&&(!row.number||!resumeMs)){drawDetail();return;}
        for(int i=0;i<ecount;i++){
            const auto &ep=episodes[i];
            if(row.vid[0]&&strcmp(row.vid,ep.vid))continue;
            if(row.number&&row.number!=ep.number)continue;
            if(!fullEpisode(i)){
                drawDetail();
                toast(protectedEpisode(i)?protectedHint:ep.availability==Availability::Restricted?restrictedHint:
                      ep.preview?"该集提供试看，未更改进度":"暂未获取该集正片，请刷新");
                return;
            }
            play(i,resumeMs);return;
        }
        resumeMs=0;
        drawDetail();toast("记录中的分集暂不可播，请选集");
    }
    void continueShow(int i){
        if(i<0||i>=count)return;
        prepareSeries(cards[i],i);detail(0,-2,true);
    }
    void continueItem(const Item &it){
        prepareSeries(it,-1);detail(0,-2,true);
    }
    void switchSeries(int i){
        if(i<0||i>=count)return;
        if(mode==Player){remember();stop();mode=Detail;}
        openCard(i);
    }
    void episodeSearch(const char *term){
        copyTo(query,sizeof(query),term);
        openHub(SearchHub);
    }

    void returnShelf(){
        if(hub==HomeFeed){resumeHome();return;}
        if(isLocalLikes()){showLikes();return;}
        const int y=scroll;
        if(dirty||isCloudShelf()||tab==Tab::History||tab==Tab::Saved||!count){
            shelf(tab,pageOffset);scroll=y;return;
        }
        error=false;drawShelf();
        // Keep the shelf and completed covers on screen during a refill.
        for(int i=0;i<count;i++)if(!pixels[i]){
            Command c{};c.op=Op::Feed;c.tab=tab;c.offset=pageOffset;
            if(tab==Tab::Search)copyTo(c.query,sizeof(c.query),query);
            c.drama=true;c.serial=ticket=++tickets;
            refilling=dy::send(c);break;
        }
    }
    #include "hg_episodes.inc"
    // Retry only the intended episode, at most once. Simply looking through
    // a page of mobile listings must not probe the rest of the catalogue.
    bool recheckEpisode(){
        if(episodeRechecked||series.local||(!resolving&&mode!=Detail))return false;
        uint16_t target=episodeTarget.number?episodeTarget.number:resumeEpisode;
        const bool cloud=autoIndex==-3&&isCloudShelf()&&selected>=0&&selected<count;
        const bool playback=resolving||episodeTarget.play||autoIndex!=-1;
        if(cloud&&(!logged()||strcmp(cards[selected].id,series.id)||
                   (!*cards[selected].vid&&(!target||!resumeMs))))return false;
        if(!target&&!cloud&&epOffset==0)target=1;
        for(int i=0;i<ecount;i++){
            const Item &ep=episodes[i];
            if(!canCheck(i)||(target&&target!=ep.number))continue;
            if(ep.availability==Availability::Listed?!playback:!logged())continue;
            const char *vid=cloud&&*cards[selected].vid?cards[selected].vid:ep.vid;
            if(strcmp(vid,ep.vid)&&(!target||*ep.vid||ep.origin!=EpisodeOrigin::Catalogue))continue;
            if(!target&&(!cloud||!cards[selected].vid[0]))continue;
            episodeTarget.number=ep.number;
            copyTo(episodeTarget.vid,sizeof(episodeTarget.vid),vid);
            episodeRechecked=true;
            Command c{};c.op=Op::Feed;c.tab=Tab::Episodes;c.offset=epOffset;
            c.requestId=ep.number;c.refresh=true;
            copyTo(c.query,sizeof(c.query),series.id);
            if(!post(c))return false;
            if(status)lv_label_set_text_fmt(status,"正在核对第%u集正片",unsigned(ep.number));
            return true;
        }
        return false;
    }

    bool logged()const{return !strcmp(login,"signed_in");}
    bool checking()const{
        return !strcmp(login,"opening")||!strcmp(login,"pending")||!strcmp(login,"verification");
    }
    void drawAccount(){
        const bool guideOpen=mode==AccountPage&&pop;
        mode=AccountPage;clear();banner(204);backKey();navigation();
        label(root,"我的红果",74,15,235,Ink,&hosino_font_20);
        auto *refresh=key(root,362,5,91,43,Recheck,"",Paper,Ink,22);
        lv_obj_set_style_bg_opa(refresh,195,0);
        icon(refresh,bili_glyph_refresh,Ink,9,9);
        label(refresh,"刷新",39,11,46,Ink);
        if(qrLogin&&!error&&!strcmp(login,"pending")&&loadQr()){
            box(root,0,52,W,322,Paper);
            qrCanvas=lv_canvas_create(root);lv_obj_remove_flag(qrCanvas,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
            lv_canvas_set_buffer(qrCanvas,loginImage,LoginQrSize,LoginQrSize,LV_COLOR_FORMAT_RGB565);
            lv_obj_set_pos(qrCanvas,136,54);
            label(root,"用红果短剧扫码，在手机上确认",12,270,456,Ink,&hosino_font_18,true);
            key(root,132,308,216,46,AccountAction,"取消等待",Tint,Red,23);
            return;
        }
        auto *top=box(root,22,60,436,159,Paper,22);
        auto *avatar=box(top,16,13,58,58,logged()?0xe1f6ec:Tint,29);
        lv_obj_center(icon(avatar,bili_glyph_person,logged()?0x168d62:Red,0,0));
        const char *title="尚未登录",*help="在服务器桌面完成红果官网登录",*action="打开官网登录";
        bool quiet=false;
        if(error){title="连接失败";help=failure;action="重新连接";}
        else if(checkingAccount&&!checking()){title="正在检查账号";help="等待官网确认当前登录状态";action="读取中";quiet=true;}
        else if(!*login){title="正在检查账号";help="正在连接配对的媒体服务";action="读取中";quiet=true;}
        else if(logged()){title="红果官网已登录";help="登录由服务器保留，选集页标明可播范围";action=accountFromDetail?"刷新选集":"刷新登录状态";}
        else if(!strcmp(login,"unconfigured")){title="游客模式";help="媒体服务尚未启用浏览器登录";action="查看连接说明";}
        else if(!strcmp(login,"opening")){title="正在打开官网";help="请查看服务器桌面上的红果窗口";action="取消等待";}
        else if(!strcmp(login,"pending")){title="等待官网登录";help="在服务器的红果窗口中扫码或输入验证码";action="取消等待";}
        else if(!strcmp(login,"verification")){title="等待安全验证";help="在红果官方窗口完成验证，手表会自动更新";action="取消等待";}
        else if(!strcmp(login,"expired")){title="登录已过期";help="追剧和历史记录仍然保留";action="重新登录";}
        else if(!strcmp(login,"unavailable")){title="浏览器未就绪";help="请确认服务器桌面可用，再重试";action="重试连接";}
        if(qrLogin&&!error&&!checkingAccount){
            if(!strcmp(login,"guest")){title="尚未登录";help="确认后由配对服务器保存登录状态";action="扫码登录红果";}
            if(!strcmp(login,"opening")){title="正在获取二维码";help="正在连接红果官网";action="取消等待";}
            if(!strcmp(login,"pending")){title="二维码暂不可用";help="请稍后刷新，或取消后重新获取";action="取消等待";}
            if(!strcmp(login,"verification")){title="官网要求安全验证";help="请在红果官方应用完成验证后重试";action="取消等待";}
            if(!strcmp(login,"unavailable")){title="暂时无法登录";help="未能完成官网验证，请稍后再试";action="重新获取二维码";}
        }
        label(top,title,88,11,333,Ink,&hosino_font_20);
        auto *detail=label(top,help,88,43,330,Gray,&hosino_chat_font_16);
        lv_obj_set_height(detail,47);
        auto *main=key(top,14,98,408,48,AccountAction,action,quiet?Fog:checking()?Tint:Red,quiet?Gray:checking()?Red:Paper,24);
        if(quiet)lv_obj_remove_flag(main,LV_OBJ_FLAG_CLICKABLE);
        const lv_image_dsc_t *icons[]={&bili_glyph_bookmark,&bili_glyph_history};
        for(int i=0;i<2;i++){
            auto *button=key(root,23+i*222,234,211,65,i?Recent:Saved,"",Fog,Ink,18);
            auto *badge=box(button,12,12,41,41,i?0xe5edff:0xffe7e0,20);
            lv_obj_center(icon(badge,*icons[i],i?0x4771c4:Red,0,0));
            label(button,i?"观看历史":"我的追剧",65,22,106,Ink,&hosino_font_18);
            label(button,LV_SYMBOL_RIGHT,176,23,22,Gray,&lv_font_montserrat_14,true);
        }
        auto *link=key(root,29,307,422,46,Guide,"",Paper);
        lv_obj_center(label(link,"登录和播放说明",0,0,380,Gray,&hosino_chat_font_16,true));
        if(guideOpen)explainLogin();
    }
    void accountRequest(Op op,bool refresh=false){
        accountOp=op;
        Command c{};c.op=op;c.tab=Tab::Account;c.refresh=refresh;
        if(!post(c)){accountPolling=false;drawAccount();return;}
        lastCheck=lv_tick_get();
    }
    void myPage(){
        if(mode==AccountPage)return;
        if(mode==Player){remember();stop();mode=Detail;inFeed=false;}
        accountFromDetail=mode==Detail;
        if(mode==Shelf&&list)scroll=lv_obj_get_scroll_y(list);
        login[0]=0;error=false;accountPolling=checkingAccount=false;
        drawAccount();accountRequest(Op::Account,true);
    }
    void explainLogin(){
        pop=key(root,0,0,W,H,Return,"",0x26232a,Ink,0);
        lv_obj_set_style_bg_opa(pop,151,0);
        auto *panel=box(pop,24,39,432,345,Paper,24);
        label(panel,"登录和播放",24,22,366,Ink,&hosino_font_20);
        const char *steps[]={qrLogin?"点「扫码登录红果」，用红果短剧扫描手表上的官方二维码。":"在配对服务器启用红果浏览器后，点「打开官网登录」。",
                             qrLogin?"在手机确认。登录由配对服务器保管，手表只显示登录结果。":"在官方窗口完成验证。手表会自动更新登录状态。",
                             "点选集号直接在手表观看。暂时无法播放时，点「重试本集」重新核对。"};
        for(int i=0;i<3;i++){
            auto *dot=box(panel,23,65+i*74,28,28,Tint,14);
            auto *num=label(dot,"",0,0,28,Red,&lv_font_montserrat_16,true);
            lv_label_set_text_fmt(num,"%d",i+1);lv_obj_center(num);
            auto *body=label(panel,steps[i],64,65+i*74,343,0x504e54,&hosino_chat_font_16);
            lv_obj_set_height(body,65);
        }
        label(panel,"知道了",30,294,372,Red,&hosino_font_18,true);
    }
    void remember(){
        if(mode!=Player||current<0||current>=ecount||!first||episodes[current].preview)return;
        resumeEpisode=episodes[current].number;resumeMs=ms&&position+600>=ms?0:position;
        saveProgress(series.id,resumeEpisode,resumeMs);captureResume();
    }

    void play(int i,uint32_t seek=0){
        if(i<0||i>=ecount)return;
        if(protectedEpisode(i)){toast(protectedHint);return;}
        if(!episodes[i].playable){
            if(canCheck(i))lookupEpisode(episodes[i].number,seek,&episodes[i]);
            else toast(episodes[i].availability==Availability::Restricted?restrictedHint:"该集暂时无法在手表播放");
            return;
        }
        if(!episodes[i].preview&&!fullEpisode(i)){toast("该集正片尚未确认");return;}
        if(mode==Player)remember();
        episodeTarget={};
        if(episodes[i].ms&&(episodes[i].ms<=600||seek>=episodes[i].ms-600))seek=0;
        current=i;position=seek;ms=episodes[i].ms;playing=paused=restored=false;checkpoint=lv_tick_get();
        Command c{};c.op=Op::Play;c.tab=Tab::Episodes;c.seek=seek;c.profile=profile;
        copyTo(c.id,sizeof(c.id),episodes[i].id);
        if(fullEpisode(i)&&fullEpisode(i+1)&&episodes[i+1].number==episodes[i].number+1)
            copyTo(c.next,sizeof(c.next),episodes[i+1].id);
        post(c);drawPlayer();
        if(!waiting)playError();
    }
    void playError(){
        dismissEpisodeChoice(false);
        const auto state=model.current.availability;
        if(model.serial==ticket&&(state==Availability::Protected||state==Availability::Restricted)){
            remember();stop();inFeed=error=false;
            auto &ep=episodes[current];
            episodeTarget={};episodeTarget.number=ep.number;episodeTarget.play=true;
            episodeTarget.seek=ep.preview?(ep.number==resumeEpisode?resumeMs:0):position;
            copyTo(episodeTarget.vid,sizeof(episodeTarget.vid),ep.vid);
            ep.playable=ep.preview=ep.retryable=ep.canCheckFull=false;ep.availability=state;
            drawDetail();toast(state==Availability::Protected?protectedHint:restrictedHint);return;
        }
        playing=false;error=true;waiting=false;dy_media_detach(canvas);show(canvas,false);show(pauseMark,false);
        show(busyDot,false);lv_label_set_text(status,failure);show(status,true);
        auto &ep=episodes[current];
        const auto issue=model.serial==ticket?model.playIssue:PlayIssue::None;
        // An unregistered or retired session ticket cannot succeed a second
        // time. Keep the original episode identity, never the failed grant.
        if(!ep.preview&&(issue!=PlayIssue::None||ep.origin==EpisodeOrigin::Mobile))requireRecheck(ep);
        if(issue==PlayIssue::Account){
            key(root,57,inFeed?180:184,174,44,AccountHome,"检查登录",Fog,Ink,22);
            key(root,241,inFeed?180:184,182,44,Retry,"重新核对",Red,Paper,22);
        }else key(root,155,inFeed?180:184,170,44,Retry,ep.retryable?"重新核对":
                 ep.licensed?"刷新选集":"重新播放",Red,Paper,22);
    }
    void change(int dir){
        int i=current+dir;
        if(current<0||current>=ecount)return;
        const int wanted=int(episodes[current].number)+dir;
        if((i>=ecount&&epMore)||(i<0&&epOffset)){
            // The next page may be sparse or the first response may fail.
            // Keep the requested number independent of catalogue row offsets.
            EpisodeTarget target{};target.number=wanted;target.play=true;
            const bool fresh=mobileCount>=0||catalogue==Catalogue::Merged||catalogue==Catalogue::Mobile;
            detail(i<0?std::max(0,epOffset-episodeStep):epOffset+ecount,-1,false,fresh,&target);
            return;
        }
        if(i<0||i>=ecount){
            toast(i<0?"已经是第一集":partialCatalogue()?"后续集数未列出，请刷新选集":"已到最后一集");
            return;
        }
        if(episodes[i].number==wanted&&canCheckAdjacent(i)){lookupEpisode(wanted,0,&episodes[i]);return;}
        if(episodes[i].number!=wanted||!fullEpisode(i)){
            toast(episodes[i].number==wanted&&protectedEpisode(i)?protectedHint:"相邻集正片不可用，请手动选集");return;
        }
        play(i);
    }
    void toggle(){
        if(feedEnded&&mode==Player){play(current);return;}
        if(!playing||!first)return;
        paused=!paused;dy::pause(paused);show(pauseMark,paused);
        if(paused)remember();
    }
    void goBack(){
        if(motionType||down){cancelMove();down=false;suppress=true;}
        if(markPending){afterMark=Return;return;}
        if(choiceRow>=0){dismissEpisodeChoice(true);return;}
        if(writingNote){endNote(nullptr);return;}
        if(panel!=NoPanel){closePanel();return;}
        if(clean){setClean(false);return;}
        if(keyboard){
            lv_obj_delete(keyboard);keyboard=nullptr;
            if(restorePage){restorePage=false;returnShelf();}
            else if(restorePlay&&mode==Player&&paused){restorePlay=false;toggle();}
            return;
        }
        if(pop){lv_obj_delete(pop);pop=nullptr;return;}
        if(mode==AccountPage){
            accountPolling=checkingAccount=false;
            if(accountFromDetail){accountFromDetail=false;detail(epOffset,-1,false,true);}
            else{
                stop();
                returnShelf();
            }
            return;
        }
        if(mode==Player){
            if(inFeed){remember();stop();owner->notifyCoreClosed();return;}
            if(backToFeed&&hub==HomeFeed&&!error){backToFeed=false;inFeed=true;refreshChrome();return;}
            const bool reload=error&&episodes[current].licensed;
            remember();stop();error=false;
            if(reload)detail(epOffset);else drawDetail();
            return;
        }
        if(mode==Detail){
            stop();
            returnShelf();
            return;
        }
        if(backHub())return;
        if(hub!=HomeFeed){openHome(feedChannel);return;}
        owner->notifyCoreClosed();
    }
    void search(){
        if(keyboard)return;
        restorePlay=mode==Player&&playing&&first&&!paused;
        if(restorePlay)toggle();
        keyboard=dy_keyboard_create(root,[](void *ctx,const char *word){
            auto &v=*static_cast<View *>(ctx);
            if(!word||!*word){v.goBack();return;}
            v.restorePage=false;copyTo(v.query,sizeof(v.query),word);v.openHub(SearchHub);
        },this);
        if(!keyboard){if(restorePlay)toggle();restorePlay=false;toast("暂时无法打开键盘");}
    }
    void act(int action){
        if(markPending){if(action!=Follow)afterMark=action;return;}
        if(episodeAction(action)||shelfAction(action)||feedAction(action))return;
        if(action>=Episode&&action<Episode+Page){
            int i=action-Episode;
            if(i<ecount){
                if(pendingEpisode()&&episodeTarget.number==episodes[i].number&&canCheck(i)&&!episodes[i].playable){
                    checkOnWatch();return;
                }
                if(offersChoice(i)){showEpisodeChoice(i);return;}
                if(inFeed&&(episodes[i].playable||canCheck(i))){backToFeed=true;inFeed=false;}
                play(i);
            }
            return;
        }
        if(action>=Card&&action<Card+6){openCard(action-Card);return;}
        if(action>=Genre&&action<Genre+7){category=action-Genre;shelf(genres[category]);return;}
        switch(action){
        case Return:goBack();break;
        case AccountHome:myPage();break;
        case AccountAction:
            if(checkingAccount&&!checking()&&!error)break;
            if(waiting&&(!checking()||!accountPolling))break;
            if(error){error=false;login[0]=0;drawAccount();accountRequest(Op::Account,true);}
            else if(!strcmp(login,"unconfigured"))explainLogin();
            else if(logged()&&accountFromDetail)goBack();
            else if(logged())accountRequest(Op::Account,true);
            else if(checking()){accountPolling=false;accountRequest(Op::CancelLogin);}
            else accountRequest(Op::BeginLogin);
            break;
        case Recheck:if(!waiting)accountRequest(Op::Account,true);break;
        case Guide:explainLogin();break;
        case Theatre:openHub(TheatreHub);break;
        case Search:search();break;
        case Saved:openHub(FollowHub);break;
        case Recent:openHub(MineHub,3);break;
        case PrevPage:shelf(tab,pageOffset-6);break;
        case NextPage:shelf(tab,pageOffset+count);break;
        case More:detail(epOffset+ecount);break;
        case Earlier:detail(epOffset-Page);break;
        case Retry:
            if(mode==Player&&(episodes[current].retryable||episodes[current].origin==EpisodeOrigin::Mobile))
                checkOnWatch();
            else if(mode==Player&&episodes[current].licensed)detail(epOffset,-1,true,true);
            else if(mode==Player)play(current,position);
            else if(pendingEpisode())checkOnWatch();
            else if(mode==Detail)detail(epOffset,-1,false,true);
            else shelf(tab,pageOffset,true);
            break;
        case MainPlay:{
            if(pendingEpisode()){checkOnWatch();break;}
            const int i=episodeIndex(resumeEpisode?resumeEpisode:1);
            if(fullEpisode(i))playResume(i);
            else if(canCheck(i))lookupEpisode(episodes[i].number,resumeEpisode?resumeMs:0,&episodes[i]);
            else if(!waiting)detail(epOffset,-1,false,true);
            break;
        }
        case Follow:{
            if(markPending||waiting||!series.id[0])break;
            Command c{};c.op=Op::Mark;c.drama=true;c.serial=ticket;c.requestId=++reply;
            copyTo(c.id,sizeof(c.id),series.id);c.saved=!series.saved;
            markPending=dy::send(c);markAt=lv_tick_get();followState();if(!markPending)toast("追剧请求失败");break;
        }
        case ReadIntro:episodeTab=0;if(mode==Player)openPanel(SelectPanel,false);else drawDetail();break;
        case PrevEp:change(-1);break;
        case NextEp:change(1);break;
        case Episodes:episodeTab=1;openPanel(SelectPanel,true);break;
        case Pause:toggle();break;
        case Quality:
            profile=static_cast<Profile>((int(profile)+1)%3);play(current,position);break;
        }
    }
    #include "hg_gestures.inc"
    void finishEpisodePage(){
        if(strcmp(model.current.id,series.id)){
            error=true;copyTo(failure,sizeof(failure),"选集已变化，请刷新");
            if(resolving){resolving=inFeed=false;drawHome();}
            else if(mode==Detail)drawDetail();
            return;
        }
        webCount=model.webCount;mobileCount=model.mobileCount;catalogue=model.catalogue;
        ecount=std::min(model.count,Page);series=model.current;series.saved=model.saved;
        if(!isCloudShelf()&&selected>=0&&selected<count)cards[selected]=series;
        epMore=model.more;
        if(model.offset>=0)epOffset=model.offset;
        copyTo(intro,sizeof(intro),*model.intro?model.intro:model.message);
        for(int i=0;i<ecount;i++)episodes[i]=model.rows[i];
        if(recheckEpisode())return;
        int n=autoIndex;autoIndex=-1;
        const auto target=episodeTarget;episodeTarget={};
        const int found=episodeIndex(target.number);
        if(found>=0&&fullEpisode(found)&&!target.matches(episodes[found])){
            // A conflicting ID is not a valid replacement for the selected
            // episode. Keep the expected identity for any explicit retry.
            requireRecheck(episodes[found]);
            copyTo(episodes[found].vid,sizeof(episodes[found].vid),target.vid);
        }
        const bool matched=!target.number||(fullEpisode(found)&&target.matches(episodes[found]));
        const uint16_t wanted=target.number?target.number:(resolving||n==-2)?(resumeEpisode?resumeEpisode:1):0;
        const int row=episodeIndex(wanted);
        const char *limit=protectedEpisode(row)?protectedHint:
                          row>=0&&episodes[row].availability==Availability::Restricted?restrictedHint:nullptr;
        if(resolving){finishFeed(matched);if(limit)toast(limit);return;}
        // Keep the failed selection and timestamp for the next deliberate
        // tap. A catalogue placeholder, sample or stale ID must not play.
        if(!matched&&target.play&&!series.local)episodeTarget=target;
        if(limit){drawDetail();toast(limit);return;}
        if(!matched){
            if(n==-3)resumeMs=0;
            drawDetail();
            toast(found>=0&&episodes[found].preview?"尚未确认正片，可手动选择试看":
                  found>=0&&episodes[found].retryable?"未确认该集正片，可点重试重新核对":"未确认该集正片，请手动选集");
            return;
        }
        if(target.play){play(found,target.seek);return;}
        if(n==-3){finishCloud();return;}
        if(n==-2){int pick=playableIndex();if(pick>=0){playResume(pick);return;}}
        drawDetail();
    }
    void update(){
        if(model.serial!=ticket)return;
        if(mode==AccountPage){
            if(model.state==dy::Status::Loading)return;
            if(model.state==dy::Status::Error){
                waiting=accountPolling=false;error=true;
                copyTo(failure,sizeof(failure),model.message);drawAccount();return;
            }
            if(model.state!=dy::Status::Listed||model.tab!=Tab::Account)return;
            bool changed=error||strcmp(login,model.account)||checkingAccount!=model.checking;
            // Cancellation intentionally carries no QR bytes or mode flag.
            // Preserve the mode of the service that issued this challenge.
            if(accountOp!=Op::CancelLogin){
                if(qrLogin!=model.qrLogin)changed=true;
                qrLogin=model.qrLogin;
            }
            if(model.qrReady&&!changed&&qrCanvas){
                if(loadQr())lv_obj_invalidate(qrCanvas);else changed=true;
            }else if(bool(qrCanvas)!=model.qrReady)changed=true;
            checkingAccount=model.checking;
            waiting=error=false;lastCheck=lv_tick_get();
            copyTo(login,sizeof(login),*model.account?model.account:"unavailable");
            accountPolling=(checking()||checkingAccount)&&!(qrLogin&&!strcmp(login,"verification"));
            if(changed)drawAccount();
            return;
        }
        if(refilling&&mode==Shelf){
            if(model.state==dy::Status::Error){refilling=false;return;}
            if(model.state!=dy::Status::Listed)return;
            refilling=false;
            bool same=model.count==count;
            for(int i=0;i<count&&same;i++)same=!strcmp(cards[i].id,model.rows[i].id);
            if(!same){stop();return;}
            return;
        }
        if(markPending&&model.reply==reply){
            markPending=false;
            if(!strcmp(model.message,"已追剧")||!strcmp(model.message,"已取消追剧")){
                series.saved=model.saved;
                if(!isCloudShelf()&&selected>=0&&selected<count)cards[selected].saved=model.saved;
                syncHeart();
            }
            dirty=true;followState();toast(model.message);
            int pending=afterMark;afterMark=0;
            if(pending){act(pending);return;}
            if(mode!=Player||(model.state!=dy::Status::Finished&&model.state!=dy::Status::Error))return;
        }
        if(model.state==dy::Status::Error){
            if(error)return;
            copyTo(failure,sizeof(failure),model.message);error=true;waiting=false;
            if(*model.account)copyTo(login,sizeof(login),model.account);
            if(mode==Shelf){if(hub==HomeFeed){resolving=awaitCover=false;drawHome();}else shelfFailure();}
            else if(mode==Detail)drawDetail();
            else if(mode==Player){if(keyboard){lv_obj_delete(keyboard);keyboard=nullptr;writingNote=false;}closePanel();playError();}
            return;
        }
        if(model.state==dy::Status::Listed&&waiting){
            waiting=false;
            if(*model.account)copyTo(login,sizeof(login),model.account);
            if(model.tab==Tab::Episodes){
                finishEpisodePage();
            }else if(mode==Shelf){
                if(!model.count&&pageOffset>0){shelf(tab,std::max(0,pageOffset-6));return;}
                count=std::min(6,model.count);more=model.more;
                for(int i=0;i<count;i++)cards[i]=model.rows[i];
                if(tab==Tab::Saved)for(int i=0;i<count;i++)cards[i].saved=true;
                drawCards();
            }
            return;
        }
        if(mode!=Player)return;
        if(model.state==dy::Status::Finished){
            position=ms;remember();playing=false;
            if(choiceRow>=0){dismissEpisodeChoice(false);stop();drawDetail();return;}
            if(inFeed){stop();show(pauseMark,panel==NoPanel);paused=true;feedEnded=true;toast(episodes[current].preview?"试看结束，上滑换剧":"本集已结束，上滑换剧");return;}
            if(episodes[current].preview){stop();drawDetail();toast("试看结束，可刷新选集");return;}
            if(autoNext&&(((fullEpisode(current+1)||canCheckAdjacent(current+1))&&
                           episodes[current+1].number==episodes[current].number+1)||
                          (current+1==ecount&&epMore))){change(1);return;}
            const bool missing=current+1==ecount&&partialCatalogue();
            if(missing)episodeTab=1;
            stop();drawDetail();toast(missing?"后续集数未列出，请刷新选集":"本集已播完");return;
        }
        if(model.state!=dy::Status::Playing&&model.state!=dy::Status::Paused)return;
        if(strcmp(model.current.id,episodes[current].id))return;
        ms=model.current.ms;position=model.position;
        if(first&&playing&&!paused&&lv_tick_elaps(checkpoint)>30000){remember();checkpoint=lv_tick_get();}
        waiting=false;playing=true;paused=model.state==dy::Status::Paused;
        if(first&&restored){restored=false;if(!paused)toggle();}
        if(lastDraw!=position/500){
            lastDraw=position/500;
            char a[18],b[18];duration(a,sizeof(a),position);duration(b,sizeof(b),ms);
            lv_label_set_text_fmt(timerText,"%s/%s",a,b);
            int w=trackWidth;
            lv_obj_set_width(bar,std::clamp(int(uint64_t(position)*w/std::max<uint32_t>(1,ms)),1,w));
        }
        show(pauseMark,paused&&first&&panel==NoPanel);
    }
    void poll(){
        auto *app=owner;
        if(!active)return;
        if(hasKeys&&!down&&!motionType){
            hosino_buttons_poll(lv_tick_get());hosino_button_event_t k;
            while(hosino_buttons_take_event(&k)){
                if(keyboard||pop||panel!=NoPanel){if(k.button==HOSINO_BUTTON_BOOT)goBack();}
                else if(mode==Player){
                    if(k.button==HOSINO_BUTTON_POWER)act(Pause);
                    else if(inFeed)moveFeed(k.button==HOSINO_BUTTON_BOOT?-1:1);
                    else act(k.button==HOSINO_BUTTON_BOOT?PrevEp:NextEp);
                }
                else if(k.button==HOSINO_BUTTON_BOOT)goBack();
                else if(mode==AccountPage){
                    if(k.button==HOSINO_BUTTON_POWER)act(AccountAction);else act(Recheck);
                }else if(mode==Shelf){
                    if(k.button==HOSINO_BUTTON_POWER)search();
                    else if(hub==HomeFeed)moveFeed(1);
                    else if(more&&count&&!waiting)shelf(tab,pageOffset+count);
                    else swipeHub(1);
                }else if(!waiting&&!error)act(k.button==HOSINO_BUTTON_POWER?MainPlay:Follow);
                if(app->ui!=this||!active)return;
            }
        }
        tickMotion();
        if(app->ui!=this||!active)return;
        if(!keyboard&&!down&&!motionType&&!(panel==OptionsPanel&&mode==Shelf)&&snapshot(model))update();
        if(app->ui!=this||!active)return;
        if(markPending&&lv_tick_elaps(markAt)>12500){
            markPending=false;followState();toast("请刷新追剧记录确认结果");int pending=afterMark;afterMark=0;if(pending)act(pending);
            if(app->ui!=this||!active)return;
        }
        if(!journalReady&&hgJournalReady()){
            journalReady=true;if(localWait&&mode==Shelf&&!keyboard)showLikes();else syncHeart();
        }
        if(mode==AccountPage&&accountPolling&&!waiting&&!pop&&lv_tick_elaps(lastCheck)>=1800)
            accountRequest(Op::Account);
        if(busyDot&&(waiting||(mode==Player&&playing&&!first)))
            lv_obj_set_x(busyDot,211+int(lv_tick_get()/180%3)*20);
        if(hud&&lv_tick_elaps(hudAt)>700)show(hud,false);
        if(mode==Shelf&&!waiting&&!error&&!refilling&&count){
            int slot=-1;auto *pix=takePoster(ticket,slot);
            if(pix){
                if(slot>=0&&slot<count&&!pixels[slot]){
                    pixels[slot]=pix;if(poster[slot])drawPoster(poster[slot],slot);
                }else heap_caps_free(pix);
            }
        }
        if(!keyboard&&!down&&!motionType&&panel==NoPanel&&mode==Shelf&&awaitCover&&!waiting&&selected>=0&&selected<count&&
           (pixels[selected]||lv_tick_elaps(coverAt)>430))resolveFeed();
        if(mode==Player&&playing&&!keyboard&&model.serial==ticket&&canvas&&
           (panel==NoPanel||panelHeight<H)&&dy_media_present(canvas,W,H)){
            if(!first){
                auto *buf=lv_canvas_get_draw_buf(canvas);
                first=true;show(canvas,true);show(status,false);show(busyDot,false);show(loadingCover,false);
                if(buf){pictureW=buf->header.w;pictureH=buf->header.h;}
                if(isPortrait()&&panel==NoPanel&&!clean)refreshChrome();else layoutVideo();
                if(restored){restored=false;if(!paused)toggle();}
            }
        }
        if(note&&lv_tick_elaps(notifyAt)>1450)show(note,false);
        if(status&&(waiting||(mode==Player&&playing&&!first))&&lv_tick_elaps(requested)>6000){
            requested=lv_tick_get();lv_label_set_text(status,mode==Player?"正在缓冲，可返回选集":"网络较慢，请稍候");
        }
    }
};
HosinoHongguo::HosinoHongguo():App("红果短剧",logo(),true,true,false){}
HosinoHongguo *HosinoHongguo::requestInstance(){static auto *p=new(std::nothrow) HosinoHongguo;return p;}
HosinoHongguo::~HosinoHongguo(){close();}
bool HosinoHongguo::run(){
    if(ui)return resume();
    auto *mem=heap_caps_calloc(1,sizeof(View),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if(!mem)return false;
    ui=new(mem)View;ui->owner=this;ui->root=lv_screen_active();ui->active=true;
    lv_obj_remove_style_all(ui->root);lv_obj_remove_flag(ui->root,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(ui->root,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_set_style_bg_opa(ui->root,LV_OPA_COVER,0);
    for(auto ev:{LV_EVENT_PRESSED,LV_EVENT_PRESSING,LV_EVENT_RELEASED,LV_EVENT_PRESS_LOST})
        lv_obj_add_event_cb(ui->root,View::touch,ev,ui);
    ui->clock=lv_timer_create([](lv_timer_t *t){static_cast<View *>(lv_timer_get_user_data(t))->poll();},20,ui);
    if(!ui->clock){close();return false;}
    ui->hasKeys=hosino_buttons_init()==ESP_OK;if(ui->hasKeys)hosino_buttons_set_active(true);
    ui->volume=std::clamp(bsp_extra_codec_volume_get(),0,100);
    ui->journalReady=hgJournalReady();dy::start();ui->openHome();return true;
}
bool HosinoHongguo::back(){if(ui)ui->goBack();return true;}
bool HosinoHongguo::pause(){
    if(!ui||!ui->active)return true;
    ui->active=false;ui->down=false;ui->markPending=false;ui->afterMark=0;ui->motionType=0;
    if(ui->mode==Player&&ui->keyboard){lv_obj_delete(ui->keyboard);ui->keyboard=nullptr;}
    if(ui->qrCanvas){show(ui->qrCanvas,false);memset(ui->loginImage,0,LoginQrSize*LoginQrSize*2);}
    if(ui->hasKeys)hosino_buttons_set_active(false);
    if(ui->clock)lv_timer_pause(ui->clock);
    if(ui->mode==Player){
        ui->remember();ui->restored=ui->paused&&!ui->restorePlay;ui->first=false;dy_media_detach(ui->canvas);
    }
    dy::shutdown();return true;
}
bool HosinoHongguo::resume(){
    if(!ui)return run();
    if(ui->active)return true;
    ui->active=true;if(ui->hasKeys)hosino_buttons_set_active(true);
    dy::start();lv_timer_resume(ui->clock);
    if(ui->mode==Player){
        bool wasPaused=ui->restored;
        ui->play(ui->current,ui->position);ui->restored=wasPaused;
    }
    else if(ui->mode==AccountPage){ui->accountPolling=false;ui->login[0]=0;ui->drawAccount();ui->accountRequest(Op::Account,true);}
    else if(ui->mode==Detail){
        if(ui->pendingEpisode()&&!ui->waiting)ui->drawDetail();
        else if(ui->pendingEpisode()){
            const auto target=ui->episodeTarget;
            ui->detail(ui->epOffset,-1,false,true,&target);
        }else ui->detail(ui->epOffset);
    }
    else if(ui->keyboard)ui->restorePage=true;
    else if(ui->mode==Shelf&&!ui->keyboard){
        int y=ui->list?lv_obj_get_scroll_y(ui->list):0;
        if(ui->hub==View::HomeFeed)ui->resumeHome();
        else if(ui->isLocalLikes())ui->showLikes();
        else{ui->shelf(ui->tab,ui->pageOffset);ui->scroll=y;}
    }
    return true;
}
bool HosinoHongguo::close(){
    if(!ui)return true;
    pause();
    if(ui->root&&lv_obj_is_valid(ui->root)){
        lv_obj_remove_event_cb_with_user_data(ui->root,View::touch,ui);
        lv_obj_clean(ui->root);
    }
    ui->discardQr();ui->freePosters();ui->~View();heap_caps_free(ui);ui=nullptr;return true;
}
bool HosinoHongguo::deinit(){return close();}
bool HosinoHongguo::cleanResource(){return close();}
} // namespace esp_brookesia::apps
