// SPDX-License-Identifier: Apache-2.0
#include "StarVoice.hpp"
#include "StarSpeech.hpp"
#include "hosino_console_client.hpp"
#include "hosino_buttons.h"
#include "hosino_chat_fonts.h"
#include "hosino_ui_fonts.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

namespace esp_brookesia::apps {
namespace {
using namespace hosino_console;
using Cmd=CommandType;
constexpr uint32_t Night=0x090f20, Fog=0x18243c, White=0xf1f7ff, Dim=0x9eb2d0;
constexpr uint32_t Blue=0x4e62eb, Teal=0x62eadc, Lilac=0xb4bfff, Coral=0xff8c96;
constexpr char prefix[]="agent:main:dashboard:";
constexpr int Ram=MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT;
enum class Page { Connect, Login, Welcome, Pick, Loading, Home, Prepare, Listen, Upload,
                  Cancel, Preview, Sending, Wait, Answer, History, Uncertain, Error,
                  SpeechConsent, Speech, Editor };
enum Action { Back=1, Retry, Switch, NewChat, History, Record, Finish, Cancel, Discard,
              Send, Update, Prev, Next, Confirm, Read, Agree, Type, Edit, Save, Again, Append, Revert, Older, Latest,
              Chinese, Lower, Upper, Number, Clear, Brief, Example, Detail, Choose=40 };
constexpr const char *suggestionsText[]={"请简短总结一下。","可以举个例子吗？","请再详细说说。"};
bool deviceChat(const char *key,const char *channel){
    return !strncmp(key,prefix,sizeof(prefix)-1)&&key[sizeof(prefix)-1]&&
           (!strcmp(channel,"dashboard")||!*channel||!strcmp(channel,"未知"));
}
void wipe(void *p,size_t count){
    auto *q=static_cast<volatile unsigned char *>(p);
    while(count--)*q++=0;
}
template<size_t N> void copy(char (&to)[N],const char *s){
    // Source buffers for each field are the same size on both sides.
    snprintf(to,N,"%s",s?s:"");
}
const lv_image_dsc_t *icon(){
    alignas(16) static EXT_RAM_BSS_ATTR uint8_t data[64*64*3];
    static const auto d=[]{
        for(int i=0;i<4096;i++){
            int x=i%64-32,y=i/64-32;
            int dx=std::max(0,std::abs(x)-16),dy=std::max(0,std::abs(y)-16);
            int ax=std::abs(x),ay=std::abs(y-1);
            int u=std::max(0,ax-8),v=std::max(0,ay-3);
            uint16_t c=((11-y/9)<<11)|((25+y/3)<<5)|29;
            if((ay<7&&ax<26)||(ax<=1&&y>=-21&&y<-10))c=0x777c;
            if(x*x+(y+21)*(y+21)<10)c=0xffb5;
            if(u*u+v*v<177)c=0xefbf;
            if(u*u+v*v<85&&ay<11)c=0x08e6;
            if((ax-7)*(ax-7)+std::max(0,ay-2)*std::max(0,ay-2)<=5)c=0x77de;
            if(ax<10&&y==22)c=0x9eff;
            data[i*2]=c;data[i*2+1]=c>>8;data[8192+i]=std::clamp((242-dx*dx-dy*dy)*8,0,255);
        }
        lv_image_dsc_t img{};img.header.magic=LV_IMAGE_HEADER_MAGIC;
        img.header.cf=LV_COLOR_FORMAT_RGB565A8;img.header.w=img.header.h=64;
        img.header.stride=128;img.data_size=sizeof(data);img.data=data;return img;
    }();
    return &d;
}
lv_obj_t *shape(lv_obj_t *p,int x,int y,int w,int h,uint32_t c,int r=0){
    auto *o=lv_obj_create(p);lv_obj_remove_style_all(o);
    lv_obj_set_pos(o,x,y);lv_obj_set_size(o,w,h);
    lv_obj_remove_flag(o,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(o,lv_color_hex(c),0);lv_obj_set_style_bg_opa(o,LV_OPA_COVER,0);
    if(r)lv_obj_set_style_radius(o,r,0);
    return o;
}
void grad(lv_obj_t *o,uint32_t c,lv_grad_dir_t dir=LV_GRAD_DIR_VER){
    lv_obj_set_style_bg_grad_color(o,lv_color_hex(c),0);lv_obj_set_style_bg_grad_dir(o,dir,0);
}
lv_obj_t *label(lv_obj_t *p,const char *s,int x,int y,int w,uint32_t color=White,
                const lv_font_t *font=&hosino_chat_font_16,bool center=false){
    auto *o=lv_label_create(p);lv_obj_set_pos(o,x,y);lv_obj_set_size(o,w,font->line_height+3);
    lv_obj_remove_flag(o,LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_text_font(o,font,0);lv_obj_set_style_text_color(o,lv_color_hex(color),0);
    if(center)lv_obj_set_style_text_align(o,LV_TEXT_ALIGN_CENTER,0);
    lv_label_set_long_mode(o,LV_LABEL_LONG_DOT);lv_label_set_text(o,s);return o;
}
lv_obj_t *scrollPanel(lv_obj_t *p,int y,int h){
    auto *o=shape(p,18,y,444,h,Night);
    lv_obj_add_flag(o,LV_OBJ_FLAG_SCROLLABLE|LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scroll_dir(o,LV_DIR_VER);lv_obj_set_scrollbar_mode(o,LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_bg_color(o,lv_color_hex(0x617eae),LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(o,LV_OPA_70,LV_PART_SCROLLBAR);
    lv_obj_set_style_width(o,3,LV_PART_SCROLLBAR);
    return o;
}
void sparkle(lv_obj_t *p,int x,int y,int n,uint32_t c){
    shape(p,x-n,y-1,n*2+1,3,c,2);shape(p,x-1,y-n,3,n*2+1,c,2);
    if(n>=6)shape(p,x-3,y-3,7,7,c,3);
}
void lift(lv_obj_t *o,int y,int offset=12){
    lv_anim_t a;lv_anim_init(&a);lv_anim_set_var(&a,o);lv_anim_set_duration(&a,145);
    lv_anim_set_values(&a,y+offset,y);lv_anim_set_path_cb(&a,lv_anim_path_ease_out);
    lv_anim_set_exec_cb(&a,[](void *arg,int32_t pos){lv_obj_set_y(static_cast<lv_obj_t *>(arg),pos);});
    lv_anim_start(&a);
}
bool readable(const char *s){
    for(;s&&*s;++s)if(static_cast<unsigned char>(*s)>32)return true;
    return false;
}
int triangle(int t,int n){return n-std::abs(t%(n*2)-n);}
} // namespace

struct StarVoice::View {
    StarVoice *app{};
    lv_obj_t *root{},*face{},*eyes[2]{},*mouth{},*wave[19]{},*clock{},*progress{};
    lv_timer_t *timer{};
    Client *client{};
    Snapshot *s{};
    Command command{};
    Page page=Page::Connect,afterHistory=Page::Home;
    bool active=false,keys=false,ending=false,uncertain=false;
    uint32_t tick=0,animated=0,entered=0,issued=0,serial=0,pending=0,voiceRevision=0,historyRevision=0;
    int seconds=-1;
    unsigned offset=0;
    struct Entry {char key[kSessionKeySize];char name[96];} entries[kSessionCount]{};
    char key[kSessionKeySize]{},draft[kCommandTextSize]{},reason[160]{},formatted[1536]{};
    char previousId[96]{},previousText[768]{};
    char reply[768]{};
    bool replyCut=false;
    lv_obj_t *area{},*kbd{},*counter{},*strip{},*switches[4]{},*historyList{};
    lv_obj_t *stars[3]{},*orb{},*cheeks[2]{},*spaceText{};
    int input=Chinese,candidatePage=0,oldHeight=0;
    char backup[kCommandTextSize]{},question[kCommandTextSize]{},syllable[9]{},picks[8][5]{};
    const char *pickMap[9]{};
    const lv_pinyin_dict_t *dict{};
    const char *choices{};
    Page previous=Page::Home,recordFrom=Page::Home;
    bool append=false,showOlder=false;
    uint32_t clearAt=0;
    int composition=0;
    uint32_t speech=0;
    star_speech::Status audio{};
    unsigned priorCount=0;
    Cmd operation=Cmd::RefreshStatus;

    bool connected() const {
        return client&&s&&s->authed&&s->selected&&s->send_available&&
               deviceChat(s->selected_key,s->selected_channel)&&key[0]&&!strcmp(key,s->selected_key);
    }
    bool recording() const {return page==Page::Prepare||page==Page::Listen||page==Page::Upload;}
    lv_obj_t *button(lv_obj_t *p,int x,int y,int w,int h,int action,const char *name,
                     uint32_t color=White,uint32_t bg=Fog,const lv_font_t *font=&hosino_font_16){
        auto *b=shape(p,x,y,w,h,bg,std::min(23,h/2));
        if(bg==Blue)grad(b,0x8462ec,LV_GRAD_DIR_HOR);
        lv_obj_add_flag(b,LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_bg_color(b,lv_color_hex(0x394b78),LV_STATE_PRESSED);
        lv_obj_set_style_bg_grad_dir(b,LV_GRAD_DIR_NONE,LV_STATE_PRESSED);
        lv_obj_set_user_data(b,reinterpret_cast<void *>(intptr_t(action)));
        lv_obj_add_event_cb(b,[](lv_event_t *e){
            auto &v=*static_cast<View *>(lv_event_get_user_data(e));
            auto *o=static_cast<lv_obj_t *>(lv_event_get_current_target(e));
            if(v.active)v.act(int(intptr_t(lv_obj_get_user_data(o))));
        },LV_EVENT_CLICKED,this);
        if(name&&*name)lv_obj_center(label(b,name,0,0,w-8,color,font,true));
        return b;
    }
    void mic(lv_obj_t *parent,int x,int y,uint32_t color){
        shape(parent,x+6,y,9,15,color,5);
        auto *arc=shape(parent,x+1,y+1,19,18,color,10);
        lv_obj_set_style_bg_opa(arc,LV_OPA_TRANSP,0);
        lv_obj_set_style_border_width(arc,2,0);lv_obj_set_style_border_color(arc,lv_color_hex(color),0);
        lv_obj_set_style_border_side(arc,LV_BORDER_SIDE_BOTTOM,0);
        shape(parent,x+9,y+17,3,4,color);shape(parent,x+5,y+20,11,2,color,1);
    }
    lv_obj_t *action(int x,int w,int id,const char *symbol,const char *name,uint32_t tone=White,uint32_t bg=Fog){
        auto *b=button(root,x,336,w,66,id,"",tone,bg);
        if(id==Record)mic(b,w/2-10,8,White);
        else{
            auto *im=label(b,symbol,0,8,w,tone,&lv_font_montserrat_20,true);
            lv_obj_set_style_text_opa(im,245,0);
        }
        label(b,name,0,36,w,tone,&hosino_chat_font_16,true);
        return b;
    }
    void mainAction(int action,const char *name){
        lift(button(root,23,337,434,64,action,name,White,Blue,&hosino_font_20),337,7);
    }
    void pairActions(int a,const char *first,int b,const char *last){
        button(root,22,337,161,63,a,first,Lilac);
        button(root,194,337,264,63,b,last,White,Blue,&hosino_font_18);
    }
    void header(const char *name){
        button(root,16,8,50,48,Back,LV_SYMBOL_LEFT,White,Fog,&lv_font_montserrat_18);
        label(root,name,81,20,249,White,&hosino_font_20);
        if(page==Page::Home||page==Page::Answer){
            auto *b=button(root,328,9,134,46,Switch,"",Lilac,0x202949);
            label(b,LV_SYMBOL_SHUFFLE,14,14,23,Lilac,&lv_font_montserrat_16,true);
            label(b,"切换会话",40,13,80,Lilac,&hosino_font_16,true);
        }else if(page==Page::Preview){
            auto *b=button(root,342,9,119,46,Again,"",Lilac);
            label(b,LV_SYMBOL_REFRESH,16,14,22,Lilac,&lv_font_montserrat_16,true);
            label(b,"重新录音",41,13,70,Lilac,&hosino_font_16,true);
        }else if(page==Page::History){
            if(!uncertain&&s&&s->history_next_before[0])button(root,242,9,110,46,Older,"更早消息",Lilac);
            button(root,361,9,100,46,Update,"刷新",Teal);
        }else{
            const bool ready=s&&s->authed;
            auto *tag=shape(root,342,13,118,38,ready?0x103333:0x1b2542,19);
            shape(tag,13,15,8,8,ready?Teal:Lilac,4);
            label(tag,ready?"设备对话":page==Page::Connect?"连接中":"未连接",27,10,82,
                  ready?Teal:Lilac,&hosino_font_16,true);
        }
    }
    void avatar(){
        bool listening=page==Page::Listen;
        auto *sky=shape(root,14,62,452,184,Night);
        // Small bounded accents keep the background static between gestures.
        for(int j=0;j<2;j++){
            auto *orbit=shape(sky,51+j*21,36+j*12,350-j*42,101-j*24,Night,55);
            lv_obj_set_style_bg_opa(orbit,0,0);lv_obj_set_style_border_width(orbit,1,0);
            lv_obj_set_style_border_color(orbit,lv_color_hex(listening?0x215152:0x273157),0);
        }
        auto *halo=shape(sky,116,0,220,186,listening?0x0f474b:0x222859,110);
        grad(halo,Night);
        auto *inner=shape(sky,129,13,194,171,listening?0x15575d:0x333b83,98);
        grad(inner,Night);
        sparkle(sky,96,55,7,0xa8b7fc);sparkle(sky,351,98,8,Teal);
        sparkle(sky,316,28,4,0xffdaa1);sparkle(sky,129,121,4,0x7d97fc);
        stars[0]=shape(sky,65,115,6,6,0x8aafff,3);stars[1]=shape(sky,381,61,7,7,0xd59aff,4);
        stars[2]=shape(sky,102,124,4,4,Teal,2);
        shape(sky,146,28,4,4,0x717ddb,2);shape(sky,318,134,4,4,0x8386c8,2);
        shape(sky,169,150,114,12,0x141d38,7);
        face=shape(sky,142,9,168,138,Night);
        lv_obj_set_style_bg_opa(face,LV_OPA_TRANSP,0);
        shape(face,81,8,6,26,0x94aaf5,3);
        orb=shape(face,75,0,18,18,listening?0xffa68b:0xa9fff0,9);
        grad(orb,listening?0xff576c:0x36cfc7);
        shape(face,79,3,6,5,White,3);
        for(int i=0;i<2;i++){
            auto *ear=shape(face,1+144*i,61,22,42,0x839efe,11);
            grad(ear,0x4754b2);shape(face,5+152*i,72,6,20,Teal,3);
        }
        auto *shell=shape(face,11,24,146,105,0xf0f7ff,44);grad(shell,0x90abf3);
        shape(face,17,27,134,91,0xf4f9ff,39);
        auto *visor=shape(face,23,36,122,78,0x1d284a,34);grad(visor,0x0b112a);
        shape(face,43,42,35,3,0x32446b,2);
        for(int i=0;i<2;i++){
            int x=51+53*i;
            eyes[i]=shape(face,x,59,13,24,0xb4fff8,7);grad(eyes[i],0x43dfd5);
            cheeks[i]=shape(face,37+80*i,86,13,5,0xfb9aaa,3);
        }
        mouth=shape(face,77,86,14,6,Teal,4);
        if(page==Page::Home){
            for(int i=0;i<2;++i){
                auto *wing=shape(sky,i?305:120,93,29,34,0xe4efff,14);
                grad(wing,0x779af1);shape(wing,6,7,16,7,0xf7fbff,4);
            }
        }
        if(listening||page==Page::Upload||page==Page::Prepare||page==Page::Wait||
           (page==Page::Speech&&audio.state==star_speech::State::Playing)){
            for(int i=0;i<19;i++){
                auto *o=shape(sky,134+10*i,161,5,6,listening?Teal:Lilac,3);wave[i]=o;
            }
        }
    }
    void animate(){
        if(!face||lv_tick_elaps(animated)<85)return;
        animated=lv_tick_get();
        const unsigned t=lv_tick_elaps(entered)/90;
        lv_obj_set_y(face,5+triangle(t,8));
        lv_obj_set_style_bg_opa(orb,174+triangle(t,8)*10,0);
        for(int i=0;i<3;i++)lv_obj_set_style_bg_opa(stars[i],77+16*triangle(t+i*4,11),0);
        bool blink=t%41==30||t%41==31;
        for(int i=0;i<2;++i){
            auto *eye=eyes[i];
            lv_obj_set_height(eye,blink?4:23);lv_obj_set_y(eye,blink?70:59);
            lv_obj_set_x(eye,51+53*i+(t%68>48?3:t%68>35?-3:0));
            lv_obj_set_style_bg_opa(cheeks[i],160+11*triangle(t,8),0);
        }
        bool live=page==Page::Listen;
        lv_obj_set_height(mouth,live||page==Page::Speech?4+triangle(t,4):5);
        // This is a recording-state animation. The ASR client exposes elapsed time, not PCM levels.
        if(wave[0])for(int i=0;i<19;i++){
            int h=4+(9-std::abs(i-9))*triangle(t*(live?2:1)+i*5,7)/3;
            lv_obj_set_pos(wave[i],134+10*i,165-h/2);lv_obj_set_height(wave[i],h);
        }
        if(clock&&s){
            int elapsed=std::min(150,int(s->voice_elapsed_ms/100));
            if(elapsed!=seconds){
                seconds=elapsed;
                lv_label_set_text_fmt(clock,"%d.%d / 15 s",elapsed/10,elapsed%10);
                lv_obj_set_width(progress,1+elapsed*229/150);
            }
        }
    }
    void title(const char *h,const char *sub,uint32_t tone=Dim){
        label(root,h,22,247,436,White,&hosino_font_20,true);
        auto *o=label(root,sub,26,281,428,tone,&hosino_chat_font_16,true);
        lv_obj_set_height(o,46);lv_label_set_long_mode(o,LV_LABEL_LONG_WRAP);
    }
    const Message *answer() const {
        if(!s||!s->history_available)return nullptr;
        for(int i=int(s->message_count)-1;i>=0;i--){
            const auto &m=s->messages[i];
            if(!strcmp(m.role,"assistant")&&m.text[0])return &m;
        }
        return nullptr;
    }
    void stopSpeech(){
        if(speech)star_speech::cancel(speech);
        speech=0;audio={};
    }
    void play(){
        if(!connected()||!reply[0]||speech)return;
        speech=star_speech::start(reply);
        if(speech)audio=star_speech::status(speech);
        else{
            audio.state=star_speech::State::Error;
            copy(audio.message,"朗读暂不可用，请检查电脑配对或稍后再试");
        }
        show(Page::Speech);
    }
    void speechView(){
        using SS=star_speech::State;
        const bool busy=audio.state==SS::Preparing||audio.state==SS::Playing;
        const char *what=audio.state==SS::Preparing?"正在生成语音":audio.state==SS::Playing?"正在朗读":
                         audio.state==SS::Done?"朗读完成":audio.state==SS::Stopped?"已停止朗读":"朗读暂不可用";
        char line[160]{};
        if(audio.state==SS::Playing&&audio.total>0)
            snprintf(line,sizeof(line),"第 %d / %d 段%s",audio.part,audio.total,audio.truncated?" · 只读前 240 字":"");
        else copy(line,audio.message[0]?audio.message:busy?"请保持电脑端开启":audio.state==SS::Error?"请检查电脑端的配对和朗读开关":"可返回查看本次回复");
        title(what,line,audio.state==SS::Error?Coral:Dim);
        mainAction(Back,busy?"停止朗读":"返回回复");
    }
    // Keep the uncommitted syllable separate from the draft. Moving the
    // insertion point never lets a candidate erase existing message text.
    void editNotice(const char *why=nullptr){
        if(!counter||!area)return;
        char text[44];
        if(why)copy(text,why);
        else if(composition)copy(text,syllable);
        else snprintf(text,sizeof(text),"%u / %u B",unsigned(strlen(lv_textarea_get_text(area))),unsigned(kCommandTextSize-1));
        lv_obj_set_style_text_color(counter,lv_color_hex(why?Coral:composition?Teal:Dim),0);
        lv_label_set_text(counter,text);
    }
    void suggestions(){
        const char *base[]={"，","。","？","！","、","：","；","…"};
        const char *ascii[]={",",".","?","!","@","_","-","/"};
        choices=nullptr;
        if(composition&&dict){
            for(const auto *p=dict;p->py;++p){
                if(!strcmp(p->py,syllable)){choices=p->py_mb;break;}
            }
        }
        size_t len=choices?strlen(choices)/3:0;
        if(candidatePage<0||size_t(candidatePage*6)>=len)candidatePage=0;
        for(int k=0;k<8;++k){
            auto &slot=picks[k];
            if(!composition)copy(slot,input==Chinese?base[k]:ascii[k]);
            else if(k==0)copy(slot,candidatePage?"<":" ");
            else if(k==7)copy(slot,size_t((candidatePage+1)*6)<len?">":" ");
            else{
                const size_t n=candidatePage*6+k-1;
                if(n<len){memcpy(slot,choices+n*3,3);slot[3]=0;}
                else copy(slot," ");
            }
            pickMap[k]=slot;
        }
        pickMap[8]="";
        lv_buttonmatrix_set_map(strip,pickMap);
        lv_buttonmatrix_set_button_ctrl_all(strip,LV_BUTTONMATRIX_CTRL_NO_REPEAT);
        lv_obj_invalidate(strip);editNotice();
        if(spaceText)lv_label_set_text(spaceText,composition&&choices?"选首字":"空格");
    }
    bool insert(const char *value){
        if(strlen(value)+strlen(lv_textarea_get_text(area))>=kCommandTextSize){
            editNotice("字数已满");return false;
        }
        lv_textarea_add_text(area,value);editNotice();return true;
    }
    void composeReset(){
        composition=0;candidatePage=0;syllable[0]=0;suggestions();
    }
    void keyPress(lv_obj_t *m){
        if(page!=Page::Editor||!area)return;
        const auto index=lv_buttonmatrix_get_selected_button(m);
        if(index==LV_BUTTONMATRIX_BUTTON_NONE)return;
        const auto *key=lv_buttonmatrix_get_button_text(m,index);
        if(!key||!*key)return;
        clearAt=0;
        if(m==strip){
            if(!composition){insert(key);return;}
            if(!strcmp(key," "))return;
            if(index==0||index==7){candidatePage+=index==0?-1:1;suggestions();return;}
            if(insert(key))composeReset();
            return;
        }
        if(!strcmp(key,LV_SYMBOL_BACKSPACE)){
            if(composition){syllable[--composition]=0;candidatePage=0;suggestions();}
            else{lv_textarea_delete_char(area);editNotice();}
            return;
        }
        if(!strcmp(key,LV_SYMBOL_LEFT)||!strcmp(key,LV_SYMBOL_RIGHT)){
            if(composition){editNotice("请先选字");return;}
            if(!strcmp(key,LV_SYMBOL_LEFT))lv_textarea_cursor_left(area);
            else lv_textarea_cursor_right(area);
            return;
        }
        if(input==Chinese&&key[0]>='a'&&key[0]<='z'&&!key[1]){
            if(composition>=7){editNotice("请先选字");return;}
            syllable[composition++]=*key;syllable[composition]=0;
            candidatePage=0;suggestions();return;
        }
        if(composition){
            if(!strcmp(key," ")&&choices&&strcmp(picks[1]," ")){
                if(insert(picks[1]))composeReset();
            }else editNotice("请先选字");
            return;
        }
        insert(!strcmp(key,LV_SYMBOL_NEW_LINE)?"\n":key);
    }
    void setKeys(int mode){
        static const char *const small[]={
            "q","w","e","r","t","y","u","i","o","p","\n",
            "a","s","d","f","g","h","j","k","l",LV_SYMBOL_BACKSPACE,"\n",
            "z","x","c","v","b","n","m",",",".","\n",
            LV_SYMBOL_LEFT," ",LV_SYMBOL_RIGHT,LV_SYMBOL_NEW_LINE,""};
        static const char *const caps[]={
            "Q","W","E","R","T","Y","U","I","O","P","\n",
            "A","S","D","F","G","H","J","K","L",LV_SYMBOL_BACKSPACE,"\n",
            "Z","X","C","V","B","N","M",",",".","\n",
            LV_SYMBOL_LEFT," ",LV_SYMBOL_RIGHT,LV_SYMBOL_NEW_LINE,""};
        static const char *const digits[]={
            "1","2","3","4","5","\n","6","7","8","9","0","\n",
            "+","-","*","/","=",":",LV_SYMBOL_BACKSPACE,"\n",
            LV_SYMBOL_LEFT," ",LV_SYMBOL_RIGHT,LV_SYMBOL_NEW_LINE,""};
        input=mode;
        for(int i=0;i<4;i++){
            const bool activeMode=i+Chinese==mode;
            lv_obj_set_style_bg_color(switches[i],lv_color_hex(activeMode?0x3159bd:Fog),0);
        }
        lv_buttonmatrix_set_map(kbd,mode==Upper?caps:mode==Number?digits:small);
        lv_buttonmatrix_set_button_ctrl_all(kbd,LV_BUTTONMATRIX_CTRL_NO_REPEAT);
        lv_buttonmatrix_clear_button_ctrl(kbd,mode==Number?16:19,LV_BUTTONMATRIX_CTRL_NO_REPEAT);
        lv_buttonmatrix_set_button_width(kbd,mode==Number?18:30,3);
        composeReset();
    }
    lv_obj_t *matrix(int y,int h,bool keys){
        auto *m=lv_buttonmatrix_create(root);
        lv_obj_set_pos(m,12,y);lv_obj_set_size(m,456,h);
        lv_obj_remove_flag(m,LV_OBJ_FLAG_CLICK_FOCUSABLE);
        lv_obj_set_style_pad_all(m,0,0);lv_obj_set_style_pad_gap(m,4,0);
        lv_obj_set_style_bg_opa(m,LV_OPA_TRANSP,0);lv_obj_set_style_border_width(m,0,0);
        lv_obj_set_style_bg_color(m,lv_color_hex(keys?0x242f4a:0x162941),LV_PART_ITEMS);
        lv_obj_set_style_radius(m,10,LV_PART_ITEMS);
        lv_obj_set_style_text_font(m,keys?&lv_font_montserrat_20:&hosino_chat_font_16,LV_PART_ITEMS);
        lv_obj_set_style_text_color(m,lv_color_hex(keys?White:Teal),LV_PART_ITEMS);
        lv_obj_set_style_bg_color(m,lv_color_hex(Blue),static_cast<lv_style_selector_t>(LV_PART_ITEMS)|LV_STATE_PRESSED);
        lv_obj_add_event_cb(m,[](lv_event_t *ev){
            auto *v=static_cast<View *>(lv_event_get_user_data(ev));
            if(v->active)v->keyPress(static_cast<lv_obj_t *>(lv_event_get_current_target(ev)));
        },LV_EVENT_VALUE_CHANGED,this);
        return m;
    }
    void editor(){
        button(root,14,6,74,45,Back,"取消",Dim);
        label(root,"编辑草稿",100,19,103,White,&hosino_font_18);
        counter=label(root,"",199,19,159,Dim,&hosino_chat_font_16,true);
        button(root,365,6,100,45,Save,"完成",White,Blue);
        area=lv_textarea_create(root);
        lv_obj_set_pos(area,13,59);lv_obj_set_size(area,454,75);
        lv_obj_set_style_text_font(area,&hosino_chat_font_16,0);
        lv_obj_set_style_text_font(area,&hosino_chat_font_16,LV_PART_TEXTAREA_PLACEHOLDER);
        lv_obj_set_style_text_color(area,lv_color_hex(White),0);
        lv_obj_set_style_text_color(area,lv_color_hex(Dim),LV_PART_TEXTAREA_PLACEHOLDER);
        lv_obj_set_style_bg_color(area,lv_color_hex(0x19243d),0);
        lv_obj_set_style_border_color(area,lv_color_hex(0x415f92),0);
        lv_obj_set_style_radius(area,14,0);lv_obj_set_style_pad_all(area,9,0);
        lv_obj_set_style_border_width(area,1,0);lv_obj_set_style_text_line_space(area,4,0);
        lv_obj_set_style_border_width(area,2,LV_PART_CURSOR);
        lv_obj_set_style_border_side(area,LV_BORDER_SIDE_LEFT,LV_PART_CURSOR);
        lv_obj_set_style_border_color(area,lv_color_hex(Teal),LV_PART_CURSOR);
        lv_textarea_set_placeholder_text(area,"输入问题，完成后先预览");
        lv_textarea_set_cursor_click_pos(area,true);
        lv_textarea_set_text(area,draft);
        lv_textarea_set_cursor_pos(area,LV_TEXTAREA_CURSOR_LAST);lv_obj_add_state(area,LV_STATE_FOCUSED);
        const char *names[]={"拼音","abc","ABC","123"};
        for(int i=0;i<4;++i)switches[i]=button(root,12+i*92,141,86,39,Chinese+i,names[i]);
        button(root,380,141,87,39,Clear,"清空",Coral);
        strip=matrix(186,39,false);kbd=matrix(230,181,true);
#if LV_USE_IME_PINYIN && LV_IME_PINYIN_USE_DEFAULT_DICT
        // Use LVGL's compiled dictionary; only this app owns the composition
        // buffer, so the cursor and uncommitted pinyin cannot diverge.
        if(!dict){
            auto *ime=lv_ime_pinyin_create(root);
            if(ime){dict=lv_ime_pinyin_get_dict(ime);lv_obj_delete(ime);}
        }
#endif
        spaceText=label(root,"空格",103,380,196,0xc8d4f3,&hosino_font_16,true);
        clearAt=0;setKeys(dict?input:Lower);
    }
    void editorAction(int a){
        if(a==Save){
            if(composition){editNotice("请先选字");return;}
            const char *value=lv_textarea_get_text(area);
            if(!readable(value)){editNotice("请输入文字");return;}
            if(strlen(value)>=sizeof(draft)){editNotice("字数已满");return;}
            if(strcmp(draft,value)){
                copy(backup,draft);copy(draft,value);
            }
            show(Page::Preview);return;
        }
        if(a==Clear){
            if(clearAt&&lv_tick_elaps(clearAt)<1600){
                lv_textarea_set_text(area,"");composeReset();clearAt=0;
            }else{clearAt=lv_tick_get();editNotice("再点一次清空");}
            return;
        }
        if(a>=Chinese&&a<=Number){
            clearAt=0;
            if(composition){editNotice("请先选字");return;}
            if(a==Chinese&&!dict){editNotice("拼音不可用");return;}
            setKeys(a);
        }
    }
    int message(lv_obj_t *p,int y,const char *body,bool self,bool cut=false){
        hosino_chat_format_display(formatted,sizeof(formatted),body);
        auto *box=shape(p,self?27:0,y,406,100,self?0x242f60:0x14263a,19);
        auto *badge=shape(box,14,10,23,23,self?0x3c5589:0x174446,12);
        if(self)label(badge,LV_SYMBOL_EDIT,0,5,23,Lilac,&lv_font_montserrat_12,true);
        else{
            shape(badge,4,6,15,11,0x6fe7dc,5);
            shape(badge,7,9,3,5,0x193054,2);shape(badge,13,9,3,5,0x193054,2);
            shape(badge,10,3,3,4,0x6fe7dc,2);
        }
        label(box,self?"我":cut?"星野 · 部分内容":"星野",45,12,324,self?Lilac:Teal);
        auto *line=label(box,formatted,16,39,373);
        lv_obj_set_style_text_line_space(line,5,0);
        lv_label_set_long_mode(line,LV_LABEL_LONG_WRAP);lv_obj_set_height(line,LV_SIZE_CONTENT);
        lv_obj_update_layout(line);
        int height=lv_obj_get_height(line)+55;
        lv_obj_set_height(box,height);
        return y+height+9;
    }
    void history(){
        historyList=scrollPanel(root,66,254);
        int y=0;
        const bool hasEarlier=!uncertain&&s->history_next_before[0];
        if(hasEarlier){
            button(historyList,114,1,206,42,Older,"加载更早对话",Lilac);
            y=52;
        }
        for(unsigned i=0;i<s->message_count&&i<kMessageCount;++i){
            const auto &m=s->messages[i];
            const bool self=!strcmp(m.role,"user");
            if(!self&&strcmp(m.role,"assistant"))continue;
            if(m.text[0])y=message(historyList,y,m.text,self,m.truncated);
        }
        if(!y)label(historyList,"暂无对话",0,88,440,Dim,&hosino_font_20,true);
        lv_obj_update_layout(historyList);
        const int bottom=std::max(0,int(lv_obj_get_scroll_bottom(historyList)));
        int position=bottom;
        if(showOlder){
            // Align near the prior first message and show a full earlier bubble.
            position=std::clamp(y-oldHeight-132,0,bottom);
        }
        showOlder=false;
        lv_obj_scroll_to_y(historyList,position,LV_ANIM_OFF);
        oldHeight=y;
        if(uncertain)pairActions(Update,"刷新",Confirm,"已核对，不重发");
        else{
            action(18,128,Latest,LV_SYMBOL_DOWN,"回到最新",Lilac);
            action(155,129,Type,LV_SYMBOL_KEYBOARD,"文字追问",Teal);
            action(293,169,Record,LV_SYMBOL_AUDIO,"继续录音",White,Blue);
        }
    }
    void preview(){
        auto *tag=shape(root,21,70,440,35,0x121f35,14);
        shape(tag,14,13,8,8,Teal,4);
        label(tag,"仅发给星野",32,8,99,Teal);
        label(tag,s->selected_name,133,8,215,Dim);
        unsigned chars=0;for(const unsigned char *p=reinterpret_cast<const unsigned char *>(draft);*p;p++)if((*p&0xc0)!=0x80)++chars;
        char count[18];snprintf(count,sizeof(count),"%u 字",chars);
        label(tag,count,349,8,80,Dim,&hosino_chat_font_16,true);
        auto *list=scrollPanel(root,115,151);
        hosino_chat_format_display(formatted,sizeof(formatted),draft);
        auto *box=shape(list,2,0,433,150,0x1c2946,17);
        auto *line=label(box,formatted,17,15,398);
        lv_label_set_long_mode(line,LV_LABEL_LONG_WRAP);lv_obj_set_height(line,LV_SIZE_CONTENT);
        lv_obj_set_style_text_line_space(line,6,0);
        lv_obj_update_layout(line);
        lv_obj_set_height(box,std::max(128,int(lv_obj_get_height(line))+32));
        auto *bar=shape(root,20,272,440,48,Night);
        button(bar,0,0,210,47,Append,"接着说",Teal,0x103437);
        if(backup[0])button(bar,220,0,220,47,Revert,"还原上一版",Lilac);
        else label(bar,"续录会加在草稿末尾",218,14,220,Dim,&hosino_chat_font_16,true);
        action(18,121,Discard,LV_SYMBOL_TRASH,"放弃草稿",Coral);
        action(148,130,Edit,LV_SYMBOL_EDIT,"编辑文字",Teal);
        action(287,175,Send,LV_SYMBOL_UPLOAD,"确认发送",White,Blue);
        lift(bar,272,6);
    }
    void respond(){
        auto *list=scrollPanel(root,68,254);
        int y=0;
        if(*question){
            auto *quoted=shape(list,3,y,429,43,0x1c2848,15);
            shape(quoted,12,10,3,23,Lilac,2);
            hosino_chat_format_display(formatted,sizeof(formatted),question);
            label(quoted,formatted,25,12,390,0xc6d3f8);
            y=53;
        }
        if(*reply){
            y=message(list,y,reply,false,replyCut);
            const char *follow[]={"简短总结","举个例子","再详细些"};
            for(int i=0;i<3;i++){
                auto *chip=button(list,3+144*i,y+5,136,45,Brief+i,follow[i],i==1?Teal:Lilac,
                                  i==1?0x103238:0x1b2746);
                lv_obj_set_style_border_color(chip,lv_color_hex(i==1?0x21554d:0x303f63),0);
                lv_obj_set_style_border_width(chip,1,0);
            }
        }
        else label(list,"请到最近对话查看",0,90,434,Dim,&hosino_font_16,true);
        action(17,83,History,LV_SYMBOL_LIST,"对话",Lilac);
        action(108,81,Type,LV_SYMBOL_KEYBOARD,"打字",Lilac);
        if(*reply)action(197,123,Read,LV_SYMBOL_VOLUME_MAX,"电脑朗读",Teal);
        action(328,135,Record,LV_SYMBOL_AUDIO,"继续录音",White,Blue);
    }
    void sessions(){
        auto *list=scrollPanel(root,66,249);
        int y=0;
        wipe(entries,sizeof(entries));
        for(unsigned i=0;i<s->session_count&&i<kSessionCount;i++){
            const auto &entry=s->sessions[i];
            if(!deviceChat(entry.key,entry.channel))continue;
            copy(entries[i].key,entry.key);copy(entries[i].name,entry.name);
            auto *k=button(list,2,y,431,57,Choose+i,"");
            shape(k,20,25,8,8,!strcmp(key,entry.key)?Teal:Lilac,4);
            label(k,entry.name,41,17,336);
            label(k,LV_SYMBOL_RIGHT,381,19,34,Dim,&lv_font_montserrat_16,true);
            y+=64;
        }
        if(!y)label(list,"本页没有设备会话",0,88,438,Dim,&hosino_font_18,true);
        if(offset)button(root,20,337,113,62,Prev,"上一页");
        if(s->sessions_have_more)button(root,347,337,113,62,Next,"下一页");
        button(root,143,337,194,62,NewChat,"新建会话",White,Blue,&hosino_font_18);
    }
    void show(Page next){
        if(!active)return;
        page=next;entered=lv_tick_get();
        lv_obj_clean(root);face=clock=progress=mouth=nullptr;
        area=kbd=counter=strip=historyList=spaceText=nullptr;
        clearAt=0;
        if(page==Page::Editor){editor();return;}
        for(auto &o:wave)o=nullptr;
        seconds=-1;
        const char *name=page==Page::History?"最近对话":page==Page::Pick?"设备会话":
                         page==Page::SpeechConsent||page==Page::Speech?"电脑朗读":
                         page==Page::Preview?"语音草稿":page==Page::Answer?"星野的回复":"星野语音";
        header(name);
        switch(page){
        case Page::Pick:sessions();return;
        case Page::History:history();return;
        case Page::Preview:preview();return;
        case Page::Answer:respond();return;
        case Page::SpeechConsent:{
            label(root,"仅将本条回复发送到已配对的电脑",25,78,425,Teal);
            label(root,"电脑离线合成，手表播放。最长朗读前 240 字。",25,107,435,Dim);
            auto *list=scrollPanel(root,144,168);
            message(list,0,reply,false,replyCut);
            pairActions(Back,"取消",Agree,"同意并朗读");return;
        }
        default:break;
        }
        avatar();
        switch(page){
        case Page::Speech:speechView();break;
        case Page::Connect:title("正在连接星野","正在恢复控制台登录");break;
        case Page::Login:title("先连接星野控制台","请在控制台配对设备，或登录时勾选记住登录");mainAction(Retry,"重新连接");break;
        case Page::Welcome:title("你好，我是星野","使用独立的设备会话，确认后才会发送");pairActions(Switch,"选择会话",NewChat,"新建语音会话");break;
        case Page::Loading:title("正在打开会话","只使用设备会话");break;
        case Page::Home:{
            label(root,"你好，我是星野",18,247,444,White,&hosino_font_20,true);
            auto *tag=shape(root,92,281,296,34,0x14253c,17);
            shape(tag,18,13,7,7,Teal,4);
            label(tag,s->selected_name,34,7,240,0xbbd7fa,&hosino_chat_font_16,true);
            action(18,107,History,LV_SYMBOL_LIST,"最近对话",Lilac);
            action(134,100,Type,LV_SYMBOL_KEYBOARD,"打字",Teal);
            auto *go=button(root,243,336,219,66,Record,"",White,Blue);
            mic(go,34,21,White);
            label(go,"点击录音",57,22,133,White,&hosino_font_20,true);
            lift(go,336);
            break;
        }
        case Page::Prepare:title("正在开启麦克风","录音最长 15 秒，结束后转文字");mainAction(Cancel,"取消");break;
        case Page::Listen:{
            label(root,"我在听",18,247,444,White,&hosino_font_20,true);
            clock=label(root,"0.0 / 15 s",35,278,410,Teal,&lv_font_montserrat_16,true);
            auto *track=shape(root,125,307,230,5,0x253757,3);
            progress=shape(track,0,0,1,5,Teal,3);
            pairActions(Cancel,"取消",Finish,"结束并识别");break;
        }
        case Page::Upload:title("正在转成文字","识别结果会先填入草稿");mainAction(Cancel,"取消");break;
        case Page::Cancel:title("正在取消","已停止接收本次识别结果");break;
        case Page::Sending:title("正在发送","只发给星野，不转发到其他渠道");break;
        case Page::Wait:title("正在等待回复","已发送，可在最近对话中查看回复");pairActions(History,"最近对话",Update,"查询回复");break;
        case Page::Uncertain:title("请核对发送结果","可能已送达，请核对最近对话，不会自动重发",Coral);mainAction(History,"查看最近对话");break;
        case Page::Error:title("操作未完成",reason,Coral);
            if(connected()&&draft[0])pairActions(Discard,"放弃草稿",Back,"查看草稿");
            else if(connected())pairActions(History,"最近对话",Back,"返回");
            else mainAction(Retry,"重新连接");
            break;
        default:break;
        }
        animate();
    }
    void fail(const char *why){
        copy(reason,why&&*why?why:"请检查网络后重试");show(Page::Error);
    }
    void stop(){
        stopSpeech();
        if(client){client->stopVoice(true);client->setForeground(false);client->release();client=nullptr;}
        if(s){Client::freeSnapshot(s);s=nullptr;}
        wipe(&command,sizeof(command));wipe(draft,sizeof(draft));wipe(formatted,sizeof(formatted));
        wipe(previousText,sizeof(previousText));wipe(previousId,sizeof(previousId));wipe(reply,sizeof(reply));
        wipe(backup,sizeof(backup));wipe(question,sizeof(question));wipe(syllable,sizeof(syllable));
        composition=0;clearAt=0;append=showOlder=false;recordFrom=Page::Home;
        wipe(key,sizeof(key));wipe(entries,sizeof(entries));wipe(reason,sizeof(reason));
        uncertain=false;pending=0;ending=false;offset=0;
    }
    void begin(){
        stop();
        s=Client::allocSnapshot();if(s)client=Client::create();
        if(!client){fail("内存不足，请关闭其他应用");return;}
        client->setForeground(true);show(Page::Connect);
    }
    bool submit(Cmd type,unsigned entry=0){
        if(!client||!s||pending||!s->authed)return false;
        command.~Command();new(&command) Command;
        command.type=type;command.request_id=++serial;
        if(!command.request_id)command.request_id=++serial;
        if(type==Cmd::SelectSession){
            if(entry>=kSessionCount||!deviceChat(entries[entry].key,"dashboard"))return false;
            copy(command.session_key,entries[entry].key);
            copy(command.label,entries[entry].name);copy(command.channel,"dashboard");
        }else if(type==Cmd::CreateSession)copy(command.text,"星野语音");
        else if(type==Cmd::RefreshSessions){
            command.offset=offset;
            if(page==Page::Connect)copy(command.text,"星野语音");
        }else{
            if(!connected())return false;
            copy(command.session_key,key);
            if(type==Cmd::LoadOlderHistory){
                if(!s->history_next_before[0])return false;
                copy(command.text,s->history_next_before);
            }
            if(type==Cmd::TranscribeMic)voiceRevision=s->voice_result_revision;
            if(type==Cmd::Send){
                if(!readable(draft)||s->send_uncertain||uncertain)return false;
                copy(command.text,draft);command.deliver=false;
                const auto *last=answer();
                copy(previousId,last?last->id:"");copy(previousText,last?last->text:"");
                priorCount=s->message_count;historyRevision=s->history_content_revision;
            }else if(type==Cmd::ResolveUncertain)command.confirm=true;
        }
        auto result=client->submit(command);
        if(result!=ESP_OK){wipe(&command,sizeof(command));fail("操作暂不可用，请稍后重试");return false;}
        operation=type;pending=command.request_id;issued=lv_tick_get();
        wipe(&command,sizeof(command));return true;
    }
    void choose(unsigned pos){
        if(submit(Cmd::SelectSession,pos))show(Page::Loading);
    }
    void list(unsigned start){
        offset=start;
        if(submit(Cmd::RefreshSessions))show(Page::Loading);
    }
    void cancel(){
        if(!client)return;
        client->stopVoice(true);ending=true;show(Page::Cancel);
    }
    void discard(){
        wipe(draft,sizeof(draft));wipe(backup,sizeof(backup));
        append=false;show(Page::Home);
    }
    void act(int a){
        if(!active)return;
        if(a==Back){
            if(page==Page::Speech||page==Page::SpeechConsent){stopSpeech();show(Page::Answer);return;}
            if(recording()){cancel();return;}
            if(page==Page::Editor){wipe(syllable,sizeof(syllable));composition=0;show(previous);return;}
            if(page==Page::Preview){discard();return;}
            if(page==Page::History){show(uncertain?Page::Uncertain:afterHistory);return;}
            if(page==Page::Pick){show(connected()?Page::Home:Page::Welcome);return;}
            if(page==Page::Answer||page==Page::Wait){show(Page::Home);return;}
            if(page==Page::Error&&connected()){show(*draft?Page::Preview:Page::Home);return;}
            app->notifyCoreClosed();return;
        }
        if(a==Retry&&(page==Page::Login||page==Page::Error)){begin();return;}
        if(!client||!s)return;
        if(page==Page::Editor){editorAction(a);return;}
        if(page==Page::SpeechConsent){
            if(a==Agree&&lv_tick_elaps(entered)>=380)play();
            return;
        }
        if(page==Page::Speech)return;
        if(a==Read&&page==Page::Answer&&connected()&&*reply){show(Page::SpeechConsent);return;}
        if(a==Cancel&&recording()){cancel();return;}
        if(a==Finish&&page==Page::Listen&&!ending){
            ending=true;client->stopVoice(false);show(Page::Upload);return;
        }
        if(pending)return;
        if(uncertain&&a!=History&&a!=Confirm&&a!=Update)return;
        if(page==Page::Answer&&a>=Brief&&a<=Detail&&connected()&&*reply){
            copy(draft,suggestionsText[a-Brief]);
            wipe(backup,sizeof(backup));show(Page::Preview);return;
        }
        if(a==Type&&(page==Page::Home||page==Page::Answer||page==Page::History)){
            wipe(draft,sizeof(draft));wipe(backup,sizeof(backup));
            previous=page;show(Page::Editor);return;
        }
        if(a==Edit&&page==Page::Preview){previous=page;show(Page::Editor);return;}
        if(a==Revert&&page==Page::Preview&&backup[0]){
            copy(draft,backup);wipe(backup,sizeof(backup));show(Page::Preview);return;
        }
        if(a==Older&&page==Page::History&&historyList&&s->history_next_before[0]){
            submit(Cmd::LoadOlderHistory);return;
        }
        if(a==Latest&&page==Page::History){submit(Cmd::RefreshHistory);return;}
        if(a==NewChat&&(page==Page::Welcome||page==Page::Pick)){
            if(submit(Cmd::CreateSession))show(Page::Loading);
        }else if(a==Switch&&(page==Page::Home||page==Page::Welcome||page==Page::Answer)){stopSpeech();list(0);}
        else if(a==Prev&&page==Page::Pick&&offset)list(offset-kSessionCount);
        else if(a==Next&&page==Page::Pick&&s->sessions_have_more)list(offset+kSessionCount);
        else if(a>=Choose&&page==Page::Pick)choose(unsigned(a-Choose));
        else if(a==History&&connected()){
            afterHistory=page==Page::Wait?Page::Wait:page==Page::Answer?Page::Answer:Page::Home;
            if(submit(Cmd::RefreshHistory))show(Page::History);
        }else if(a==Update&&(page==Page::Wait||page==Page::History))submit(Cmd::RefreshHistory);
        else if(a==Confirm&&page==Page::History&&uncertain)submit(Cmd::ResolveUncertain);
        else if((a==Record&&(page==Page::Home||page==Page::Answer||page==Page::History))||
                ((a==Again||a==Append)&&page==Page::Preview)){
            recordFrom=page;append=a==Append;
            if(submit(Cmd::TranscribeMic)){ending=false;show(Page::Prepare);}
        }else if(a==Discard&&(page==Page::Preview||page==Page::Error)){
            discard();
        }else if(a==Send&&page==Page::Preview&&lv_tick_elaps(entered)>=380){
            if(submit(Cmd::Send))show(Page::Sending);
        }
    }
    bool newAnswer() const {
        if(!s||s->history_content_revision==historyRevision)return false;
        const auto *last=answer();if(!last)return false;
        // A response to this question can only follow its user message.
        // Re-reading an old assistant answer never counts as completion.
        if(last->id[0]&&previousId[0]&&!strcmp(last->id,previousId))return false;
        if((!last->id[0]||!previousId[0])&&s->message_count<=priorCount&&!strcmp(last->text,previousText))return false;
        int pos=int(last-s->messages);
        for(int i=pos+1;i<s->message_count;i++)if(!strcmp(s->messages[i].role,"user"))return false;
        return true;
    }
    void showAnswer(){
        const auto *a=answer();
        if(!a||!connected())return;
        copy(reply,a->text);replyCut=a->truncated;
        show(Page::Answer);
    }
    void complete(){
        uint32_t id=pending;pending=0;
        const auto err=s->completed_request_error;
        const auto *why=s->completed_request_status;
        if(!s->authed){stop();show(Page::Login);return;}
        if(operation==Cmd::RefreshSessions){
            if(err!=ESP_OK||!s->sessions_available){fail(why);return;}
            if(page==Page::Connect){
                for(unsigned i=0;i<s->session_count&&i<kSessionCount;i++){
                    const auto &entry=s->sessions[i];
                    if(!strcmp(entry.name,"星野语音")&&deviceChat(entry.key,entry.channel)){
                        copy(entries[0].key,entry.key);copy(entries[0].name,entry.name);choose(0);return;
                    }
                }
                show(Page::Welcome);
            }else show(Page::Pick);
            return;
        }
        if(operation==Cmd::SelectSession||operation==Cmd::CreateSession){
            if(!s->selected||!deviceChat(s->selected_key,s->selected_channel)||
               !s->history_available||!s->send_available){
                wipe(key,sizeof(key));
                fail(err==ESP_OK?"请选择星野设备会话":why);return;
            }
            copy(key,s->selected_key);uncertain=s->send_uncertain;
            wipe(reply,sizeof(reply));wipe(question,sizeof(question));wipe(backup,sizeof(backup));wipe(draft,sizeof(draft));
            show(uncertain?Page::Uncertain:Page::Home);return;
        }
        if(!connected()){stop();fail("设备会话已变更，请重新连接");return;}
        if(operation==Cmd::TranscribeMic){
            if(page==Page::Cancel||s->voice_state==VoiceState::Cancelled){show(recordFrom);return;}
            if(err!=ESP_OK||s->voice_state!=VoiceState::Ready||!s->voice_text[0]||
               !s->voice_result_revision||s->voice_result_revision==voiceRevision||
               strcmp(key,s->voice_session_key)){
                fail(err==ESP_OK?"未收到本次识别结果，请重试":why);return;
            }
            if(!readable(s->voice_text)){fail("没有识别到文字，请重试");return;}
            const size_t used=append?strlen(draft):0;
            if(used+strlen(s->voice_text)+(used?1:0)>=sizeof(draft)){fail("补充后超出长度，原草稿已保留");return;}
            copy(backup,draft);
            if(used){draft[used]='\n';memcpy(draft+used+1,s->voice_text,strlen(s->voice_text)+1);}
            else copy(draft,s->voice_text);
            show(Page::Preview);return;
        }
        if(operation==Cmd::Send){
            if(s->accepted_send_request_id==id&&!strcmp(s->send_result_key,key)){
                copy(question,draft);wipe(draft,sizeof(draft));wipe(backup,sizeof(backup));show(Page::Wait);
            }else if(s->send_uncertain){
                wipe(draft,sizeof(draft));wipe(backup,sizeof(backup));uncertain=true;show(Page::Uncertain);
            }else fail(why);
            return;
        }
        if(operation==Cmd::ResolveUncertain){
            uncertain=s->send_uncertain;
            if(!uncertain&&err==ESP_OK)show(Page::Home);
            else show(Page::Uncertain);
            return;
        }
        if(operation==Cmd::LoadOlderHistory){
            if(page==Page::History){
                if(err!=ESP_OK){fail(why);return;}
                showOlder=true;show(Page::History);
            }
            return;
        }
        if(operation==Cmd::RefreshHistory){
            if(page==Page::History){
                if(err!=ESP_OK&&!s->history_available){fail(why);return;}
                show(Page::History);
            }else if(page==Page::Wait&&newAnswer())showAnswer();
        }
    }
    void sync(){
        if(!client||!s||!client->copySnapshot(*s))return;
        if(page!=Page::Connect&&page!=Page::Login&&page!=Page::Error&&!s->authed){
            stop();show(Page::Login);return;
        }
        if(pending&&pending==s->completed_request_id){complete();return;}
        const uint32_t elapsed=lv_tick_elaps(entered);
        if(page==Page::Connect&&!pending){
            if(s->authed){submit(Cmd::RefreshSessions);return;}
            if(s->auth_known&&!s->busy&&!s->device_credential_busy&&!s->remember_busy&&
               s->pairing_state!=PairState::Activating&&s->pairing_state!=PairState::Verifying){
                stop();show(Page::Login);return;
            }
            if(elapsed>25000){stop();fail("控制台连接超时，请检查网络");}
            return;
        }
        if((page==Page::Home||page==Page::Prepare||page==Page::Listen||page==Page::Upload||
            page==Page::Preview||page==Page::Editor||page==Page::Sending||page==Page::History||page==Page::Wait||
            page==Page::Answer||page==Page::SpeechConsent||page==Page::Speech)&&!connected()){
            stop();fail("设备会话已变更，请重新连接");return;
        }
        if(pending&&lv_tick_elaps(issued)>100000){
            bool write=operation==Cmd::Send||operation==Cmd::CreateSession;
            stop();fail(write?"请在控制台核对结果，不会自动重试":"等待超时，请检查网络");return;
        }
        if(page==Page::Cancel&&!s->busy){
            pending=0;show(recordFrom);return;
        }
        if(recording()&&!ending&&!strcmp(s->voice_session_key,key)){
            if(s->voice_state==VoiceState::Recording&&page!=Page::Listen)show(Page::Listen);
            if(s->voice_state==VoiceState::Uploading&&page!=Page::Upload)show(Page::Upload);
        }
        if(page==Page::Wait&&!pending&&newAnswer())showAnswer();
        if(page==Page::Speech&&speech){
            auto latest=star_speech::status(speech);
            if(latest.state!=audio.state||latest.part!=audio.part||latest.total!=audio.total||
               latest.truncated!=audio.truncated||strcmp(latest.message,audio.message)){
                audio=latest;show(Page::Speech);
            }
        }
    }
    void poll(){
        if(!active)return;
        if(keys){
            hosino_buttons_poll(lv_tick_get());
            hosino_button_event_t k;
            while(hosino_buttons_take_event(&k)){
                if(k.button==HOSINO_BUTTON_BOOT){act(Back);return;}
                if(k.button==HOSINO_BUTTON_USER){
                    if(page==Page::Listen)act(Finish);
                    else if(page==Page::Home||page==Page::Answer)act(Record);
                }
                if(k.button==HOSINO_BUTTON_POWER&&(page==Page::Home||page==Page::Answer||page==Page::Wait))act(History);
                if(!active)return;
            }
        }
        if(page==Page::Editor&&clearAt&&lv_tick_elaps(clearAt)>1600){clearAt=0;editNotice();}
        if(lv_tick_elaps(tick)>=80){tick=lv_tick_get();sync();}
        animate();
    }
};
StarVoice::StarVoice():App("星野语音",icon(),true,true,false){}
StarVoice *StarVoice::requestInstance(){static auto *p=new(std::nothrow) StarVoice;return p;}
StarVoice::~StarVoice(){close();}
bool StarVoice::run(){
    if(ui)return resume();
    auto *p=heap_caps_calloc(1,sizeof(View),Ram);if(!p)return false;
    ui=new(p)View;ui->app=this;ui->root=lv_screen_active();
    lv_obj_remove_style_all(ui->root);lv_obj_remove_flag(ui->root,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(ui->root,lv_color_hex(Night),0);
    lv_obj_set_style_bg_opa(ui->root,LV_OPA_COVER,0);
    ui->timer=lv_timer_create([](lv_timer_t *t){
        static_cast<View *>(lv_timer_get_user_data(t))->poll();
    },20,ui);
    if(!ui->timer){close();return false;}
    ui->keys=hosino_buttons_init()==ESP_OK;
    return resume();
}
bool StarVoice::back(){if(ui&&ui->active)ui->act(Back);return true;}
bool StarVoice::pause(){
    if(ui&&ui->active){
        ui->active=false;if(ui->keys)hosino_buttons_set_active(false);
        lv_timer_pause(ui->timer);ui->stop();
        if(lv_obj_is_valid(ui->root))lv_obj_clean(ui->root);
    }
    return true;
}
bool StarVoice::resume(){
    if(!ui)return run();
    if(!ui->active){
        ui->active=true;if(ui->keys)hosino_buttons_set_active(true);
        lv_timer_resume(ui->timer);ui->begin();
    }
    return true;
}
bool StarVoice::close(){
    if(!ui)return true;
    pause();ui->~View();wipe(ui,sizeof(View));heap_caps_free(ui);ui=nullptr;return true;
}
bool StarVoice::deinit(){return close();}
bool StarVoice::cleanResource(){return close();}
} // namespace esp_brookesia::apps

