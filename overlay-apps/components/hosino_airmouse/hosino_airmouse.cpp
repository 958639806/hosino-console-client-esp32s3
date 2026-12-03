// SPDX-License-Identifier: Apache-2.0
#include "hosino_airmouse.hpp"
#include "airmouse_icon.hpp"
#include "airmouse_motion.h"
#include "esp_brookesia.hpp"
#include "hosino_ble_mouse.h"
#include "hosino_buttons.h"
#include "hosino_ui_fonts.h"
#include "nvs.h"
#include "esp_log.h"
#include <algorithm>
#include <cstdio>

namespace esp_brookesia::apps {
namespace {
constexpr int kScrollPixels = 18;
constexpr uint32_t kText = 0xedf7f7, kDim = 0xadc1cd, kAccent = 0x77ddd2;
constexpr uint32_t kGround = 0x101d26, kPanel = 0x1e3440, kBorder = 0x355362;
enum DeviceAction { OpenDevices, CloseDevices, AddDevice, SelectFirst, ForgetFirst = SelectFirst + HOSINO_MOUSE_MAX_HOSTS };
constexpr float kGain[] = {0.55f, 1.0f, 1.55f};
constexpr const char *kSpeedLabel[] = {"速度 · 精细", "速度 · 灵敏", "速度 · 快速"};

lv_obj_t *label(lv_obj_t *parent, const char *text, const lv_font_t *font, uint32_t color)
{
    auto *obj = lv_label_create(parent);
    lv_label_set_text_static(obj, text);
    lv_obj_set_style_text_font(obj, font, 0);
    lv_obj_set_style_text_color(obj, lv_color_hex(color), 0);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    return obj;
}

lv_obj_t *touchArea(lv_obj_t *screen, int x, int y, int w, int h, uint32_t color)
{
    auto *obj = lv_obj_create(screen);
    lv_obj_remove_style_all(obj);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, w, h);
    lv_obj_set_style_bg_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(obj, 22, 0);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(obj, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_PRESS_LOCK);
    return obj;
}

void outline(lv_obj_t *obj, uint32_t color)
{
    lv_obj_set_style_border_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_border_width(obj, 1, 0);
}

lv_obj_t *deviceButton(lv_obj_t *parent,int x,int y,int w,int h,const char *text,
                       uint32_t bg,int action,lv_event_cb_t cb,void *self)
{
    auto *button = touchArea(parent,x,y,w,h,bg);
    auto *caption = label(button,"",&hosino_font_16,kText);
    lv_label_set_text(caption,text);
    lv_obj_center(caption);
    lv_obj_set_user_data(button,reinterpret_cast<void *>(static_cast<intptr_t>(action)));
    lv_obj_add_event_cb(button,cb,LV_EVENT_CLICKED,self);
    return button;
}
}

HosinoAirMouse::HosinoAirMouse() : App("蓝牙飞鼠", airmouse_art::icon(), true, true, false) {}
HosinoAirMouse::~HosinoAirMouse() { stop(); }

