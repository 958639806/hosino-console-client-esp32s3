// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "lvgl.h"
#include "systems/phone/esp_brookesia_phone_app.hpp"

namespace esp_brookesia::apps {
class DeskWatch final : public systems::phone::App {
public:
    using Presenter=bool(*)(lv_obj_t *,uint8_t *);
    static DeskWatch *requestInstance();
    void setFramePresenter(Presenter p){present=p;}
    void setTouchCountReader(uint8_t (*fn)()){contacts=fn;}
    ~DeskWatch() override;
protected:
    bool run() override;
    bool pause() override;
    bool resume() override;
    bool close() override;
    bool back() override;
    bool deinit() override;
    bool cleanResource() override;
private:
    DeskWatch();
    struct View;
    View *ui=nullptr;
    Presenter present=nullptr;
    uint8_t (*contacts)()=nullptr;
};
} // namespace esp_brookesia::apps
