// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "hosino_shade.hpp"
#include "ble_settings.h"
#include "bsp/display.h"
#include "bsp_board_extra.h"
#include <atomic>
#include <ctime>

namespace hosino::shell {
static Shade shade;
static Phone *systemPhone{};
static std::atomic_bool switching{false},switchFailed{false};
static bool routing=false;
static Action pendingRoute=Action::Settings;
static lv_obj_t *routeOwner{};

static bool available(){
    if(!systemPhone||routing)return false;
    auto &d=systemPhone->getDisplay();
    auto *status=d.getStatusBar();
    auto *recent=d.getRecentsScreen();
    return status&&status->checkVisible()&&(!recent||!recent->checkVisible());
}
static void sample(State &s){
    brookesia::system_status::Snapshot hw{};
    if(brookesia::system_status::get_snapshot(hw)){
        s.wifiOn=hw.wifi_enabled;s.wifiConnected=hw.wifi_connected;s.rssi=hw.wifi_rssi;
        s.battery=hw.battery_valid&&hw.battery_present?hw.battery_percent:-1;
        s.charging=hw.charging;
    }
    s.wifiBusy=switching.load();
    s.radioError=switchFailed.exchange(false);
    static ble_settings_snapshot_t ble{};
    ble_settings_get_snapshot(&ble);
    // This is the Settings BLE scanning lease. The independent mouse lease
    // is never revoked just because the quick switch is turned off.
    s.btOn=ble.requested_enabled;s.btScanning=ble.scanning;
    s.btBusy=ble.state==BLE_SETTINGS_STARTING||ble.state==BLE_SETTINGS_STOPPING;
    s.brightness=bsp_display_brightness_get();s.volume=bsp_extra_codec_volume_get();
    time_t now=time(nullptr);struct tm tm{};
    if(localtime_r(&now,&tm)&&tm.tm_year>=124){
        static const char *days[]={"日","一","二","三","四","五","六"};
        std::snprintf(s.clock,sizeof(s.clock),"%02d:%02d",tm.tm_hour,tm.tm_min);
        std::snprintf(s.date,sizeof(s.date),"%d月%d日  星期%s",tm.tm_mon+1,tm.tm_mday,days[tm.tm_wday]);
    }else{
        std::snprintf(s.clock,sizeof(s.clock),"--:--");
        std::snprintf(s.date,sizeof(s.date),"等待校时");
    }
}
static void switchWifi(void *param){
    const bool enabled=param!=nullptr;
    const auto result=brookesia::system_status::set_wifi_enabled(enabled);
    switchFailed.store(result!=ESP_OK);
    switching.store(false);
    vTaskDelete(nullptr);
}

static void openSettings(void *){
    using Context=esp_brookesia::systems::base::Context;
    using Nav=esp_brookesia::systems::base::Manager::NavigateType;
    const Action target=pendingRoute;
    routing=false;
    if(!available()||routeOwner!=lv_screen_active())return;
    auto *settings=esp_brookesia::apps::Settings::requestInstance();
    auto &manager=systemPhone->getManager();
    if(!settings||manager.getInstalledApp(settings->getId())!=settings)return;
    const char *name=nullptr;
    switch(target){
        case Action::Wireless: name="无线网络";break;
        case Action::BluetoothPage: name="蓝牙";break;
        case Action::Display: name="显示";break;
        case Action::Sound: name="声音";break;
        case Action::Power: name="电源";break;
        case Action::Storage: name="存储";break;
        case Action::About: name="关于";break;
        case Action::Settings: break;
        default:return;
    }
    if(manager.getActiveApp()!=settings){
        // The manager's START for a new app assumes the previous app has
        // already been paused. Use its standard HOME and START lifecycle.
        if(manager.getActiveApp()&&(!systemPhone->sendNavigateEvent(Nav::HOME)||manager.getActiveApp()))return;
        Context::AppEventData start{settings->getId(),Context::AppEventType::START,nullptr};
        if(!systemPhone->sendAppEvent(&start)||manager.getActiveApp()!=settings)return;
    }
    settings->showShortcut(name);
}
static bool perform(Action action,int v){
    switch(action){
        case Action::Wifi:
            if(switching.exchange(true))return false;
            if(xTaskCreate(switchWifi,"shade_wifi",5120,v?&shade:nullptr,5,nullptr)!=pdPASS){
                switching.store(false);return false;
            }
            return true;
        case Action::Bluetooth:return ble_settings_set_enabled(v!=0)==ESP_OK;
        case Action::Brightness:return bsp_display_brightness_set(std::clamp(v,20,100))==ESP_OK;
        case Action::Volume:return bsp_extra_codec_volume_set(std::clamp(v,0,95),nullptr)==ESP_OK;
        default:
            if(routing)return false;
            pendingRoute=action;routeOwner=lv_screen_active();routing=true;
            if(lv_async_call(openSettings,nullptr)==LV_RESULT_OK)return true;
            routing=false;return false;
    }
}
static bool install(Phone *phone){
    systemPhone=phone;
    return shade.begin(lv_display_get_layer_sys(phone->getDisplayDevice()),{available,sample,perform,[](){
        return systemPhone && !systemPhone->getManager().getActiveApp() &&
               lv_screen_active()==systemPhone->getDisplay().getMainScreen();
    }});
}
} // namespace hosino::shell

extern "C" bool hosino_shade_busy(void){
    return hosino::shell::shade.busy()||hosino::shell::routing;
}
