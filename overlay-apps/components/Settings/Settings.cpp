/*
 * SPDX-FileCopyrightText: 2023-2025 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "Settings.hpp"
#include "ui/SettingsUI.hpp"
#include "ui/SettingsHome.hpp"
#include <cstdio>
#include <algorithm>
#include "hosino_ui_motion.h"
#include "lvgl.h"
#include "esp_brookesia.hpp"
#include "esp_event.h"
#include "esp_netif.h"
#include "system_status.hpp"
#include "esp_wifi.h"
#include <stdlib.h>
#include <sys/time.h>
#include <time.h>
#ifdef ESP_UTILS_LOG_TAG
#undef ESP_UTILS_LOG_TAG
#endif
#define ESP_UTILS_LOG_TAG "BS:Settings"
#include "esp_lib_utils.h"

LV_IMG_DECLARE(img_app_settings);

namespace esp_brookesia::apps
{
    Settings *Settings::_instance = nullptr;

    Settings *Settings::requestInstance(bool use_status_bar, bool use_navigation_bar)
    {
        if (_instance == nullptr)
        {
            _instance = new Settings(use_status_bar, use_navigation_bar);
        }
        return _instance;
    }

    Settings::Settings(bool use_status_bar, bool use_navigation_bar)
        : App("设置", &img_app_settings, true, use_status_bar, use_navigation_bar),
          page_root(nullptr), list1(nullptr), active_page(ActivePage::None)
    {
    }

    Settings::~Settings()
    {
        cancelNavigation();
    }

    void Settings::create_settings_ui()
    {
        if (!canNavigate()) {
            return;
        }
        destroy_settings_ui();
        lv_obj_clean(_app_screen);

        page_root = settings_ui::create_page(_app_screen);
        using namespace settings_ui::home;
        static_assert(routeCount==7);
        lv_obj_update_layout(page_root);
        list1=scroller(page_root,0,lv_obj_get_height(page_root)-13);
        picture(list1,titleArt,20,10);
        auto *search=block(list1,18,65,444,50,25,0x1f2128);
        search_icon(search);
        label(search,"搜索设置项",54,13,336,&hosino_font_18,0x9fa4b1);
        action(search,[](lv_event_t *e){
            static_cast<Settings *>(lv_event_get_user_data(e))->toggle_search(true);
        },this);

        auto *id=block(list1,18,129,444,80,22,0x232a40);
        lv_obj_set_style_bg_grad_color(id,lv_color_hex(0x1d202d),0);
        lv_obj_set_style_bg_grad_dir(id,LV_GRAD_DIR_HOR,0);
        _summary[0]=row(id,0,0,false,event_handler_cb,this);
        changed(_summary[0],"关于");
        for(int group=0;group<3;group++){
            auto *card=block(list1,18,223+146*group,444,132,22,settings_ui::COLOR_SURFACE);
            for(int j=0;j<2;j++){
                int i=1+group*2+j;
                _summary[i]=row(card,i,66*j,false,event_handler_cb,this);
            }
            block(card,72,65,351,1,0,settings_ui::COLOR_BORDER);
        }
        changed(_summary[6],"Flash / TF");
        // Keep the last control well clear of the global home gesture.
        block(list1,18,652,1,29,0,settings_ui::COLOR_BACKGROUND);
        lv_obj_update_layout(list1);
        lv_obj_scroll_to_y(list1,_home_scroll,LV_ANIM_OFF);
        refresh_summary();
        _summary_timer=lv_timer_create([](lv_timer_t *t){
            auto *s=static_cast<Settings *>(lv_timer_get_user_data(t));
            if(s->canNavigate() && s->list1 && !s->_search_panel)s->refresh_summary();
        },1800,this);
        if(_restore_search)toggle_search(true);
    }

    void Settings::refresh_summary()
    {
        using settings_ui::home::changed;
        brookesia::system_status::Snapshot hw{};
        const bool valid=brookesia::system_status::get_snapshot(hw);
        changed(_summary[1],!valid?"--":hw.wifi_connected?"已连接":hw.wifi_enabled?"未连接":"已关闭");
        // A snapshot contains up to 20 devices. Keep it off the LVGL task stack.
        static ble_settings_snapshot_t bt{};
        ble_settings_get_snapshot(&bt);
        changed(_summary[2],bt.scanning?"扫描中":bt.enabled?"已开启":"已关闭");
        char value[40]{};
        const int brightness=bsp_display_brightness_get(),volume=bsp_extra_codec_volume_get();
        std::snprintf(value,sizeof(value),"%d%%",brightness);
        changed(_summary[3],brightness<0?"--":value);
        std::snprintf(value,sizeof(value),"%d%%",volume);
        changed(_summary[4],volume<0?"--":volume==0?"静音":value);
        std::snprintf(value,sizeof(value),"%s%d%%",hw.charging?"充电中  ":"",hw.battery_percent);
        changed(_summary[5],valid&&hw.battery_valid&&hw.battery_present&&hw.battery_percent>=0?value:"--");
    }

    void Settings::destroy_settings_ui()
    {
        if(_summary_timer){lv_timer_delete(_summary_timer);_summary_timer=nullptr;}
        if(page_root){
            _home_scroll=std::max(0,int(lv_obj_get_scroll_y(list1)));
            _restore_search=_search_panel!=nullptr;
            if(_results)_search_scroll=std::max(0,int(lv_obj_get_scroll_y(_results)));
            lv_obj_delete(page_root);
        }
        for(auto &p:_summary)p=nullptr;
        _search_panel=_search_text=_results=page_root=list1=nullptr;
    }

    void Settings::toggle_search(bool open)
    {
        using namespace settings_ui::home;
        if(!canNavigate()||!list1||open==(_search_panel!=nullptr))return;
        if(!open){
            lv_obj_delete(_search_panel);
            _search_panel=_search_text=_results=nullptr;
            _query[0]=0;_restore_search=false;_search_scroll=0;
            lv_obj_remove_flag(list1,LV_OBJ_FLAG_HIDDEN);
            refresh_summary();animate(list1,-1);
            return;
        }
        lv_obj_add_flag(list1,LV_OBJ_FLAG_HIDDEN);
        _search_panel=block(page_root,0,0,480,lv_obj_get_height(page_root),0,settings_ui::COLOR_BACKGROUND);
        auto *bar=block(_search_panel,18,9,367,49,25,0x20232b);
        search_icon(bar);
        _search_text=label(bar,"",48,13,265,&hosino_font_18);
        auto *clear=block(bar,314,1,48,46,23,0x20232b);
        auto *cross=label(clear,LV_SYMBOL_CLOSE,0,0,22,&lv_font_montserrat_16,0x9da4b5);
        lv_obj_set_style_text_align(cross,LV_TEXT_ALIGN_CENTER,0);lv_obj_center(cross);
        action(clear,search_key,this);
        auto *cancel=block(_search_panel,388,8,77,51,22,settings_ui::COLOR_BACKGROUND);
        label(cancel,"取消",16,14,55,&hosino_font_18,0x77aaff);
        action(cancel,[](lv_event_t *e){
            static_cast<Settings *>(lv_event_get_user_data(e))->toggle_search(false);
        },this);
        const int bottom=lv_obj_get_height(page_root)-180;
        _results=scroller(_search_panel,69,bottom-80);
        const char *keys[]={"QWERTYUIOP","ASDFGHJKL","ZXCVBNM<"};
        for(int i=0;i<3;i++){
            int n=int(strlen(keys[i])),x=(480-n*46)/2;
            for(int j=0;j<n;j++){
                char token[2]={keys[i][j],0};
                auto *b=block(_search_panel,x+46*j,bottom+52*i,43,47,12,
                              token[0]=='<'?0x335285:0x2b2e36);
                auto *l=label(b,token[0]=='<'?LV_SYMBOL_BACKSPACE:token,0,0,39,&lv_font_montserrat_18);
                lv_obj_set_style_text_align(l,LV_TEXT_ALIGN_CENTER,0);lv_obj_center(l);
                lv_obj_set_user_data(b,reinterpret_cast<void *>(static_cast<uintptr_t>(token[0])));
                action(b,search_key,this);
            }
        }
        filter_results();
        if(_search_scroll>0){
            lv_obj_update_layout(_results);lv_obj_scroll_to_y(_results,_search_scroll,LV_ANIM_OFF);
        }
        animate(_search_panel,1);
    }

    void Settings::search_key(lv_event_t *e)
    {
        auto *s=static_cast<Settings *>(lv_event_get_user_data(e));
        if(!s->canNavigate()||!s->_results)return;
        auto *target=static_cast<lv_obj_t *>(lv_event_get_current_target(e));
        const char c=static_cast<char>(reinterpret_cast<uintptr_t>(lv_obj_get_user_data(target)));
        size_t n=strlen(s->_query);
        if(!c)s->_query[0]=0;
        else if(c=='<'){if(n)s->_query[n-1]=0;}
        else if(n+1<sizeof(s->_query)){s->_query[n]=c;s->_query[n+1]=0;}
        s->_search_scroll=0;s->filter_results();
    }

    void Settings::filter_results()
    {
        using namespace settings_ui::home;
        changed(_search_text,*_query?_query:"输入拼音或首字母");
        lv_obj_set_style_text_color(_search_text,lv_color_hex(*_query?0xf2f4fa:0x9fa4b1),0);
        lv_obj_clean(_results);
        lv_obj_scroll_to_y(_results,0,LV_ANIM_OFF);
        int found=0;
        for(int i=0;i<routeCount;i++){
            // Match the beginning of a pinyin word or its initials. For
            // example GY should route to 关于 and not to the middle of JINGYIN.
            const char *word=routes[i].keywords;
            while(word&&strncmp(word,_query,strlen(_query))!=0){
                word=strchr(word,' ');
                if(word)++word;
            }
            if(!word)continue;
            auto *card=block(_results,18,found++*63,444,57,19,settings_ui::COLOR_SURFACE);
            row(card,i,0,true,event_handler_cb,this);
        }
        if(!found){
            auto *l=label(_results,"没有找到设置项",30,68,420,&hosino_font_18,settings_ui::COLOR_SECONDARY_TEXT);
            lv_obj_set_style_text_align(l,LV_TEXT_ALIGN_CENTER,0);
        }
    }

    void Settings::event_handler_cb(lv_event_t *e)
    {
        Settings *instance = static_cast<Settings *>(lv_event_get_user_data(e));
        if (instance != nullptr)
        {
            instance->event_handler(e);
        }
    }

    bool Settings::canNavigate() const
    {
        return _foreground && _app_screen != nullptr &&
               lv_obj_is_valid(_app_screen) && lv_screen_active() == _app_screen;
    }

    void Settings::cancelNavigation()
    {
        (void)lv_async_call_cancel(open_page_async_cb, this);
        (void)lv_async_call_cancel(show_root_async_cb, this);
        _pending_page = nullptr;
        _pending_root = false;
    }

    bool Settings::showShortcut(const char *page_name)
    {
        if (!canNavigate()) return false;
        cancelNavigation();
        if (_search_panel) toggle_search(false);
        _restore_search = false;
        _query[0] = 0;
        _search_scroll = 0;
        if (!page_name) {
            if (active_page != ActivePage::None) showRootPage();
            return true;
        }
        // Only accept routes present in the Settings app itself.
        for (const auto &route : settings_ui::home::routes) {
            if (strcmp(route.page, page_name) == 0) {
                open_page(route.page);
                return true;
            }
        }
        return false;
    }

    void Settings::requestPage(const char *page_name)
    {
        if (!canNavigate() || page_name == nullptr || _pending_page != nullptr || _pending_root) {
            return;
        }
        // Callers pass static route literals, never a label's soon-to-be-deleted text buffer.
        _pending_page = page_name;
        if (lv_async_call(open_page_async_cb, this) != LV_RESULT_OK) {
            _pending_page = nullptr;
        }
    }

    void Settings::requestRootPage()
    {
        if (!canNavigate()) {
            return;
        }
        cancelNavigation();
        _pending_root = true;
        if (lv_async_call(show_root_async_cb, this) != LV_RESULT_OK) {
            _pending_root = false;
        }
    }

    void Settings::open_page_async_cb(void *user_data)
    {
        auto *instance = static_cast<Settings *>(user_data);
        if (instance == nullptr) {
            return;
        }
        const char *page_name = instance->_pending_page;
        instance->_pending_page = nullptr;
        if (instance->canNavigate() && page_name != nullptr) {
            instance->open_page(page_name);
        }
    }

    void Settings::show_root_async_cb(void *user_data)
    {
        auto *instance = static_cast<Settings *>(user_data);
        if (instance == nullptr) {
            return;
        }
        const bool requested = instance->_pending_root;
        instance->_pending_root = false;
        if (requested && instance->canNavigate()) {
            instance->showRootPage();
        }
    }

    void Settings::event_handler(lv_event_t *e)
    {
        if (!canNavigate() || list1 == nullptr || lv_event_get_code(e) != LV_EVENT_CLICKED) {
            return;
        }

        auto *target=static_cast<lv_obj_t *>(lv_event_get_current_target(e));
        const auto *route=static_cast<const char *>(lv_obj_get_user_data(target));
        if(route)requestPage(route);
    }

    void Settings::open_page(const char *page_name)
    {
        if (!canNavigate() || page_name == nullptr) {
            return;
        }
        cancelNavigation();
        close_active_page();
        destroy_settings_ui();

        if (strcmp(page_name, "无线网络") == 0)
        {
            active_page = ActivePage::Wlan;
            WlanPage::requestInstance(false, false)->run();
        }
        else if (strcmp(page_name, "蓝牙") == 0)
        {
            active_page = ActivePage::Bluetooth;
            BluetoothPage::requestInstance(false, false)->run();
        }
        else if (strcmp(page_name, "声音") == 0)
        {
            active_page = ActivePage::Sound;
            SoundPage::requestInstance(false, false)->run();
        }
        else if (strcmp(page_name, "显示") == 0)
        {
            active_page = ActivePage::Display;
            DisplayPage::requestInstance(false, false)->run();
        }
        else if (strcmp(page_name, "电源") == 0)
        {
            active_page = ActivePage::Power;
            PowerPage::requestInstance(false, false)->run();
        }
        else if (strcmp(page_name, "存储") == 0)
        {
            active_page = ActivePage::Storage;
            StoragePage::requestInstance(false, false)->run();
        }
        else if (strcmp(page_name, "关于") == 0)
        {
            active_page = ActivePage::About;
            AboutPage::requestInstance(false, false)->run();
        }

        // The routed panes mount a single root under the app-owned screen.
        if (active_page != ActivePage::None && lv_obj_get_child_count(_app_screen) == 1) {
            settings_ui::home::animate(lv_obj_get_child(_app_screen, 0), 1);
        }
    }

    void Settings::close_active_page()
    {
        switch (active_page)
        {
        case ActivePage::Wlan:
            WlanPage::requestInstance(false, false)->close();
            break;
        case ActivePage::Bluetooth:
            BluetoothPage::requestInstance(false, false)->close();
            break;
        case ActivePage::Sound:
            SoundPage::requestInstance(false, false)->close();
            break;
        case ActivePage::Display:
            DisplayPage::requestInstance(false, false)->close();
            break;
        case ActivePage::Power:
            PowerPage::requestInstance(false, false)->close();
            break;
        case ActivePage::Storage:
            StoragePage::requestInstance(false, false)->close();
            break;
        case ActivePage::About:
            AboutPage::requestInstance(false, false)->close();
            break;
        case ActivePage::None:
        default:
            break;
        }
        active_page = ActivePage::None;
    }

    void Settings::showRootPage()
    {
        if (!canNavigate()) {
            return;
        }
        cancelNavigation();
        const bool returning = active_page != ActivePage::None;
        close_active_page();
        create_settings_ui();
        if (returning && page_root && !_search_panel) settings_ui::home::animate(page_root, -1);
    }

    bool Settings::run(void)
    {
        ESP_UTILS_LOGD("Run");
        cancelNavigation();
        _app_screen = lv_screen_active();
        _foreground = true;
        active_page = ActivePage::None;
        if (page_root == nullptr)
        {
            create_settings_ui();
        }
        return true;
    }

    bool Settings::back(void)
    {
        ESP_UTILS_LOGD("Back");
        if(_search_panel){toggle_search(false);return true;}
        if (active_page != ActivePage::None)
        {
            showRootPage();
            return true;
        }
        return notifyCoreClosed();
    }

    bool Settings::close(void)
    {
        ESP_UTILS_LOGD("Close");
        _foreground = false;
        cancelNavigation();
        close_active_page();
        destroy_settings_ui();
        _home_scroll=_search_scroll=0;_restore_search=false;_query[0]=0;
        _app_screen = nullptr;
        return true;
    }

    bool Settings::init()
    {
        ESP_UTILS_LOGD("Init");
        return initWifi() == ESP_OK;
    }

    bool Settings::deinit()
    {
        ESP_UTILS_LOGD("Deinit");
        _foreground = false;
        cancelNavigation();
        return true;
    }

    bool Settings::pause()
    {
        ESP_UTILS_LOGD("Pause");
        if (_app_screen && lv_obj_is_valid(_app_screen) && lv_obj_get_child_count(_app_screen) == 1) {
            hosino_ui_motion_stop(lv_obj_get_child(_app_screen, 0));
        }
        _foreground = false;
        cancelNavigation();
        if(_summary_timer)lv_timer_pause(_summary_timer);
        if (active_page == ActivePage::Bluetooth) BluetoothPage::requestInstance()->pause();
        return true;
    }

    bool Settings::resume()
    {
        ESP_UTILS_LOGD("Resume");
        _foreground = _app_screen != nullptr && lv_screen_active() == _app_screen;
        if(_foreground && _summary_timer){refresh_summary();lv_timer_resume(_summary_timer);}
        if (_foreground && active_page == ActivePage::Bluetooth) BluetoothPage::requestInstance()->resume();
        return _foreground;
    }

    esp_err_t Settings::initWifi()
    {
        return brookesia::system_status::init_wifi_stack();
    }

} // namespace esp_brookesia::apps
