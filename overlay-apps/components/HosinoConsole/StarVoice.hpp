// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "systems/phone/esp_brookesia_phone_app.hpp"

namespace esp_brookesia::apps {
class StarVoice final : public systems::phone::App {
public:
    static StarVoice *requestInstance();
    ~StarVoice() override;
    bool run() override;
protected:
    bool back() override;
    bool close() override;
    bool pause() override;
    bool resume() override;
    bool deinit() override;
    bool cleanResource() override;
private:
    StarVoice();
    struct View;
    View *ui=nullptr;
};
} // namespace esp_brookesia::apps
