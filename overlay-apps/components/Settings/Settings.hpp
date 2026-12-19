/*
 * SPDX-FileCopyrightText: 2023-2025 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "systems/phone/esp_brookesia_phone_app.hpp"
#include "lvgl.h"
#include "bsp/esp-bsp.h"
#include "bsp_board_extra.h"
#include "./ui/AboutPage.hpp"
#include "./ui/DisplayPage.hpp"
#include "./ui/PowerPage.hpp"
#include "./ui/SoundPage.hpp"
#include "./ui/StoragePage.hpp"
#include "./ui/WlanPage.hpp"
#include "./ui/BluetoothPage.hpp"

namespace esp_brookesia::apps
{

    /**
     * @brief Settings application for displaying a list of options
     *
     */
    class Settings : public systems::phone::App
    {
    public:
        static Settings *requestInstance(bool use_status_bar = true, bool use_navigation_bar = false);
        ~Settings();
        bool run(void) override;
        void showRootPage();
        void requestRootPage();
        // System shortcuts pass a static route literal or nullptr for home.
        bool showShortcut(const char *page_name);

    protected:
        Settings(bool use_status_bar, bool use_navigation_bar);

        bool back(void) override;
        bool close(void) override;
        bool init(void) override;
        bool deinit(void) override;
        bool pause(void) override;
        bool resume(void) override;

    private:
        enum class ActivePage {
            None,
            Wlan,
            Bluetooth,
            Sound,
            Display,
            Power,
            Storage,
            About,
        };

        static void event_handler_cb(lv_event_t *e);
        static void open_page_async_cb(void *user_data);
        static void show_root_async_cb(void *user_data);
        bool canNavigate() const;
        void cancelNavigation();
        void requestPage(const char *page_name);
        void refresh_summary();
        void toggle_search(bool open);
        void filter_results();
        static void search_key(lv_event_t *e);
        void create_settings_ui();
        void destroy_settings_ui();
        void event_handler(lv_event_t *e);
        void open_page(const char *page_name);
        void close_active_page();

        esp_err_t initWifi();

    private:
        static Settings *_instance;
        lv_obj_t *page_root;
        lv_obj_t *list1;
        lv_obj_t *_summary[7]{};
        lv_obj_t *_search_panel = nullptr, *_search_text = nullptr, *_results = nullptr;
        lv_timer_t *_summary_timer = nullptr;
        int _home_scroll = 0;
        int _search_scroll = 0;
        bool _restore_search = false;
        char _query[21]{};
        ActivePage active_page;
        lv_obj_t *_app_screen = nullptr;
        bool _foreground = false;
        const char *_pending_page = nullptr;
        bool _pending_root = false;
    };

} // namespace esp_brookesia::apps
