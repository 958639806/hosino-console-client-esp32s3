// SPDX-License-Identifier: Apache-2.0
#include "BiliKeyShortcuts.hpp"
#include "nvs.h"

namespace esp_brookesia::apps::bili {
namespace {
constexpr char Namespace[] = "bili_keys";
constexpr char Key[] = "shortcuts";
constexpr uint8_t Version = 1;
constexpr std::array ActionNames{"无", "返回", "播放当前视频", "快捷菜单", "搜索", "弹幕开关", "旋转画面"};
constexpr std::array ButtonNames{"中键 · 2", "左键 · 1", "右键 · 3"};
static_assert(ActionNames.size() == static_cast<unsigned>(BiliKeyAction::Count));
static_assert(HOSINO_BUTTON_POWER == 0 && HOSINO_BUTTON_BOOT == 1 && HOSINO_BUTTON_USER == 2);
}

esp_err_t BiliKeyShortcuts::load()
{
    reset();
    nvs_handle_t handle;
    esp_err_t result = nvs_open(Namespace, NVS_READONLY, &handle);
    if (result != ESP_OK) return result == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : result;

    uint8_t stored[1 + Defaults.size()]{};
    size_t length = sizeof(stored);
    result = nvs_get_blob(handle, Key, stored, &length);
    nvs_close(handle);
    if (result != ESP_OK) return result == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : result;
    if (length != sizeof(stored)) return ESP_ERR_INVALID_SIZE;
    if (stored[0] != Version) return ESP_ERR_INVALID_VERSION;

    // Validate the complete blob before replacing any defaults.
    for (size_t i = 1; i < sizeof(stored); ++i) {
        if (stored[i] >= ActionNames.size()) return ESP_ERR_INVALID_ARG;
    }
    for (size_t i = 0; i < _actions.size(); ++i) _actions[i] = static_cast<BiliKeyAction>(stored[i + 1]);
    return ESP_OK;
}

esp_err_t BiliKeyShortcuts::save() const
{
    uint8_t stored[1 + Defaults.size()] = {Version};
    for (size_t i = 0; i < _actions.size(); ++i) stored[i + 1] = static_cast<uint8_t>(_actions[i]);

    nvs_handle_t handle;
    esp_err_t result = nvs_open(Namespace, NVS_READWRITE, &handle);
    if (result != ESP_OK) return result;
    result = nvs_set_blob(handle, Key, stored, sizeof(stored));
    if (result == ESP_OK) result = nvs_commit(handle);
    nvs_close(handle);
    return result;
}

BiliKeyAction BiliKeyShortcuts::action(hosino_button_id_t button) const
{
    const auto index = static_cast<unsigned>(button);
    return index < _actions.size() ? _actions[index] : BiliKeyAction::Disabled;
}

bool BiliKeyShortcuts::set(hosino_button_id_t button, BiliKeyAction action)
{
    const auto index = static_cast<unsigned>(button);
    if (index >= _actions.size() || static_cast<unsigned>(action) >= ActionNames.size()) return false;
    _actions[index] = action;
    return true;
}

void BiliKeyShortcuts::reset()
{
    _actions = Defaults;
}

const char *BiliKeyShortcuts::caption(BiliKeyAction action)
{
    const auto index = static_cast<unsigned>(action);
    return index < ActionNames.size() ? ActionNames[index] : ActionNames[0];
}

const char *BiliKeyShortcuts::buttonCaption(hosino_button_id_t button)
{
    const auto index = static_cast<unsigned>(button);
    return index < ButtonNames.size() ? ButtonNames[index] : "未知键";
}

} // namespace esp_brookesia::apps::bili
