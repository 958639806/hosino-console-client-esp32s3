/*
 * SPDX-FileCopyrightText: 2026 Waveshare
 * SPDX-License-Identifier: Apache-2.0
 */
#include "AboutPage.hpp"
#include "SettingsMeters.hpp"
#include "../Settings.hpp"

#include <cinttypes>
#include <cstdio>
#include <cstring>
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_psram.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_private/esp_clk.h"
#include "bsp/esp-bsp.h"

#define ESP_UTILS_LOG_TAG "BS:AboutPage"
#include "esp_lib_utils.h"

namespace esp_brookesia::apps {
namespace {
lv_obj_t *addValue(lv_obj_t *list, const char *name, const char *value, lv_style_t &style)
{
    auto *row = settings_ui::add_info_row(list, nullptr, name, value, style);
    return lv_obj_get_child(row, -1);
}

void drawOrbit(lv_event_t *event)
{
    using namespace settings_ui::meters;
    lv_area_t a;
    lv_obj_get_coords(static_cast<lv_obj_t *>(lv_event_get_current_target(event)), &a);
    const int x = a.x2 - 87, y = a.y1 + 75;
    auto *layer = lv_event_get_layer(event);
    arc(layer, x, y, 55, 2, 15, 279, 0x739ff7);
    arc(layer, x, y, 55, 2, 296, 345, 0xabc5ff);
    arc(layer, x, y, 40, 8, 148, 326, 0x90dfff);
    arc(layer, x, y, 40, 8, 341, 125, 0xb1a1ff);
    arc(layer, x, y, 27, 16, 0, 360, 0x5782fb);
    arc(layer, x, y, 16, 16, 0, 360, 0x5782fb);
    stroke(layer, x - 62, y + 25, x + 62, y - 25, 3, 0xecf7ff);
    const int sx = x + 35, sy = y - 43;
    stroke(layer, sx - 7, sy, sx + 7, sy, 3, 0xf7fcff);
    stroke(layer, sx, sy - 8, sx, sy + 8, 3, 0xf7fcff);
    stroke(layer, x - 33, y + 43, x - 32, y + 43, 8, 0xeef9ff);
}

void deviceBanner(lv_obj_t *list, const char *version)
{
    using namespace settings_ui::meters;
    auto *hero = surface(list, 151, 0x182547);
    lv_obj_set_style_bg_grad_color(hero, lv_color_hex(0x343f94), 0);
    lv_obj_set_style_bg_grad_dir(hero, LV_GRAD_DIR_HOR, 0);
    caption(hero, "星野系统", &hosino_font_18, LV_ALIGN_TOP_LEFT, 23, 21, 0xdce9ff);
    auto *brand = caption(hero, "HOSINO", &lv_font_montserrat_32, LV_ALIGN_LEFT_MID, 21, -1);
    lv_obj_set_style_text_letter_space(brand, 3, 0);
    auto *build = caption(hero, version, &hosino_font_16, LV_ALIGN_BOTTOM_LEFT, 23, -21, 0xc4d6ff);
    lv_obj_set_width(build, lv_pct(55));
    lv_label_set_long_mode(build, LV_LABEL_LONG_DOT);
    lv_obj_add_event_cb(hero, drawOrbit, LV_EVENT_DRAW_MAIN_END, nullptr);
}

void memoryCard(lv_obj_t *list)
{
    using namespace settings_ui::meters;
    auto *card = surface(list, 96);
    auto *divider = surface(card, 46, 0x343742);
    lv_obj_set_width(divider, 1);
    lv_obj_center(divider);
    uint32_t flash = 0;
    const bool haveFlash = esp_flash_get_physical_size(nullptr, &flash) == ESP_OK;
    for (int i = 0; i < 2; ++i) {
        const int offset = i ? 112 : -112;
        const bool valid = i ? esp_psram_is_initialized() : haveFlash;
        caption(card, i ? "PSRAM 容量" : "Flash 容量", &hosino_font_16,
                LV_ALIGN_TOP_MID, offset, 15, settings_ui::COLOR_SECONDARY_TEXT);
        char text[40];
        if (valid) {
            const auto bytes = i ? esp_psram_get_size() : flash;
            std::snprintf(text, sizeof(text), "%.1f MiB", bytes / 1048576.0);
        }
        auto *amount = caption(card, valid ? text : i ? "未初始化" : "不可用",
                               valid ? &lv_font_montserrat_22 : &hosino_font_18,
                               LV_ALIGN_BOTTOM_MID, offset, -19);
        lv_obj_set_style_text_color(amount, lv_color_hex(i ? 0xbab8ff : 0x83baff), 0);
    }
}
}

AboutPage *AboutPage::_instance = nullptr;

AboutPage *AboutPage::requestInstance(bool use_status_bar, bool use_navigation_bar)
{
    if (_instance == nullptr) {
        _instance = new AboutPage(use_status_bar, use_navigation_bar);
    }
    return _instance;
}

AboutPage::AboutPage(bool use_status_bar, bool use_navigation_bar)
    : App("关于", nullptr, true, use_status_bar, use_navigation_bar)
{
}

AboutPage::~AboutPage() = default;

bool AboutPage::run()
{
    if (page_root != nullptr) {
        close();
    }
    lv_obj_clean(lv_screen_active());
    page_root = settings_ui::create_page(lv_screen_active());
    settings_ui::create_header(page_root, "关于设备", [](lv_event_t *) {
        Settings::requestInstance()->requestRootPage();
    });
    settings_ui::init_list_styles(style_list, style_list_btn, style_list_text, style_list_btn_pressed);
    list1 = settings_ui::create_content_list(page_root);
    lv_obj_add_style(list1, &style_list, LV_PART_MAIN);

    const auto *app = esp_app_get_description();
    deviceBanner(list1, app->version);
    memoryCard(list1);
    settings_ui::add_section(list1, "设备", style_list_text);
    addValue(list1, "制造商", "Waveshare", style_list_btn);
    settings_ui::add_detail_row(list1, "型号", "ESP32-S3-Touch-AMOLED-2.16", style_list_btn);
    esp_chip_info_t chip = {};
    esp_chip_info(&chip);
    char text[96];
    std::snprintf(text, sizeof(text), "ESP32-S3 / rev %u", static_cast<unsigned>(chip.revision));
    addValue(list1, "芯片", text, style_list_btn);
    std::snprintf(text, sizeof(text), "%u 核", static_cast<unsigned>(chip.cores));
    addValue(list1, "CPU 核数", text, style_list_btn);
    cpu_value = addValue(list1, "CPU 频率", "正在读取…", style_list_btn);
    std::snprintf(text, sizeof(text), "%d x %d", BSP_LCD_H_RES, BSP_LCD_V_RES);
    addValue(list1, "屏幕分辨率", text, style_list_btn);

    settings_ui::add_section(list1, "软件", style_list_text);
    settings_ui::add_detail_row(list1, "固件版本", app->version, style_list_btn);
    settings_ui::add_detail_row(list1, "ESP-IDF", esp_get_idf_version(), style_list_btn);
    std::snprintf(text, sizeof(text), "%u.%u.%u%s", lv_version_major(), lv_version_minor(),
                  lv_version_patch(), lv_version_info());
    addValue(list1, "LVGL", text, style_list_btn);
#ifdef HOSINO_BROOKESIA_VERSION
    addValue(list1, "Brookesia", HOSINO_BROOKESIA_VERSION, style_list_btn);
#elif defined(BROOKESIA_CORE_VER_MAJOR)
    std::snprintf(text, sizeof(text), "%d.%d.%d", BROOKESIA_CORE_VER_MAJOR,
                  BROOKESIA_CORE_VER_MINOR, BROOKESIA_CORE_VER_PATCH);
    addValue(list1, "Brookesia", text, style_list_btn);
#else
    addValue(list1, "Brookesia", "版本不可用", style_list_btn);
#endif
    std::snprintf(text, sizeof(text), "%s %s", app->date, app->time);
    settings_ui::add_detail_row(list1, "编译时间", text, style_list_btn);
    uptime_value = addValue(list1, "运行时间", "正在读取…", style_list_btn);
    refreshRuntime();
    refresh_timer = lv_timer_create(refreshTimerCallback, 1000, this);
    return refresh_timer != nullptr;
}

bool AboutPage::back()
{
    Settings::requestInstance()->showRootPage();
    return true;
}

bool AboutPage::close()
{
    if (refresh_timer != nullptr) {
        lv_timer_delete(refresh_timer);
        refresh_timer = nullptr;
    }
    if (page_root != nullptr) {
        lv_obj_delete(page_root);
        page_root = nullptr;
        uptime_value = nullptr;
        cpu_value = nullptr;
        list1 = nullptr;
        settings_ui::reset_list_styles(style_list, style_list_btn, style_list_text, style_list_btn_pressed);
    }
    return true;
}

void AboutPage::refreshTimerCallback(lv_timer_t *timer)
{
    auto *page = static_cast<AboutPage *>(lv_timer_get_user_data(timer));
    if (page != nullptr) {
        page->refreshRuntime();
    }
}

void AboutPage::refreshRuntime()
{
    if (uptime_value != nullptr) {
        const uint64_t seconds = static_cast<uint64_t>(esp_timer_get_time()) / 1000000;
        lv_label_set_text_fmt(uptime_value, "%" PRIu64 " 天 %02u:%02u:%02u", seconds / 86400,
            static_cast<unsigned>((seconds / 3600) % 24), static_cast<unsigned>((seconds / 60) % 60),
            static_cast<unsigned>(seconds % 60));
    }
    if (cpu_value != nullptr) {
        char current[24];
        std::snprintf(current, sizeof(current), "%d MHz", esp_clk_cpu_freq() / 1000000);
        if (std::strcmp(current, lv_label_get_text(cpu_value))) lv_label_set_text(cpu_value, current);
    }
}

} // namespace esp_brookesia::apps
