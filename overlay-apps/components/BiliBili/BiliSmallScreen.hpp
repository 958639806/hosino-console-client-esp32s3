// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include "esp_err.h"

namespace esp_brookesia::apps::bili {

enum class BiliLanding : uint8_t { Recommended, Discover, Profile, Count };
enum class BiliTheme : uint8_t { Night, Slate, Rose, Day, Count };
enum class BiliMenuItem : uint8_t { Recommended, Discover, Profile, Search, Offline, History, Settings, Count };

struct BiliThemePalette { uint32_t background, surface, accent, muted, text; };

struct ExperiencePrefs {
    bool avatars=true, hdCovers=true, showStats=true, previewMessages=true;
    bool rememberSearch=true, rememberProgress=true, autoFold=true, animate=true;
    esp_err_t load();
    esp_err_t save() const;
};

class BiliSmallScreenPrefs {
public:
    static constexpr size_t MenuCount=static_cast<size_t>(BiliMenuItem::Count);

    esp_err_t load();
    esp_err_t save() const;
    BiliLanding landing() const { return _landing; }
    BiliTheme theme() const { return _theme; }
    BiliMenuItem menuAt(size_t index) const;
    bool setLanding(BiliLanding landing);
    bool setTheme(BiliTheme theme);
    bool moveMenuUp(size_t index);
    void reset();

    static const char *landingCaption(BiliLanding);
    static const char *themeCaption(BiliTheme);
    static const char *menuCaption(BiliMenuItem);
    static BiliThemePalette palette(BiliTheme);

private:
    BiliLanding _landing=BiliLanding::Recommended;
    BiliTheme _theme=BiliTheme::Day;
    static constexpr std::array<BiliMenuItem,MenuCount> DefaultMenu{
        BiliMenuItem::Recommended, BiliMenuItem::Discover, BiliMenuItem::Search, BiliMenuItem::Offline,
        BiliMenuItem::History, BiliMenuItem::Profile, BiliMenuItem::Settings,
    };
    std::array<BiliMenuItem,MenuCount> _menu=DefaultMenu;
};

enum class BiliPageSwipeAction : uint8_t { None, PreviousTab, NextTab, OpenMenu };

class BiliPageSwipe {
public:
    void begin(int x,int y,int width,int height);
    BiliPageSwipeAction end(int x,int y);
    void cancel() { _candidate=false; }

private:
    int _x=0,_y=0;
    bool _candidate=false,_sidebar=false;
};

class BiliTopbarScroll {
public:
    // Feed LVGL's positive content scroll offset. Return whether the bar is compact.
    bool update(int scrollY);
    void reset() { _anchor=0; _compact=false; }

private:
    int _anchor=0;
    bool _compact=false;
};

} // namespace esp_brookesia::apps::bili
