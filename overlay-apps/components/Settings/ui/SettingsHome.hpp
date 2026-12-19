// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "SettingsUI.hpp"
#include <cstring>

namespace esp_brookesia::apps::settings_ui::home {
#include "SettingsArtwork.inc"

template<size_t N> constexpr lv_image_dsc_t asset(const uint8_t (&data)[N], int w=40, int h=40)
{
    lv_image_dsc_t img{};
    img.header.magic=LV_IMAGE_HEADER_MAGIC;
    img.header.cf=LV_COLOR_FORMAT_RGB565A8;
    img.header.w=w;img.header.h=h;img.header.stride=2*w;
    img.data=data; img.data_size=N;
    return img;
}
static constexpr auto titleArt=asset(titlePixels,80,44);
struct Route {
    const char *label;
    const char *page;
    const char *keywords;
    lv_image_dsc_t icon;
};
static constexpr Route routes[]={
    {"我的设备","关于","GY GUANYU WDSB WODESHEBEI SHEBEI SB ABOUT DEVICE ESP32 S3 BANBEN BB XITONG XT XINXI GUANYUSHEBEI GYSB",asset(glyph0)},
    {"无线网络","无线网络","WXWL WUXIANWANGLUO WIFI WLAN WL WANGLUO LIANJIE LJ IP MAC XINHAO SULV SL MIMA MM",asset(glyph1)},
    {"蓝牙","蓝牙","LY LANYA BLE BLUETOOTH BT SAOMIAO SM",asset(glyph2)},
    {"显示","显示","XS XIANSHI LIANGDU LD PINGMU PM BRIGHTNESS DISPLAY SCREEN",asset(glyph3)},
    {"声音","声音","SY SHENGYIN YINLIANG YL JINGYIN JY VOLUME SOUND AUDIO",asset(glyph4)},
    {"电源","电源","DY DIANYUAN DIANCHI DC DIANLIANG DL CHONGDIAN CD WENDU WD POWER BATTERY",asset(glyph5)},
    {"存储","存储","CC CUNCHU KONGJIAN KJ NEICUN NC TF SD SDMMC NVS FLASH STORAGE DUXIE CESU CS RONGLIANG RL CUNCHUKONGJIAN CCKJ NEICUNKA NCK",asset(glyph6)}
};
static constexpr int routeCount=sizeof(routes)/sizeof(routes[0]);

inline lv_obj_t *block(lv_obj_t *parent,int x,int y,int w,int h,int radius,uint32_t rgb)
{
    auto *obj=lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_set_size(obj,w,h);lv_obj_set_pos(obj,x,y);
    lv_obj_remove_flag(obj,LV_OBJ_FLAG_SCROLLABLE|LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(obj,lv_color_hex(rgb),0);
    lv_obj_set_style_bg_opa(obj,LV_OPA_COVER,0);
    lv_obj_set_style_radius(obj,radius,0);
    return obj;
}
inline lv_obj_t *label(lv_obj_t *parent,const char *s,int x,int y,int w,
                       const lv_font_t *font=&hosino_font_18,uint32_t color=COLOR_PRIMARY_TEXT)
{
    auto *l=lv_label_create(parent);
    lv_obj_remove_flag(l,LV_OBJ_FLAG_CLICKABLE);
    lv_label_set_text(l,s);lv_label_set_long_mode(l,LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(l,font,0);lv_obj_set_style_text_color(l,lv_color_hex(color),0);
    lv_obj_set_size(l,w,font->line_height+2);lv_obj_set_pos(l,x,y);
    return l;
}
inline void action(lv_obj_t *b, lv_event_cb_t fn, void *owner)
{
    lv_obj_add_flag(b,LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(b,lv_color_hex(COLOR_SURFACE_PRESSED),LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(b,LV_OPA_COVER,LV_STATE_PRESSED);
    lv_obj_add_event_cb(b,fn,LV_EVENT_CLICKED,owner);
}
inline lv_obj_t *picture(lv_obj_t *parent,const lv_image_dsc_t &img,int x,int y)
{
    auto *im=lv_image_create(parent);
    lv_image_set_src(im,&img);lv_obj_set_pos(im,x,y);
    lv_obj_remove_flag(im,LV_OBJ_FLAG_CLICKABLE);
    return im;
}
inline lv_obj_t *scroller(lv_obj_t *p,int y,int height)
{
    auto *o=block(p,0,y,480,height,0,COLOR_BACKGROUND);
    lv_obj_add_flag(o,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE|LV_OBJ_FLAG_SCROLL_MOMENTUM|LV_OBJ_FLAG_SCROLL_ELASTIC);
    lv_obj_set_scroll_dir(o,LV_DIR_VER);
    lv_obj_set_scrollbar_mode(o,LV_SCROLLBAR_MODE_OFF);
    return o;
}
inline lv_obj_t *row(lv_obj_t *card,int i,int y,bool compact,lv_event_cb_t fn,void *owner)
{
    const auto &r=routes[i];
    const bool device=i==0&&!compact;
    int h=device?80:compact?57:66;
    auto *b=block(card,0,y,444,h,19,COLOR_SURFACE);
    lv_obj_set_style_bg_opa(b,LV_OPA_TRANSP,0);
    action(b,fn,owner);
    lv_obj_set_user_data(b,const_cast<char *>(r.page));
    picture(b,r.icon,16,(h-40)/2);
    label(b,r.label,72,device?13:(h-26)/2,168,&hosino_font_20);
    if(device)label(b,"星野   ESP32-S3",73,44,243,&hosino_font_16,0xb0b9d4);
    label(b,LV_SYMBOL_RIGHT,410,(h-20)/2,19,&lv_font_montserrat_16,0x888d9c);
    if(compact)return nullptr;
    auto *value=label(b,"",248,(h-22)/2,150,&hosino_font_16,COLOR_SECONDARY_TEXT);
    lv_obj_set_style_text_align(value,LV_TEXT_ALIGN_RIGHT,0);
    return value;
}
inline void changed(lv_obj_t *l,const char *s)
{
    if(l&&strcmp(lv_label_get_text(l),s))lv_label_set_text(l,s);
}
inline void search_icon(lv_obj_t *p)
{
    lv_obj_add_event_cb(p,[](lv_event_t *e){
        auto *obj=static_cast<lv_obj_t *>(lv_event_get_current_target(e));
        lv_area_t a;lv_obj_get_coords(obj,&a);
        const int x=a.x1+26,y=a.y1+23;
        lv_draw_arc_dsc_t ring;lv_draw_arc_dsc_init(&ring);
        ring.center.x=x;ring.center.y=y;ring.width=2;ring.radius=8;
        ring.color=lv_color_hex(0xa8acb8);ring.start_angle=0;ring.end_angle=360;
        lv_draw_arc(lv_event_get_layer(e),&ring);
        lv_draw_line_dsc_t handle;lv_draw_line_dsc_init(&handle);
        handle.width=2;handle.color=ring.color;handle.round_end=true;
        handle.p1.x=x+5;handle.p1.y=y+5;handle.p2.x=x+10;handle.p2.y=y+10;
        lv_draw_line(lv_event_get_layer(e),&handle);
    },LV_EVENT_DRAW_MAIN,nullptr);
}
inline void animate(lv_obj_t *o, int direction)
{
    lv_anim_t a;
    lv_anim_init(&a);lv_anim_set_var(&a,o);
    lv_anim_set_values(&a,direction>0?44:-29,0);lv_anim_set_duration(&a,190);
    lv_anim_set_path_cb(&a,lv_anim_path_ease_out);
    lv_anim_set_exec_cb(&a,[](void *target,int32_t x){
        lv_obj_set_style_translate_x(static_cast<lv_obj_t *>(target),x,0);
    });
    if(!lv_anim_start(&a))lv_obj_set_style_translate_x(o,0,0);
}
} // namespace esp_brookesia::apps::settings_ui::home
