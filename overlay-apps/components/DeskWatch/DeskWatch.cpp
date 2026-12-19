// SPDX-License-Identifier: Apache-2.0
#include "DeskWatch.hpp"
#include "DeskTransport.hpp"
#include "hosino_ui_fonts.h"
#include "hosino_chat_fonts.h"
#include "hosino_buttons.h"
#include "airmouse_motion.h"
#include "DeskSymbols.inc"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

namespace esp_brookesia::apps {
namespace {
using DS=desk::State;
#include "DeskSky.inc"
constexpr uint32_t Ink=0xf5f6ff, Muted=0xaab4d1, Dark=0x0e1121, Panel=0x1c213b, Line=0x323b5b;
constexpr uint32_t Mint=0x6dedcc, Blue=0x466bfa, Violet=0x8858ee, Ice=0xb0c9ff, Red=0xff929e;
constexpr int Left=0, Top=71, W=480, H=272, Band=Top+H;
enum Action { Exit=1,Main,Import,Forget,Help,Cancel,Confirm,ZoomOut,ZoomIn,Reset,Control,Gyro,Rate,Details,Focus,Guide };
const lv_image_dsc_t *art(){
    alignas(16) static EXT_RAM_BSS_ATTR uint8_t pixels[64*64*3];
    static auto icon=[]{
        for(int i=0;i<4096;i++){
            int y=i/64,x=i%64;
            int ax=std::max(0,std::max(15-x,x-48)),ay=std::max(0,std::max(15-y,y-48));
            int k=x+y;
            int r=60+87*k/126,g=118-43*k/126,b=255-17*k/126;
            int u=x-8,v=y-8;
            if(u>=0&&v>=0&&u<48&&v<48){
                int a=desk_art::cast_alpha[(v/2)*24+u/2];
                r+=(255-r)*a/255;g+=(255-g)*a/255;b+=(255-b)*a/255;
            }
            uint16_t c=((r>>3)<<11)|((g>>2)<<5)|(b>>3);
            pixels[i*2]=c;pixels[i*2+1]=c>>8;
            pixels[8192+i]=std::clamp((241-ax*ax-ay*ay)*9,0,255);
        }
        lv_image_dsc_t d{};d.header.magic=LV_IMAGE_HEADER_MAGIC;d.header.cf=LV_COLOR_FORMAT_RGB565A8;
        d.header.w=d.header.h=64;d.header.stride=128;d.data=pixels;d.data_size=sizeof(pixels);
        return d;
    }();
    return &icon;
}
lv_obj_t *box(lv_obj_t *p,int x,int y,int w,int h,uint32_t color,int radius=0){
    auto *o=lv_obj_create(p);lv_obj_remove_style_all(o);lv_obj_set_pos(o,x,y);lv_obj_set_size(o,w,h);
    lv_obj_remove_flag(o,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(o,lv_color_hex(color),0);lv_obj_set_style_bg_opa(o,LV_OPA_COVER,0);
    if(radius)lv_obj_set_style_radius(o,radius,0);
    return o;
}
lv_obj_t *text(lv_obj_t *p,const char *s,int x,int y,int w,uint32_t color=Ink,
               const lv_font_t *font=&hosino_font_16,bool centered=false){
    auto *l=lv_label_create(p);lv_obj_set_pos(l,x,y);lv_obj_set_size(l,w,font->line_height+3);
    lv_obj_set_style_text_font(l,font,0);lv_obj_set_style_text_color(l,lv_color_hex(color),0);
    if(centered)lv_obj_set_style_text_align(l,LV_TEXT_ALIGN_CENTER,0);
    lv_label_set_long_mode(l,LV_LABEL_LONG_DOT);lv_label_set_text(l,s);
    lv_obj_remove_flag(l,LV_OBJ_FLAG_CLICKABLE);return l;
}
lv_obj_t *glyph(lv_obj_t *p,const lv_image_dsc_t &d,uint32_t color=Ink){
    auto *im=lv_image_create(p);lv_image_set_src(im,&d);lv_obj_remove_flag(im,LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_image_recolor(im,lv_color_hex(color),0);lv_obj_set_style_image_recolor_opa(im,LV_OPA_COVER,0);
    lv_obj_center(im);return im;
}
void visible(lv_obj_t *o,bool value){
    if(!o)return;
    if(value)lv_obj_remove_flag(o,LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(o,LV_OBJ_FLAG_HIDDEN);
}
lv_obj_t *mark(lv_obj_t *p,const lv_image_dsc_t &symbol,int x,int y,uint32_t color=Ink){
    auto *o=glyph(p,symbol,color);
    lv_obj_set_align(o,LV_ALIGN_TOP_LEFT);lv_obj_set_pos(o,x,y);return o;
}
void tint(lv_obj_t *o,uint32_t color){
    lv_obj_set_style_image_recolor(o,lv_color_hex(color),0);
}
void border(lv_obj_t *o,uint32_t color){
    lv_obj_set_style_border_width(o,1,0);lv_obj_set_style_border_color(o,lv_color_hex(color),0);
    lv_obj_set_style_border_post(o,true,0);
    lv_obj_set_style_pad_all(o,-1,0);
}
void gradient(lv_obj_t *o){
    lv_obj_set_style_bg_grad_color(o,lv_color_hex(Violet),0);
    lv_obj_set_style_bg_grad_dir(o,LV_GRAD_DIR_HOR,0);
    lv_obj_set_style_bg_grad_color(o,lv_color_hex(0x583cc9),LV_STATE_PRESSED);
}
void settle(lv_obj_t *o,int from,int to){
    // The anim belongs to the child and is cancelled when LVGL deletes the object.
    lv_anim_t a;lv_anim_init(&a);
    lv_anim_set_var(&a,o);
    lv_anim_set_values(&a,from,to);lv_anim_set_duration(&a,165);
    lv_anim_set_exec_cb(&a,[](void *p,int32_t y){lv_obj_set_y(static_cast<lv_obj_t *>(p),y);});
    lv_anim_set_path_cb(&a,lv_anim_path_ease_out);lv_anim_start(&a);
}
inline int clip(int n,int lo,int hi){return std::max(lo,std::min(n,hi));}
}
struct DeskWatch::View {
    DeskWatch *app{};
    lv_timer_t *timer{};
    lv_obj_t *root{},*canvas{},*hint{},*hintText{},*popup{},*meter{},*zoomLabel{},*controlBtn{},*controlText{};
    lv_obj_t *gyroBtn{},*gyroText{},*rateText{},*anchor{},*busy{},*preview{},*pointer{},*connection{};
    lv_obj_t *head{},*tools{},*quietTop{},*quietBottom{},*quietState{},*quietScale{};
    lv_obj_t *gyroIcon{},*controlIcon{},*mini{},*location{},*statusDot{};
    uint16_t *scene{};
    bool focus=false;
    int labelZoom=0,labelRate=0;
    uint8_t *shown{};
    desk::Info info{};
    bool active=false,keys=false,started=false,stream=false,control=false,gyro=false,calibrating=false;
    bool down=false,panned=false,multi=false,pinched=false,tapped=false,live=false,stale=false;
    int zoom=100,cx=5000,cy=5000,fps=15,px=240,py=136,focusX=0,focusY=0;
    int sx=0,sy=0,baseX=0,baseY=0,tapX=0,tapY=0,beginZoom=100;
    uint32_t pressedAt=0,tappedAt=0,hintAt=0,lastFrame=0,updateAt=0,gyroAt=0,connectAt=0;
    lv_obj_t *key(lv_obj_t *parent,int x,int y,int w,int h,int action,const char *name,
                  uint32_t bg=Panel,uint32_t color=Ink,int r=15,const lv_font_t *font=&hosino_font_16){
        auto *b=box(parent,x,y,w,h,bg,r);lv_obj_add_flag(b,LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_bg_color(b,lv_color_hex(bg==Blue?0x2154c8:0x304365),LV_STATE_PRESSED);
        lv_obj_set_user_data(b,reinterpret_cast<void *>(intptr_t(action)));
        lv_obj_add_event_cb(b,[](lv_event_t *e){
            auto &v=*static_cast<View *>(lv_event_get_user_data(e));
            auto *b=static_cast<lv_obj_t *>(lv_event_get_current_target(e));
            if(v.active)v.act(int(intptr_t(lv_obj_get_user_data(b))));
        },LV_EVENT_CLICKED,this);
        if(name&&*name)lv_obj_center(text(b,name,0,0,w-4,color,font,true));
        return b;
    }
    lv_obj_t *actionRow(lv_obj_t *p,int x,int y,int w,int h,Action a,const char *title,
                        const lv_image_dsc_t &icon,int chars,bool primary=false,uint32_t color=Ink){
        auto *button=key(p,x,y,w,h,a,"",primary?Blue:Panel,Ink,primary?22:18);
        if(primary)gradient(button);
        const int size=primary?20:16;
        const int start=(w-chars*size-34)/2;
        mark(button,icon,start,(h-24)/2,color);
        auto *label=text(button,title,0,0,chars*size+8,color,primary?&hosino_font_20:&hosino_font_16,true);
        lv_obj_align(label,LV_ALIGN_CENTER,17,0);
        return button;
    }
    void setControl(){
        if(!controlBtn)return;
        const uint32_t tapColor=control?Mint:info.control?Ink:Muted;
        const uint32_t gyroColor=gyro?Mint:control?Ink:Muted;
        lv_obj_set_style_bg_color(controlBtn,lv_color_hex(control?0x113e40:info.control?0x333267:Panel),0);
        lv_obj_set_style_text_color(controlText,lv_color_hex(tapColor),0);
        lv_label_set_text(controlText,control?"控制中":info.control?"控制":"只看");
        lv_image_set_src(controlIcon,control||info.control?&desk_art::cursor:&desk_art::eye);
        tint(controlIcon,tapColor);
        lv_obj_set_style_bg_color(gyroBtn,lv_color_hex(gyro?0x113e40:Panel),0);
        lv_obj_set_style_text_color(gyroText,lv_color_hex(gyroColor),0);
        tint(gyroIcon,gyroColor);
        lv_label_set_text(gyroText,calibrating?"校准":"飞鼠");
        lv_label_set_text(quietState,control?"控制中":"只看");
        lv_obj_set_style_text_color(quietState,lv_color_hex(control?Mint:Muted),0);
        lv_obj_set_style_bg_color(statusDot,lv_color_hex(stale?Red:live?Mint:Ice),0);
        visible(pointer,gyro&&!calibrating&&control&&live&&!stale);
    }
    void gyroOff(){
        down=tapped=false;
        if(gyro){airmouse_motion_set_tracking(false);airmouse_motion_stop();}
        gyro=calibrating=false;visible(pointer,false);
    }
    void disarm(){
        gyroOff();control=down=tapped=multi=pinched=panned=false;
    }
    void release(){
        if(canvas&&lv_obj_is_valid(canvas)){
            if(app->present)app->present(canvas,nullptr);
            lv_obj_delete(canvas);
        }
        canvas=nullptr;
        if(shown){desk::recycle(shown);shown=nullptr;}
        live=false;
    }
    void clear(){
        disarm();release();lv_obj_clean(root);
        hint=hintText=popup=meter=zoomLabel=controlBtn=controlText=gyroBtn=gyroText=rateText=nullptr;
        anchor=busy=preview=pointer=connection=nullptr;stream=stale=focus=false;
        head=tools=quietTop=quietBottom=quietState=quietScale=nullptr;
        gyroIcon=controlIcon=mini=location=statusDot=nullptr;
    }
    void toast(const char *msg){
        if(!hint){
            hint=box(root,43,stream?13:200,394,44,0x2b355d,20);
            hintText=text(hint,"",0,0,370,Ink,&hosino_chat_font_16,true);lv_obj_center(hintText);
        }
        lv_label_set_text(hintText,msg);lv_obj_move_foreground(hint);visible(hint,true);hintAt=lv_tick_get();
        settle(hint,stream?4:208,stream?13:200);
    }
    void wallpaper(lv_obj_t *p){
        // The only full-size illustration is borrowed by the home screen.
        // Drop its storage before allocating any incoming desktop frames.
        if(!scene){
            scene=static_cast<uint16_t *>(heap_caps_malloc(444*196*2,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
            if(scene){
                const uint16_t *read=desk_sky;
                auto *out=scene;
                while(read<desk_sky+sizeof(desk_sky)/2){
                    int cmd=*read++,len=cmd&32767;
                    if(cmd&32768){
                        int distance=*read++;
                        while(len--){*out=out[-distance];++out;}
                    }else{
                        memcpy(out,read,len*2);out+=len;read+=len;
                    }
                }
            }
        }
        if(!scene){
            auto *o=box(p,275,32,128,128,0x343869,35);
            auto *symbol=glyph(o,desk_art::cast,Ice);
            lv_image_set_scale(symbol,640);return;
        }
        auto *wall=lv_canvas_create(p);
        lv_obj_remove_flag(wall,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
        lv_canvas_set_buffer(wall,scene,444,196,LV_COLOR_FORMAT_RGB565);
        lv_obj_set_pos(wall,0,0);
    }
    void dropScene(){
        if(scene){heap_caps_free(scene);scene=nullptr;}
    }
    void home(){
        clear();
        const bool paired=info.host[0];
        const bool loading=info.state==DS::Importing||info.state==DS::Connecting;
        const bool error=info.state==DS::Error;
        auto *back=key(root,18,8,49,49,Exit,"",Panel,Ink,25);
        glyph(back,desk_art::back);
        text(root,"星野投屏",81,20,170,Ink,&hosino_font_20);
        auto *tag=box(root,296,14,116,36,error?0x382033:paired&&!loading?0x122e34:0x1b2544,18);
        auto *guide=key(root,415,7,49,49,Guide,"",Dark,Ink,24);
        glyph(guide,desk_art::help,Ice);
        if(loading)lv_obj_remove_flag(guide,LV_OBJ_FLAG_CLICKABLE);
        uint32_t accent=error?Red:!loading&&paired?Mint:Ice;
        box(tag,15,14,8,8,accent,4);
        text(tag,loading?"请稍候":error?"未连接":paired?"已配对":"等待配对",26,9,83,accent,&hosino_font_16,true);
        auto *card=key(root,18,67,444,196,paired?Details:Help,"",0x1c2752,Ink,28);
        if(loading)lv_obj_remove_flag(card,LV_OBJ_FLAG_CLICKABLE);
        wallpaper(card);
        mark(card,paired?desk_art::monitor:desk_art::cast,21,27,Ice);
        text(card,paired?"Windows":"局域网投屏",54,30,153,Ice,paired?&lv_font_montserrat_16:&hosino_font_16);
        text(card,paired?"我的电脑":"连接你的电脑",22,66,198,Ink,&hosino_font_20);
        auto *sub=text(card,paired?info.host:"从存储卡导入配对",22,97,204,0xd5dfff,
                       paired?&lv_font_montserrat_18:&hosino_font_16);
        if(paired)lv_label_set_long_mode(sub,LV_LABEL_LONG_DOT);
        if(loading||error){
            auto *notice=box(card,14,138,416,44,0x121832,15);
            lv_obj_set_style_bg_opa(notice,233,0);
            if(error)mark(notice,desk_art::warning,10,10,Red);
            else{
                auto *track=box(notice,12,20,49,4,0x404a72,2);
                busy=box(track,0,0,17,4,Mint,2);
            }
            auto *msg=text(notice,info.message,error?43:73,12,error?362:334,error?Red:Ink,&hosino_chat_font_16);
            lv_label_set_long_mode(msg,LV_LABEL_LONG_SCROLL);
        }else{
            auto *more=box(card,21,132,124,41,0x364578,21);
            lv_obj_set_style_bg_opa(more,219,0);
            text(more,paired?"查看详情":"配对步骤",14,11,75,Ink,&hosino_font_16,true);
            mark(more,desk_art::chevron,89,8,Ice);
        }
        const char *main=info.state==DS::Connecting?"取消连接":info.state==DS::Importing?"正在读取":
                         !started?"重试":paired?"连接电脑":"导入配对";
        const auto &symbol=info.state==DS::Connecting?desk_art::close:!started?desk_art::refresh:
                           paired?desk_art::cast:desk_art::importFile;
        auto *go=actionRow(root,18,277,444,60,Main,main,symbol,started?4:2,!loading);
        if(info.state==DS::Importing)lv_obj_remove_flag(go,LV_OBJ_FLAG_CLICKABLE);
        if(loading){
            text(root,"请将手表和电脑连接到同一局域网",20,369,440,Muted,&hosino_font_16,true);
        }else if(paired){
            actionRow(root,18,350,216,55,Import,"更换配对",desk_art::refresh,4,false,Ice);
            actionRow(root,246,350,216,55,Forget,"移除配对",desk_art::unlink,4,false,0xf3b7c6);
        }else actionRow(root,18,350,444,55,Help,"如何配对",desk_art::help,4,false,Ice);
        if(!loading&&!error)settle(go,286,277);
    }
    void modal(int page){
        bool remove=page==Forget,details=page==Details,guide=page==Guide;
        visible(hint,false);
        popup=box(root,0,0,480,432,0x02040e);
        lv_obj_set_style_bg_opa(popup,207,0);lv_obj_add_flag(popup,LV_OBJ_FLAG_CLICKABLE);
        int top=remove?89:36;
        auto *panel=box(popup,20,top,440,remove?238:358,0x191f38,28);
        border(panel,0x394365);settle(panel,top+21,top);
        auto *badge=box(panel,22,17,45,45,remove?0x422638:0x2b3660,15);
        glyph(badge,remove?desk_art::unlink:details?desk_art::monitor:guide?desk_art::help:desk_art::cast,remove?Red:Ice);
        text(panel,remove?"移除这台电脑？":details?"设备详情":guide?"操作指南":"连接电脑",81,28,312,Ink,&hosino_font_20);
        if(remove){
            text(panel,info.host,24,80,392,Ice,&lv_font_montserrat_18);
            text(panel,"仅清除这块手表保存的配对信息。",24,111,396,Muted,&hosino_chat_font_16);
            key(panel,20,157,193,57,Cancel,"取消",Line);
            key(panel,227,157,193,57,Confirm,"确认移除",0x522738,Red);
        }else if(guide){
            const lv_image_dsc_t *icons[]={&desk_art::focus,&desk_art::add,&desk_art::cursor,&desk_art::gyro};
            const char *names[]={"专注模式","放大细节","点击电脑","飞鼠控制"};
            const char *lines[]={"点顶部地址收起工具栏，点黑边恢复","双指缩放，放大后拖动，只看时可双击",
                                 "两端开启控制后，轻点左键，长按右键","先静止校准，再转腕瞄准，轻点确认"};
            for(int i=0;i<4;i++){
                int y=73+i*53;
                mark(panel,*icons[i],29,y+6,Ice);
                text(panel,names[i],68,y,337,Ink,&hosino_font_16);
                text(panel,lines[i],68,y+21,356,Muted,&hosino_chat_font_16);
            }
            auto *done=key(panel,22,290,396,50,Cancel,"知道了",Blue);
            gradient(done);
        }else if(details){
            const char *labels[]={"电脑地址","传输方式","画面大小","鼠标控制"};
            const char *values[]={info.host,"HTTPS","480 × 272","每次连接单独开启"};
            const lv_image_dsc_t *icons[]={&desk_art::monitor,&desk_art::lock,&desk_art::focus,&desk_art::cursor};
            for(int i=0;i<4;i++){
                int y=85+i*44;
                mark(panel,*icons[i],26,y-3,i==1?Mint:Ice);
                text(panel,labels[i],63,y,94,Muted,&hosino_font_16);
                auto *value=text(panel,values[i],155,y,256,i==1?Mint:Ink,i<2?&lv_font_montserrat_16:&hosino_chat_font_16);
                lv_obj_set_style_text_align(value,LV_TEXT_ALIGN_RIGHT,0);
                if(i!=3)box(panel,63,y+30,345,1,Line);
            }
            text(panel,"先在电脑端点「开始投屏」，再用手表连接。",16,256,408,Muted,&hosino_chat_font_16,true);
            auto *done=key(panel,22,290,396,50,Cancel,"知道了",Blue);
            gradient(done);
        }else{
            const char *lines[]={"电脑选择局域网地址，点「生成配对」。",
                                 "把 desk-watch.json 放到存储卡根目录，插回手表后点「导入配对」。",
                                 "电脑点「开始投屏」，手表点「连接电脑」。"};
            const lv_image_dsc_t *icons[]={&desk_art::monitor,&desk_art::importFile,&desk_art::cast};
            for(int i=0;i<3;i++){
                auto *tag=box(panel,24,81+i*68,37,37,0x243151,13);
                glyph(tag,*icons[i],i==2?Mint:Ice);
                if(i<2)box(panel,42,123+i*68,1,20,0x444e71);
                auto *l=text(panel,lines[i],74,79+i*68,347,Ink,&hosino_chat_font_16);
                lv_obj_set_height(l,60);
            }
            auto *done=key(panel,22,290,396,50,Cancel,"知道了",Blue);
            gradient(done);
        }
    }
    void viewChanged(){
        int edge=500000/zoom;
        cx=clip(cx,edge,10000-edge);cy=clip(cy,edge,10000-edge);
        desk::view(zoom,cx,cy,fps);
        if(zoomLabel){
            if(labelZoom!=zoom){
                lv_label_set_text_fmt(zoomLabel,"%d%%",zoom);
                lv_label_set_text_fmt(quietScale,"%d%%",zoom);
                visible(static_cast<lv_obj_t *>(lv_obj_get_user_data(location)),zoom==100);
                labelZoom=zoom;
            }
            // The rectangle shows which portion of the source is visible.
            int w=(4800+zoom/2)/zoom,h=(2600+zoom/2)/zoom;
            lv_obj_set_size(location,w,h);
            lv_obj_set_pos(location,clip((cx*48+5000)/10000-w/2,0,48-w),
                           clip((cy*26+5000)/10000-h/2,0,26-h));
        }
        if(rateText&&labelRate!=fps){
            labelRate=fps;lv_label_set_text_fmt(rateText,"%d FPS",fps);
        }
    }
    void resetView(){
        zoom=100;cx=cy=5000;px=240;py=136;tapped=false;
        viewChanged();
    }
    void zoomAt(int value,int x=240,int y=136){
        int old=zoom;
        zoom=clip(value,100,400);
        if(zoom==100){resetView();return;}
        cx+=int(int64_t(x-240)*1000000*(zoom-old)/(480LL*old*zoom));
        cy+=int(int64_t(y-136)*1000000*(zoom-old)/(272LL*old*zoom));
        viewChanged();
    }
    void focusMode(bool value){
        if(!stream||value==focus)return;
        down=tapped=multi=pinched=panned=false;
        focus=value;
        visible(hint,false);
        visible(head,!focus);visible(tools,!focus);
        visible(quietTop,focus);visible(quietBottom,focus);
        if(!focus){
            settle(head,-14,0);settle(tools,Band+14,Band);
        }
    }
    void showStream(){
        clear();dropScene();stream=true;
        labelZoom=labelRate=0;
        head=box(root,0,0,480,Top,Dark);
        auto *back=key(head,12,10,50,50,Exit,"",Panel,Ink,25);glyph(back,desk_art::back);
        auto *host=key(head,71,4,189,62,Focus,"",Dark);
        mark(host,desk_art::focus,0,18,Ice);
        connection=text(host,info.host,32,8,157,Ink,&lv_font_montserrat_16);
        statusDot=box(host,33,39,7,7,Mint,4);
        meter=text(host,"连接中",48,33,140,Muted,&hosino_font_14);
        gyroBtn=key(head,263,10,91,50,Gyro,"",Panel,Ink,18);
        gyroIcon=mark(gyroBtn,desk_art::gyro,12,13);
        gyroText=text(gyroBtn,"飞鼠",40,15,41,Muted,&hosino_font_16,true);
        auto *rate=key(head,361,10,108,50,Rate,"",0x252d52,Ice,18);
        mark(rate,desk_art::speed,10,13,Ice);
        rateText=text(rate,"15 FPS",37,16,64,Ink,&lv_font_montserrat_14,true);
        quietTop=key(root,0,0,480,Top,Focus,"",0x000000,Muted,0);
        lv_obj_set_style_bg_color(quietTop,lv_color_hex(0x050914),LV_STATE_PRESSED);
        visible(quietTop,false);
        preview=box(root,Left,Top,W,H,0x050815);
        lv_obj_add_flag(preview,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_PRESS_LOCK);
        lv_obj_remove_flag(preview,LV_OBJ_FLAG_GESTURE_BUBBLE);
        for(auto ev:{LV_EVENT_PRESSED,LV_EVENT_PRESSING,LV_EVENT_RELEASED,LV_EVENT_PRESS_LOST,LV_EVENT_GESTURE})
            lv_obj_add_event_cb(preview,touch,ev,this);
        anchor=text(preview,"正在接收画面",0,125,W,Muted,&hosino_font_16,true);
        canvas=lv_canvas_create(preview);lv_obj_remove_flag(canvas,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_pos(canvas,0,0);lv_obj_set_size(canvas,W,H);visible(canvas,false);
        pointer=box(preview,px-12,py-12,25,25,0x14283b,13);
        lv_obj_set_style_bg_opa(pointer,LV_OPA_TRANSP,0);
        lv_obj_set_style_border_width(pointer,2,0);lv_obj_set_style_border_color(pointer,lv_color_hex(Mint),0);
        box(pointer,8,8,5,5,Mint,3);visible(pointer,false);
        tools=box(root,0,Band,480,432-Band,Dark);
        // The stepped zoom keys share one outline and never overlap the picture.
        auto *stepper=box(tools,14,12,198,57,Panel,22);
        auto *less=key(stepper,0,0,97,57,ZoomOut,"",Panel,Ink,22);glyph(less,desk_art::minus,Ink);
        auto *more=key(stepper,101,0,97,57,ZoomIn,"",Panel,Ink,22);glyph(more,desk_art::add,Ink);
        box(stepper,98,13,1,31,0x3c4565);
        auto *reset=key(tools,220,12,124,57,Reset,"",Panel,Ink,20);
        auto *map=box(reset,9,14,52,30,0x4d5982,6);
        mini=box(map,2,2,48,26,0x191e36,4);
        location=box(mini,0,0,48,26,0x4058ad,3);
        lv_obj_set_style_border_width(location,1,0);
        lv_obj_set_style_border_color(location,lv_color_hex(0xa7baff),0);
        auto *cross=glyph(location,desk_art::focus,0xe2eaff);
        lv_image_set_scale(cross,182);
        lv_obj_set_user_data(location,cross);
        zoomLabel=text(reset,"",61,8,62,Ink,&lv_font_montserrat_14,true);
        text(reset,"还原",61,29,62,Ice,&hosino_font_14,true);
        controlBtn=key(tools,352,12,115,57,Control,"",Panel,Ink,20);
        controlIcon=mark(controlBtn,desk_art::eye,15,16);
        controlText=text(controlBtn,"",42,19,62,Muted,&hosino_font_16,true);
        quietBottom=key(root,0,Band,480,432-Band,Focus,"",0x000000,Ink,0);
        lv_obj_set_style_bg_color(quietBottom,lv_color_hex(0x050914),LV_STATE_PRESSED);
        quietState=text(quietBottom,"只看",151,28,82,Muted,&hosino_font_14,true);
        box(quietBottom,239,31,1,13,0x39425c);
        quietScale=text(quietBottom,"",248,29,82,Muted,&lv_font_montserrat_14,true);
        box(quietBottom,208,59,64,3,0x464d62,2);
        visible(quietBottom,false);
        setControl();viewChanged();
        settle(head,-14,0);settle(tools,Band+14,Band);
        lastFrame=lv_tick_get();updateAt=lastFrame-1000;
    }
    void updateState(bool force=false){
        auto latest=desk::info();
        const bool redraw=force||latest.state!=info.state||strcmp(latest.host,info.host);
        const bool lost=info.control&&!latest.control;
        const bool changed=info.control!=latest.control;
        bool warning=latest.message[0]&&strcmp(info.message,latest.message);
        info=latest;
        if(redraw){
            if(info.state==DS::Streaming)showStream();
            else home();
        }else if(stream&&changed){
            if(lost)disarm();
            setControl();
        }
        if(stream&&warning)toast(info.message);
    }
    void begin(){
        started=desk::start();
        if(started)updateState(true);
        else{
            info={};info.state=DS::Error;
            snprintf(info.message,sizeof(info.message),"内存不足，请先关闭其他应用");home();
        }
    }
    void back(){
        if(popup){lv_obj_delete(popup);popup=nullptr;return;}
        if(focus){focusMode(false);return;}
        if(stream||info.state==DS::Connecting){
            clear();desk::disconnect();updateState(true);return;
        }
        app->notifyCoreClosed();
    }
    void act(int action){
        if(popup&&action!=Cancel&&action!=Confirm)return;
        if(action==Exit||action==Cancel){back();return;}
        if(action==Help||action==Forget||action==Details||action==Guide){modal(action);return;}
        if(action==Confirm){
            if(!popup)return;
            back();desk::forget();updateState(true);return;
        }
        if(action==Main||action==Import){
            if(!started){begin();return;}
            if(info.state==DS::Importing)return;
            if(info.state==DS::Connecting){if(lv_tick_elaps(connectAt)>=450)back();return;}
            if(action==Import||!*info.host)desk::importPair();
            else {resetView();connectAt=lv_tick_get();desk::connect();}
            updateState();return;
        }
        if(!stream)return;
        down=false;tapped=false;
        switch(action){
        case Focus:focusMode(!focus);break;
        case ZoomOut:zoomAt(zoom-50);break;
        case ZoomIn:zoomAt(zoom+50);break;
        case Reset:resetView();break;
        case Rate:fps=fps==15?20:fps==20?10:15;viewChanged();break;
        case Control:
            if(!info.control){toast("请先在电脑端允许点击");return;}
            if(!live||stale){toast("请等待画面更新");return;}
            if(control){disarm();toast("已切换为只看");}
            else {control=true;toast("轻点左键，长按右键");}
            setControl();break;
        case Gyro:
            if(gyro){gyroOff();setControl();return;}
            if(!control||!info.control||!live||stale){toast("请先开启点击控制");return;}
            if(airmouse_motion_start()!=ESP_OK){toast("传感器暂不可用");return;}
            gyro=true;calibrating=true;gyroAt=lv_tick_get();px=240;py=136;
            airmouse_motion_set_sensitivity(0.65f);setControl();toast("请保持手腕静止，正在校准");break;
        }
    }
    void gesture(lv_event_t *e){
#if LV_USE_GESTURE_RECOGNITION
        if(lv_event_get_gesture_type(e)!=LV_INDEV_GESTURE_PINCH)return;
        if(lv_event_get_gesture_state(e,LV_INDEV_GESTURE_PINCH)!=LV_INDEV_GESTURE_STATE_RECOGNIZED)return;
        const float scale=lv_event_get_pinch_scale(e);
        tapped=false;multi=true;
        if(scale<0.15f||scale>8.0f)return;
        if(!pinched){beginZoom=zoom;pinched=true;}
        int wanted=clip(int((beginZoom*scale+5)/10)*10,100,400);
        if(wanted!=zoom)zoomAt(wanted);
#else
        (void)e;
#endif
    }
    static void touch(lv_event_t *e){
        auto &v=*static_cast<View *>(lv_event_get_user_data(e));
        if(!v.active||!v.stream||!v.live||v.popup||v.stale||v.calibrating)return;
        auto code=lv_event_get_code(e);
        if(code==LV_EVENT_GESTURE){v.gesture(e);return;}
        if(code==LV_EVENT_PRESS_LOST){v.down=v.tapped=false;return;}
        auto *input=lv_indev_active();if(!input)return;
        lv_point_t p{};lv_indev_get_point(input,&p);
        lv_area_t bounds;lv_obj_get_coords(v.preview,&bounds);
        int x=p.x-bounds.x1,y=p.y-bounds.y1;
        const bool many=v.app->contacts&&v.app->contacts()>1;
        if(code==LV_EVENT_PRESSED){
            v.down=true;v.multi=many;v.pinched=v.panned=false;v.pressedAt=lv_tick_get();
            v.sx=x;v.sy=y;v.baseX=v.cx;v.baseY=v.cy;
            v.focusX=v.px;v.focusY=v.py;v.beginZoom=v.zoom;return;
        }
        if(!v.down)return;
        if(many)v.multi=true;
        bool up=code==LV_EVENT_RELEASED;if(up)v.down=false;
        if(v.multi||v.pinched){v.tapped=false;return;}
        int dx=x-v.sx,dy=y-v.sy;
        if(std::abs(dx)>10||std::abs(dy)>10)v.panned=true;
        if(v.panned){
            v.tapped=false;
            if(v.zoom>100){
                v.cx=v.baseX-int(1000000LL*dx/(W*v.zoom));
                v.cy=v.baseY-int(1000000LL*dy/(H*v.zoom));
                v.viewChanged();
            }
            return;
        }
        if(!up||x<0||x>=W||y<0||y>=H)return;
        if(v.control){
            if(!v.info.control||v.calibrating||lv_tick_elaps(v.lastFrame)>550)return;
            int tx=v.gyro?v.focusX:x,ty=v.gyro?v.focusY:y;
            if(!desk::click(tx,ty,lv_tick_elaps(v.pressedAt)>=520))v.toast("等待新画面，请再点一次");
            return;
        }
        if(lv_tick_elaps(v.pressedAt)>330){v.tapped=false;return;}
        if(v.tapped&&lv_tick_elaps(v.tappedAt)<=300&&std::abs(v.tapX-x)<32&&std::abs(v.tapY-y)<32){
            v.tapped=false;v.zoomAt(v.zoom>100?100:200,x,y);
        }else{v.tapped=true;v.tappedAt=lv_tick_get();v.tapX=x;v.tapY=y;}
    }
    void render(){
        if(auto *pixels=desk::takeFrame()){
            auto *old=shown;
            if(!old||!app->present||!app->present(canvas,pixels))
                lv_canvas_set_buffer(canvas,pixels,W,H,LV_COLOR_FORMAT_RGB565);
            shown=pixels;lastFrame=lv_tick_get();
            if(old)desk::recycle(old);
            if(!live||stale){live=true;stale=false;visible(anchor,false);visible(canvas,true);setControl();}
        }
        if(lv_tick_elaps(lastFrame)>1600&&!stale){
            stale=true;disarm();setControl();
            visible(canvas,false);lv_label_set_text(anchor,"画面暂时中断，正在等待电脑");visible(anchor,true);
        }
        if(lv_tick_elaps(lastFrame)>6500){
            focusMode(false);back();toast("等待超时，请重新连接");return;
        }
        if(lv_tick_elaps(updateAt)>=420){
            updateAt=lv_tick_get();
            if(stale)lv_label_set_text(meter,"等待画面");
            else if(info.fps>0)lv_label_set_text_fmt(meter,"%d FPS   %d ms",info.fps,info.latency);
            else lv_label_set_text(meter,live?"画面已连接":"连接中");
        }
        if(!gyro)return;
        auto status=airmouse_motion_status();
        if(status!=ESP_OK){
            if(status==ESP_ERR_NOT_FINISHED&&lv_tick_elaps(gyroAt)<6000)return;
            gyroOff();setControl();toast("校准失败，请重试");return;
        }
        if(calibrating){
            down=tapped=false;
            calibrating=false;airmouse_motion_set_tracking(true);
            visible(hint,false);setControl();
        }
        int8_t x=0,y=0;airmouse_motion_take_delta(&x,&y);
        if(!down){px=clip(px+x,0,W-1);py=clip(py+y,0,H-1);}
        lv_obj_set_pos(pointer,px-12,py-12);
    }
    void poll(){
        if(!active)return;
        if(started)updateState();
        if(keys){
            hosino_buttons_poll(lv_tick_get());
            hosino_button_event_t k;
            while(hosino_buttons_take_event(&k)){
                if(stream)act(k.button==HOSINO_BUTTON_POWER?Reset:k.button==HOSINO_BUTTON_BOOT?ZoomOut:ZoomIn);
                else if(k.button==HOSINO_BUTTON_BOOT)back();
                else if(k.button==HOSINO_BUTTON_POWER&&!popup)act(Main);
                if(!active)return;
            }
        }
        if(stream)render();
        if(hint&&lv_tick_elaps(hintAt)>=1400)visible(hint,false);
        if(busy)lv_obj_set_x(busy,32-std::abs(32-int(lv_tick_get()/17%64)));
    }
};
DeskWatch::DeskWatch():App("星野投屏",art(),true,true,false){}
DeskWatch *DeskWatch::requestInstance(){static auto *p=new(std::nothrow) DeskWatch;return p;}
DeskWatch::~DeskWatch(){close();}
bool DeskWatch::run(){
    if(ui)return resume();
    auto *mem=heap_caps_calloc(1,sizeof(View),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if(!mem)return false;
    ui=new(mem)View;ui->app=this;ui->root=lv_screen_active();
    lv_obj_remove_style_all(ui->root);lv_obj_remove_flag(ui->root,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_opa(ui->root,LV_OPA_COVER,0);lv_obj_set_style_bg_color(ui->root,lv_color_hex(Dark),0);
    ui->timer=lv_timer_create([](lv_timer_t *t){static_cast<View *>(lv_timer_get_user_data(t))->poll();},16,ui);
    if(!ui->timer){close();return false;}
    ui->active=true;ui->keys=hosino_buttons_init()==ESP_OK;
    if(ui->keys)hosino_buttons_set_active(true);
    ui->begin();return true;
}
bool DeskWatch::back(){if(ui)ui->back();return true;}
bool DeskWatch::pause(){
    if(ui&&ui->active){
        ui->active=false;
        if(ui->timer)lv_timer_pause(ui->timer);
        if(ui->keys)hosino_buttons_set_active(false);
        ui->disarm();
        if(ui->started)desk::shutdown();
        ui->started=false;
        ui->release();
        if(lv_obj_is_valid(ui->root))lv_obj_clean(ui->root);
        ui->dropScene();
        ui->pointer=nullptr;
    }
    return true;
}
bool DeskWatch::resume(){
    if(!ui)return run();
    if(ui->active)return true;
    ui->active=true;
    if(ui->keys)hosino_buttons_set_active(true);
    lv_timer_resume(ui->timer);
    ui->begin();return true;
}
bool DeskWatch::close(){
    if(!ui)return true;
    pause();ui->~View();heap_caps_free(ui);ui=nullptr;return true;
}
bool DeskWatch::cleanResource(){return close();}
bool DeskWatch::deinit(){return close();}
} // namespace esp_brookesia::apps

