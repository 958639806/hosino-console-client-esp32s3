// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "lvgl.h"
#include "src/core/lv_obj_event_private.h"
#if LV_USE_SNAPSHOT
#include "esp_heap_caps.h"
#include "src/misc/cache/instance/lv_image_cache.h"
#include "src/others/snapshot/lv_snapshot.h"
#endif
#include "hosino_ui_fonts.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cstdlib>

namespace hosino::shell {

struct State {
    bool wifiOn=false,wifiConnected=false,btOn=false,btScanning=false,charging=false;
    int battery=-1,brightness=50,volume=45,rssi=-127;
    char clock[10]{},date[56]{};
    bool wifiBusy=false,btBusy=false,radioError=false;
};
enum class Action { Wifi, Bluetooth, Brightness, Volume, Settings, Power, Display, Sound, Wireless, BluetoothPage, Storage, About };
struct Hooks {
    bool (*available)();
    void (*sample)(State&);
    bool (*perform)(Action,int);
    // Optional. A caller must explicitly opt in on non-media surfaces.
    bool (*canCache)()=nullptr;
};

// The only persistent UI is a transparent status-bar touch target. A clipped
// sheet owns its controls only while visible. No persistent pixel buffers.
class Shade {
public:
    bool begin(lv_obj_t *layer,Hooks hooks) {
        if(edge||!layer||!hooks.available||!hooks.sample||!hooks.perform)return false;
        io=hooks;
        edge=block(layer,0,0,480,48,0,0);
        lv_obj_set_style_bg_opa(edge,LV_OPA_TRANSP,0);
        lv_obj_add_flag(edge,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_PRESS_LOCK|LV_OBJ_FLAG_ADV_HITTEST);
        lv_obj_add_event_cb(edge,[](lv_event_t *e){
            auto *s=static_cast<Shade *>(lv_event_get_user_data(e));
            auto *h=lv_event_get_hit_test_info(e);
            if(h&&!s->visible()&&!s->io.available())h->res=false;
        },LV_EVENT_HIT_TEST,this);
        for(auto c:{LV_EVENT_PRESSED,LV_EVENT_PRESSING,LV_EVENT_RELEASED,LV_EVENT_PRESS_LOST,LV_EVENT_INDEV_RESET})
            lv_obj_add_event_cb(edge,touch,c,this);
        lv_obj_add_event_cb(edge,[](lv_event_t *e){
            auto *s=static_cast<Shade *>(lv_event_get_user_data(e));
            s->edge=nullptr;s->closeNow();
        },LV_EVENT_DELETE,this);
        io.sample(state);
        add("星野系统","系统已启动",Action::About);
        if(state.battery>=0&&state.battery<=15&&!state.charging)add("电量较低","请及时充电",Action::Power);
        return true;
    }
    bool visible() const {return clip!=nullptr;}
    bool busy() const {return tracking||visible();}
    void tick() {
        if(!edge)return;
        State next{};io.sample(next);
        std::snprintf(state.clock,sizeof(state.clock),"%s",next.clock);
        if(next.wifiConnected!=state.wifiConnected||next.wifiOn!=state.wifiOn)
            add("无线网络",!next.wifiOn?"无线网络已关闭":next.wifiConnected?"已连接到无线网络":
                !state.wifiOn?"无线网络已开启":"无线网络已断开",Action::Wireless);
        if(next.btOn!=state.btOn)add("蓝牙",next.btOn?"蓝牙已开启":"蓝牙已关闭",Action::BluetoothPage);
        if(next.charging!=state.charging&&next.battery>=0)
            add("电源",next.charging?"正在充电":next.battery>=100?"电池已充满":"已停止充电",Action::Power);
        if(next.battery>=0&&next.battery<=15&&(state.battery<0||state.battery>15||state.charging)&&!next.charging)
            add("电量较低","请及时充电",Action::Power);
        if(next.radioError&&!state.radioError)add("无线网络","开关操作未完成，请到设置查看",Action::Wireless);
        if(next.volume>0)lastVolume=std::clamp(next.volume,1,95);
        state=next;
        if(!visible())return;
        // An app may hide the system bar or leave the foreground via a key.
        if(!io.available()||lv_screen_active()!=owner){closeNow();return;}
        if(!tracking&&!animating){
            refresh();
            if(banner&&lv_tick_elaps(bannerAt)>1600)lv_obj_add_flag(banner,LV_OBJ_FLAG_HIDDEN);
        }
    }
private:
    static constexpr int W=480,H=432,ContentH=384;
    static constexpr uint32_t White=0xf6f8ff,Dim=0xafbdd2,Tile=0x24324a,Blue=0x337afe;
    struct Note {const char *title{},*detail{}; Action link{};char time[10]{};};
    Note notes[9]{};
    int count=0,page=0,lastVolume=40;
    State state{};
    Hooks io{};
    lv_obj_t *edge{},*clip{},*tray{},*body{},*owner{},*banner{};
    lv_obj_t *panes[2]{},*dateLabel[2]{},*marker{};
    struct Row {lv_obj_t *box{},*disc{},*icon{},*title{},*detail{},*time{};} rows[3]{};
    lv_obj_t *emptyIcon{},*emptyText{},*newer{},*older{};
    lv_obj_t *network[2]{},*networkSub[2]{},*level[2]{},*fill[2]{},*mute{},*muteText{},*muteIcon{},*battery{};
    int sx=0,sy=0,pixels=0,initial=0,axis=0,lastLevel=-1;
    bool tracking=false,pulling=false,controls=true,dirty=false,animating=false,ignoreTap=false;
    uint32_t started=0,bannerAt=0,lastApply=0;
    // Position is measured from the notification page in screen pixels.
    int position=W,originX=0,lastX=0,lastY=0,velocity=0,grabAxis=0;
    uint32_t sampleAt=0;
    bool sliding=false;
    bool triedCache=false;
    uint32_t mountedAt=0;
#if LV_USE_SNAPSHOT
    lv_draw_buf_t snapshot{};
    lv_obj_t *picture{};
#endif
    void add(const char *title,const char *detail,Action link){
        if(count<9)++count;
        for(int i=count-1;i>0;--i)notes[i]=notes[i-1];
        notes[0]={title,detail,link,{}};
        std::snprintf(notes[0].time,sizeof(notes[0].time),"%s",state.clock);
        dirty=true;
    }
    static lv_obj_t *block(lv_obj_t *p,int x,int y,int w,int h,uint32_t color,int radius){
        auto *o=lv_obj_create(p);lv_obj_remove_style_all(o);
        lv_obj_set_pos(o,x,y);lv_obj_set_size(o,w,h);
        lv_obj_set_style_bg_color(o,lv_color_hex(color),0);
        lv_obj_set_style_bg_opa(o,LV_OPA_COVER,0);lv_obj_set_style_radius(o,radius,0);
        lv_obj_remove_flag(o,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
        return o;
    }
    static lv_obj_t *label(lv_obj_t *p,const char *s,int x,int y,int w,
                            const lv_font_t *font=&hosino_font_16,uint32_t color=White,bool center=false){
        auto *l=lv_label_create(p);lv_obj_set_pos(l,x,y);lv_obj_set_size(l,w,font->line_height+3);
        lv_label_set_long_mode(l,LV_LABEL_LONG_DOT);lv_label_set_text(l,s);
        lv_obj_set_style_text_color(l,lv_color_hex(color),0);lv_obj_set_style_text_font(l,font,0);
        if(center)lv_obj_set_style_text_align(l,LV_TEXT_ALIGN_CENTER,0);
        lv_obj_remove_flag(l,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
        return l;
    }
    static void update(lv_obj_t *l,const char *s){if(std::strcmp(lv_label_get_text(l),s))lv_label_set_text(l,s);}
    static void bg(lv_obj_t *o,uint32_t rgb){
        auto col=lv_color_hex(rgb);
        if(!lv_color_eq(lv_obj_get_style_bg_color(o,LV_PART_MAIN),col))lv_obj_set_style_bg_color(o,col,0);
    }
    static lv_obj_t *symbol(lv_obj_t *o,const char *name,const lv_font_t *f=&lv_font_montserrat_22,uint32_t tint=White){
        auto *l=label(o,name,0,0,40,f,tint,true);lv_obj_center(l);return l;
    }
    static void sun(lv_event_t *e){
        lv_area_t a;lv_obj_get_coords(static_cast<lv_obj_t *>(lv_event_get_current_target(e)),&a);
        auto *layer=lv_event_get_layer(e);const int x=a.x1+19,y=a.y1+19;
        lv_draw_arc_dsc_t arc;lv_draw_arc_dsc_init(&arc);
        arc.center.x=x;arc.center.y=y;arc.radius=8;arc.width=3;
        arc.color=lv_color_hex(0x263655);arc.start_angle=0;arc.end_angle=360;lv_draw_arc(layer,&arc);
        lv_draw_line_dsc_t line;lv_draw_line_dsc_init(&line);line.width=2;
        line.round_start=line.round_end=true;line.color=arc.color;
        for(int i=-1;i<=1;i++)for(int j=-1;j<=1;j++)if(i||j){
            const int r1=i&&j?8:11,r2=i&&j?10:14;
            line.p1.x=x+r1*i;line.p1.y=y+r1*j;line.p2.x=x+r2*i;line.p2.y=y+r2*j;
            lv_draw_line(layer,&line);
        }
    }
    void showError(const char *s){
        if(!tray)return;
        if(!banner){
            banner=block(tray,98,302,284,49,0x111a2e,24);
            auto *l=label(banner,s,0,0,272,&hosino_font_16,White,true);lv_obj_center(l);
        }else update(lv_obj_get_child(banner,0),s);
        lv_obj_remove_flag(banner,LV_OBJ_FLAG_HIDDEN);bannerAt=lv_tick_get();
    }
    void values(){
        update(dateLabel[1],state.date);
        bg(network[0],state.wifiOn?Blue:Tile);bg(network[1],state.btOn?0x356cdd:Tile);
        char t[48]{};
        if(state.wifiBusy)std::snprintf(t,sizeof(t),"切换中");
        else if(state.radioError)std::snprintf(t,sizeof(t),"操作失败");
        else if(state.wifiConnected&&state.rssi>=-100&&state.rssi<=0)
            std::snprintf(t,sizeof(t),"%d dBm",state.rssi);
        else std::snprintf(t,sizeof(t),"%s",state.wifiConnected?"已连接":state.wifiOn?"未连接":"已关闭");
        update(networkSub[0],t);
        update(networkSub[1],state.btBusy?"切换中":state.btScanning?"扫描中":state.btOn?"已开启":"已关闭");
        std::snprintf(t,sizeof(t),"%d%%",state.battery);
        update(battery,state.battery<0?"电源":t);
        bg(mute,state.volume==0?Blue:Tile);
        update(muteText,state.volume==0?"取消静音":"静音");
        update(muteIcon,state.volume==0?LV_SYMBOL_MUTE:LV_SYMBOL_VOLUME_MID);
        for(int i=0;i<2;i++){
            const int n=i?state.volume:state.brightness;
            const int pct=std::clamp(n,0,100);
            std::snprintf(t,sizeof(t),"%d%%",pct);update(level[i],n>=0?t:"--");
            const int h=std::max(1,181*pct/100);
            lv_obj_set_height(fill[i],h);lv_obj_set_y(fill[i],181-h);
        }
    }
    void panel(){
        for(int i=0;i<2;i++){
            auto *tile=network[i]=block(body,20+225*i,70,215,86,Tile,27);
            auto *round=block(tile,13,19,48,48,White,24);lv_obj_set_style_bg_opa(round,38,0);
            symbol(round,i?LV_SYMBOL_BLUETOOTH:LV_SYMBOL_WIFI);
            label(tile,i?"蓝牙":"无线网络",72,16,115,&hosino_font_18);
            networkSub[i]=label(tile,"",72,45,125,&hosino_font_16,0xe3edff);
            label(tile,LV_SYMBOL_RIGHT,187,33,20,&lv_font_montserrat_14,0xcbdcff);
        }
        const char *icons[]={LV_SYMBOL_BATTERY_3,LV_SYMBOL_SD_CARD,LV_SYMBOL_VOLUME_MID,LV_SYMBOL_SETTINGS};
        const char *text[]={"电源","存储","静音","我的设备"};
        const uint32_t colors[]={0x71efb2,0xb1a1ff,0xffffff,0x9fcaff};
        for(int i=0;i<4;i++){
            auto *b=block(body,20+112*(i%2),171+96*(i/2),103,85,Tile,26);
            auto *icon=label(b,icons[i],0,14,103,&lv_font_montserrat_24,colors[i],true);
            auto *l=label(b,text[i],0,50,103,&hosino_font_16,White,true);
            if(i==2){mute=b;muteText=l;muteIcon=icon;}
            if(i==0)battery=l;
        }
        for(int i=0;i<2;i++){
            auto *rail=block(body,251+i*109,171,96,181,0x354665,40);
            lv_obj_set_style_clip_corner(rail,true,0);
            fill[i]=block(rail,0,179,96,2,i?0x85d8fc:0xbfcfff,0);
            auto *pill=block(rail,14,16,68,32,0x1b2c49,16);
            level[i]=label(pill,"",0,0,66,&lv_font_montserrat_16,White,true);lv_obj_center(level[i]);
            auto *disc=block(rail,29,125,38,38,0xf3f7ff,19);
            if(!i)lv_obj_add_event_cb(disc,sun,LV_EVENT_DRAW_MAIN_END,nullptr);
            else symbol(disc,LV_SYMBOL_VOLUME_MAX,&lv_font_montserrat_18,0x263655);
        }
        label(body,"亮度",251,360,96,&hosino_font_16,Dim,true);
        label(body,"音量",360,360,96,&hosino_font_16,Dim,true);
        values();
    }
    static void show(lv_obj_t *o,bool yes){
        if(yes)lv_obj_remove_flag(o,LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(o,LV_OBJ_FLAG_HIDDEN);
    }
    void notifications(){
        // Only the text and tint change as notifications arrive. Reuse the
        // three visible slots across all pages instead of rebuilding a tree.
        auto *p=panes[0];
        if(!count&&!emptyIcon){
            emptyIcon=block(p,200,127,80,80,Tile,40);
            symbol(emptyIcon,LV_SYMBOL_BELL,&lv_font_montserrat_28,0xa4bbeb);
            emptyText=label(p,"暂无通知",80,224,320,&hosino_font_20,Dim,true);
        }
        if(emptyIcon){show(emptyIcon,!count);show(emptyText,!count);}
        for(int j=0;j<3;j++){
            auto &r=rows[j];
            const int i=3*page+j;
            if(i>=count){if(r.box)show(r.box,false);continue;}
            if(!r.box){
                r.box=block(p,20,70+96*j,440,85,Tile,25);
                r.disc=block(r.box,15,19,47,47,Blue,24);
                r.icon=symbol(r.disc,"",&lv_font_montserrat_20);
                r.title=label(r.box,"",77,15,232,&hosino_font_18);
                r.detail=label(r.box,"",77,46,350,&hosino_font_16,Dim);
                r.time=label(r.box,"",323,19,95,&lv_font_montserrat_14,Dim);
                lv_obj_set_style_text_align(r.time,LV_TEXT_ALIGN_RIGHT,0);
            }
            const auto &n=notes[i];
            const bool power=n.link==Action::Power;
            show(r.box,true);
            bg(r.disc,power?0x1f9465:n.link==Action::About?0x7761da:Blue);
            update(r.icon,power?LV_SYMBOL_BATTERY_3:n.link==Action::About?LV_SYMBOL_SETTINGS:
                    n.link==Action::BluetoothPage?LV_SYMBOL_BLUETOOTH:LV_SYMBOL_WIFI);
            update(r.title,n.title);update(r.detail,n.detail);update(r.time,n.time);
        }
        if(!newer){
            newer=label(p,"较新",30,358,88,&hosino_font_16,Dim,true);
            older=label(p,"更早",362,358,88,&hosino_font_16,Dim,true);
        }
        show(newer,page>0);show(older,(page+1)*3<count);
        dirty=false;
    }
    void refresh(){
        if(!tray)return;
        if(panes[1])values();
        if(panes[0]){
            update(dateLabel[0],state.date);
            if(dirty)notifications();
        }
    }
    void ensurePane(bool control){
        if(panes[control])return;
        body=panes[control]=block(tray,(control?W:0)-position,0,W,ContentH,0x101b30,0);
        label(body,control?"控制中心":"通知中心",30,22,128,&hosino_font_20);
        dateLabel[control]=label(body,state.date,146,25,246,&hosino_font_16,Dim);
        auto *gear=block(body,402,11,50,50,0x293c5b,25);
        symbol(gear,control?LV_SYMBOL_SETTINGS:LV_SYMBOL_TRASH,&lv_font_montserrat_20);
        if(control)panel();else notifications();
        if(banner)lv_obj_move_foreground(banner);
    }
    // The controls, including the two masked slider ends, are the expensive
    // page. Only cache that page, and only during a desktop drag. The first
    // visible strip is drawn normally; avoid doing snapshot work on touch-down.
    void cacheControls(){
#if LV_USE_SNAPSHOT
        if(picture||triedCache||!panes[1]||!io.canCache||lv_tick_elaps(mountedAt)<32)return;
        if(!sliding&&axis!=2&&!controls)return;
        triedCache=true;
        if(!io.canCache()||owner!=lv_screen_active())return;
        constexpr auto caps=MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT;
        const uint32_t stride=lv_draw_buf_width_to_stride(W,LV_COLOR_FORMAT_RGB565);
        const size_t size=stride*ContentH;
        if(heap_caps_get_free_size(caps)<size+1280U*1024U||
           heap_caps_get_largest_free_block(caps)<size+32U)return;
        auto *mem=heap_caps_aligned_alloc(32,size,caps);
        if(!mem)return;
        if(lv_draw_buf_init(&snapshot,W,ContentH,LV_COLOR_FORMAT_RGB565,stride,mem,size)!=LV_RESULT_OK||
           lv_snapshot_take_to_draw_buf(panes[1],LV_COLOR_FORMAT_RGB565,&snapshot)!=LV_RESULT_OK){
            heap_caps_free(mem);snapshot={};return;
        }
        picture=lv_image_create(tray);
        if(!picture){heap_caps_free(mem);snapshot={};return;}
        lv_obj_remove_flag(picture,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
        lv_image_set_src(picture,&snapshot);
        lv_obj_set_pos(picture,W-position,0);
        lv_obj_set_style_opa_layered(panes[1],LV_OPA_TRANSP,0);
        if(banner)lv_obj_move_foreground(banner);
#endif
    }
    void releaseCache(){
#if LV_USE_SNAPSHOT
        if(!picture)return;
        lv_obj_delete(picture);picture=nullptr;
        lv_image_cache_drop(&snapshot);
        heap_caps_free(snapshot.data);snapshot={};
        lv_obj_remove_local_style_prop(panes[1],LV_STYLE_OPA_LAYERED,0);
#endif
    }
    void mount(){
        owner=lv_screen_active();page=0;mountedAt=lv_tick_get();
        // Keep the 48px edge geometry fixed; extending hit testing requires
        // no redraw and never invalidates the full system layer on a touch.
        lv_obj_set_ext_click_area(edge,H);
        position=controls?W:0;
        clip=block(lv_obj_get_parent(edge),0,48,W,1,0,0);
        lv_obj_set_style_bg_opa(clip,LV_OPA_TRANSP,0);
        tray=block(clip,0,-H,W,H,0x101b30,0);
        ensurePane(controls);
        block(tray,220,388,7,7,0x72809a,4);
        block(tray,253,388,7,7,0x72809a,4);
        marker=block(tray,controls?236:220,388,24,7,White,4);
        block(tray,165,413,150,5,0xcad5ee,3);
    }
    void place(int n){
        n=std::clamp(n,0,H);
        if(n==pixels)return;
        if(n>0&&n<H)cacheControls();
        pixels=n;
        lv_obj_set_height(clip,std::max(1,pixels));
        lv_obj_set_y(tray,pixels-H);
    }
    void translate(int n){
        n=std::clamp(n,0,W);
        if(n==position)return;
        if(n<W)ensurePane(false);
        if(n>0)ensurePane(true);
        if(n>0&&n<W)cacheControls();
        position=n;
        if(panes[0])lv_obj_set_x(panes[0],-n);
        if(panes[1])lv_obj_set_x(panes[1],W-n);
#if LV_USE_SNAPSHOT
        if(picture)lv_obj_set_x(picture,W-n);
#endif
        lv_obj_set_x(marker,220+(n*16+W/2)/W);
    }
    void closeNow(){
        lv_anim_delete(this,move);
        releaseCache();
        if(clip)lv_obj_delete(clip);
        clip=tray=body=banner=owner=marker=emptyIcon=emptyText=newer=older=nullptr;
        for(auto &r:rows)r={};
        panes[0]=panes[1]=dateLabel[0]=dateLabel[1]=nullptr;
        pixels=0;animating=tracking=sliding=false;
        if(edge)lv_obj_set_ext_click_area(edge,0);
    }
    static void move(void *data,int32_t n){
        auto *s=static_cast<Shade *>(data);
        if(!s->tray)return;
        if(s->sliding)s->translate(int(n));else s->place(int(n));
    }
    void landed(){
        animating=false;
        if(!pixels){closeNow();return;}
        releaseCache();
        sliding=false;
        refresh();
    }
    void animate(bool horizontal,int end){
        if(!visible())return;
        lv_anim_delete(this,move);
        sliding=horizontal;
        const int start=horizontal?position:pixels;
        if(start==end){landed();return;}
        animating=true;
        const int dist=std::abs(end-start);
        const int along=std::max(0,(end>start?1:-1)*(horizontal?-velocity:velocity));
        const int duration=std::clamp(103+dist/4-along/38,86,218);
        lv_anim_t a;lv_anim_init(&a);lv_anim_set_var(&a,this);
        lv_anim_set_exec_cb(&a,move);lv_anim_set_values(&a,start,end);
        lv_anim_set_duration(&a,duration);
        lv_anim_set_path_cb(&a,lv_anim_path_ease_out);
        lv_anim_set_completed_cb(&a,[](lv_anim_t *a){static_cast<Shade *>(a->var)->landed();});
        if(!lv_anim_start(&a)){move(this,end);landed();}
    }
    void settle(bool open){animate(false,open?H:0);}
    void settlePage(bool control){
        controls=control;animate(true,control?W:0);
    }
    void sampleMotion(int x,int y){
        const uint32_t dt=lv_tick_elaps(sampleAt);
        if(dt<5)return;
        const int d=axis==2?x-lastX:y-lastY;
        const int speed=dt>80?0:std::clamp(d*1000/int(dt),-5200,5200);
        velocity=dt>80?0:(velocity+speed*2)/3;
        lastX=x;lastY=y;sampleAt=lv_tick_get();
    }
    void route(Action action){
        if(!io.perform(action,0)){showError("暂时无法打开");return;}
        closeNow();
    }
    void adjust(int i,int y,bool final){
        const int v=std::clamp((400-y)*100/181,i?0:20,i?95:100);
        if(v==lastLevel||(!final&&lv_tick_elaps(lastApply)<36))return;
        lastApply=lv_tick_get();
        if(!io.perform(i?Action::Volume:Action::Brightness,v)){showError("调节失败");return;}
        if(i){state.volume=v;if(v>0)lastVolume=v;}else state.brightness=v;
        lastLevel=v;values();
    }
    void tap(int x,int y,bool held){
        if(y<48||y>=445){settle(false);return;}
        if(y<116){
            if(x>=394){
                if(controls)route(Action::Settings);
                else {page=count=0;notifications();}
            }
            return;
        }
        if(!controls){
            if(y>=405){
                if(page&&x<135){--page;notifications();}
                else if(x>345&&(page+1)*3<count){++page;notifications();}
                return;
            }
            const int n=(y-118)/96+page*3;
            if(y>=118&&y<396&&(y-118)%96<85&&x>=20&&x<460&&n<count)route(notes[n].link);
            return;
        }
        if(y>=118&&y<204&&x>=20&&x<460&&(x<235||x>=245)){
            const int i=x>=245;
            if(held||x-(20+i*225)>=169){route(i?Action::BluetoothPage:Action::Wireless);return;}
            if(i?state.btBusy:state.wifiBusy)return;
            const bool newValue=i?!state.btOn:!state.wifiOn;
            if(!io.perform(i?Action::Bluetooth:Action::Wifi,newValue)){showError("操作未完成，请到设置查看");return;}
            tick();return;
        }
        if(y<219||y>=400)return;
        if(x>=251&&x<456){
            if(x>=347&&x<360)return;
            const int i=x>=360;
            if(held)route(i?Action::Sound:Action::Display);
            else adjust(i,y,true);
        }else if(x>=20&&x<235&&(x-20)%112<103&&(y-219)%96<85){
            int k=(x-20)/112+2*((y-219)/96);
            if(k==2&&!held){
                const int next=state.volume>0?0:lastVolume;
                if(state.volume>0)lastVolume=std::clamp(state.volume,1,95);
                if(io.perform(Action::Volume,next)){state.volume=next;values();}
                else showError("音量调节失败");
            }else route(k==0?Action::Power:k==1?Action::Storage:k==2?Action::Sound:Action::About);
        }
    }
    static void touch(lv_event_t *e){
        auto &s=*static_cast<Shade *>(lv_event_get_user_data(e));
        const auto code=lv_event_get_code(e);
        if(code==LV_EVENT_PRESS_LOST||code==LV_EVENT_INDEV_RESET){
            if(s.tracking){
                s.tracking=false;
                if(s.axis==2||s.grabAxis==2)s.settlePage(s.controls);
                else s.settle(!s.pulling&&(!s.ignoreTap||s.pixels>H/2));
            }
            return;
        }
        if(!lv_indev_active())return;
        lv_point_t p{};lv_indev_get_point(lv_indev_active(),&p);
        if(code==LV_EVENT_PRESSED){
            if(!s.visible()&&(p.y>=48||!s.io.available()))return;
            s.ignoreTap=s.animating;
            s.triedCache=false;
            s.grabAxis=s.animating?(s.sliding?2:1):0;
            lv_anim_delete(&s,move);s.animating=false;
            s.tracking=true;s.pulling=!s.visible();s.axis=0;s.initial=s.pixels;s.lastLevel=-1;
            s.originX=s.position;s.velocity=0;
            s.lastX=s.sx=p.x;s.lastY=s.sy=p.y;s.started=s.sampleAt=lv_tick_get();s.lastApply=s.started-45;
            return;
        }
        if(!s.tracking)return;
        const int dx=p.x-s.sx,dy=p.y-s.sy,ax=std::abs(dx),ay=std::abs(dy);
        const bool release=code==LV_EVENT_RELEASED;
        if(!s.axis&&std::max(ax,ay)>=13){
            if(s.pulling)s.axis=dy>0&&dy>ax?1:4;
            else if(s.grabAxis)s.axis=s.grabAxis;
            else if(ax>ay)s.axis=2;
            else if(s.controls&&s.sy>=219&&s.sy<400&&
                    ((s.sx>=251&&s.sx<347)||(s.sx>=360&&s.sx<456)))s.axis=3;
            else s.axis=1;
            if(s.axis==2&&s.banner)lv_obj_add_flag(s.banner,LV_OBJ_FLAG_HIDDEN);
        }
        if(s.axis==1||s.axis==2)s.sampleMotion(p.x,p.y);
        if(s.axis==1){
            if(!s.visible()&&s.io.available()){
                s.tick();s.controls=s.sx>=240;s.mount();
            }
            if(s.visible())s.place(s.initial+dy);
        }else if(s.axis==2)s.translate(s.originX-dx);
        else if(s.axis==3)s.adjust(s.sx>=360,p.y,release);
        if(!release)return;
        s.tracking=false;
        const bool fast=lv_tick_elaps(s.started)<265;
        if(s.pulling){
            if(s.visible())s.settle(dy>=78||(fast&&dy>=43));
            return;
        }
        if(s.axis==1){
            if(s.grabAxis==1){
                const int projected=s.pixels+s.velocity/11;
                s.settle(projected>H/2);
            }else s.settle(!(dy<=-68||(fast&&dy<=-39)));
            return;
        }
        if(s.axis==2){
            const int projected=s.position-s.velocity/10;
            bool next=s.controls;
            if(s.grabAxis==2)next=projected>=W/2;
            else if(s.controls&&dx>=38)next=!(dx>=136||projected<=W-133);
            else if(!s.controls&&dx<=-38)next=(-dx>=136||projected>=133);
            s.settlePage(next);return;
        }
        if(s.ignoreTap){
            if(s.grabAxis==2)s.settlePage(s.controls);else s.settle(s.pixels>H/2);
            return;
        }
        if(!s.axis)s.tap(s.sx,s.sy,lv_tick_elaps(s.started)>=520);
    }
};
} // namespace hosino::shell
