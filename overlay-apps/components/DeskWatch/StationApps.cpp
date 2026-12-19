// SPDX-License-Identifier: Apache-2.0
#include "StationApps.hpp"
#include "StationLink.hpp"
#include "DeskSymbols.inc"
#include "hosino_ui_fonts.h"
#include "hosino_chat_fonts.h"
#include "hosino_buttons.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

namespace esp_brookesia::apps {
namespace {
using State=station::State;
using Result=station::Result;
using Mode=station::Mode;
using Sample=station::Stats;
using Color=uint32_t;
constexpr Color Dark=0x0b0f1d, Tile=0x192137, Rule=0x303c55, White=0xf4f7ff, Gray=0xa7b3cd;
constexpr Color Coral=0xff9288, Blue=0x7eb5ff, Mint=0x55e7c4, Violet=0xbf9dff;
constexpr Color accents[3][3]={{Mint,Violet,Blue},{0xffad61,0xff7998,0x78e4ff},{0xbbf27d,0x72d9f4,0xf6dd75}};
constexpr int Samples=120, PlotW=416, PlotH=112;
constexpr Color Gold=0xffcb76;
constexpr int BodyY=62, BodyH=300;
enum Action { Back=1, Info, Refresh, Theme, Prev, Next, Done, Star, Favorite, Freeze, Tab0=20, Tab1, Tab2, Tab3 };

Color blend(Color a,Color b,int f){
    Color c=0;
    for(int n=0;n<24;n+=8)c|=((((a>>n)&255)*(100-f)+((b>>n)&255)*f)/100)<<n;
    return c;
}
template<bool deck>
const lv_image_dsc_t *launcher(){
    alignas(16) static EXT_RAM_BSS_ATTR uint8_t data[64*64*3];
    static auto image=[]{
        for(int i=0;i<4096;i++){
            int x=i%64,y=i/64;
            int u=std::max(0,std::max(15-x,x-48)),v=std::max(0,std::max(15-y,y-48));
            auto c=deck?blend(0x5540b6,0x142047,(x+2*y)*100/189):blend(0x33d3c4,0x2858d4,(x+2*y)*100/189);
            if(deck){
                int ax=x-11,ay=y-11;
                if(ax>=0&&ay>=0&&ax<42&&ay<42&&ax%15<12&&ay%15<12){
                    int dx=std::max(0,std::abs((ax%15)*2-11)-4);
                    int dy=std::max(0,std::abs((ay%15)*2-11)-4);
                    if(dx*dx+dy*dy<52){
                        constexpr Color colors[]={0xe8c4ff,0xff98b1,0xffd185,0x65e4f6,0xffffff,0x69e5c2,0x97b7ff,0xb898fd,0xffae85};
                        c=colors[ay/15*3+ax/15];
                    }
                }
            }else{
                int sy=x>=20&&x<28?33-(x-20)*2:x>=28&&x<36?17+3*(x-28):x>=36&&x<45?41-(x-36):33;
                if(x>10&&x<54&&std::abs(sy-y)<(x>=20&&x<38?5:3))c=0xffffff;
                if(y>=49&&y<52&&x>15&&x<49)c=0x8cf7ef;
            }
            uint16_t rgb=((c>>8)&0xf800)|((c>>5)&0x7e0)|((c>>3)&31);
            data[2*i]=rgb;data[2*i+1]=rgb>>8;data[8192+i]=std::clamp(9*(241-u*u-v*v),0,255);
        }
        lv_image_dsc_t d{};d.header.magic=LV_IMAGE_HEADER_MAGIC;d.header.cf=LV_COLOR_FORMAT_RGB565A8;
        d.header.w=d.header.h=64;d.header.stride=128;d.data=data;d.data_size=sizeof(data);
        return d;
    }();
    return &image;
}
lv_obj_t *box(lv_obj_t *p,int x,int y,int w,int h,Color bg=0,int r=0){
    auto *o=lv_obj_create(p);lv_obj_remove_style_all(o);
    lv_obj_set_pos(o,x,y);lv_obj_set_size(o,w,h);
    lv_obj_remove_flag(o,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
    if(bg){
        lv_obj_set_style_bg_color(o,lv_color_hex(bg),0);
        lv_obj_set_style_bg_opa(o,LV_OPA_COVER,0);
    }
    if(r)lv_obj_set_style_radius(o,r,0);
    return o;
}
lv_obj_t *label(lv_obj_t *p,const char *value,int x,int y,int w,Color fg=White,
                const lv_font_t *f=&hosino_font_16,lv_text_align_t a=LV_TEXT_ALIGN_LEFT){
    auto *o=lv_label_create(p);lv_obj_set_pos(o,x,y);lv_obj_set_size(o,w,f->line_height+2);
    lv_label_set_long_mode(o,LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(o,f,0);lv_obj_set_style_text_color(o,lv_color_hex(fg),0);
    lv_obj_set_style_text_align(o,a,0);lv_obj_remove_flag(o,LV_OBJ_FLAG_CLICKABLE);
    lv_label_set_text(o,value);return o;
}
void set(lv_obj_t *o,const char *s){
    if(strcmp(lv_label_get_text(o),s))lv_label_set_text(o,s);
}
void tint(lv_obj_t *o,Color c){lv_obj_set_style_text_color(o,lv_color_hex(c),0);}
void show(lv_obj_t *o,bool visible){
    if(visible)lv_obj_remove_flag(o,LV_OBJ_FLAG_HIDDEN);else lv_obj_add_flag(o,LV_OBJ_FLAG_HIDDEN);
}
lv_obj_t *icon(lv_obj_t *p,const lv_image_dsc_t &d,Color c=White){
    auto *o=lv_image_create(p);lv_obj_remove_flag(o,LV_OBJ_FLAG_CLICKABLE);
    lv_image_set_src(o,&d);lv_obj_set_style_image_recolor(o,lv_color_hex(c),0);
    lv_obj_set_style_image_recolor_opa(o,LV_OPA_COVER,0);lv_obj_center(o);return o;
}
// Paint directly into LVGL's draw list. No per-icon frame buffers, font symbols or image decoders.
struct Pen {
    lv_layer_t *layer;int x,y;Color fg;
    void line(int x1,int y1,int x2,int y2,int thick=3,int opa=255)const{
        lv_draw_line_dsc_t d;lv_draw_line_dsc_init(&d);
        d.p1.x=x+x1;d.p1.y=y+y1;d.p2.x=x+x2;d.p2.y=y+y2;
        d.width=thick;d.opa=opa;d.color=lv_color_hex(fg);d.round_end=d.round_start=1;
        lv_draw_line(layer,&d);
    }
    void arc(int cx,int cy,int r,int a,int b,int width=3,bool round=true)const{
        if(a>=b)return;
        lv_draw_arc_dsc_t d;lv_draw_arc_dsc_init(&d);d.center.x=x+cx;d.center.y=y+cy;
        d.radius=r;d.start_angle=a;d.end_angle=b;d.width=width;d.rounded=round;
        d.color=lv_color_hex(fg);lv_draw_arc(layer,&d);
    }
    void rect(int ox,int oy,int w,int h,int r,bool solid=false,int thick=3)const{
        lv_area_t a={x+ox,y+oy,x+ox+w-1,y+oy+h-1};
        lv_draw_rect_dsc_t d;lv_draw_rect_dsc_init(&d);d.radius=r;
        d.bg_color=d.border_color=lv_color_hex(fg);
        d.bg_opa=solid?LV_OPA_COVER:LV_OPA_TRANSP;d.border_width=solid?0:thick;
        lv_draw_rect(layer,&d,&a);
    }
    void triangle(int x1,int y1,int x2,int y2,int x3,int y3)const{
        lv_draw_triangle_dsc_t d;lv_draw_triangle_dsc_init(&d);
        d.p[0].x=x+x1;d.p[0].y=y+y1;d.p[1].x=x+x2;d.p[1].y=y+y2;d.p[2].x=x+x3;d.p[2].y=y+y3;
        d.color=lv_color_hex(fg);lv_draw_triangle(layer,&d);
    }
    // 36 x 36 design grid. Unknown symbols use a neutral star.
    void draw(const char *s)const{
        auto is=[s](const char *n){return !strcmp(s,n);};
        if(is("play")){triangle(9,4,32,18,9,32);return;}
        if(is("prev")||is("next")){
            int a=is("prev")?7:29;
            triangle(36-a,5,a+ (a==7?4:-4),18,36-a,31);line(a,6,a,30,4);return;
        }
        if(is("pause")){rect(7,5,8,26,3,true);rect(21,5,8,26,3,true);return;}
        if(is("stop")){rect(5,5,26,26,6,true);return;}
        if(is("mute")||is("volup")||is("voldown")){
            rect(2,13,11,11,2,true);triangle(6,18,18,6,18,30);
            if(is("mute")){line(24,14,32,22);line(32,14,24,22);}
            else{line(23,18,33,18);if(is("volup"))line(28,13,28,23);}
            return;
        }
        if(is("music")){
            line(12,25,12,9);line(12,9,29,5,4);line(29,5,29,22);
            rect(2,22,11,9,5,true);rect(19,18,11,9,5,true);return;
        }
        if(is("mic")){
            rect(12,2,13,21,7);arc(18,17,13,0,180);line(18,29,18,33);return;
        }
        if(is("camera")){
            rect(2,9,32,23,6);rect(11,5,14,5,2,true);arc(18,20,7,0,360);return;
        }
        if(is("video")){
            rect(2,7,22,23,6);triangle(20,18,33,9,33,27);return;
        }
        if(is("record")){arc(18,18,16,0,360);rect(10,10,17,17,9,true);return;}
        if(is("home")){
            line(3,16,18,4);line(18,4,33,16);line(7,14,7,30);line(29,14,29,30);
            line(7,30,14,30);line(22,30,29,30);line(14,30,14,22);line(14,22,22,22);line(22,22,22,30);return;
        }
        if(is("left")||is("right")){
            int d=is("left")?-1:1;line(18-d*13,18,18+d*13,18);
            line(18+d*2,7,18+d*13,18);line(18+d*2,29,18+d*13,18);return;
        }
        if(is("up")||is("down")){
            int d=is("up")?-1:1;line(18,18-d*13,18,18+d*13);
            line(7,18+d*2,18,18+d*13);line(29,18+d*2,18,18+d*13);return;
        }
        if(is("folder")){
            rect(2,9,32,22,5);rect(3,5,13,7,3,true);line(9,16,26,16,2);return;
        }
        if(is("browser")){
            arc(18,18,16,0,360);line(4,18,32,18,2);
            line(18,4,12,13,2);line(18,4,24,13,2);line(12,13,12,23,2);line(24,13,24,23,2);
            line(12,23,18,32,2);line(24,23,18,32,2);return;
        }
        if(is("calc")){
            rect(6,2,25,32,5);line(12,9,24,9,3);
            for(int j=0;j<2;j++)for(int i=0;i<3;i++)rect(11+i*6,16+j*7,4,4,1,true);
            return;
        }
        if(is("monitor")||is("screen")){
            rect(1,4,34,23,5);line(18,26,18,32);line(12,32,24,32);
            if(is("screen"))triangle(14,9,24,15,14,21);
            else{line(7,17,12,17,2);line(12,17,16,10,2);line(16,10,20,21,2);line(20,21,23,14,2);line(23,14,28,14,2);}
            return;
        }
        if(is("light")){
            arc(18,18,9,0,360);
            for(int i=0;i<360;i+=45)line(lv_trigo_cos(i)*12/32768+18,lv_trigo_sin(i)*12/32768+18,
                                        lv_trigo_cos(i)*16/32768+18,lv_trigo_sin(i)*16/32768+18);
            return;
        }
        if(is("keyboard")){
            rect(1,7,34,23,4);line(12,24,24,24,2);
            for(int j=0;j<2;j++)for(int i=0;i<5;i++)rect(6+i*5,12+j*5,3,3,1,true);
            return;
        }
        if(is("refresh")){arc(18,18,15,48,326);triangle(32,5,32,16,21,14);return;}
        if(is("copy")){rect(3,3,21,21,5);rect(12,12,21,21,5);return;}
        if(is("check")){line(5,19,14,28);line(14,28,31,8);return;}
        if(is("empty")){line(9,18,27,18,2);line(18,9,18,27,2);return;}
        int x0=18,y0=3;
        for(int a=54;a<=630;a+=144){
            int xx=18+lv_trigo_cos(a%360)*15/32768,yy=18+lv_trigo_sin(a%360)*15/32768;
            line(x0,y0,xx,yy,2);x0=xx;y0=yy;
        }
    }
};

// User-selected icon colours stay fixed even when the shortcut is moved.
Color accentFor(const char *s){
    const char *names[]={"play","pause","prev","next","mute","volup","voldown","stop","mic","camera","video","record","screen","home","left","right","up","down","folder","browser","calc","music","monitor","star","light","keyboard","refresh","copy","check"};
    constexpr Color colors[]={Mint,Mint,Blue,Blue,0xffab79,Violet,Violet,Coral,0xf693bd,Blue,0x53d8f1,Coral,Mint,0xffad6b,Blue,Blue,Violet,Violet,0xffc478,0x5edbf3,0x9ce283,0xf88ac3,Blue,Mint,0xfde295,Blue,Violet,0x75deea,Mint};
    for(unsigned i=0;i<sizeof(colors)/sizeof(colors[0]);i++)if(!strcmp(s,names[i]))return colors[i];
    return Gray;
}
void number(char *s,int len,int v,const char *suffix){
    if(v<0)snprintf(s,len,"--");else snprintf(s,len,"%d%s",v,suffix);
}
void throughput(char *s,int len,int v){
    if(v<0)snprintf(s,len,"--");
    else if(v<1024)snprintf(s,len,"%d KiB/s",v);
    else{
        auto q=(int)((10LL*v+512)/1024);
        snprintf(s,len,"%d.%d MiB/s",q/10,q%10);
    }
}
void ringStar(Pen p,int x,int y,int size){
    int lastX=x,lastY=y-size;
    for(int n=1;n<=10;++n){
        const int a=(270+n*36)%360,r=n%2?size/2:size;
        const int nx=x+lv_trigo_cos(a)*r/32768,ny=y+lv_trigo_sin(a)*r/32768;
        p.line(lastX,lastY,nx,ny,size>=12?3:2);
        lastX=nx;lastY=ny;
    }
}
void border(lv_obj_t *o,Color c,int w=1){
    lv_obj_set_style_outline_width(o,w,0);
    lv_obj_set_style_outline_pad(o,-w,0);
    lv_obj_set_style_outline_color(o,lv_color_hex(c),0);
}
void rise(lv_obj_t *o,int start,int end){
    lv_anim_t a;lv_anim_init(&a);lv_anim_set_var(&a,o);
    lv_anim_set_duration(&a,155);lv_anim_set_values(&a,start,end);
    lv_anim_set_exec_cb(&a,[](void *p,int32_t y){lv_obj_set_y(static_cast<lv_obj_t *>(p),y);});
    lv_anim_set_path_cb(&a,lv_anim_path_ease_out);lv_anim_start(&a);
}
uint16_t rgb565(Color c){return ((c>>8)&0xf800)|((c>>5)&0x7e0)|((c>>3)&31);}
void slideX(void *o,int32_t pos){lv_obj_set_x(static_cast<lv_obj_t *>(o),pos);}
void slide(lv_obj_t *o,int start){
    if(!start)return;
    lv_anim_t a;lv_anim_init(&a);lv_anim_set_var(&a,o);
    lv_anim_set_duration(&a,135);lv_anim_set_values(&a,start,0);
    lv_anim_set_exec_cb(&a,slideX);lv_anim_set_path_cb(&a,lv_anim_path_ease_out);
    lv_anim_start(&a);
}
// Binding includes both layout position and displayed identity. No control
// permission or label is stored. A changed key cannot silently inherit a star.
struct FavoriteSet {
    int count=0;
    uint8_t slot[9]{};
    uint32_t stamp[9]{};
    static uint32_t signature(const station::Snapshot &s,int index){
        uint32_t hash=2166136261u;
        for(const char *str : {s.host,s.keys[index].name,s.keys[index].icon}){
            do{hash=(hash^uint8_t(*str))*16777619u;}while(*str++);
        }
        hash=(hash^s.keys[index].tag)*16777619u;
        hash=(hash^uint32_t(index))*16777619u;
        return hash?hash:1u;
    }
    int find(int n)const{
        for(int i=0;i<count;i++)if(slot[i]==n)return i;
        return -1;
    }
    void remove(int i){
        for(;i+1<count;i++){slot[i]=slot[i+1];stamp[i]=stamp[i+1];}
        --count;slot[count]=0;stamp[count]=0;
    }
    bool verify(const station::Snapshot &s){
        int before=count;
        for(int i=count-1;i>=0;--i){
            const int n=slot[i];
            if(n>=27||!s.keys[n].name[0]||signature(s,n)!=stamp[i])remove(i);
        }
        return count!=before;
    }
};
const char *deckTab(int page){
    const char *tabs[]={"影音","办公","桌面","常用"};return tabs[page];
}
const char *metricName(int k){
    const char *names[]={"处理器负载","内存使用率","显卡负载","下载速度","上传速度","处理器频率","显卡温度","显卡功耗","游戏帧率"};
    return names[k];
}
} // namespace

struct StationView {
    Mode mode;
    systems::phone::App *app;
    uint8_t (*contacts)();
    lv_timer_t *timer=nullptr;
    lv_obj_t *root=nullptr,*board=nullptr,*content=nullptr,*nav=nullptr,*layer=nullptr,*status=nullptr;
    lv_obj_t *tiles[9]{},*values[14]{},*statusDot=nullptr,*badge=nullptr,*graph=nullptr;
    lv_obj_t *msg=nullptr,*msgText=nullptr;
    uint32_t token=0, hintAt=0, pressAt=0, keyAt=0, turnAt=0;
    uint32_t revision=0, pendingSince=0;
    station::Snapshot snap{};
    Sample history[Samples]{},frozen[Samples]{};
    lv_obj_t *actionBadge=nullptr,*freezeKey=nullptr;
    lv_obj_t *plotImage=nullptr,*holdLine=nullptr,*unavailable=nullptr;
    uint16_t *raster=nullptr;
    int saved=0,window=30,cursor=0,preview=-1,flash=-1,viewport=0;
    uint32_t previewRev=0,flashAt=0;bool paused=false,scrubbing=false;
    int lastAction=-1;
    FavoriteSet favorites{};
    bool loadedStars=false;
    bool storeStars(){
        station::Favorites list{};
        for(int i=0;i<favorites.count;i++){
            list.items[i].slot=favorites.slot[i];list.items[i].signature=favorites.stamp[i];
        }
        return station::saveFavorites(token,snap.rev,list);
    }
    bool readStars(){
        if(!loadedStars){
            favorites={};loadedStars=true;
            for(const auto &item:snap.favorites.items){
                if(item.slot<0||item.slot>26||!item.signature||favorites.find(item.slot)>=0)continue;
                favorites.slot[favorites.count]=uint8_t(item.slot);
                favorites.stamp[favorites.count++]=item.signature;
            }
        }
        if(!favorites.verify(snap))return false;
        storeStars();
        return true;
    }
    bool detail()const{return !isDeck()&&picked>=0;}
    const Sample *samples()const{return paused?frozen:history;}
    int total()const{return paused?saved:hist;}
    int count()const{return std::min(window,total());}
    int source(int local)const{
        if(local<0||local>8)return -1;
        if(page!=3)return page*9+local;
        return local<favorites.count?favorites.slot[local]:-1;
    }
    bool available(int i)const{return i>=0&&i<27&&snap.keys[i].name[0];}
    Color series(int k)const{return color(k<=2?k:k==3||k==5?0:k==4?1:2);}
    void hideLayer(){
        if(layer)lv_obj_delete(layer);
        layer=nullptr;preview=-1;previewRev=0;
    }
    void resetPause(){paused=false;saved=0;scrubbing=false;cursor=0;}
    int traceHeight()const{return detail()?86:page==2?106:68;}
    int visibleFirst()const{return total()-count();}
    const Sample &currentSample()const{
        if(paused&&saved)return frozen[std::clamp(cursor,visibleFirst(),saved-1)];
        return snap.stats;
    }
    bool active=false,keys=false,touching=false,moved=false,multiple=false,confirm=false,waiting=false,uncertain=false;
    int page=0,theme=0,picked=-1,hist=0,fromX=0,fromY=0,slot=-1;

    bool isDeck()const{return mode==Mode::Deck;}
    Color color(int i)const{return accents[theme][i];}
    StationView(Mode m,systems::phone::App *owner,uint8_t (*fn)()):mode(m),app(owner),contacts(fn){}
    lv_obj_t *button(lv_obj_t *p,int x,int y,int w,int h,Action a,Color bg=Tile,int radius=18){
        auto *o=box(p,x,y,w,h,bg,radius);lv_obj_add_flag(o,LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_bg_color(o,lv_color_hex(0x354775),LV_STATE_PRESSED);
        lv_obj_set_user_data(o,reinterpret_cast<void *>(intptr_t(a)));
        lv_obj_add_event_cb(o,[](lv_event_t *e){
            auto *v=static_cast<StationView *>(lv_event_get_user_data(e));
            auto *o=static_cast<lv_obj_t *>(lv_event_get_current_target(e));
            if(v->active)v->act(Action(intptr_t(lv_obj_get_user_data(o))));
        },LV_EVENT_CLICKED,this);
        return o;
    }
    void hint(const char *s,Color c=White){
        if(!msg){
            msg=box(root,73,367,334,45,0x25304b,21);
            lv_obj_add_flag(msg,LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(msg,[](lv_event_t *e){
                show(static_cast<lv_obj_t *>(lv_event_get_current_target(e)),false);
            },LV_EVENT_CLICKED,nullptr);
            msgText=label(msg,"",0,0,320,c,&hosino_chat_font_16,LV_TEXT_ALIGN_CENTER);lv_obj_center(msgText);
        }
        tint(msgText,c);set(msgText,s);show(msg,true);lv_obj_move_foreground(msg);hintAt=lv_tick_get();
    }
    void statusText(const char *s,Color c){
        if(uncertain&&snap.state==State::Ready){s="待核对";c=0xffc172;}
        set(status,s);tint(status,c);lv_obj_set_style_bg_color(statusDot,lv_color_hex(c),0);
        lv_obj_set_style_bg_color(badge,lv_color_hex(blend(Dark,c,11)),0);
    }
    void header(){
        auto *back=button(root,16,6,48,48,Back,Tile,24);icon(back,desk_art::back);
        label(root,isDeck()?"快捷面板":"电脑监控",78,18,124,White,&hosino_font_20);
        auto *info=button(root,163,7,45,45,Info,Dark,20);icon(info,desk_art::help,Gray);
        badge=button(root,288,12,116,36,Info,Tile,18);
        statusDot=box(badge,14,14,8,8,Mint,4);
        status=label(badge,"",25,8,83,Mint,&hosino_font_16,LV_TEXT_ALIGN_CENTER);
        if(snap.state==State::Ready){
            bool readOnly=isDeck()&&!snap.enabled;
            statusText(readOnly?"只读":isDeck()?"可控制":"已连接",readOnly?0xffbb82:Mint);
        }else statusText(snap.state==State::Connecting?"连接中":snap.state==State::Unpaired?"待配对":"未连接",Gray);
        bool change=(!isDeck()&&snap.state==State::Ready);
        if(snap.state==State::Ready&&isDeck()){
            auto *star=button(root,228,7,47,47,Star,0x2b2831,23);
            lv_obj_add_event_cb(star,[](lv_event_t *e){
                lv_area_t a;lv_obj_get_coords(static_cast<lv_obj_t *>(lv_event_get_current_target(e)),&a);
                ringStar({lv_event_get_layer(e),a.x1,a.y1,Gold},23,23,12);
            },LV_EVENT_DRAW_MAIN,this);
        }
        if(change){
            freezeKey=button(root,230,7,47,47,Freeze,Tile,23);
            lv_obj_add_event_cb(freezeKey,[](lv_event_t *e){
                auto *v=static_cast<StationView *>(lv_event_get_user_data(e));
                lv_area_t a;lv_obj_get_coords(static_cast<lv_obj_t *>(lv_event_get_current_target(e)),&a);
                Pen p{lv_event_get_layer(e),a.x1+6,a.y1+6,v->paused?Gold:White};
                if(v->paused)p.triangle(12,8,27,18,12,28);
                else{p.rect(10,9,5,18,2,true);p.rect(21,9,5,18,2,true);}
            },LV_EVENT_DRAW_MAIN,this);
        }
        auto *tool=button(root,415,6,48,48,change?Theme:Refresh,Tile,24);
        if(change){
            for(int i=0;i<3;i++)box(tool,11+i*9,i==1?12:17,6,i==1?24:14,color(i),3);
        }else icon(tool,desk_art::refresh,Blue);
    }
    void errorView(){
        const bool busy=snap.state==State::Connecting,unpaired=snap.state==State::Unpaired;
        const char *title=busy?"正在连接电脑":unpaired?"先配对电脑":snap.state==State::Version?"请更新电脑端":
                        snap.state==State::Denied?"电脑尚未授权":snap.state==State::Offline?"无法连接电脑":"暂时不可用";
        auto *plate=box(root,18,72,444,247,Tile,29);
        auto *ring=box(plate,177,18,90,90,0x273865,45);
        auto *center=box(ring,9,9,72,72,0x344c88,36);
        auto *im=icon(center,unpaired?desk_art::cast:busy?desk_art::monitor:
                          snap.state==State::Denied?desk_art::lock:desk_art::warning,busy||unpaired?Blue:0xffc5a6);
        lv_image_set_scale(im,315);
        label(plate,title,8,122,428,White,&hosino_font_20,LV_TEXT_ALIGN_CENTER);
        const char *why=busy?"请在电脑端打开「监控与快捷面板」。":snap.message;
        if(unpaired&&!*why)why="先在「星野投屏」导入电脑配对文件。";
        if(!*why)why="请检查电脑和手表的网络连接。";
        auto *desc=label(plate,why,18,162,408,Gray,&hosino_chat_font_16,LV_TEXT_ALIGN_CENTER);
        lv_obj_set_height(desc,61);
        auto *go=button(root,20,340,440,60,unpaired?Info:Refresh,0x405ff0,22);
        auto *action=label(go,unpaired?"查看连接步骤":busy?"正在连接":"重新连接",0,0,379,White,&hosino_font_18,LV_TEXT_ALIGN_CENTER);
        lv_obj_center(action);if(busy)lv_obj_remove_flag(go,LV_OBJ_FLAG_CLICKABLE);
    }
    void explain(){
        if(layer)return;
        cancelTouch();confirm=false;
        if(msg)show(msg,false);
        layer=box(root,0,0,480,432,0x030510);
        lv_obj_set_style_bg_opa(layer,216,0);lv_obj_add_flag(layer,LV_OBJ_FLAG_CLICKABLE);
        auto *panel=box(layer,20,27,440,364,Tile,27);
        bool setup=snap.state!=State::Ready;
        label(panel,setup?"连接电脑":isDeck()?"面板操作":"监控操作",24,21,176,White,&hosino_font_20);
        auto *host=label(panel,snap.host,194,23,217,Blue,&lv_font_montserrat_16,LV_TEXT_ALIGN_RIGHT);
        (void)host;
        const char *pair[]={"手表和电脑连接到同一局域网。","电脑打开星野投屏，生成配对文件，再在手表「星野投屏」中导入。",
                            "电脑端打开「监控与快捷面板」，选择要共享的功能，再启动共享。"};
        const char *deck[]={"在电脑端编辑布局并开启快捷键。轻点执行，长按松开后可查看和收藏。",
                            "点顶部星形查看常用，最多九项。位置或名称变化后请重新核对。",
                            "左右滑动或短按两侧按键翻页。连续短按两次中键执行本页中央动作。"};
        const char *monitor[]={"点圆环、硬件行或网速查看详情。详情可切换最近 30、60 或 120 次采样。",
                               "点顶部暂停键或曲线暂停回看，拖动曲线选取样本。再点顶部播放键恢复。",
                               "左右滑动或短按两侧按键翻页。短按中键切换配色。缺失值不计入统计。"};
        for(int i=0;i<3;i++){
            auto *tag=box(panel,24,72+72*i,34,34,0x293b61,17);
            auto *num=label(tag,"",0,0,28,Blue,&lv_font_montserrat_16,LV_TEXT_ALIGN_CENTER);
            lv_label_set_text_fmt(num,"%d",i+1);lv_obj_center(num);
            auto *l=label(panel,setup?pair[i]:isDeck()?deck[i]:monitor[i],72,69+i*72,345,White,&hosino_chat_font_16);
            lv_obj_set_height(l,62);
        }
        auto *b=button(panel,22,291,396,52,Done,0x435ff4,18);
        lv_obj_center(label(b,"知道了",0,0,200,White,&hosino_font_16,LV_TEXT_ALIGN_CENTER));
    }
    void navigation(){
        if(nav)lv_obj_delete(nav);
        nav=box(root,0,365,480,51);
        auto *left=button(nav,13,0,51,50,Prev,Tile,23);
        auto *right=button(nav,416,0,51,50,Next,Tile,23);
        icon(left,desk_art::back,Gray);icon(right,desk_art::chevron,Gray);
        const char *sections[]={"总览","硬件","网络"};
        int n=isDeck()?4:3,w=336/n;
        auto *rail=box(nav,68,1,344,48,0x141b2e,22);
        for(int i=0;i<n;i++){
            const Color c=isDeck()?(i==3?Gold:Blue):color(0);
            auto *tab=button(rail,4+i*w,4,w,40,Action(Tab0+i),i==page?blend(Tile,c,23):0x141b2e,19);
            const char *name=isDeck()?deckTab(i):sections[i];
            auto *t=label(tab,name,0,0,w-4,i==page?White:Gray,&hosino_font_16,LV_TEXT_ALIGN_CENTER);
            lv_obj_center(t);
            if(i==page)border(tab,blend(Tile,c,51));
        }
    }
    void inspect(int n){
        if(!available(n)){hint("请先在电脑端设置这个按键");return;}
        if(layer||waiting||snap.result==Result::Pending){hint("请等待上一次操作完成",Blue);return;}
        if(msg)show(msg,false);
        preview=n;previewRev=snap.rev;confirm=false;
        const auto &k=snap.keys[n];
        bool star=favorites.find(n)>=0;
        Color c=accentFor(k.icon);
        layer=box(root,0,0,480,432,0x020510);
        lv_obj_set_style_bg_opa(layer,210,0);lv_obj_add_flag(layer,LV_OBJ_FLAG_CLICKABLE);
        auto *panel=box(layer,24,49,432,326,0x171f34,30);
        border(panel,blend(Tile,c,38));
        label(panel,"按键预览",24,23,145,White,&hosino_font_18);
        char meta[72];
        snprintf(meta,sizeof(meta),"%s   %d / 9",deckTab(n/9),n%9+1);
        label(panel,meta,187,24,218,Gray,&hosino_chat_font_16,LV_TEXT_ALIGN_RIGHT);
        auto *plate=box(panel,177,60,78,75,blend(Tile,c,18),25);
        border(plate,blend(Tile,c,38));
        lv_obj_add_event_cb(plate,[](lv_event_t *e){
            auto *v=static_cast<StationView *>(lv_event_get_user_data(e));
            if(!v->available(v->preview))return;
            const auto &key=v->snap.keys[v->preview];
            lv_area_t a;lv_obj_get_coords(static_cast<lv_obj_t *>(lv_event_get_current_target(e)),&a);
            Pen p{lv_event_get_layer(e),a.x1+21,a.y1+20,accentFor(key.icon)};p.draw(key.icon);
        },LV_EVENT_DRAW_MAIN,this);
        label(panel,k.name,16,148,400,White,&hosino_chat_font_16,LV_TEXT_ALIGN_CENTER);
        auto *caption=label(panel,!snap.enabled?"只读模式也可以编辑常用":star?"移出常用后，原按键仍然保留":"添加到常用，方便从任意页面访问",
              13,184,406,Gray,&hosino_chat_font_16,LV_TEXT_ALIGN_CENTER);
        lv_obj_set_height(caption,43);
        auto *cancel=button(panel,20,242,145,60,Done,0x28344d,21);
        lv_obj_center(label(cancel,"取消",0,0,120,White,&hosino_font_16,LV_TEXT_ALIGN_CENTER));
        auto *save=button(panel,177,242,235,60,Favorite,star?0x452d37:0xffce83,21);
        lv_obj_center(label(save,star?"移出常用":"添加到常用",0,0,204,star?Coral:Dark,&hosino_chat_font_16,LV_TEXT_ALIGN_CENTER));
        rise(panel,67,49);
    }
    void toggleFavorite(){
        const int n=preview;
        if(!layer||!available(n)||previewRev!=snap.rev||snap.state!=State::Ready)return;
        const int old=favorites.find(n);
        FavoriteSet prior=favorites;
        if(old>=0)favorites.remove(old);
        else if(favorites.count>=9){hideLayer();hint("常用已满，请先移出一项",Gold);return;}
        else{
            int i=favorites.count++;favorites.slot[i]=uint8_t(n);favorites.stamp[i]=FavoriteSet::signature(snap,n);
        }
        if(!storeStars()){
            favorites=prior;hideLayer();hint("保存失败，请刷新后重试",Coral);return;
        }
        hideLayer();pageBody();
        hint(old>=0?"已移出常用":"已添加到常用",Gold);
    }
    void deckPage(){
        if(page==3&&!favorites.count){
            auto *p=box(content,16,4,448,289,0x161e32,28);
            auto *s=box(p,179,30,90,90,0x403544,35);
            lv_obj_add_event_cb(s,[](lv_event_t *e){
                lv_area_t a;lv_obj_get_coords(static_cast<lv_obj_t *>(lv_event_get_current_target(e)),&a);
                ringStar({lv_event_get_layer(e),a.x1,a.y1,Gold},45,45,24);
            },LV_EVENT_DRAW_MAIN,this);
            label(p,"把常用按键放到这里",14,144,420,White,&hosino_font_20,LV_TEXT_ALIGN_CENTER);
            label(p,"在其他页长按一个按键，松开后",12,187,424,Gray,&hosino_chat_font_16,LV_TEXT_ALIGN_CENTER);
            label(p,"点「添加到常用」，最多可收藏九项",12,216,424,Gray,&hosino_chat_font_16,LV_TEXT_ALIGN_CENTER);
            return;
        }
        for(int i=0;i<9;i++){
            int n=source(i);bool assigned=available(n);
            const auto &k=snap.keys[assigned?n:0];
            const bool starred=assigned&&favorites.find(n)>=0;
            Color c=assigned?accentFor(k.icon):Gray;
            if(!snap.enabled)c=blend(Dark,c,67);
            const Color fill=blend(0x0f1525,c,assigned?13:3);
            auto *o=tiles[i]=box(content,16+i%3*152,3+i/3*100,144,92,fill,21);
            border(o,blend(0x141c31,c,assigned?34:9));
            lv_obj_set_style_bg_color(o,lv_color_hex(blend(0x11182a,c,52)),LV_STATE_PRESSED);
            lv_obj_set_style_outline_color(o,lv_color_hex(c),LV_STATE_PRESSED);
            lv_obj_set_style_outline_width(o,2,LV_STATE_PRESSED);
            lv_obj_set_style_outline_pad(o,-2,LV_STATE_PRESSED);
            lv_obj_set_user_data(o,reinterpret_cast<void *>(intptr_t(i)));
            if(assigned){
                auto *plate=box(o,46,7,52,45,blend(fill,c,13),17);
                border(plate,blend(fill,c,20));
                lv_obj_set_user_data(plate,reinterpret_cast<void *>(intptr_t(n)));
                lv_obj_add_event_cb(plate,[](lv_event_t *e){
                    auto *v=static_cast<StationView *>(lv_event_get_user_data(e));
                    auto *obj=static_cast<lv_obj_t *>(lv_event_get_current_target(e));
                    const auto &k=v->snap.keys[int(intptr_t(lv_obj_get_user_data(obj)))];
                    Color c=accentFor(k.icon);
                    if(!v->snap.enabled)c=blend(Dark,c,67);
                    lv_area_t a;lv_obj_get_coords(obj,&a);
                    Pen pen{lv_event_get_layer(e),a.x1+8,a.y1+4,c};
                    pen.draw(k.icon);
                },LV_EVENT_DRAW_MAIN,this);
                if(starred){
                    lv_obj_add_event_cb(o,[](lv_event_t *e){
                        lv_area_t a;lv_obj_get_coords(static_cast<lv_obj_t *>(lv_event_get_current_target(e)),&a);
                        ringStar({lv_event_get_layer(e),a.x1,a.y1,Gold},123,17,8);
                    },LV_EVENT_DRAW_MAIN,this);
                }
                label(o,k.name,4,60,136,snap.enabled?White:Gray,&hosino_chat_font_16,LV_TEXT_ALIGN_CENTER);
            }else{
                auto *mark=icon(o,desk_art::add,0x465372);
                lv_obj_align(mark,LV_ALIGN_TOP_MID,0,18);
                label(o,page==3?"空位":"未设置",4,56,136,0x7887a4,&hosino_chat_font_16,LV_TEXT_ALIGN_CENTER);
            }
        }
    }
    void feedback(Color tone,bool success){
        if(lastAction<0||!isDeck()||!board||layer)return;
        int index=-1;
        for(int j=0;j<9;j++)if(source(j)==lastAction)index=j;
        if(index<0||!tiles[index])return;
        if(actionBadge)lv_obj_delete(actionBadge);
        actionBadge=box(tiles[index],9,8,23,23,blend(Tile,tone,23),12);
        auto *badge=icon(actionBadge,success?desk_art::check:desk_art::warning,tone);
        lv_image_set_scale(badge,182);rise(actionBadge,13,8);
        border(tiles[index],tone,2);flash=index;flashAt=lv_tick_get();
    }
    int metric(const Sample &s,int k)const{
        switch(k){
        case 0:return s.cpu;case 1:return s.ram;case 2:return s.gpu;case 3:return s.down;
        case 4:return s.up;case 5:return s.freq;case 6:return s.temp;case 7:return s.watts;
        default:return s.fps;
        }
    }
    void format(char *s,int n,int k,int v)const{
        if(k==3||k==4)throughput(s,n,v);
        else number(s,n,v,k==5?" MHz":k==6?" °C":k==7?" W":k==8?" FPS":"%");
    }
    int aggregate(int k,bool average=false)const{
        int peak=-1,n=0;int64_t sum=0;
        for(int i=visibleFirst();i<total();i++){
            int value=metric(samples()[i],k);
            if(value<0)continue;
            peak=std::max(peak,value);sum+=value;++n;
        }
        if(average&&n)return int((sum+n/2)/n);
        return peak;
    }
    int axisTop()const{
        if(detail())return picked<3?100:std::max(1,aggregate(picked));
        return page==0?100:std::max(1,std::max(aggregate(3),aggregate(4)));
    }
    int px(int i)const{return 6+(window-total()+i)*(PlotW-13)/(window-1);}
    int py(int value,int top)const{return traceHeight()-6-int(int64_t(traceHeight()-12)*std::min(value,top)/top);}
    int track(int x)const{
        return std::clamp(((x-38)*(window-1)+(PlotW-13)/2)/(PlotW-13)+total()-window,visibleFirst(),total()-1);
    }
    // The graph's shaded area is a reusable PSRAM buffer. Fill it only when
    // the sample window changes; scrubbing reuses it. On allocation failure
    // keep the curves, ticks and readouts, omitting just the filled area.
    void paintArea(){
        if(!plotImage||!raster)return;
        int len=traceHeight(),k=detail()?picked:page==0?0:3,top=axisTop();
        const int empty=len+1;
        auto *bar=raster+PlotW*PlotH;
        for(int i=0;i<PlotW;i++)bar[i]=uint16_t(empty);
        int x0=0,y0=-1;
        for(int j=visibleFirst();j<total();j++){
            const int value=metric(samples()[j],k);
            if(value<0){y0=-1;continue;}
            const int x=px(j),y=py(value,top);
            if(y0>=0){
                for(int t=x0;t<x;t++)bar[t]=uint16_t(y0+(y-y0)*(t-x0)/(x-x0));
            }
            x0=x;y0=y;
        }
        const uint16_t bg=rgb565(Tile);Color c=series(k);
        for(int y=0;y<len;y++){
            const uint16_t fill=rgb565(blend(Tile,c,(len-1-y)*(detail()?40:24)/len));
            auto *row=raster+y*PlotW;
            for(int x=0;x<PlotW;x++)row[x]=bar[x]<=y?fill:bg;
        }
        lv_obj_invalidate(plotImage);
    }
    void trace(Pen p)const{
        const int h=traceHeight(),top=axisTop();
        p.fg=0x3e4b6a;
        for(int i=0;i<3;i++)p.line(5,5+i*(h-12)/2,PlotW-6,5+i*(h-12)/2,1,130);
        for(int i=1;i<6;i++)p.line(6+i*(PlotW-13)/6,4,6+i*(PlotW-13)/6,h-5,1,70);
        int mark=paused?cursor:total()-1;
        if(paused&&mark>=0){
            p.fg=0xb5c6e3;p.line(px(mark),3,px(mark),h-4,1,225);
        }
        for(int i=0;i<(detail()?1:page==0?3:2);i++){
            int k=detail()?picked:page==0?i:3+i;
            int prev=-1,x0=0;
            p.fg=series(k);
            for(int j=visibleFirst();j<total();j++){
                int val=metric(samples()[j],k);
                if(val<0){prev=-1;continue;}
                int x=px(j),y=py(val,top);
                if(prev>=0)p.line(x0,prev,x,y,detail()?3:2,255);
                x0=x;prev=y;
            }
            if(mark>=visibleFirst()&&mark<total()){
                int val=metric(samples()[mark],k);
                if(val>=0){
                    const int x=px(mark),y=py(val,top);
                    p.fg=series(k);p.rect(x-4,y-4,9,9,4,true);
                    p.fg=White;p.rect(x-1,y-1,3,3,1,true);
                }
            }
        }
    }
    void plot(int y,int h,int inset){
        graph=box(content,16,y,448,h,Tile,21);
        border(graph,0x293550);
        if(!raster)raster=static_cast<uint16_t *>(heap_caps_malloc(PlotW*(PlotH+1)*2,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
        if(raster){
            plotImage=lv_canvas_create(graph);lv_obj_remove_flag(plotImage,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
            lv_canvas_set_buffer(plotImage,raster,PlotW,traceHeight(),LV_COLOR_FORMAT_RGB565);
            lv_obj_set_pos(plotImage,16,inset);
        }
        auto *lines=box(graph,16,inset,PlotW,traceHeight());
        lv_obj_add_event_cb(lines,[](lv_event_t *e){
            auto *v=static_cast<StationView *>(lv_event_get_user_data(e));
            auto *o=static_cast<lv_obj_t *>(lv_event_get_current_target(e));
            lv_area_t a;lv_obj_get_coords(o,&a);
            v->trace({lv_event_get_layer(e),a.x1,a.y1,0});
        },LV_EVENT_DRAW_MAIN,this);
        viewport=y;
    }
    void overview(){
        for(int i=0;i<3;i++){
            auto *dial=tiles[i]=box(content,16+i*152,0,144,117);
            lv_obj_set_user_data(dial,reinterpret_cast<void *>(intptr_t(i)));
            lv_obj_add_event_cb(dial,[](lv_event_t *e){
                auto *v=static_cast<StationView *>(lv_event_get_user_data(e));
                auto *o=static_cast<lv_obj_t *>(lv_event_get_current_target(e));
                int k=int(intptr_t(lv_obj_get_user_data(o)));
                int val=v->metric(v->currentSample(),k);
                lv_area_t area;lv_obj_get_coords(o,&area);
                Pen p{lv_event_get_layer(e),area.x1+72,area.y1+61,0x25324b};
                const Color tone=v->color(k);
                p.arc(0,0,55,141,399,9);
                if(val>0){
                    int a=141+std::min(val,100)*258/100;
                    p.fg=tone;p.arc(0,0,55,141,a,9);
                    int x=lv_trigo_cos(a%360)*50/32768,y=lv_trigo_sin(a%360)*50/32768;
                    p.fg=White;p.rect(x-2,y-2,5,5,3,true);
                }
                p.fg=blend(Dark,tone,45);
                for(int n=0;n<=10;n++){
                    const int a=(141+n*258/10)%360,co=lv_trigo_cos(a),si=lv_trigo_sin(a);
                    p.line(co*39/32768,si*39/32768,co*41/32768,si*41/32768,1,184);
                }
            },LV_EVENT_DRAW_MAIN,this);
            values[i]=label(dial,"--",0,44,144,White,&lv_font_montserrat_26,LV_TEXT_ALIGN_CENTER);
            const char *name=i==0?"CPU":i==1?"RAM":"GPU";
            label(dial,name,0,81,144,color(i),&lv_font_montserrat_16,LV_TEXT_ALIGN_CENTER);
        }
        plot(117,121,41);
        values[3]=label(graph,"实时负载",20,12,137,White,&hosino_font_16);
        values[4]=label(graph,"",143,13,281,Gray,&hosino_chat_font_16,LV_TEXT_ALIGN_RIGHT);
        for(int i=0;i<2;i++){
            auto *c=box(content,16+i*228,247,220,49,blend(Dark,color(i),10),18);
            auto *arrow=icon(c,desk_art::arrow,color(i));
            lv_image_set_rotation(arrow,i?2700:900);
            lv_obj_align(arrow,LV_ALIGN_LEFT_MID,11,0);
            label(c,i?"上传":"下载",40,15,43,color(i),&hosino_font_16);
            values[5+i]=label(c,"--",82,15,124,White,&lv_font_montserrat_16,LV_TEXT_ALIGN_RIGHT);
        }
    }
    void hardware(){
        const char *names[]={"处理器频率","内存占用","显卡温度","显卡功耗","游戏帧率"};
        const char *units[]={"CPU","RAM","GPU","GPU","FPS"};
        for(int i=0;i<5;i++){
            int y=3+i*60;Color c=color(i>3?0:std::min(i,2));
            auto *card=box(content,16,y,448,54,Tile,17);
            auto *tag=box(card,12,9,66,36,blend(Tile,c,14),11);
            auto *t=label(tag,units[i],0,0,63,c,&lv_font_montserrat_16,LV_TEXT_ALIGN_CENTER);lv_obj_center(t);
            label(card,names[i],91,17,113,White,&hosino_font_16);
            values[i]=label(card,"",174,16,236,White,&lv_font_montserrat_18,LV_TEXT_ALIGN_RIGHT);
            auto *go=icon(card,desk_art::chevron,0x8498b8);lv_obj_align(go,LV_ALIGN_RIGHT_MID,-8,0);
        }
    }
    void network(){
        for(int i=0;i<2;i++){
            auto *card=box(content,16+i*228,3,220,94,blend(Tile,color(i),10),19);
            auto *im=icon(card,desk_art::arrow,color(i));
            lv_obj_align(im,LV_ALIGN_TOP_LEFT,12,10);lv_image_set_rotation(im,i?2700:900);
            label(card,i?"上传速度":"下载速度",43,12,158,color(i));
            values[i]=label(card,"--",15,47,201,White,&lv_font_montserrat_24);
        }
        plot(107,188,45);
        label(graph,"网速趋势",19,13,128,White,&hosino_font_16);
        values[2]=label(graph,"",155,14,275,Gray,&hosino_chat_font_16,LV_TEXT_ALIGN_RIGHT);
        values[3]=label(graph,"",20,157,405,Gray,&hosino_chat_font_16,LV_TEXT_ALIGN_CENTER);
    }
    void single(){
        Color c=series(picked);
        auto *top=box(content,16,2,448,92,blend(Tile,c,7),20);
        auto *arrow=icon(top,desk_art::back,c);lv_obj_align(arrow,LV_ALIGN_TOP_LEFT,11,10);
        label(top,metricName(picked),40,13,172,c,&hosino_font_16);
        values[0]=label(top,"",17,42,209,White,(picked==3||picked==4)?&lv_font_montserrat_22:&lv_font_montserrat_28);
        box(top,223,17,1,58,blend(Tile,c,25));
        label(top,"平均",241,15,54,Gray,&hosino_font_16);
        label(top,"峰值",241,52,54,Gray,&hosino_font_16);
        values[1]=label(top,"",285,16,147,White,&lv_font_montserrat_16,LV_TEXT_ALIGN_RIGHT);
        values[2]=label(top,"",285,53,147,c,&lv_font_montserrat_16,LV_TEXT_ALIGN_RIGHT);
        plot(103,136,38);
        values[3]=label(graph,"",17,10,210,c,&hosino_chat_font_16);
        values[4]=label(graph,"",225,10,205,Gray,&hosino_chat_font_16,LV_TEXT_ALIGN_RIGHT);
        unavailable=box(graph,70,56,308,43,0x26314b,18);
        auto *missing=label(unavailable,"电脑暂未提供此项数据",0,0,292,Gray,&hosino_chat_font_16,LV_TEXT_ALIGN_CENTER);
        lv_obj_center(missing);
        for(int i=0;i<3;++i){
            bool selected=window==(30<<i);
            auto *cell=box(content,16+i*152,250,144,46,selected?blend(Tile,c,23):Tile,16);
            if(selected)border(cell,blend(Tile,c,58));
            auto *title=label(cell,i==0?"30 次":i==1?"60 次":"120 次",0,0,136,selected?White:Gray,&hosino_chat_font_16,LV_TEXT_ALIGN_CENTER);
            lv_obj_center(title);
        }
    }
    void numbers(bool redraw=true){
        char s[86];
        const auto &v=currentSample();
        if(detail()){
            format(s,sizeof(s),picked,metric(v,picked));set(values[0],s);
            format(s,sizeof(s),picked,aggregate(picked,true));set(values[1],s);
            format(s,sizeof(s),picked,aggregate(picked));set(values[2],s);
            if(paused)snprintf(s,sizeof(s),"回看  %d / %d",cursor-visibleFirst()+1,count());
            else snprintf(s,sizeof(s),"实时  %d / %d",count(),window);
            set(values[3],s);
            const bool missing=aggregate(picked)<0;
            show(unavailable,missing);
            set(values[4],missing?"等待数据":paused?"拖动查看 · 顶部恢复":"点曲线暂停回看");
        }else if(page==0){
            for(int i=0;i<3;i++){
                auto val=metric(v,i);number(s,sizeof(s),val,"%");set(values[i],s);lv_obj_invalidate(tiles[i]);
            }
            set(values[3],paused?"负载回看":"实时负载");
            if(paused)snprintf(s,sizeof(s),"第 %d / %d 次采样",cursor-visibleFirst()+1,count());
            else snprintf(s,sizeof(s),"最近 %d 次采样",count());
            set(values[4],s);
            throughput(s,sizeof(s),v.down);set(values[5],s);
            throughput(s,sizeof(s),v.up);set(values[6],s);
        }else if(page==1){
            number(s,sizeof(s),v.freq," MHz");set(values[0],s);
            if(v.used>=0&&v.total>0){
                int a=int((v.used*10LL+512)/1024),b=int((v.total*10LL+512)/1024);
                snprintf(s,sizeof(s),"%d.%d / %d.%d GiB",a/10,a%10,b/10,b%10);
            }else number(s,sizeof(s),v.ram,"%");
            set(values[1],s);
            number(s,sizeof(s),v.temp," °C");set(values[2],s);
            number(s,sizeof(s),v.watts," W");set(values[3],s);
            number(s,sizeof(s),v.fps," FPS");set(values[4],s);
        }else{
            throughput(s,sizeof(s),v.down);set(values[0],s);
            throughput(s,sizeof(s),v.up);set(values[1],s);
            char peakText[32];throughput(peakText,sizeof(peakText),std::max(aggregate(3),aggregate(4)));
            snprintf(s,sizeof(s),"峰值 %s",peakText);set(values[2],s);
            if(paused)snprintf(s,sizeof(s),"回看 %d / %d   拖动曲线查看",cursor-visibleFirst()+1,count());
            else snprintf(s,sizeof(s),"点上方网速，查看平均值与峰值");
            set(values[3],s);
        }
        if(graph){
            if(redraw)paintArea();
            lv_obj_invalidate(graph);
        }
        if(freezeKey)lv_obj_invalidate(freezeKey);
        if(paused)statusText("回看中",Gold);
        else statusText("已连接",Mint);
    }
    void freeze(int x=-1){
        if(!board||isDeck()||layer)return;
        if(paused&&x<0){resetPause();numbers();return;}
        if(!hist&&!paused){hint("请等待第一个样本",Gold);return;}
        if(!paused){
            memcpy(frozen,history,hist*sizeof(Sample));
            saved=hist;cursor=hist-1;paused=true;
        }
        if(x>=0)cursor=track(x);
        numbers(false);
    }
    void monitorTap(int x,int y){
        if(x<16||x>=464||y<0||y>=BodyH)return;
        if(detail()){
            if(y<95){picked=-1;pageBody();return;}
            if(y>=246){
                int col=(x-16)/152;
                if(col<3&&(x-16)%152<144){
                    window=30<<col;
                    if(paused)cursor=std::clamp(cursor,visibleFirst(),saved-1);
                    pageBody();return;
                }
            }
        }else if(page==0&&y<116){
            picked=(x-16)/152;pageBody();return;
        }else if(page==0&&y>=247){
            picked=x<240?3:4;pageBody();return;
        }else if(page==1&&y>=3){
            const int rows[]={5,1,6,7,8};
            if((y-3)%60<54){picked=rows[(y-3)/60];pageBody();}
            return;
        }else if(page==2&&y<98){
            picked=x<240?3:4;pageBody();return;
        }
        if(graph&&y>=viewport&&y<viewport+lv_obj_get_height(graph))freeze(x);
    }
    void pageBody(int shift=0){
        cancelTouch();
        if(content)lv_obj_delete(content);
        content=box(board,0,0,480,BodyH);
        graph=actionBadge=plotImage=unavailable=nullptr;confirm=false;flash=-1;
        for(auto &tile:tiles)tile=nullptr;
        for(auto &value:values)value=nullptr;
        if(isDeck())deckPage();
        else{if(detail())single();else if(page==0)overview();else if(page==1)hardware();else network();numbers();}
        navigation();
        if(shift){slide(content,shift);turnAt=lv_tick_get();}
        if(layer)lv_obj_move_foreground(layer);
    }
    void cancelTouch(){
        touching=scrubbing=false;
        if(holdLine){lv_obj_delete(holdLine);holdLine=nullptr;}
        if(slot>=0&&tiles[slot])lv_obj_remove_state(tiles[slot],LV_STATE_PRESSED);
        slot=-1;
        if(content){lv_anim_delete(content,slideX);lv_obj_set_x(content,0);}
    }
    void resetScreen(){
        cancelTouch();lv_obj_clean(root);
        board=content=nav=layer=status=statusDot=badge=graph=msg=msgText=nullptr;
        actionBadge=freezeKey=plotImage=unavailable=nullptr;flash=preview=-1;
        if(raster){heap_caps_free(raster);raster=nullptr;}
        for(auto &tile:tiles)tile=nullptr;
        for(auto &value:values)value=nullptr;
        confirm=false;
    }
    void screen(){
        resetScreen();header();
        if(snap.state!=State::Ready){errorView();return;}
        board=box(root,0,BodyY,480,BodyH,Dark);
        lv_obj_add_flag(board,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_PRESS_LOCK);
        lv_obj_remove_flag(board,LV_OBJ_FLAG_GESTURE_BUBBLE);
        for(auto event:{LV_EVENT_PRESSED,LV_EVENT_PRESSING,LV_EVENT_RELEASED,LV_EVENT_PRESS_LOST})
            lv_obj_add_event_cb(board,touch,event,this);
        pageBody();
    }
    void flip(int d){
        if(!board)return;
        if(msg)show(msg,false);
        const int total=isDeck()?4:3;
        page=(page+d+total)%total;picked=-1;pageBody(d>0?50:-50);
    }
    void closeOrBack(){
        if(layer){hideLayer();return;}
        if(board&&detail()){picked=-1;pageBody();return;}
        if(board&&paused){resetPause();numbers();return;}
        if(isDeck())static_cast<QuickDeck *>(app)->notifyCoreClosed();
        else static_cast<PcMonitor *>(app)->notifyCoreClosed();
    }
    void fire(int index){
        if(!isDeck()||!board||layer||index<0||index>=9||snap.state!=State::Ready)return;
        if(uncertain){hint("请先核对电脑，再点右上角刷新",0xffc172);return;}
        if(waiting||snap.result==Result::Pending){hint("请等待上一次操作完成",Blue);return;}
        if(!snap.enabled){hint("请在电脑端允许快捷操作",0xffbb82);return;}
        int n=source(index);
        if(!available(n)){hint(page==3?"请先长按原按键添加到常用":"请先在电脑端设置这个按键");return;}
        if(!station::press(token,snap.rev,n/9,n%9)){hint("当前无法执行，请刷新面板",Coral);return;}
        lastAction=n;
        waiting=true;pendingSince=lv_tick_get();
        hint("正在执行",Blue);
    }
    void middleKey(){
        if(!board||layer||touching||lv_tick_elaps(turnAt)<170)return;
        if(!isDeck()){act(Theme);return;}
        const int n=source(4);
        if(uncertain||!snap.enabled||waiting||!available(n)){fire(4);return;}
        if(confirm&&lv_tick_elaps(keyAt)<1600){confirm=false;fire(4);return;}
        keyAt=lv_tick_get();confirm=true;
        char s[83];snprintf(s,sizeof(s),"再次短按中键执行「%s」",snap.keys[n].name);
        hint(s,Blue);
    }
    void act(Action a){
        if(a==Back||a==Done){closeOrBack();return;}
        if(a==Favorite){toggleFavorite();return;}
        if(layer)return;
        confirm=false;
        if(a==Info){explain();return;}
        if(a==Refresh){
            if(!token){connect();return;}
            if(waiting||snap.result==Result::Pending){hint("请等待上一次操作完成",Blue);return;}
            uncertain=false;
            station::refresh(token);
            hint("正在刷新",Blue);return;
        }
        if(!board)return;
        if(a==Star||a>=Tab0){
            int target=a==Star?3:int(a)-int(Tab0);
            if(target<0||target>=(isDeck()?4:3))return;
            int shift=target>page?44:target<page?-44:0;
            if(msg)show(msg,false);
            page=target;picked=-1;pageBody(shift);return;
        }
        if(a==Freeze){freeze();return;}
        if(a==Theme){theme=(theme+1)%3;screen();}
        else if(a==Prev)flip(-1);
        else if(a==Next)flip(1);
    }
    static int slotAt(int x,int y){
        x-=16;y-=3;
        if(x<0||y<0||x/152>=3||y/100>=3||x%152>=144||y%100>=92)return -1;
        return y/100*3+x/152;
    }
    static void touch(lv_event_t *e){
        auto *v=static_cast<StationView *>(lv_event_get_user_data(e));
        if(!v->active||!v->board||v->layer)return;
        auto code=lv_event_get_code(e);
        if(code==LV_EVENT_PRESS_LOST){v->cancelTouch();return;}
        auto *indev=lv_indev_active();if(!indev)return;
        lv_area_t a;lv_obj_get_coords(v->board,&a);
        lv_point_t point;lv_indev_get_point(indev,&point);
        int x=point.x-a.x1,y=point.y-a.y1;
        const bool multiple=v->contacts&&v->contacts()>1;
        if(code==LV_EVENT_PRESSED){
            v->cancelTouch();v->confirm=false;
            if(lv_tick_elaps(v->turnAt)<145)return;
            v->fromX=x;v->fromY=y;v->touching=true;v->multiple=multiple;v->moved=false;
            v->pressAt=lv_tick_get();v->revision=v->snap.rev;
            v->scrubbing=v->paused&&v->graph&&!multiple&&x>=16&&x<464&&
                         y>=v->viewport&&y<v->viewport+lv_obj_get_height(v->graph);
            if(v->isDeck()&&!multiple){
                v->slot=slotAt(x,y);
                if(v->slot>=0&&v->tiles[v->slot])lv_obj_add_state(v->tiles[v->slot],LV_STATE_PRESSED);
            }
            return;
        }
        if(!v->touching)return;
        int dx=x-v->fromX,dy=y-v->fromY;
        if(multiple)v->multiple=true;
        if(v->scrubbing){
            if(!v->multiple&&v->total()){
                int index=v->track(std::clamp(x,16,463));
                if(index!=v->cursor){v->cursor=index;v->numbers(false);}
            }
            if(code==LV_EVENT_RELEASED)v->cancelTouch();
            return;
        }
        if(v->multiple||std::abs(dx)>10||std::abs(dy)>10){
            v->moved=true;
            if(v->holdLine){lv_obj_delete(v->holdLine);v->holdLine=nullptr;}
            if(v->slot>=0&&v->tiles[v->slot])lv_obj_remove_state(v->tiles[v->slot],LV_STATE_PRESSED);
        }
        int offset=!v->multiple&&std::abs(dx)>std::abs(dy)?std::clamp(dx/3,-65,65):0;
        if(code!=LV_EVENT_RELEASED){
            if(v->moved)lv_obj_set_x(v->content,offset);
            return;
        }
        int slot=v->slot;v->cancelTouch();
        if(v->multiple)return;
        if(v->moved){
            if(std::abs(dx)>48&&std::abs(dx)>std::abs(dy)*3/2)v->flip(dx<0?1:-1);
            else slide(v->content,offset);
            return;
        }
        if(v->isDeck()){
            if(slot<0||slotAt(x,y)!=slot||v->revision!=v->snap.rev)return;
            if(lv_tick_elaps(v->pressAt)>=530){v->inspect(v->source(slot));return;}
            v->fire(slot);
        }else v->monitorTap(x,y);
    }
    void result(Result r){
        if(r!=Result::None&&r!=Result::Pending)waiting=false;
        if(r!=Result::Pending&&r!=Result::None)feedback(r==Result::Ok?Mint:Coral,r==Result::Ok);
        switch(r){
        case Result::Pending:hint("正在执行",Blue);break;
        case Result::Ok:hint("操作完成",Mint);break;
        case Result::Denied:hint("电脑未允许此操作",Coral);break;
        case Result::Changed:hint("布局已更改，请核对后重新选择",0xffc172);break;
        case Result::Unknown:hint("未收到结果，请先核对电脑",0xffc172);break;
        case Result::Busy:hint("电脑正忙，请稍后再试",0xffc172);break;
        case Result::Failed:hint("操作失败，请检查电脑设置",Coral);break;
        default:break;
        }
    }
    void update(){
        const auto state=snap.state;
        const auto selected=snap.rev;
        const auto event=snap.event;
        const bool enabled=snap.enabled;
        const bool prevError=snap.favorites_error;
        uint32_t sample=snap.sample;
        if(!token||!station::poll(token,snap))return;
        bool redraw=state!=snap.state;
        const bool layoutChanged=selected!=snap.rev||enabled!=snap.enabled;
        bool starsChanged=false;
        if(isDeck()&&snap.state==State::Ready&&(redraw||layoutChanged||!loadedStars)){
            if(preview>=0)hideLayer();
            starsChanged=readStars();
        }
        if(state==State::Ready&&snap.state!=State::Ready){
            hist=0;picked=-1;confirm=false;resetPause();
        }
        if(!isDeck()&&snap.state==State::Ready&&sample!=snap.sample){
            if(hist==Samples){memmove(history,history+1,(Samples-1)*sizeof(Sample));--hist;}
            history[hist++]=snap.stats;
        }
        if(isDeck()&&event!=snap.event&&snap.result==Result::Unknown)uncertain=true;
        if(redraw)screen();
        else if(board){
            if(isDeck()&&(selected!=snap.rev||enabled!=snap.enabled)){
                pageBody();statusText(snap.enabled?"可控制":"只读",snap.enabled?Mint:0xffbb82);
                if(selected!=snap.rev&&!layer&&!uncertain)hint("面板已更新",Blue);
            }else if(!isDeck()&&sample!=snap.sample&&!paused)numbers();
        }
        if(isDeck()&&event!=snap.event&&!layer)result(snap.result);
        if(isDeck()&&!layer&&starsChanged&&snap.state==State::Ready)hint("按键已变更，已移出常用，请核对",Gold);
        if(isDeck()&&!prevError&&snap.favorites_error&&!layer)hint("常用保存失败，仅本次可用",Gold);
        if(uncertain&&snap.state==State::Ready)statusText("待核对",0xffc172);
        if(isDeck()&&event!=snap.event&&snap.result!=Result::Pending)waiting=false;
    }
    void tick(){
        if(!active)return;
        update();
        if(touching&&isDeck()&&!moved&&!multiple&&slot>=0&&tiles[slot]&&available(source(slot))){
            const uint32_t held=lv_tick_elaps(pressAt);
            if(held>170){
                if(!holdLine)holdLine=box(tiles[slot],30,84,1,3,Gold,2);
                lv_obj_set_width(holdLine,1+int(std::min<uint32_t>(held-170,360))*83/360);
            }
        }
        if(keys){
            hosino_buttons_poll(lv_tick_get());
            hosino_button_event_t k;
            while(hosino_buttons_take_event(&k)){
                if(layer){if(k.button==HOSINO_BUTTON_BOOT)closeOrBack();continue;}
                if(k.button==HOSINO_BUTTON_POWER)middleKey();
                else if(board&&!touching)flip(k.button==HOSINO_BUTTON_BOOT?-1:1);
                else if(!board&&k.button==HOSINO_BUTTON_USER)act(Refresh);
            }
        }
        if(actionBadge&&flash>=0&&lv_tick_elaps(flashAt)>850){
            lv_obj_delete(actionBadge);actionBadge=nullptr;
            int n=source(flash);
            if(tiles[flash]&&available(n))border(tiles[flash],blend(0x141c31,accentFor(snap.keys[n].icon),34));
            flash=-1;
        }
        if(confirm&&lv_tick_elaps(keyAt)>1600)confirm=false;
        if(msg&&lv_tick_elaps(hintAt)>=1700)show(msg,false);
        if(waiting&&lv_tick_elaps(pendingSince)>8000){
            uncertain=true;waiting=false;hint("未收到结果，请先核对电脑",0xffc172);
            if(snap.state==State::Ready)statusText("待核对",0xffc172);
        }
    }
    void connect(){
        snap.change=snap.sample=snap.rev=snap.event=0;
        snap.state=State::Connecting;snap.enabled=false;snap.message[0]=snap.host[0]=0;
        snap.result=Result::None;
        hist=0;picked=-1;turnAt=lv_tick_get()-250;
        resetPause();loadedStars=false;favorites={};lastAction=-1;
        token=station::start(mode);
        if(!token){
            snap.state=State::Error;snprintf(snap.message,sizeof(snap.message),"内存不足，请先关闭其他应用");
        }
        screen();update();
    }
    bool begin(){
        if(active)return true;
        root=lv_screen_active();
        lv_obj_remove_style_all(root);lv_obj_remove_flag(root,LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_style_bg_opa(root,LV_OPA_COVER,0);lv_obj_set_style_bg_color(root,lv_color_hex(Dark),0);
        if(!timer)timer=lv_timer_create([](lv_timer_t *t){
            static_cast<StationView *>(lv_timer_get_user_data(t))->tick();
        },20,this);
        if(!timer)return false;
        lv_timer_resume(timer);active=true;
        keys=hosino_buttons_init()==ESP_OK;
        if(keys)hosino_buttons_set_active(true);
        connect();return true;
    }
    void suspend(){
        if(!active)return;
        active=false;lv_timer_pause(timer);
        if(keys)hosino_buttons_set_active(false);
        if(token)station::stop(token);
        token=0;waiting=confirm=false;
        if(lv_obj_is_valid(root))resetScreen();
        else if(raster){heap_caps_free(raster);raster=nullptr;}
    }
};
namespace {
bool stop(StationView *&ui){
    if(!ui)return true;
    ui->suspend();
    ui->~StationView();heap_caps_free(ui);ui=nullptr;
    return true;
}
bool start(StationView *&ui,Mode m,systems::phone::App *app,uint8_t (*contacts)()){
    if(!ui){
        auto *slot=heap_caps_malloc(sizeof(StationView),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
        if(!slot)return false;
        ui=new(slot) StationView(m,app,contacts);
    }
    if(ui->begin())return true;
    stop(ui);return false;
}
}
PcMonitor::PcMonitor():App("电脑监控",launcher<false>(),true,true,false){}
PcMonitor *PcMonitor::requestInstance(){static auto *p=new(std::nothrow) PcMonitor;return p;}
PcMonitor::~PcMonitor(){close();}
bool PcMonitor::run(){return start(ui,Mode::Monitor,this,nullptr);}
bool PcMonitor::back(){if(ui)ui->closeOrBack();return true;}
bool PcMonitor::pause(){if(ui)ui->suspend();return true;}
bool PcMonitor::resume(){return run();}
bool PcMonitor::close(){return stop(ui);}
bool PcMonitor::deinit(){return close();}
bool PcMonitor::cleanResource(){return close();}
QuickDeck::QuickDeck():App("快捷面板",launcher<true>(),true,true,false){}
QuickDeck *QuickDeck::requestInstance(){static auto *p=new(std::nothrow) QuickDeck;return p;}
QuickDeck::~QuickDeck(){close();}
bool QuickDeck::run(){return start(ui,Mode::Deck,this,contacts);}
bool QuickDeck::back(){if(ui)ui->closeOrBack();return true;}
bool QuickDeck::pause(){if(ui)ui->suspend();return true;}
bool QuickDeck::resume(){return run();}
bool QuickDeck::close(){return stop(ui);}
bool QuickDeck::deinit(){return close();}
bool QuickDeck::cleanResource(){return close();}
} // namespace esp_brookesia::apps