bool HosinoAirMouse::run()
{
    const int w = lv_area_get_width(&getVisualArea());
    const int h = lv_area_get_height(&getVisualArea());
    lv_obj_t *screen = lv_screen_active();
    lv_obj_remove_style_all(screen);
    lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(screen, lv_color_hex(kGround), 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
    lv_obj_set_pos(label(screen, "蓝牙飞鼠", &hosino_font_20, kText), 32, 15);
    outline(deviceButton(screen,w-161,7,129,42,LV_SYMBOL_BLUETOOTH "  切换设备",kPanel,OpenDevices,deviceAction,this),kBorder);
    dot_ = touchArea(screen,34,56,8,8,kAccent);
    lv_obj_remove_flag(dot_,LV_OBJ_FLAG_CLICKABLE);
    status_ = label(screen, "", &hosino_font_16, kAccent);
    lv_obj_set_pos(status_, 52, 47);

    const int top = 82, pad_height = h - top - 80, strip_width = 72;
    pad_ = touchArea(screen, 20, top, w - 50 - strip_width, pad_height, 0x173c46);
    outline(pad_,0x38616a);
    lv_obj_set_style_bg_color(pad_,lv_color_hex(0x22505a),LV_STATE_PRESSED);
    auto *cursor = lv_image_create(pad_);
    lv_image_set_src(cursor, airmouse_art::icon());
    lv_obj_remove_flag(cursor, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(cursor, LV_ALIGN_CENTER, 0, -25);
    hint_ = label(pad_, "按住转腕移动", &hosino_font_20, kText);
    lv_obj_align(hint_, LV_ALIGN_CENTER, 0, 34);
    wheel_ = touchArea(screen, w - 20 - strip_width, top, strip_width, pad_height, kPanel);
    outline(wheel_,kBorder);
    auto *up = label(wheel_, LV_SYMBOL_UP, &hosino_font_16, kAccent);
    lv_obj_align(up, LV_ALIGN_TOP_MID, 0, 18);
    auto *grip = label(wheel_, LV_SYMBOL_BARS, &hosino_font_16, kAccent);
    lv_obj_align(grip, LV_ALIGN_CENTER, 0, -13);
    lv_obj_align(label(wheel_, "滚动", &hosino_font_16, kText), LV_ALIGN_CENTER, 0, 15);
    auto *down = label(wheel_, LV_SYMBOL_DOWN, &hosino_font_16, kAccent);
    lv_obj_align(down, LV_ALIGN_BOTTOM_MID, 0, -18);
    for (auto *area : { pad_, wheel_ }) {
        for (auto code : { LV_EVENT_PRESSED, LV_EVENT_PRESSING, LV_EVENT_RELEASED, LV_EVENT_PRESS_LOST })
            lv_obj_add_event_cb(area, touch, code, this);
    }
    nvs_handle_t prefs;
    if (nvs_open("airmouse", NVS_READONLY, &prefs) == ESP_OK) {
        uint8_t saved;
        if (nvs_get_u8(prefs, "speed", &saved) == ESP_OK && saved < 3) speed_ = saved;
        nvs_close(prefs);
    }
    airmouse_motion_set_sensitivity(kGain[speed_]);
    auto *speed = touchArea(screen, 25, h - 69, 153, 42, 0x235057);
    outline(speed,0x3f7779);
    speed_label_ = label(speed, kSpeedLabel[speed_], &hosino_font_16, kText);
    lv_obj_center(speed_label_);
    lv_obj_add_event_cb(speed, changeSensitivity, LV_EVENT_CLICKED, this);
    auto *keys = label(screen, "左键单击  ·  右键菜单", &hosino_font_16, kDim);
    lv_obj_align(keys, LV_ALIGN_BOTTOM_RIGHT, -28, -38);
    retry_ = touchArea(screen, w - 121, 50, 82, 29, 0x294956);
    lv_obj_center(label(retry_, "重试", &hosino_font_16, kText));
    lv_obj_add_event_cb(retry_, retry, LV_EVENT_CLICKED, this);
    lv_obj_add_flag(retry_, LV_OBJ_FLAG_HIDDEN);

    // Brookesia records this timer with the screen and reclaims it on close.
    timer_ = lv_timer_create(tick, 8, this);
    if (!timer_) return false;
    start();
    return true;
}

void HosinoAirMouse::start()
{
    foreground_ = true;
    keys_ = hosino_buttons_init() == ESP_OK;
    if (keys_) hosino_buttons_set_active(false);
    ble_start_ = hosino_ble_mouse_start();
    motion_start_ = airmouse_motion_start();
    last_status_ = -1;
    poll();
}

void HosinoAirMouse::resetTouch()
{
    if (tracking_) {
        airmouse_motion_set_tracking(false);
        tracking_ = false;
        lv_label_set_text_static(hint_, "按住转腕移动");
    }
    scrolling_ = false;
    wheel_steps_ = 0;
}

void HosinoAirMouse::stop()
{
    if (!foreground_) return;
    foreground_ = false;
    resetTouch();
    if (ready_) {
        (void)hosino_ble_mouse_report(0, 0, 0, 0);
        hosino_buttons_set_active(false);
    }
    ready_ = false;
    sent_buttons_ = 0;
    airmouse_motion_stop();
    hosino_ble_mouse_stop();
}

bool HosinoAirMouse::pause()
{
    if (timer_) lv_timer_pause(timer_);
    stop();
    return true;
}
bool HosinoAirMouse::resume()
{
    if (!foreground_) start();
    if (timer_) { lv_timer_reset(timer_); lv_timer_resume(timer_); }
    return true;
}
bool HosinoAirMouse::back() { if (sheet_) { closeDevices(); return true; } return notifyCoreClosed(); }
bool HosinoAirMouse::close() { stop(); return true; }
bool HosinoAirMouse::deinit() { stop(); return true; }
bool HosinoAirMouse::cleanResource()
{
    stop();
    timer_ = nullptr;
    pad_ = wheel_ = status_ = hint_ = retry_ = speed_label_ = nullptr;
    sheet_ = device_rows_ = dot_ = nullptr;
    view_ = {};
    return true;
}

void HosinoAirMouse::tick(lv_timer_t *timer)
{
    static_cast<HosinoAirMouse *>(lv_timer_get_user_data(timer))->poll();
}

void HosinoAirMouse::poll()
{
    if (!foreground_) return;
    const esp_err_t ble = ble_start_ == ESP_OK ? hosino_ble_mouse_status() : ble_start_;
    const esp_err_t motion = motion_start_ == ESP_OK ? airmouse_motion_status() : motion_start_;
    const bool connected = hosino_ble_mouse_connected();
    const bool changed = connected != ready_;
    if (changed) {
        resetTouch();
        sent_buttons_ = 0;
        ready_ = connected;
        if (keys_) hosino_buttons_set_active(connected && !sheet_);
    }
    if (motion != ESP_OK && tracking_) resetTouch();
    updateStatus(ble, motion);
    if (sheet_) {
        hosino_mouse_hosts_t hosts;
        hosino_ble_mouse_hosts(&hosts);
        if (hosts.revision != view_.revision || hosts.loaded != view_.loaded || changed) {
            confirm_forget_ = -1;
            drawDevices();
        }
        return;
    }
    if (!ready_) return;
    if (keys_) hosino_buttons_poll(lv_tick_get());
    const uint8_t buttons = (hosino_buttons_is_pressed(HOSINO_BUTTON_BOOT) ? 1 : 0) |
                            (hosino_buttons_is_pressed(HOSINO_BUTTON_USER) ? 2 : 0);
    for (int report = 0; report < 3; ++report) {
        int8_t dx = 0, dy = 0;
        if (tracking_) airmouse_motion_take_delta(&dx, &dy);
        const int wheel = std::clamp(wheel_steps_, -127, 127);
        if (buttons == sent_buttons_ && !dx && !dy && !wheel) break;
        if (hosino_ble_mouse_report(buttons, dx, dy, static_cast<int8_t>(wheel)) != ESP_OK) {
            airmouse_motion_return_delta(dx, dy);
            break;
        }
        sent_buttons_ = buttons;
        wheel_steps_ -= wheel;
        if (std::abs(dx) < 127 && std::abs(dy) < 127) break;
    }
}

void HosinoAirMouse::updateStatus(esp_err_t ble, esp_err_t motion)
{
    enum Status { BluetoothError, Starting, MotionError, KeyError, Calibrating, Pairing, Connected, Unsteady };
    const Status state = ble != ESP_OK && ble != ESP_ERR_NOT_FINISHED ? BluetoothError :
                         ble == ESP_ERR_NOT_FINISHED ? Starting :
                         motion == ESP_ERR_TIMEOUT ? Unsteady :
                         motion != ESP_OK && motion != ESP_ERR_NOT_FINISHED ? MotionError :
                         !keys_ ? KeyError :
                         motion == ESP_ERR_NOT_FINISHED ? Calibrating : ready_ ? Connected : Pairing;
    if (state == last_status_) return;
    const char *const texts[] = {"蓝牙启动失败", "正在启动蓝牙", "运动传感器不可用", "实体键不可用",
                                 "请静置片刻，正在校准", "请在电脑蓝牙设置中配对", "已连接，可控制光标",
                                 "请静置设备片刻，可重试"};
    if (state == Pairing || state == Connected) {
        hosino_mouse_hosts_t hosts;
        hosino_ble_mouse_hosts(&hosts);
        if (hosts.loaded && hosts.has_selected) {
            const auto &v = hosts.selected.val;
            lv_label_set_text_fmt(status_,"%s · %02X:%02X:%02X",state == Connected ? "已连接" : "等待设备",v[2],v[1],v[0]);
        } else {
            lv_label_set_text_static(status_,"请在新设备的蓝牙设置中配对");
        }
    } else {
        lv_label_set_text_static(status_, texts[state]);
    }
    lv_obj_set_style_bg_color(dot_,lv_color_hex(state == Connected ? kAccent : 0xecb779),0);
    if (state == BluetoothError || state == MotionError || state == KeyError || state == Unsteady)
        lv_obj_remove_flag(retry_, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(retry_, LV_OBJ_FLAG_HIDDEN);
    last_status_ = state;
}

void HosinoAirMouse::touch(lv_event_t *event)
{
    auto *self = static_cast<HosinoAirMouse *>(lv_event_get_user_data(event));
    if (!self->foreground_ || !self->ready_) return;
    auto code = lv_event_get_code(event);
    if (lv_event_get_current_target(event) == self->pad_) {
        if (code == LV_EVENT_PRESSED && airmouse_motion_status() == ESP_OK) {
            self->tracking_ = true;
            airmouse_motion_set_tracking(true);
            lv_label_set_text_static(self->hint_, "松手停止移动");
        } else if ((code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) && self->tracking_) {
            self->resetTouch();
        }
        return;
    }
    if (code == LV_EVENT_PRESS_LOST) {
        self->scrolling_ = false;
        return;
    }
    auto *indev = lv_event_get_indev(event);
    if (!indev) return;
    lv_point_t point;
    lv_indev_get_point(indev, &point);
    if (code == LV_EVENT_PRESSED) {
        self->scrolling_ = true;
        self->wheel_y_ = point.y;
    } else if ((code == LV_EVENT_PRESSING || code == LV_EVENT_RELEASED) && self->scrolling_) {
        const int steps = (self->wheel_y_ - point.y) / kScrollPixels;
        self->wheel_y_ -= steps * kScrollPixels;
        self->wheel_steps_ = std::clamp(self->wheel_steps_ + steps, -127, 127);
        if (code == LV_EVENT_RELEASED) self->scrolling_ = false;
    }
}

void HosinoAirMouse::retry(lv_event_t *event)
{
    auto *self = static_cast<HosinoAirMouse *>(lv_event_get_user_data(event));
    if (!self->foreground_) return;
    self->stop();
    self->start();
}

void HosinoAirMouse::openDevices()
{
    if (sheet_) return;
    resetTouch();
    if (ready_) (void)hosino_ble_mouse_report(0,0,0,0);
    sent_buttons_ = 0;
    if (keys_) hosino_buttons_set_active(false);
    const int w = lv_area_get_width(&getVisualArea()), h = lv_area_get_height(&getVisualArea());
    sheet_ = touchArea(lv_screen_active(),0,0,w,h,kGround);
    lv_obj_set_style_radius(sheet_,0,0);
    lv_obj_set_pos(label(sheet_,"连接设备",&hosino_font_20,kText),32,20);
    outline(deviceButton(sheet_,w-119,10,88,40,"返回",kPanel,CloseDevices,deviceAction,this),kBorder);
    device_rows_ = lv_obj_create(sheet_);
    lv_obj_remove_style_all(device_rows_);
    lv_obj_set_pos(device_rows_,20,68);
    lv_obj_set_size(device_rows_,w-40,h-76);
    lv_obj_remove_flag(device_rows_,LV_OBJ_FLAG_SCROLLABLE);
    confirm_forget_ = -1;
    drawDevices();
}

void HosinoAirMouse::closeDevices()
{
    if (!sheet_) return;
    lv_obj_delete(sheet_);
    sheet_ = device_rows_ = nullptr;
    if (keys_ && foreground_) hosino_buttons_set_active(ready_);
}

void HosinoAirMouse::drawDevices()
{
    hosino_ble_mouse_hosts(&view_);
    lv_obj_clean(device_rows_);
    const int w = lv_area_get_width(&getVisualArea()) - 40;
    const char *help = !view_.loaded ? "正在读取配对设备" : view_.pairing ?
        "在新设备的蓝牙设置中选择" : "点选要控制的设备";
    lv_obj_set_pos(label(device_rows_,help,&hosino_font_16,kDim),12,0);
    if (view_.pairing)
        lv_obj_set_pos(label(device_rows_,HOSINO_BLE_MOUSE_NAME,&hosino_font_16,kAccent),12,22);
    int y = 52;
    for (unsigned i=0; i<view_.count; ++i, y+=60) {
        const auto &peer = view_.peers[i];
        const bool target = view_.has_selected && !ble_addr_cmp(&peer,&view_.selected);
        char name[88];
        std::snprintf(name,sizeof(name),"设备 %02X:%02X:%02X   ·   %s",peer.val[2],peer.val[1],peer.val[0],
                      target ? (ready_ ? "已连接" : "等待连接") : "已配对");
        auto *row = deviceButton(device_rows_,0,y,w-82,50,name,target ? 0x245159 : kPanel,SelectFirst+i,deviceAction,this);
        if (target) outline(row,kAccent);
        const bool confirm = confirm_forget_ == static_cast<int>(i);
        deviceButton(device_rows_,w-76,y,76,50,confirm ? "确认移除" : "移除",
                     confirm ? 0x803e40 : kPanel,ForgetFirst+i,deviceAction,this);
    }
    if (view_.loaded && !view_.pairing && view_.count < HOSINO_MOUSE_MAX_HOSTS) {
        outline(deviceButton(device_rows_,0,y+3,w,49,LV_SYMBOL_PLUS "  配对新设备",0x214c55,AddDevice,deviceAction,this),0x46817e);
    } else if (view_.loaded && view_.count == HOSINO_MOUSE_MAX_HOSTS) {
        lv_obj_set_pos(label(device_rows_,"已存满 3 台，移除一台可配对新设备",&hosino_font_16,kDim),12,y+7);
    }
}

void HosinoAirMouse::deviceAction(lv_event_t *event)
{
    auto *self = static_cast<HosinoAirMouse *>(lv_event_get_user_data(event));
    if (!self->foreground_) return;
    auto *button = static_cast<lv_obj_t *>(lv_event_get_current_target(event));
    const int action = static_cast<int>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(button)));
    if (action == OpenDevices) { self->openDevices(); return; }
    if (action == CloseDevices) { self->closeDevices(); return; }
    if (action == AddDevice) {
        hosino_ble_mouse_select(nullptr);
    } else if (action >= ForgetFirst) {
        const int index = action - ForgetFirst;
        if (index >= self->view_.count) return;
        if (self->confirm_forget_ != index) { self->confirm_forget_ = index; self->drawDevices(); return; }
        hosino_ble_mouse_forget(&self->view_.peers[index]);
    } else {
        const int index = action - SelectFirst;
        if (index < 0 || index >= self->view_.count) return;
        if (hosino_ble_mouse_select(&self->view_.peers[index]) == ESP_OK) self->closeDevices();
        return;
    }
    self->confirm_forget_ = -1;
    self->poll();
}

void HosinoAirMouse::changeSensitivity(lv_event_t *event)
{
    auto *self = static_cast<HosinoAirMouse *>(lv_event_get_user_data(event));
    if (!self->foreground_) return;
    self->speed_ = (self->speed_ + 1) % 3;
    airmouse_motion_set_sensitivity(kGain[self->speed_]);
    lv_label_set_text_static(self->speed_label_, kSpeedLabel[self->speed_]);
    nvs_handle_t prefs;
    esp_err_t rc = nvs_open("airmouse", NVS_READWRITE, &prefs);
    if (rc == ESP_OK) {
        rc = nvs_set_u8(prefs, "speed", self->speed_);
        if (rc == ESP_OK) rc = nvs_commit(prefs);
        nvs_close(prefs);
    }
    if (rc != ESP_OK) ESP_LOGW("airmouse", "Save speed: %s", esp_err_to_name(rc));
}

ESP_UTILS_REGISTER_PLUGIN_WITH_CONSTRUCTOR(systems::base::App, HosinoAirMouse, "HosinoAirMouse", []() {
    return std::make_shared<HosinoAirMouse>();
})
} // namespace esp_brookesia::apps
