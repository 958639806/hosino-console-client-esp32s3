// SPDX-License-Identifier: Apache-2.0
#include "BiliSmallScreen.hpp"
#include <algorithm>
#include <cstdlib>
#include "nvs.h"

namespace esp_brookesia::apps::bili {
namespace {
constexpr char Namespace[]="bili_watch", Key[]="small_screen";
constexpr uint8_t Version=1;

struct Preferences {
    uint8_t version=Version;
    BiliLanding landing=BiliLanding::Recommended;
    BiliTheme theme=BiliTheme::Night;
    std::array<BiliMenuItem,BiliSmallScreenPrefs::MenuCount> menu{};
};
static_assert(sizeof(Preferences)==10);

constexpr std::array LandingNames{"推荐", "发现", "我的"};
constexpr std::array MenuNames{"推荐", "发现", "我的", "搜索", "离线下载", "本机续播", "设置"};
constexpr std::array ThemeNames{"深夜", "蓝灰", "暖粉", "日间"};
constexpr std::array Palettes{
    BiliThemePalette{0x101218,0x21242e,0xfb7299,0xabb0c0,0xf3f5fa},
    BiliThemePalette{0x111d25,0x233845,0x79cdf0,0xb3c5d2,0xf1f7fb},
    BiliThemePalette{0x21151b,0x3b2630,0xff9bb9,0xd9b5c1,0xfff4f8},
    BiliThemePalette{0xffffff,0xf4f5f7,0xf65f91,0x777b84,0x18191c},
};
static_assert(MenuNames.size()==BiliSmallScreenPrefs::MenuCount);
static_assert(LandingNames.size()==static_cast<size_t>(BiliLanding::Count));
static_assert(ThemeNames.size()==static_cast<size_t>(BiliTheme::Count)&&Palettes.size()==ThemeNames.size());
}

esp_err_t ExperiencePrefs::load() {
    *this=ExperiencePrefs{};
    nvs_handle_t h;
    auto rc=nvs_open(Namespace,NVS_READONLY,&h);
    if(rc!=ESP_OK)return rc==ESP_ERR_NVS_NOT_FOUND?ESP_OK:rc;
    uint8_t data[3]{};size_t n=sizeof(data);
    rc=nvs_get_blob(h,"display_v1",data,&n);
    nvs_close(h);
    if(rc!=ESP_OK)return rc==ESP_ERR_NVS_NOT_FOUND?ESP_OK:rc;
    if(n!=sizeof(data)||data[0]!=1||uint8_t(~data[1])!=data[2])return ESP_ERR_INVALID_ARG;
    avatars=data[1]&1;hdCovers=data[1]&2;showStats=data[1]&4;previewMessages=data[1]&8;
    rememberSearch=data[1]&16;rememberProgress=data[1]&32;autoFold=data[1]&64;animate=data[1]&128;
    return ESP_OK;
}
esp_err_t ExperiencePrefs::save() const {
    nvs_handle_t h;
    auto rc=nvs_open(Namespace,NVS_READWRITE,&h);
    if(rc!=ESP_OK)return rc;
    const uint8_t flags=avatars|(hdCovers<<1)|(showStats<<2)|(previewMessages<<3)|
        (rememberSearch<<4)|(rememberProgress<<5)|(autoFold<<6)|(animate<<7);
    const uint8_t data[]={1,flags,uint8_t(~flags)};
    rc=nvs_set_blob(h,"display_v1",data,sizeof(data));
    if(rc==ESP_OK)rc=nvs_commit(h);
    nvs_close(h);
    return rc;
}

esp_err_t BiliSmallScreenPrefs::load()
{
    reset();
    nvs_handle_t handle;
    esp_err_t result=nvs_open(Namespace,NVS_READONLY,&handle);
    if(result!=ESP_OK) return result==ESP_ERR_NVS_NOT_FOUND?ESP_OK:result;
    Preferences stored;
    size_t length=sizeof(stored);
    result=nvs_get_blob(handle,Key,&stored,&length);
    nvs_close(handle);
    if(result!=ESP_OK) return result==ESP_ERR_NVS_NOT_FOUND?ESP_OK:result;
    if(length!=sizeof(stored)) return ESP_ERR_INVALID_SIZE;
    if(stored.version!=Version) return ESP_ERR_INVALID_VERSION;
    if(stored.landing>=BiliLanding::Count||stored.theme>=BiliTheme::Count) return ESP_ERR_INVALID_ARG;
    uint8_t visited=0;
    for(const auto item:stored.menu) {
        const unsigned index=static_cast<unsigned>(item);
        if(index>=MenuCount||(visited&(1U<<index))) return ESP_ERR_INVALID_ARG;
        visited|=1U<<index;
    }
    _landing=stored.landing;
    _theme=stored.theme;
    _menu=stored.menu;
    return ESP_OK;
}

esp_err_t BiliSmallScreenPrefs::save() const
{
    nvs_handle_t handle;
    esp_err_t result=nvs_open(Namespace,NVS_READWRITE,&handle);
    if(result!=ESP_OK) return result;
    const Preferences stored{Version,_landing,_theme,_menu};
    result=nvs_set_blob(handle,Key,&stored,sizeof(stored));
    if(result==ESP_OK) result=nvs_commit(handle);
    nvs_close(handle);
    return result;
}

BiliMenuItem BiliSmallScreenPrefs::menuAt(size_t index) const
{
    return index<_menu.size()?_menu[index]:BiliMenuItem::Count;
}

bool BiliSmallScreenPrefs::setLanding(BiliLanding landing)
{
    if(landing>=BiliLanding::Count) return false;
    _landing=landing;
    return true;
}

bool BiliSmallScreenPrefs::setTheme(BiliTheme theme)
{
    if(theme>=BiliTheme::Count) return false;
    _theme=theme;
    return true;
}

bool BiliSmallScreenPrefs::moveMenuUp(size_t index)
{
    if(!index||index>=_menu.size()) return false;
    std::swap(_menu[index-1],_menu[index]);
    return true;
}

void BiliSmallScreenPrefs::reset()
{
    _landing=BiliLanding::Recommended;
    _theme=BiliTheme::Day;
    _menu=DefaultMenu;
}

const char *BiliSmallScreenPrefs::landingCaption(BiliLanding landing)
{
    return landing<BiliLanding::Count?LandingNames[static_cast<unsigned>(landing)]:LandingNames[0];
}

const char *BiliSmallScreenPrefs::themeCaption(BiliTheme theme)
{
    return theme<BiliTheme::Count?ThemeNames[static_cast<unsigned>(theme)]:ThemeNames[0];
}

const char *BiliSmallScreenPrefs::menuCaption(BiliMenuItem item)
{
    return item<BiliMenuItem::Count?MenuNames[static_cast<unsigned>(item)]:"";
}

BiliThemePalette BiliSmallScreenPrefs::palette(BiliTheme theme)
{
    return theme<BiliTheme::Count?Palettes[static_cast<unsigned>(theme)]:Palettes[0];
}

void BiliPageSwipe::begin(int x,int y,int width,int height)
{
    _x=x;
    _y=y;
    _candidate=x>=14&&x<width-14&&y>=24&&y<height-24;
    _sidebar=x<=width/6;
}

BiliPageSwipeAction BiliPageSwipe::end(int x,int y)
{
    if(!_candidate) return BiliPageSwipeAction::None;
    cancel();
    const int dx=x-_x,dy=y-_y;
    const int horizontal=std::abs(dx),vertical=std::abs(dy);
    if(horizontal<54||horizontal*2<vertical*3) return BiliPageSwipeAction::None;
    if(_sidebar&&dx>0) return BiliPageSwipeAction::OpenMenu;
    return dx>0?BiliPageSwipeAction::PreviousTab:BiliPageSwipeAction::NextTab;
}

bool BiliTopbarScroll::update(int scrollY)
{
    if(scrollY<=4) reset();
    else if(_compact) {
        _anchor=std::max(_anchor,scrollY);
        if(_anchor-scrollY>=22) { _compact=false; _anchor=scrollY; }
    } else {
        _anchor=std::min(_anchor,scrollY);
        if(scrollY-_anchor>=34) { _compact=true; _anchor=scrollY; }
    }
    return _compact;
}

} // namespace esp_brookesia::apps::bili
