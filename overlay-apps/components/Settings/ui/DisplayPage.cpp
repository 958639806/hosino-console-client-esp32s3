#include "hosino_ui_fonts.h"
#include "DisplayPage.hpp"
#include "SettingsMeters.hpp"
#include "esp_log.h"
#include "../Settings.hpp"

#define ESP_UTILS_LOG_TAG "BS:DisplayPage"
#include "esp_lib_utils.h"

namespace esp_brookesia::apps
{
    DisplayPage *DisplayPage::_instance = nullptr;

    DisplayPage *DisplayPage::requestInstance(bool use_status_bar, bool use_navigation_bar)
    {
        if (_instance == nullptr)
        {
            _instance = new DisplayPage(use_status_bar, use_navigation_bar);
        }
        return _instance;
    }

    DisplayPage::DisplayPage(bool use_status_bar, bool use_navigation_bar)
        : App("显示", nullptr, true, use_status_bar, use_navigation_bar),
          page_root(nullptr), label(nullptr), list1(nullptr)
    {
    }

    DisplayPage::~DisplayPage()
    {
    }

    bool DisplayPage::run()
    {
        ESP_UTILS_LOGD("DisplayPage Run");
        lv_obj_clean(lv_scr_act());

        page_root = settings_ui::create_page(lv_scr_act());
        settings_ui::create_header(page_root, "显示", [](lv_event_t *e) {
            (void)e;
            Settings::requestInstance()->requestRootPage();
        });

        settings_ui::init_list_styles(style_list, style_list_btn, style_list_text, style_list_btn_pressed);
        list1 = settings_ui::create_content_list(page_root);
        lv_obj_add_style(list1, &style_list, LV_PART_MAIN);

        const int value = std::clamp<int>(bsp_display_brightness_get(), 20, 100);
        auto *brightness_slider = settings_ui::meters::level(list1, true, value, label);
        lv_obj_add_event_cb(brightness_slider, event_handler_cb, LV_EVENT_VALUE_CHANGED, this);
        return true;
    }

    void DisplayPage::event_handler_cb(lv_event_t *e)
    {
        DisplayPage *instance = static_cast<DisplayPage *>(lv_event_get_user_data(e));
        lv_obj_t *slider = static_cast<lv_obj_t *>(lv_event_get_target(e));
        if (instance == nullptr || slider == nullptr || !lv_obj_has_class(slider, &lv_slider_class)) {
            return;
        }

        const int32_t value = lv_slider_get_value(slider);
        if (instance->label != nullptr) {
            lv_label_set_text_fmt(instance->label, "%ld%%", static_cast<long>(value));
        }
        bsp_display_brightness_set(value);
    }

    bool DisplayPage::back()
    {
        ESP_UTILS_LOGD("DisplayPage Back");
        Settings::requestInstance()->showRootPage();
        return true;
    }

    bool DisplayPage::close()
    {
        ESP_UTILS_LOGD("DisplayPage Close");
        if (page_root != nullptr)
        {
            lv_obj_del(page_root);
            page_root = nullptr;
            label = nullptr;
            list1 = nullptr;
            settings_ui::reset_list_styles(style_list, style_list_btn, style_list_text, style_list_btn_pressed);
        }
        return true;
    }

} // namespace esp_brookesia::apps
