// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include "hosino_buttons.h"

namespace esp_brookesia::apps::bili {

enum class BiliKeyAction : uint8_t {
    Disabled = 0,
    Back = 1,
    PlayPause = 2,
    QuickMenu = 3,
    Search = 4,
    Danmaku = 5,
    Rotate = 6,
    Count,
};

class BiliKeyShortcuts {
public:
    // A missing setting is normal. Invalid or unreadable data leaves defaults in RAM.
    esp_err_t load();
    esp_err_t save() const;
    BiliKeyAction action(hosino_button_id_t button) const;
    bool set(hosino_button_id_t button, BiliKeyAction action);
    void reset();
    static const char *caption(BiliKeyAction action);
    static const char *buttonCaption(hosino_button_id_t button);

private:
    static constexpr std::array<BiliKeyAction, 3> Defaults{
        BiliKeyAction::QuickMenu, BiliKeyAction::Back, BiliKeyAction::QuickMenu,
    };
    std::array<BiliKeyAction, Defaults.size()> _actions = Defaults;
};

} // namespace esp_brookesia::apps::bili
