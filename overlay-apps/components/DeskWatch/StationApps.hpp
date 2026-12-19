// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "lvgl.h"
#include "systems/phone/esp_brookesia_phone_app.hpp"

namespace esp_brookesia::apps {
struct StationView;
class PcMonitor final : public systems::phone::App {
public:
    static PcMonitor *requestInstance();
    ~PcMonitor() override;
protected:
    bool run() override;
    bool pause() override;
    bool resume() override;
    bool close() override;
    bool back() override;
    bool deinit() override;
    bool cleanResource() override;
private:
    friend struct StationView;
    PcMonitor();
    StationView *ui=nullptr;
};

class QuickDeck final : public systems::phone::App {
public:
    static QuickDeck *requestInstance();
    void setTouchCountReader(uint8_t (*fn)()){ contacts=fn; }
    ~QuickDeck() override;
protected:
    bool run() override;
    bool pause() override;
    bool resume() override;
    bool close() override;
    bool back() override;
    bool deinit() override;
    bool cleanResource() override;
private:
    friend struct StationView;
    QuickDeck();
    StationView *ui=nullptr;
    uint8_t (*contacts)()=nullptr;
};
} // namespace esp_brookesia::apps
