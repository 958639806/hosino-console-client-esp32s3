// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "lvgl.h"
#include "systems/phone/esp_brookesia_phone_app.hpp"
#include "esp_err.h"
#include "hosino_ble_mouse.h"

namespace esp_brookesia::apps {
class HosinoAirMouse : public systems::phone::App {
public:
    HosinoAirMouse();
    ~HosinoAirMouse() override;

protected:
    bool run() override;
    bool pause() override;
    bool resume() override;
    bool back() override;
    bool close() override;
    bool deinit() override;
    bool cleanResource() override;

private:
    static void tick(lv_timer_t *timer);
    static void touch(lv_event_t *event);
    static void retry(lv_event_t *event);
    static void changeSensitivity(lv_event_t *event);
    static void deviceAction(lv_event_t *event);
    void openDevices();
    void closeDevices();
    void drawDevices();
    void start();
    void stop();
    void poll();
    void updateStatus(esp_err_t ble, esp_err_t motion);
    void resetTouch();
    lv_timer_t *timer_ = nullptr;
    lv_obj_t *pad_ = nullptr;
    lv_obj_t *wheel_ = nullptr;
    lv_obj_t *status_ = nullptr;
    lv_obj_t *retry_ = nullptr;
    lv_obj_t *hint_ = nullptr;
    lv_obj_t *speed_label_ = nullptr;
    lv_obj_t *sheet_ = nullptr, *device_rows_ = nullptr, *dot_ = nullptr;
    hosino_mouse_hosts_t view_{};
    int confirm_forget_ = -1;
    uint8_t speed_ = 1;
    bool foreground_ = false;
    bool ready_ = false;
    bool tracking_ = false;
    bool scrolling_ = false;
    bool keys_ = false;
    esp_err_t ble_start_ = ESP_OK;
    esp_err_t motion_start_ = ESP_OK;
    int last_status_ = -1;
    int wheel_y_ = 0;
    int wheel_steps_ = 0;
    uint8_t sent_buttons_ = 0;
};
} // namespace esp_brookesia::apps
