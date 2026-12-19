// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "lvgl.h"
#include "systems/phone/esp_brookesia_phone_app.hpp"

namespace esp_brookesia::apps {
class HosinoHongguo final : public systems::phone::App {
public:
    static HosinoHongguo *requestInstance();
    ~HosinoHongguo() override;
protected:
    bool run() override;
    bool pause() override;
    bool resume() override;
    bool close() override;
    bool back() override;
    bool deinit() override;
    bool cleanResource() override;
private:
    HosinoHongguo();
    struct View;
    View *ui = nullptr;
};
} // namespace esp_brookesia::apps
