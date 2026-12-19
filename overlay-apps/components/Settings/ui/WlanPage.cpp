#include "hosino_ui_fonts.h"
#include "hosino_chat_fonts.h"
#include "WlanPage.hpp"
#include "WlanPhyRate.hpp"
#include "../Settings.hpp"
#include "SettingsConnectivity.hpp"
#include "system_status.hpp"

#define ESP_UTILS_LOG_TAG "BS:WlanPage"
#include "esp_lib_utils.h"
#include "esp_timer.h"
#include "nvs.h"
#include "lwip/etharp.h"
#include "lwip/inet_chksum.h"
#include "lwip/ip4.h"
#include "lwip/netif.h"
#include "lwip/prot/icmp.h"
#include "lwip/prot/ip.h"
#include "lwip/tcpip.h"

#include <stdlib.h>

LV_IMG_DECLARE(wifi_1);
LV_IMG_DECLARE(wifi_2);
LV_IMG_DECLARE(wifi_3);
LV_IMG_DECLARE(wifi_4);

namespace esp_brookesia::apps
{
    namespace {
    portMUX_TYPE capture_mux = portMUX_INITIALIZER_UNLOCKED;
    uint8_t sample_sta[6]{}, sample_ap[6]{};
    wlan_rate::SampleWindow samples{};
    std::atomic_bool bulk_sample_full{false};

    void receive_link_sample(void *buffer, wifi_promiscuous_pkt_type_t type)
    {
        if (type != WIFI_PKT_DATA || !buffer || bulk_sample_full.load(std::memory_order_relaxed)) return;
        auto *packet = static_cast<const wifi_promiscuous_pkt_t *>(buffer);
        const auto &rx = packet->rx_ctrl;
        if (rx.rx_state) return;
        portENTER_CRITICAL(&capture_mux);
        if (wlan_rate::downlink_data(packet->payload, rx.sig_len, sample_sta, sample_ap)) {
            const unsigned rate = wlan_rate::rx_mbps_x10(rx.sig_mode, rx.rate, rx.mcs, rx.cwb, rx.sgi);
            // The driver's packet timestamp is less accurate during modem sleep.
            samples.add(rate, rx.sig_len, static_cast<uint32_t>(esp_timer_get_time()));
            if (samples.bulk.count == wlan_rate::FrameRates::Capacity)
                bulk_sample_full.store(true, std::memory_order_relaxed);
        }
        portEXIT_CRITICAL(&capture_mux);
    }

    struct GatewayProbe {
        uint8_t interface_index;
        uint16_t sequence;
        unsigned sent;
    };

    // Called in the TCP/IP thread. Replies are sampled by the existing radio
    // callback, so there is no second socket receive queue or ping task.
    void send_gateway_probe(void *context)
    {
        auto &probe = *static_cast<GatewayProbe *>(context);
        auto *interface = netif_get_by_index(probe.interface_index);
        if (!interface || !netif_is_up(interface) || !netif_is_link_up(interface)) return;
        const auto *gateway = netif_ip4_gw(interface);
        const auto *local = netif_ip4_addr(interface);
        if (ip4_addr_isany(gateway) || ip4_addr_isany(local) || ip4_addr_ismulticast(gateway) ||
            ip4_addr_isbroadcast(gateway, interface) ||
            !ip4_addr_netcmp(gateway, local, netif_ip4_netmask(interface))) return;

        // Capture a small reply too when this router filters ICMP.
        if (probe.sequence == 1) etharp_request(interface, gateway);
        auto *packet = pbuf_alloc(PBUF_IP, sizeof(icmp_echo_hdr) + 1120, PBUF_RAM);
        if (!packet) return;
        // lwIP allocates PBUF_RAM as a single contiguous payload.
        std::memset(packet->payload, 0, packet->len);
        auto *echo = static_cast<icmp_echo_hdr *>(packet->payload);
        echo->type = ICMP_ECHO;
        echo->id = lwip_htons(0x4853);
        echo->seqno = lwip_htons(probe.sequence);
        echo->chksum = inet_chksum_pbuf(packet);
        if (ip4_output_if(packet, local, gateway, 1, 0, IP_PROTO_ICMP, interface) == ERR_OK)
            ++probe.sent;
        pbuf_free(packet);
    }

    struct LinkMode {
        const char *protocol;
        unsigned channel_mhz;
        const char *description;
    };

    LinkMode describe_link_mode(wifi_phy_mode_t mode)
    {
        switch (mode) {
        case WIFI_PHY_MODE_HT40: return {"11n", 40, "802.11n · 40 MHz · 理论上限 150 Mbps"};
        case WIFI_PHY_MODE_HT20: return {"11n", 20, "802.11n · 20 MHz · 理论上限 72.2 Mbps"};
        case WIFI_PHY_MODE_11G: return {"11g", 20, "802.11g · 20 MHz · 理论上限 54 Mbps"};
        case WIFI_PHY_MODE_11B: return {"11b", 0, "802.11b · 理论上限 11 Mbps"};
        case WIFI_PHY_MODE_LR: return {"LR", 0, "LR"};
        default: return {"unknown", 0, "协商制式未知"};
        }
    }
    } // namespace

    static void copy_bounded_ssid(char *destination, size_t destination_size,
                                  const uint8_t *source, size_t source_size)
    {
        if (!destination || destination_size == 0) {
            return;
        }
        const size_t source_length = source ?
                                     strnlen(reinterpret_cast<const char *>(source), source_size) : 0;
        const size_t copy_length = source_length < destination_size - 1 ?
                                   source_length : destination_size - 1;
        if (copy_length > 0) {
            memcpy(destination, source, copy_length);
        }
        destination[copy_length] = '\0';
    }

    WlanPage *WlanPage::_instance = nullptr;

    lv_obj_t *WlanPage::ta = nullptr;
    lv_obj_t *WlanPage::kb = nullptr;

    WlanPage *WlanPage::requestInstance(bool use_status_bar, bool use_navigation_bar)
    {
        if (_instance == nullptr)
        {
            _instance = new WlanPage(use_status_bar, use_navigation_bar);
        }
        return _instance;
    }

    WlanPage::WlanPage(bool use_status_bar, bool use_navigation_bar)
        : App("无线网络", nullptr, true, use_status_bar, use_navigation_bar),
          page_root(nullptr), label(nullptr), list1(nullptr),
          connected_text(nullptr), conn_btn(nullptr), available_text(nullptr)
    {
        status_btn = nullptr;
        wlan_switch = nullptr;
        wifi_icon = nullptr;
        spinner = nullptr;
        password_title = nullptr;
        wifi_TaskHandle = nullptr;
        wifi_index = 0;
    }

    WlanPage::~WlanPage() {}

    bool WlanPage::run()
    {
        ESP_UTILS_LOGI("WlanPage Run");
        // Keep background producers gated until every new page object and
        // style has been constructed.
        page_active = false;
        const uint32_t generation = page_generation.fetch_add(1) + 1;
        ++link_revision;
        if (!command_busy.load()) action_error.store(ESP_OK);
        portENTER_CRITICAL(&sta_snapshot_mux);
        sta_config_snapshot = {};
        sta_config_snapshot_valid = false;
        sta_config_snapshot_generation = generation;
        portEXIT_CRITICAL(&sta_snapshot_mux);

        brookesia::system_status::Snapshot system_snapshot = {};
        if (brookesia::system_status::get_snapshot(system_snapshot)) {
            wifi_enabled = system_snapshot.wifi_enabled;
            _nvs_param_map[NVS_KEY_WIFI_ENABLE] = system_snapshot.wifi_enabled;
        } else {
            _nvs_param_map[NVS_KEY_WIFI_ENABLE] = false;
            loadNvsParam();
            wifi_enabled = _nvs_param_map[NVS_KEY_WIFI_ENABLE];
        }

        start_wifi_events();

        CreateWifiUI();

        // Reflect the resident service state without making a potentially
        // blocking Wi-Fi driver call from the LVGL worker task.
        if (wifi_enabled) {
            Wifi_state = WIFIOPEN;
            lv_obj_add_state(wlan_switch, LV_STATE_CHECKED);
            lv_obj_add_state(wlan_switch, LV_STATE_DISABLED);
            lv_obj_remove_flag(spinner, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(list1, LV_OBJ_FLAG_HIDDEN);
        } else {
            Wifi_state = WIFICLOSE;
            lv_obj_remove_state(wlan_switch, LV_STATE_CHECKED);
            lv_obj_remove_state(wlan_switch, LV_STATE_DISABLED);
            lv_obj_add_flag(spinner, LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(list1, LV_OBJ_FLAG_HIDDEN);
        }

        // The background task owns blocking scan/connect calls and posts UI work
        // back to LVGL with lv_async_call.
        if (wifi_TaskHandle == nullptr) {
            wifi_task_running = true;
            BaseType_t task_ret = xTaskCreate(wifi_task, "wifi_task", 6 * 1024, this, 9, &wifi_TaskHandle);
            if (task_ret != pdPASS) {
                wifi_task_running = false;
                wifi_TaskHandle = nullptr;
                ESP_UTILS_LOGE("Create Wi-Fi task failed");
                return false;
            }
        }

        // A worker can survive page close, so explicitly wake it when the page
        // is reopened and a fresh scan is required.
        page_active = true;
        xTaskNotifyGive(wifi_TaskHandle);

        return true;
    }

    bool WlanPage::back()
    {
        ESP_UTILS_LOGI("WlanPage Back");

        Settings::requestInstance()->showRootPage();
        return true;
    }

    bool WlanPage::close()
    {
        ESP_UTILS_LOGI("WlanPage Close");
        page_active = false;
        page_generation.fetch_add(1);
        if (network_timer) { lv_timer_delete(network_timer); network_timer = nullptr; }

        // Never wait for the scan task while the LVGL worker owns the GUI lock.
        // The WlanPage singleton outlives its page objects; the resident worker
        // checks page_active before posting any UI callback and is reused on the
        // next visit.
        if (wifi_TaskHandle) {
            xTaskNotifyGive(wifi_TaskHandle);
        }

        if(wifi_events_registered)
            stop_wifi_events();
        if (page_root != nullptr)
        {
            lv_obj_del(page_root);
            page_root = nullptr;
            label = nullptr;
            list1 = nullptr;
            connected_text = nullptr;
            conn_btn = nullptr;
            available_text = nullptr;
            status_btn = nullptr;
            wlan_switch = nullptr;
            wifi_icon = nullptr;
            spinner = nullptr;
            password_title = nullptr;
            network_status = disconnect_button = forget_button = reconnect_button = nullptr;
            link_rate_label = nullptr;
            ta = nullptr;
            kb = nullptr;
            wifi_btns.clear();
            settings_ui::reset_list_styles(style_list, style_list_btn, style_list_text, style_list_btn_pressed);
        }

        return true;
    }


    void WlanPage::CreateWifiUI()
    {
        lv_obj_clean(lv_scr_act());

        page_root = settings_ui::create_page(lv_scr_act());
        status_btn = settings_ui::create_header(page_root, "无线网络", [](lv_event_t *e) {
            (void)e;
            Settings::requestInstance()->requestRootPage();
        });

        settings_ui::init_list_styles(style_list, style_list_btn, style_list_text, style_list_btn_pressed);

        const bool round_page = settings_ui::is_round_page(page_root);
        if (round_page) {
            lv_style_set_height(&style_list_btn, 72);
            lv_style_set_pad_hor(&style_list_btn, 14);
            lv_style_set_pad_ver(&style_list_btn, 8);
            lv_style_set_text_font(&style_list_btn, &hosino_font_18);
            lv_style_set_text_font(&style_list_text, &hosino_font_18);
            lv_style_set_pad_top(&style_list_text, 10);
        }

        list1 = settings_ui::create_content_list(page_root);
        lv_obj_add_style(list1, &style_list, LV_PART_MAIN);

        wlan_switch = settings_ui::connectivity_header(list1, style_list_btn, LV_SYMBOL_WIFI,
                                                        "Wi-Fi", network_status);
        if (!wifi_enabled) lv_label_set_text(network_status, "Wi-Fi 已关闭");
        lv_obj_remove_state(wlan_switch, LV_STATE_CHECKED);

        lv_obj_add_event_cb(wlan_switch, [](lv_event_t *e)
        {
            lv_obj_t *sw = static_cast<lv_obj_t *>(lv_event_get_target(e));
            bool checked = lv_obj_has_state(sw, LV_STATE_CHECKED);
            auto page = WlanPage::requestInstance();

            if (checked) page->toggleWifiUI(WIFIOPEN);
            else page->toggleWifiUI(WIFICLOSE);
        },
        LV_EVENT_VALUE_CHANGED, nullptr);

        link_rate_label = settings_ui::add_detail_row(list1, "接收链路速率", "正在读取…", style_list_btn);
        auto *rate_row = lv_obj_get_parent(link_rate_label);
        lv_obj_add_style(rate_row, &style_list_btn_pressed, LV_STATE_PRESSED);
        lv_obj_set_style_pad_row(rate_row, 7, 0);
        auto *retry = lv_label_create(rate_row);
        lv_obj_add_flag(retry, LV_OBJ_FLAG_IGNORE_LAYOUT);
        lv_label_set_text(retry, "点此重测");
        lv_obj_set_style_text_font(retry, &hosino_chat_font_16, 0);
        lv_obj_set_style_text_color(retry, lv_color_hex(0x8dbbff), 0);
        lv_obj_align(retry, LV_ALIGN_TOP_RIGHT, 0, 1);
        lv_obj_set_style_text_font(link_rate_label, &hosino_chat_font_16, 0);
        lv_obj_set_style_text_line_space(link_rate_label, 4, 0);
        lv_obj_add_flag(rate_row, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_event_cb(rate_row, [](lv_event_t *event) {
            auto *page = static_cast<WlanPage *>(lv_event_get_user_data(event));
            ++page->link_revision;
            page->refreshNetworkActions();
            if (page->wifi_TaskHandle) xTaskNotifyGive(page->wifi_TaskHandle);
        }, LV_EVENT_SHORT_CLICKED, this);
        disconnect_button = lv_list_add_button(list1, LV_SYMBOL_CLOSE, "断开连接");
        reconnect_button = lv_list_add_button(list1, LV_SYMBOL_REFRESH, "连接已保存网络");
        forget_button = lv_list_add_button(list1, LV_SYMBOL_TRASH, "忘记此网络");
        for (auto button : {disconnect_button, reconnect_button, forget_button}) {
            lv_obj_add_style(button, &style_list_btn, LV_PART_MAIN);
            lv_obj_add_style(button, &style_list_btn_pressed, LV_STATE_PRESSED);
            settings_ui::use_ellipsis_for_button_label(button);
            lv_obj_set_flex_align(button, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            auto *name = settings_ui::get_button_label(button);
            lv_obj_set_style_text_font(name, &hosino_font_18, 0);
            lv_obj_set_style_text_color(name, lv_color_hex(button == forget_button ? 0xff8286 : 0x8dbbff), 0);
            lv_obj_set_style_text_font(lv_obj_get_child(button, 0), &lv_font_montserrat_18, 0);
            lv_obj_add_event_cb(button, networkActionCallback, LV_EVENT_CLICKED, this);
            lv_obj_add_flag(button, LV_OBJ_FLAG_HIDDEN);
        }
        network_timer = lv_timer_create([](lv_timer_t *timer) {
            auto *page = static_cast<WlanPage *>(lv_timer_get_user_data(timer));
            if (page && page->page_active) page->refreshNetworkActions();
        }, 1000, this);

        lv_obj_update_layout(page_root);
        const lv_coord_t horizontal_margin = settings_ui::get_horizontal_margin(page_root);
        const lv_coord_t header_bottom = settings_ui::get_header_top(page_root) +
                                         settings_ui::PAGE_HEADER_HEIGHT;
        const lv_coord_t keyboard_bottom = round_page
                                           ? settings_ui::get_bottom_margin(page_root) : 16;
        lv_coord_t content_width = lv_obj_get_width(page_root) - horizontal_margin * 2;
        lv_coord_t keyboard_height = lv_obj_get_height(page_root) * (round_page ? 33 : 48) / 100;
        if (content_width < 1) {
            content_width = 1;
        }
        if (keyboard_height < 1) {
            keyboard_height = 1;
        }

        spinner = lv_obj_create(page_root);
        lv_obj_remove_style_all(spinner);
        lv_obj_set_size(spinner, content_width, 124);
        lv_obj_align(spinner, LV_ALIGN_CENTER, 0, 10);
        lv_obj_remove_flag(spinner, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(spinner, LV_OBJ_FLAG_HIDDEN);
        auto *wheel = lv_spinner_create(spinner);
        lv_obj_set_size(wheel, 56, 56);
        lv_obj_align(wheel, LV_ALIGN_TOP_MID, 0, 7);
        lv_obj_set_style_arc_width(wheel, 4, LV_PART_MAIN);
        lv_obj_set_style_arc_width(wheel, 4, LV_PART_INDICATOR);
        lv_obj_set_style_arc_color(wheel, lv_color_hex(0x202b41), LV_PART_MAIN);
        lv_obj_set_style_arc_color(wheel, lv_color_hex(settings_ui::COLOR_ACCENT), LV_PART_INDICATOR);
        label = lv_label_create(spinner);
        lv_label_set_text(label, "正在搜索附近网络…");
        lv_obj_set_style_text_font(label, &hosino_chat_font_16, 0);
        lv_obj_set_style_text_color(label, lv_color_hex(settings_ui::COLOR_SECONDARY_TEXT), 0);
        lv_obj_align(label, LV_ALIGN_TOP_MID, 0, 84);

        password_title = lv_label_create(page_root);
        lv_label_set_text(password_title, "连接无线网络");
        lv_label_set_long_mode(password_title, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_width(password_title, content_width);
        lv_obj_set_style_text_font(password_title, &hosino_chat_font_16, LV_PART_MAIN);
        lv_obj_set_style_text_align(password_title, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_height(password_title, 24);
        lv_obj_set_style_text_color(password_title, lv_color_hex(settings_ui::COLOR_PRIMARY_TEXT), LV_PART_MAIN);
        lv_obj_align(password_title, LV_ALIGN_TOP_MID, 0, header_bottom + 10);
        lv_obj_add_flag(password_title, LV_OBJ_FLAG_HIDDEN);

        ta = lv_textarea_create(page_root);
        lv_obj_add_flag(ta, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_size(ta, content_width, round_page ? 52 : 60);
        lv_obj_align(ta, LV_ALIGN_TOP_MID, 0, header_bottom + 43);

        lv_textarea_set_password_mode(ta, true);
        lv_textarea_set_max_length(ta, sizeof(wifi_pwd) - 1);
        lv_textarea_set_password_show_time(ta, 1500);
        lv_textarea_set_placeholder_text(ta, "请输入密码…");
        lv_obj_set_style_bg_color(ta, lv_color_hex(settings_ui::COLOR_SURFACE), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(ta, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_border_color(ta, lv_color_hex(settings_ui::COLOR_BORDER), LV_PART_MAIN);
        lv_obj_set_style_border_color(ta, lv_color_hex(settings_ui::COLOR_ACCENT), LV_STATE_FOCUSED);
        lv_obj_set_style_border_width(ta, 2, LV_PART_MAIN);
        lv_obj_set_style_pad_hor(ta, 18, 0);
        lv_obj_set_style_pad_ver(ta, 15, 0);
        lv_obj_set_style_radius(ta, 18, LV_PART_MAIN);
        lv_obj_set_style_text_color(ta, lv_color_hex(settings_ui::COLOR_PRIMARY_TEXT), LV_PART_MAIN);
        lv_obj_set_style_text_color(ta, lv_color_hex(settings_ui::COLOR_SECONDARY_TEXT), LV_PART_TEXTAREA_PLACEHOLDER);
        lv_obj_set_style_text_font(ta,
                                   round_page ? &hosino_font_18 : &hosino_font_18,
                                   LV_PART_MAIN);
        lv_obj_set_style_text_font(ta,
                                   round_page ? &hosino_font_18 : &hosino_font_18,
                                   LV_PART_TEXTAREA_PLACEHOLDER);
        lv_obj_set_style_bg_color(ta, lv_color_white(), LV_PART_CURSOR);
        lv_obj_set_style_bg_opa(ta, LV_OPA_COVER, LV_PART_CURSOR);
        lv_obj_add_event_cb(ta, ta_event_cb, LV_EVENT_ALL, this);

        kb = lv_keyboard_create(page_root);
        lv_obj_add_flag(kb, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_size(kb, content_width, keyboard_height);
        lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, -keyboard_bottom);
        lv_obj_set_style_bg_color(kb, lv_color_hex(settings_ui::COLOR_BACKGROUND), LV_PART_MAIN);
        lv_obj_set_style_border_width(kb, 0, LV_PART_MAIN);
        lv_obj_set_style_pad_all(kb, 0, LV_PART_MAIN);
        lv_obj_set_style_pad_row(kb, 6, LV_PART_MAIN);
        lv_obj_set_style_pad_column(kb, 4, LV_PART_MAIN);
        lv_obj_set_style_bg_color(kb, lv_color_hex(0x2a2d36), LV_PART_ITEMS);
        lv_obj_set_style_bg_color(kb, lv_color_hex(settings_ui::COLOR_ACCENT),
                                  static_cast<lv_style_selector_t>(LV_PART_ITEMS) | LV_STATE_PRESSED);
        lv_obj_set_style_text_color(kb, lv_color_hex(settings_ui::COLOR_PRIMARY_TEXT), LV_PART_ITEMS);
        lv_obj_set_style_text_font(kb,
                                   round_page ? &hosino_font_16 : &hosino_font_18,
                                   LV_PART_ITEMS);
        lv_obj_set_style_border_width(kb, 0, LV_PART_ITEMS);
        lv_obj_set_style_shadow_width(kb, 0, LV_PART_ITEMS);
        lv_obj_set_style_radius(kb, 10, LV_PART_ITEMS);
        lv_keyboard_set_textarea(kb, ta);
        lv_obj_add_event_cb(kb, kb_event_cb, LV_EVENT_ALL, this);
    }

    void WlanPage::networkActionCallback(lv_event_t *event)
    {
        auto *page = static_cast<WlanPage *>(lv_event_get_user_data(event));
        if (!page || !page->page_active || lv_event_get_code(event) != LV_EVENT_CLICKED ||
                page->command_busy.load()) return;
        auto *target = static_cast<lv_obj_t *>(lv_event_get_target(event));
        if (target != page->forget_button && target != page->disconnect_button &&
                target != page->reconnect_button) return;
        WorkerCommand command = target == page->forget_button ? WorkerCommand::FORGET
            : target == page->disconnect_button ? WorkerCommand::DISCONNECT_ONLY
            : WorkerCommand::RECONNECT;
        page->action_error.store(ESP_OK);
        page->post_worker_command(command);
        page->refreshNetworkActions();
    }

    void WlanPage::refreshNetworkActions()
    {
        if (!page_active || !network_status) return;
        brookesia::system_status::Snapshot state = {};
        brookesia::system_status::get_snapshot(state);
        wifi_config_t config = {};
        bool config_valid = false;
        char rate_text[sizeof(link_snapshot)]{};
        portENTER_CRITICAL(&sta_snapshot_mux);
        config_valid = sta_config_snapshot_valid &&
                       sta_config_snapshot_generation == page_generation.load();
        if (config_valid) config = sta_config_snapshot;
        if (link_snapshot_revision == link_revision.load())
            memcpy(rate_text, link_snapshot, sizeof(rate_text));
        portEXIT_CRITICAL(&sta_snapshot_mux);
        const bool saved = config_valid && config.sta.ssid[0] != 0;
        const bool paused = brookesia::system_status::is_wifi_reconnect_paused();
        const bool busy = command_busy.load();
        const int error = action_error.load();
        char message[96];
        const char *description = nullptr;
        if (busy) description = "正在处理…";
        else if (error != ESP_OK) {
            snprintf(message, sizeof(message), "操作失败：%s", esp_err_to_name(error));
            description = message;
        } else if (!state.wifi_enabled) description = "Wi-Fi 已关闭";
        else if (state.wifi_connected) {
            snprintf(message, sizeof(message), "已连接 · %d dBm", state.wifi_rssi);
            description = message;
        } else if (paused) description = saved ? "已断开，保留密码" : "已忘记网络";
        else if (saved && (state.wifi_disconnect_reason == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT ||
                           state.wifi_disconnect_reason == WIFI_REASON_HANDSHAKE_TIMEOUT))
            description = "无线握手超时，稍后重试";
        else if (saved && state.wifi_disconnect_reason == WIFI_REASON_AUTH_FAIL)
            description = "无线认证失败，请检查密码";
        else description = saved ? "未连接，可重新连接" : "请选择网络";
        if (strcmp(lv_label_get_text(network_status), description)) lv_label_set_text(network_status, description);
        settings_ui::apply_connection_tint(network_status, state.wifi_connected, error != ESP_OK);
        auto visibility = [](lv_obj_t *object, bool visible) {
            if (!object) return;
            if (visible) lv_obj_remove_flag(object, LV_OBJ_FLAG_HIDDEN);
            else lv_obj_add_flag(object, LV_OBJ_FLAG_HIDDEN);
        };
        visibility(disconnect_button, state.wifi_enabled && saved && !paused);
        const bool show_rate = state.wifi_enabled && state.wifi_connected;
        visibility(lv_obj_get_parent(link_rate_label), show_rate);
        if (show_rate) {
            const char *value = rate_text[0] ? rate_text : "正在采样…";
            if (strcmp(lv_label_get_text(link_rate_label), value))
                lv_label_set_text(link_rate_label, value);
        }
        visibility(reconnect_button, state.wifi_enabled && saved && !state.wifi_connected);
        visibility(forget_button, saved);
        const bool scanning = Wifi_state.load() == WIFISCAN;
        for (auto button : {disconnect_button, reconnect_button, forget_button, wlan_switch}) {
            if (!button) continue;
            if (busy || scanning) lv_obj_add_state(button, LV_STATE_DISABLED);
            else lv_obj_remove_state(button, LV_STATE_DISABLED);
        }
        for (auto button : wifi_btns) {
            if (busy || scanning) lv_obj_add_state(button, LV_STATE_DISABLED);
            else lv_obj_remove_state(button, LV_STATE_DISABLED);
        }
        if (connected_text && conn_btn && wifi_icon && config_valid) {
            visibility(connected_text, saved && state.wifi_enabled);
            visibility(conn_btn, saved && state.wifi_enabled);
            if (saved) {
                char stored_ssid[33] = {};
                copy_bounded_ssid(stored_ssid, sizeof(stored_ssid), config.sta.ssid,
                                  sizeof(config.sta.ssid));
                const auto *section = state.wifi_connected ? "已连接网络" : "已保存网络";
                const auto *icon = state.wifi_connected ? LV_SYMBOL_OK : LV_SYMBOL_CLOSE;
                if (strcmp(lv_label_get_text(connected_text), section)) lv_label_set_text(connected_text, section);
                if (strcmp(lv_list_get_button_text(list1, conn_btn), stored_ssid))
                    lv_list_set_button_text(list1, conn_btn, stored_ssid);
                if (strcmp(lv_label_get_text(wifi_icon), icon)) lv_label_set_text(wifi_icon, icon);
                const auto fill = lv_color_hex(state.wifi_connected ? 0x235ec8 : settings_ui::COLOR_SURFACE);
                if (!lv_color_eq(lv_obj_get_style_bg_color(conn_btn, LV_PART_MAIN), fill)) lv_obj_set_style_bg_color(conn_btn, fill, 0);
                lv_obj_remove_flag(conn_btn, LV_OBJ_FLAG_CLICKABLE);
            }
        }
        if (wlan_switch && !busy && Wifi_state.load() != WIFISCAN &&
                Wifi_state.load() != CONNECTING) {
            if (state.wifi_enabled) lv_obj_add_state(wlan_switch, LV_STATE_CHECKED);
            else lv_obj_remove_state(wlan_switch, LV_STATE_CHECKED);
        }
    }

    bool WlanPage::OpenWifi()
    {
        ESP_UTILS_LOGI("WlanPage OpenWifi");
        if (command_busy.load() || !wifi_TaskHandle) return false;

        if (!wifi_events_registered) start_wifi_events();

        // Driver start/stop and NVS commits can wait on the resident monitor.
        // Queue them to wifi_task so this LVGL event callback always returns.
        wifi_enabled = true;
        _nvs_param_map[NVS_KEY_WIFI_ENABLE] = true;

        if (wlan_switch) {
            lv_obj_add_state(wlan_switch, LV_STATE_CHECKED);
            lv_obj_add_state(wlan_switch, LV_STATE_DISABLED);
        }
        if (spinner) {
            lv_label_set_text(label, "正在搜索附近网络…");
            lv_obj_remove_flag(spinner, LV_OBJ_FLAG_HIDDEN);
        }
        if (list1) {
            lv_obj_add_flag(list1, LV_OBJ_FLAG_HIDDEN);
        }

        return post_worker_command(WorkerCommand::ENABLE);
    }

    bool WlanPage::CloseWifi()
    {
        ESP_UTILS_LOGI("WlanPage CloseWifi");
        if (command_busy.load() || !wifi_TaskHandle) return false;
        Wifi_state = WIFICLOSE;
        wifi_enabled = false;
        _nvs_param_map[NVS_KEY_WIFI_ENABLE] = false;

        if (wlan_switch) {
            lv_obj_remove_state(wlan_switch, LV_STATE_CHECKED);
            lv_obj_remove_state(wlan_switch, LV_STATE_DISABLED);
        }
        if (spinner) {
            lv_obj_add_flag(spinner, LV_OBJ_FLAG_HIDDEN);
        }
        if (list1) {
            lv_obj_remove_flag(list1, LV_OBJ_FLAG_HIDDEN);
        }

        if (connected_text)
            lv_obj_add_flag(connected_text, LV_OBJ_FLAG_HIDDEN);
        if (conn_btn)
            lv_obj_add_flag(conn_btn, LV_OBJ_FLAG_HIDDEN);
        if (available_text)
            lv_obj_add_flag(available_text, LV_OBJ_FLAG_HIDDEN);
        for (auto btn : wifi_btns)
        {
            if (btn)
                lv_obj_add_flag(btn, LV_OBJ_FLAG_HIDDEN);
        }

        return post_worker_command(WorkerCommand::DISABLE);
    }

    void WlanPage::toggleWifiUI(WifiState visible)
    {
        if (visible == WIFIOPEN)
        {
            _nvs_param_map[NVS_KEY_WIFI_ENABLE] = true;
            printf("WIFIOPEN \r\n");
            OpenWifi();
        }
        else if(visible == WIFICLOSE) {
            printf("WIFICLOSE \r\n");
            _nvs_param_map[NVS_KEY_WIFI_ENABLE] = false;
            CloseWifi();
        }
    }
    // Runs on the LVGL thread after Wi-Fi state changes.
    void WlanPage::wifi_state_cb(void *param)
    {
        WlanPage *self = static_cast<WlanPage *>(param);
        if (!self || !self->page_active || !self->list1) {
            return;
        }
        if (self->kb) {
            lv_obj_add_flag(self->kb, LV_OBJ_FLAG_HIDDEN);
        }
        if (self->ta) {
            lv_obj_add_flag(self->ta, LV_OBJ_FLAG_HIDDEN);
        }
        if (self->password_title) {
            lv_obj_add_flag(self->password_title, LV_OBJ_FLAG_HIDDEN);
        }
        if (self->spinner) {
            lv_obj_add_flag(self->spinner, LV_OBJ_FLAG_HIDDEN);
        }
        lv_obj_remove_flag(self->list1, LV_OBJ_FLAG_HIDDEN);
        if (self->wlan_switch) {
            lv_obj_remove_state(self->wlan_switch, LV_STATE_DISABLED);
            if (self->Wifi_state == WIFICLOSE) {
                lv_obj_remove_state(self->wlan_switch, LV_STATE_CHECKED);
            } else {
                lv_obj_add_state(self->wlan_switch, LV_STATE_CHECKED);
            }
        }
        if (self->status_btn) {
            lv_obj_remove_state(self->status_btn, LV_STATE_DISABLED);
        }


        if (!create_session_timer(self->wifi_sta_cb, 100, self)) {
            ESP_UTILS_LOGW("Create Wi-Fi state refresh timer failed");
        }
        self->refreshNetworkActions();
    }

    // Handles AP list button events and owns the per-button user_data lifetime.
    void WlanPage::wifi_btn_cb(lv_event_t * e)
    {
        lv_event_code_t event_code = lv_event_get_code(e);
        btn_user_data_t *ud = (btn_user_data_t *)lv_event_get_user_data(e);
        if (!ud) {
            return;
        }
        if (event_code == LV_EVENT_DELETE) {
            free(ud);
            return;
        }
        WlanPage *page = static_cast<WlanPage *>(ud->self);
        if (!page || !page->page_active || page->command_busy.load()) {
            return;
        }
        // When a network in the list is pressed
        if(event_code == LV_EVENT_SHORT_CLICKED) {
            page->wifi_index = ud->index;

            ESP_UTILS_LOGI("wifi_index %d", page->wifi_index);

            copy_bounded_ssid(page->wifi_ssid, sizeof(page->wifi_ssid),
                              page->ap_info[page->wifi_index].ssid,
                              sizeof(page->ap_info[page->wifi_index].ssid));
            ESP_UTILS_LOGI("Selected SSID: %s", page->wifi_ssid);

            if (page->ap_info[page->wifi_index].authmode == WIFI_AUTH_OPEN) {
                page->wifi_pwd[0] = '\0';
                page->Wifi_state = CONNECTING;
                lv_obj_add_flag(page->kb, LV_OBJ_FLAG_HIDDEN);
                lv_obj_add_flag(page->ta, LV_OBJ_FLAG_HIDDEN);
                lv_label_set_text(page->label, "正在连接…");
                lv_obj_remove_flag(page->spinner, LV_OBJ_FLAG_HIDDEN);
                lv_obj_add_state(page->wlan_switch, LV_STATE_DISABLED);
                lv_obj_add_flag(page->list1, LV_OBJ_FLAG_HIDDEN);
                return;
            }

            if (page->password_title) {
                lv_label_set_text_fmt(page->password_title, "连接至 %s", page->wifi_ssid);
                lv_obj_remove_flag(page->password_title, LV_OBJ_FLAG_HIDDEN);
            }
            lv_textarea_set_text(ta, "");
            lv_obj_add_flag(page->list1, LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(ta, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_state(ta, LV_STATE_FOCUSED);
            lv_obj_remove_flag(kb, LV_OBJ_FLAG_HIDDEN);
            lv_keyboard_set_textarea(kb, ta);

        }
    }

    // Rebuilds the connected/available AP list after a background scan completes.
    void WlanPage::wifi_scan_cb(lv_timer_t * timer) {
        WlanPage *self = nullptr;
        uint32_t generation = 0;
        if (!consume_timer_context(timer, &self, &generation) ||
                !self->page_active || self->page_generation.load() != generation ||
                !self->list1) {
            return;
        }

        if (self->connected_text) {
            lv_obj_del(self->connected_text);
            self->connected_text = nullptr;
        }
        if (self->conn_btn) {
            lv_obj_del(self->conn_btn);
            self->conn_btn = nullptr;
            self->wifi_icon = nullptr;
        }
        if (self->available_text) {
            lv_obj_del(self->available_text);
            self->available_text = nullptr;
        }
        for (auto btn : self->wifi_btns) {
            if (btn) {
                lv_obj_del(btn);
            }
        }
        self->wifi_btns.clear();

        // Connected WLAN
        self->connected_text = lv_list_add_text(self->list1, "已连接网络");
        lv_obj_add_style(self->connected_text, &self->style_list_text, LV_PART_MAIN);
        lv_obj_add_flag(self->connected_text, LV_OBJ_FLAG_HIDDEN);

        self->conn_btn = lv_list_add_button(self->list1, nullptr, "SSID");
        lv_obj_add_style(self->conn_btn, &self->style_list_btn, LV_PART_MAIN);
        settings_ui::use_ellipsis_for_button_label(self->conn_btn);
        lv_obj_set_flex_align(self->conn_btn, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_add_flag(self->conn_btn, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(self->conn_btn, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_move_to_index(self->connected_text, 1);
        lv_obj_move_to_index(self->conn_btn, 2);
        lv_obj_set_style_text_font(settings_ui::get_button_label(self->conn_btn), &hosino_chat_font_16, 0);

        self->wifi_icon = lv_label_create(self->conn_btn);
        lv_label_set_text(self->wifi_icon, LV_SYMBOL_CLOSE);
        lv_obj_set_style_text_font(self->wifi_icon, &lv_font_montserrat_20, LV_PART_MAIN);
        // Available WLAN
        self->available_text = lv_list_add_text(self->list1, "可用网络");
        lv_obj_add_style(self->available_text, &self->style_list_text, LV_PART_MAIN);

        uint16_t display_count = self->scanned_ap_count;
        if (display_count > DEFAULT_SCAN_LIST_SIZE) {
            display_count = DEFAULT_SCAN_LIST_SIZE;
        }

        for (int i = 0; i < display_count; i++)
        {
            if (self->ap_info[i].ssid[0] == '\0') {
                continue;
            }
            lv_obj_t *wifi_btn = lv_list_add_button(self->list1, nullptr, (const char *)self->ap_info[i].ssid);
            lv_obj_add_style(wifi_btn, &self->style_list_btn, LV_PART_MAIN);
            lv_obj_add_style(wifi_btn, &self->style_list_btn_pressed, LV_STATE_PRESSED);
            settings_ui::use_ellipsis_for_button_label(wifi_btn);
            lv_obj_set_flex_align(wifi_btn, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            lv_obj_set_style_text_font(settings_ui::get_button_label(wifi_btn), &hosino_chat_font_16, 0);

            lv_obj_t *icon = lv_image_create(wifi_btn);
            if (self->ap_info[i].rssi >= -25)
                lv_img_set_src(icon, &wifi_4);
            else if (self->ap_info[i].rssi >= -50)
                // Add button with medium signal icon
               lv_img_set_src(icon, &wifi_3);
            else if (self->ap_info[i].rssi >= -75)
                // Add button with weak signal icon
                lv_img_set_src(icon, &wifi_2);
            else lv_img_set_src(icon, &wifi_1);
            lv_obj_move_to_index(icon, 0);
            lv_obj_set_style_image_recolor(icon, lv_color_hex(0xa3b4d2), 0);
            lv_obj_set_style_image_recolor_opa(icon, LV_OPA_COVER, 0);

            btn_user_data_t *ud = (btn_user_data_t *)malloc(sizeof(btn_user_data_t));
            if (!ud) {
                ESP_UTILS_LOGW("Allocate Wi-Fi button user data failed");
                lv_obj_del(wifi_btn);
                continue;
            }

            ud->index = i;
            ud->self = self;
            lv_obj_add_event_cb(wifi_btn,wifi_btn_cb, LV_EVENT_ALL, ud);

            self->wifi_btns.push_back(wifi_btn);
        }
        // Keep destructive actions below the scan results, away from the
        // area where a user's thumb lands while selecting another network.
        for (auto *action : {self->reconnect_button, self->disconnect_button, self->forget_button})
            lv_obj_move_to_index(action, -1);

        lv_obj_remove_state(self->wlan_switch, LV_STATE_DISABLED);
        lv_obj_remove_state(self->status_btn, LV_STATE_DISABLED);
        lv_obj_add_flag(self->spinner, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(self->list1, LV_OBJ_FLAG_HIDDEN);

        wifi_config_t wifi_config = {};
        bool config_valid = false;
        portENTER_CRITICAL(&self->sta_snapshot_mux);
        if (self->sta_config_snapshot_valid &&
                self->sta_config_snapshot_generation == generation) {
            wifi_config = self->sta_config_snapshot;
            config_valid = true;
        }
        portEXIT_CRITICAL(&self->sta_snapshot_mux);
        brookesia::system_status::Snapshot state = {};
        brookesia::system_status::get_snapshot(state);
        self->Wifi_state = state.wifi_enabled
                           ? (state.wifi_connected ? CONNECTED : DISCONNECT) : WIFICLOSE;
        if (!config_valid) {
            ESP_UTILS_LOGW("No STA configuration snapshot for this page session");
            self->refreshNetworkActions();
            return;
        }

        const bool has_stored_ssid = wifi_config.sta.ssid[0] != '\0';
        if (has_stored_ssid) {
            copy_bounded_ssid(self->wifi_ssid, sizeof(self->wifi_ssid),
                              wifi_config.sta.ssid, sizeof(wifi_config.sta.ssid));
            lv_label_set_text(self->connected_text, state.wifi_connected ? "已连接网络" : "已保存网络");
            lv_obj_remove_flag(self->connected_text, LV_OBJ_FLAG_HIDDEN);
            lv_list_set_button_text(self->list1, self->conn_btn, self->wifi_ssid);
            lv_obj_remove_flag(self->conn_btn, LV_OBJ_FLAG_HIDDEN);
            lv_label_set_text(self->wifi_icon, state.wifi_connected ? LV_SYMBOL_OK : LV_SYMBOL_CLOSE);
        }
        // Opening or rescanning the page never overrides a manual disconnect.
        self->refreshNetworkActions();
    }

    // One-shot UI refresh after a connect attempt completes or times out.
    void WlanPage::wifi_sta_cb(lv_timer_t * timer) {
        WlanPage *self = nullptr;
        uint32_t generation = 0;
        if (!consume_timer_context(timer, &self, &generation) ||
                !self->page_active || self->page_generation.load() != generation ||
                !self->list1 || !self->connected_text || !self->conn_btn ||
                !self->wifi_icon) {
            return;
        }
        self->refreshNetworkActions();
    }

    // Keyboard READY/CANCEL hides the input and lets wifi_task perform the blocking connect.
    void WlanPage::kb_event_cb(lv_event_t *e)
    {
        WlanPage *self = (WlanPage *)lv_event_get_user_data(e);
        lv_event_code_t code = lv_event_get_code(e);

        if (code == LV_EVENT_CANCEL) {
            lv_obj_add_flag(self->kb, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(self->ta, LV_OBJ_FLAG_HIDDEN);
            if (self->password_title) {
                lv_obj_add_flag(self->password_title, LV_OBJ_FLAG_HIDDEN);
            }
            lv_obj_remove_flag(self->list1, LV_OBJ_FLAG_HIDDEN);
            lv_textarea_set_text(self->ta, "");
            return;
        }

        if (code == LV_EVENT_READY) {

            strlcpy(self->wifi_pwd, lv_textarea_get_text(ta), sizeof(self->wifi_pwd));
            ESP_UTILS_LOGI("Wi-Fi password length: %u", static_cast<unsigned>(strlen(self->wifi_pwd)));
            if (strlen(self->wifi_pwd) >= 8)
            {
                self->Wifi_state = CONNECTING;
            }
            else
            {
                self->action_error.store(ESP_ERR_INVALID_ARG);
                self->Wifi_state = DISCONNECT;
                queue_lvgl_async_from_gui(wifi_state_cb, self);
            }
            lv_obj_add_flag(self->kb, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(self->ta, LV_OBJ_FLAG_HIDDEN);
            if (self->password_title) {
                lv_obj_add_flag(self->password_title, LV_OBJ_FLAG_HIDDEN);
            }
            lv_label_set_text(self->label, "正在连接…");
            lv_obj_remove_flag(self->spinner, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_state(self->wlan_switch, LV_STATE_DISABLED);
            lv_obj_add_flag(self->list1, LV_OBJ_FLAG_HIDDEN);

        }
    }

    // Textarea focus controls keyboard visibility.
    void WlanPage::ta_event_cb(lv_event_t * e)
    {
        WlanPage *self = (WlanPage *)lv_event_get_user_data(e);
        lv_obj_t * ta = (lv_obj_t*)lv_event_get_target(e);

        if (lv_event_get_code(e) == LV_EVENT_FOCUSED) {
            lv_obj_remove_flag(kb, LV_OBJ_FLAG_HIDDEN);
            lv_keyboard_set_textarea(kb, ta);
        }
        else if (lv_event_get_code(e) == LV_EVENT_DEFOCUSED) {
            lv_obj_remove_flag(self->list1, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(kb, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(ta, LV_OBJ_FLAG_HIDDEN);
            if (self->password_title) {
                lv_obj_add_flag(self->password_title, LV_OBJ_FLAG_HIDDEN);
            }
            lv_keyboard_set_textarea(kb, NULL);
        }
    }

    // ESP event loop callback. UI work is deferred with lv_async_call because the
    // event loop does not run on the LVGL task.
    bool WlanPage::queue_lvgl_async(lv_async_cb_t callback, void *param,
                                    uint32_t generation)
    {
        auto *self = static_cast<WlanPage *>(param);
        if (self == nullptr || callback == nullptr || !self->page_active) {
            return false;
        }

        const uint32_t target_generation = generation != 0 ? generation :
                                           self->page_generation.load();
        if (self->page_generation.load() != target_generation) {
            return false;
        }

        auto *context = static_cast<async_context_t *>(malloc(sizeof(async_context_t)));
        if (!context) {
            ESP_UTILS_LOGW("Allocate Wi-Fi async context failed");
            return false;
        }
        context->self = self;
        context->generation = target_generation;
        context->callback = callback;

        // Producers never wait indefinitely for a busy GUI. page_active is
        // checked again after the bounded lock to cover concurrent page close.
        auto &lock = gui::LvLock::getInstance();
        if (!lock.lock(50)) {
            free(context);
            return false;
        }

        lv_result_t result = LV_RESULT_INVALID;
        if (self->page_active && self->page_generation.load() == target_generation) {
            result = lv_async_call(guarded_async_cb, context);
        }
        lock.unlock();

        if (result != LV_RESULT_OK) {
            free(context);
        }
        if (result != LV_RESULT_OK && self->page_active) {
            ESP_UTILS_LOGW("Queue LVGL async callback failed");
            return false;
        }
        return result == LV_RESULT_OK;
    }

    bool WlanPage::queue_lvgl_async_from_gui(lv_async_cb_t callback, WlanPage *self)
    {
        if (!self || !callback || !self->page_active) {
            return false;
        }
        auto *context = static_cast<async_context_t *>(malloc(sizeof(async_context_t)));
        if (!context) {
            return false;
        }
        context->self = self;
        context->generation = self->page_generation.load();
        context->callback = callback;
        const lv_result_t result = lv_async_call(guarded_async_cb, context);
        if (result != LV_RESULT_OK) {
            free(context);
        }
        return result == LV_RESULT_OK;
    }

    void WlanPage::guarded_async_cb(void *param)
    {
        auto *context = static_cast<async_context_t *>(param);
        if (!context) {
            return;
        }
        WlanPage *self = context->self;
        const uint32_t generation = context->generation;
        const lv_async_cb_t callback = context->callback;
        free(context);

        if (self && callback && self->page_active &&
                self->page_generation.load() == generation) {
            callback(self);
        }
    }

    lv_timer_t *WlanPage::create_session_timer(lv_timer_cb_t callback, uint32_t period_ms,
                                                WlanPage *self)
    {
        if (!self || !callback || !self->page_active) {
            return nullptr;
        }
        auto *context = static_cast<timer_context_t *>(malloc(sizeof(timer_context_t)));
        if (!context) {
            return nullptr;
        }
        context->self = self;
        context->generation = self->page_generation.load();
        lv_timer_t *timer = lv_timer_create(callback, period_ms, context);
        if (!timer) {
            free(context);
            return nullptr;
        }
        lv_timer_set_repeat_count(timer, 1);
        return timer;
    }

    bool WlanPage::consume_timer_context(lv_timer_t *timer, WlanPage **self,
                                         uint32_t *generation)
    {
        if (!timer || !self || !generation) {
            return false;
        }
        auto *context = static_cast<timer_context_t *>(lv_timer_get_user_data(timer));
        if (!context) {
            return false;
        }
        *self = context->self;
        *generation = context->generation;
        lv_timer_set_user_data(timer, nullptr);
        free(context);
        return *self != nullptr;
    }

    bool WlanPage::post_worker_command(WorkerCommand command)
    {
        bool expected = false;
        if (!wifi_TaskHandle || !command_busy.compare_exchange_strong(expected, true)) return false;
        action_error.store(ESP_OK);
        pending_command.store(command);
        xTaskNotifyGive(wifi_TaskHandle);
        return true;
    }

    void WlanPage::measureLinkRate(uint32_t revision)
    {
        wifi_phy_mode_t mode{};
        const LinkMode link = esp_wifi_sta_get_negotiated_phymode(&mode) == ESP_OK ?
                              describe_link_mode(mode) : LinkMode{"unknown", 0, "协商制式未知"};
        wifi_ap_record_t ap{};
        uint8_t sta[6]{};
        bool monitoring = false;
        wifi_promiscuous_filter_t saved_filter{}, data_filter{WIFI_PROMIS_FILTER_MASK_DATA};
        wlan_rate::SampleWindow captured{};
        unsigned capture_ms = 0;
        GatewayProbe probe{};
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK && esp_wifi_get_mac(WIFI_IF_STA, sta) == ESP_OK &&
            esp_wifi_get_promiscuous(&monitoring) == ESP_OK && !monitoring &&
            esp_wifi_get_promiscuous_filter(&saved_filter) == ESP_OK &&
            esp_wifi_set_promiscuous_filter(&data_filter) == ESP_OK) {
            portENTER_CRITICAL(&capture_mux);
            memcpy(sample_ap, ap.bssid, sizeof(sample_ap));
            memcpy(sample_sta, sta, sizeof(sample_sta));
            samples = {};
            bulk_sample_full.store(false, std::memory_order_relaxed);
            portEXIT_CRITICAL(&capture_mux);
            if (esp_wifi_set_promiscuous_rx_cb(receive_link_sample) == ESP_OK) {
                if (esp_wifi_set_promiscuous(true) == ESP_OK) {
                    auto *sta_if = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
                    const int index = sta_if ? esp_netif_get_netif_impl_index(sta_if) : -1;
                    if (index > 0 && index <= UINT8_MAX) probe.interface_index = static_cast<uint8_t>(index);
                    const TickType_t start = xTaskGetTickCount();
                    const TickType_t probe_interval = pdMS_TO_TICKS(80);
                    TickType_t last_probe = start - probe_interval;
                    while (page_active && wifi_enabled && revision == link_revision.load() &&
                           pending_command.load() == WorkerCommand::NONE && !bulk_sample_full.load(std::memory_order_relaxed) &&
                           xTaskGetTickCount() - start < pdMS_TO_TICKS(800)) {
                        const TickType_t now = xTaskGetTickCount();
                        if (probe.interface_index && probe.sequence < 6 && now - last_probe >= probe_interval) {
                            ++probe.sequence;
                            tcpip_callback_wait(send_gateway_probe, &probe);
                            last_probe = xTaskGetTickCount();
                        }
                        vTaskDelay(pdMS_TO_TICKS(20));
                    }
                    esp_wifi_set_promiscuous(false);
                    capture_ms = pdTICKS_TO_MS(xTaskGetTickCount() - start);
                    portENTER_CRITICAL(&capture_mux);
                    captured = samples;
                    portEXIT_CRITICAL(&capture_mux);
                }
                esp_wifi_set_promiscuous_rx_cb(nullptr);
            }
            esp_wifi_set_promiscuous_filter(&saved_filter);
        }
        if (!page_active || revision != link_revision.load()) return;
        char result[sizeof(link_snapshot)]{};
        auto &group = captured.bulk.count ? captured.bulk : captured.small;
        const unsigned rate = group.median();
        if (rate)
            snprintf(result, sizeof(result), "%u.%u Mbps · %u %s\n%s", rate / 10, rate % 10,
                     group.count, captured.bulk.count ? "个大帧" : "个小帧", link.description);
        else
            snprintf(result, sizeof(result), "未采到数据帧\n%s", link.description);
        portENTER_CRITICAL(&sta_snapshot_mux);
        link_snapshot_revision = revision;
        memcpy(link_snapshot, result, sizeof(result));
        portEXIT_CRITICAL(&sta_snapshot_mux);
        ESP_UTILS_LOGI("LINK_RATE rx_tenths_mbps=%u bulk_frames=%u small_frames=%u phy=%s channel_mhz=%u capture_ms=%u gateway_pings=%u",
                       rate, captured.bulk.count, captured.small.count, link.protocol, link.channel_mhz, capture_ms, probe.sent);
    }

    void WlanPage::refreshStaSnapshot(uint32_t generation)
    {
        wifi_config_t config = {};
        const esp_err_t result = esp_wifi_get_config(WIFI_IF_STA, &config);
        portENTER_CRITICAL(&sta_snapshot_mux);
        sta_config_snapshot_generation = generation;
        sta_config_snapshot_valid = result == ESP_OK;
        sta_config_snapshot = result == ESP_OK ? config : wifi_config_t{};
        portEXIT_CRITICAL(&sta_snapshot_mux);
    }

    void WlanPage::wifi_event_handler(void *arg, esp_event_base_t event_base,\
                                int32_t event_id, void *event_data)
    {
        WlanPage *self = static_cast<WlanPage *>(arg);
        if (!self) {
            return;
        }
        if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
            // esp_wifi_connect();
            ESP_UTILS_LOGI("WIFI_EVENT_STA_START");
        } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
            ++self->link_revision;
            if (self->Wifi_state == WIFICLOSE || !self->wifi_enabled) {
                self->connection_num = 0;
                return;
            }
            if (brookesia::system_status::is_wifi_reconnect_paused()) {
                self->connection_num = 0;
                self->Wifi_state = DISCONNECT;
                queue_lvgl_async(wifi_state_cb, self);
                return;
            }
            if (self->connection_num < 3)
            {
                ESP_UTILS_LOGI("Resident Wi-Fi service is reconnecting");
            }
            else
            {
                self->connection_num = 0;
                ESP_UTILS_LOGI("connection_fail");
                self->Wifi_state = DISCONNECT;
                queue_lvgl_async(wifi_state_cb, self);
            }
            self->connection_num++;


        } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
            ++self->link_revision;
            // ESP_UTILS_LOGI("IP_EVENT_STA_GOT_IP");
            ip_event_got_ip_t* event = (ip_event_got_ip_t*) event_data;
            ESP_UTILS_LOGI("got ip:" IPSTR, IP2STR(&event->ip_info.ip));
            self->Wifi_state = CONNECTED;
            self->connection_num = 0;

            queue_lvgl_async(wifi_state_cb, self);
        }

    }

    void WlanPage::start_wifi_events() {
        if (wifi_events_registered) {
            return;
        }
        // Register the Wi-Fi event handler
        esp_err_t ret = esp_event_handler_register(WIFI_EVENT,
                                                   ESP_EVENT_ANY_ID,
                                                   &wifi_event_handler,
                                                   this);
        if (ret != ESP_OK) {
            ESP_UTILS_LOGW("Register Wi-Fi event handler failed: %s", esp_err_to_name(ret));
            return;
        }

        ret = esp_event_handler_register(IP_EVENT,
                                         IP_EVENT_STA_GOT_IP,
                                         &wifi_event_handler,
                                         this);
        if (ret != ESP_OK) {
            ESP_UTILS_LOGW("Register IP event handler failed: %s", esp_err_to_name(ret));
            esp_event_handler_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler);
            return;
        }

        wifi_events_registered = true;
        ESP_UTILS_LOGI("Wi-Fi event handler registered.\n");
    }

    void WlanPage::stop_wifi_events() {
        esp_err_t ret = esp_event_handler_unregister(WIFI_EVENT,
                                                    ESP_EVENT_ANY_ID,
                                                    &wifi_event_handler);
        if (ret != ESP_OK)
            ESP_UTILS_LOGI("Wi-Fi event handler unregistered Faile.\n");


        ret = esp_event_handler_unregister(IP_EVENT,
                                                    IP_EVENT_STA_GOT_IP,
                                                    &wifi_event_handler);
        if (ret != ESP_OK)
            ESP_UTILS_LOGI("IP event handler unregistered Faile.\n");

        wifi_events_registered = false;
        ESP_UTILS_LOGI("Wi-Fi event handler unregistered.\n");
    }

    // Background Wi-Fi worker. It serializes scan and connect operations so the UI
    // thread is never blocked by esp_wifi_scan_start(..., true).
    void WlanPage::wifi_task(void *arg)
    {
        WlanPage *self = static_cast<WlanPage*>(arg);
        if (!self) return;
        uint32_t last_snapshot_generation = 0;
        uint32_t measured_revision = 0;

        while (self->wifi_task_running)
        {
            const WorkerCommand command = self->pending_command.exchange(WorkerCommand::NONE);
            if (command == WorkerCommand::ENABLE) {
                const esp_err_t ret = brookesia::system_status::set_wifi_enabled(true);
                self->action_error.store(ret);
                if (ret != ESP_OK) {
                    ESP_UTILS_LOGW("Enable resident Wi-Fi service failed: %s", esp_err_to_name(ret));
                    self->wifi_enabled = false;
                    self->Wifi_state = WIFICLOSE;
                    queue_lvgl_async(wifi_state_cb, self);
                } else if (self->wifi_enabled.load()) {
                    self->Wifi_state = WIFIOPEN;
                }
            } else if (command == WorkerCommand::DISABLE) {
                const esp_err_t ret = brookesia::system_status::set_wifi_enabled(false);
                self->action_error.store(ret);
                if (ret != ESP_OK) {
                    ESP_UTILS_LOGW("Disable resident Wi-Fi service failed: %s", esp_err_to_name(ret));
                    self->wifi_enabled = true;
                    self->Wifi_state = WIFIOPEN;
                    queue_lvgl_async(wifi_state_cb, self);
                } else {
                    self->Wifi_state = WIFICLOSE;
                }
            } else if (command == WorkerCommand::RECONNECT) {
                const esp_err_t ret = self->wifi_enabled.load()
                    ? brookesia::system_status::request_wifi_connect() : ESP_ERR_INVALID_STATE;
                self->action_error.store(ret);
                if (ret != ESP_OK) {
                    ESP_UTILS_LOGW("Request resident Wi-Fi connect failed: %s", esp_err_to_name(ret));
                    if (self->wifi_enabled.load()) {
                        self->Wifi_state = DISCONNECT;
                        queue_lvgl_async(wifi_state_cb, self);
                    }
                }
            } else if (command == WorkerCommand::FORGET || command == WorkerCommand::DISCONNECT_ONLY) {
                const bool forget = command == WorkerCommand::FORGET;
                const esp_err_t ret = brookesia::system_status::disconnect_wifi(forget);
                self->action_error.store(ret);
                if (ret == ESP_OK) {
                    self->connection_num = 0;
                    self->Wifi_state = self->wifi_enabled.load() ? DISCONNECT : WIFICLOSE;
                } else {
                    ESP_UTILS_LOGW("Wi-Fi action failed: %s", esp_err_to_name(ret));
                    queue_lvgl_async(wifi_state_cb, self);
                }
            }

            const uint32_t current_generation = self->page_generation.load();
            if (command != WorkerCommand::NONE ||
                    (self->page_active && last_snapshot_generation != current_generation)) {
                // Read saved credentials even while STA is disabled; opening a
                // page must never request a connection or clear the pause flag.
                self->refreshStaSnapshot(current_generation);
                last_snapshot_generation = current_generation;
                if (command != WorkerCommand::NONE) self->command_busy.store(false);
                queue_lvgl_async([](void *param) {
                    static_cast<WlanPage *>(param)->refreshNetworkActions();
                }, self, current_generation);
            }


            // ESP_UTILS_LOGI("Failed to get STA list");
            if (self->page_active && self->wifi_enabled && self->Wifi_state == WIFIOPEN)
            {
                const uint32_t scan_generation = self->page_generation.load();
                self->Wifi_state = WIFISCAN;

                uint16_t number = DEFAULT_SCAN_LIST_SIZE;  // Maximum number of APs to scan for
                uint16_t ap_count = 0;  // Variable to hold the number of found APs

                // Start the Wi-Fi scan
                esp_err_t ret = esp_wifi_scan_start(NULL, true);
                if (ret != ESP_OK) {
                    ESP_UTILS_LOGW("esp_wifi_scan_start failed: %s", esp_err_to_name(ret));
                    self->action_error.store(ret);
                    self->Wifi_state = DISCONNECT;
                    queue_lvgl_async(wifi_state_cb, self, scan_generation);
                    vTaskDelay(pdMS_TO_TICKS(300));
                    continue;
                }

                // Clear the ap_info array to hold fresh scan results
                memset(self->ap_info, 0, sizeof(self->ap_info));

                ESP_UTILS_LOGI("Max AP number ap_info can hold = %u", number);
                ret = esp_wifi_scan_get_ap_num(&ap_count);
                if (ret != ESP_OK) {
                    ESP_UTILS_LOGW("esp_wifi_scan_get_ap_num failed: %s", esp_err_to_name(ret));
                    ap_count = 0;
                }
                ret = esp_wifi_scan_get_ap_records(&number, self->ap_info);
                if (ret != ESP_OK) {
                    ESP_UTILS_LOGW("esp_wifi_scan_get_ap_records failed: %s", esp_err_to_name(ret));
                    number = 0;
                }
                self->scanned_ap_count = number;
                ESP_UTILS_LOGI("Total APs scanned = %u, actual AP number ap_info holds = %u", ap_count, number);

                // Driver access stays in the resident worker. Publish a bounded
                // copy so the LVGL timer only reads application-owned memory.
                self->refreshStaSnapshot(scan_generation);

                if (self->page_active &&
                        self->page_generation.load() == scan_generation &&
                        self->wifi_enabled && self->Wifi_state != WIFICLOSE) {
                    queue_lvgl_async([](void *param) {
                        auto page = static_cast<WlanPage *>(param);
                        if (!page || !page->page_active || !page->list1) {
                            return;
                        }
                        if (!create_session_timer(page->wifi_scan_cb, 20, page)) {
                            ESP_UTILS_LOGW("Create Wi-Fi scan refresh timer failed");
                        }
                    }, self, scan_generation);
                }
            }

            if (self->Wifi_state == CONNECTING && self->wifi_ssid[0] != '\0')
            {
                ESP_UTILS_LOGI("ssid:%s", self->wifi_ssid);
                ESP_UTILS_LOGI("password length:%u", static_cast<unsigned>(strlen(self->wifi_pwd)));

                wifi_config_t wifi_config = {};
                const size_t ssid_length = strnlen(self->wifi_ssid, sizeof(self->wifi_ssid));
                memcpy(wifi_config.sta.ssid, self->wifi_ssid,
                       ssid_length < sizeof(wifi_config.sta.ssid) ?
                       ssid_length : sizeof(wifi_config.sta.ssid));
                strlcpy((char *)wifi_config.sta.password, self->wifi_pwd, sizeof(wifi_config.sta.password));
                wifi_config.sta.threshold.authmode = self->ap_info[self->wifi_index].authmode;

                // The resident service serializes configuration and reconnects
                // even after this page is closed.
                esp_err_t ret = brookesia::system_status::connect_wifi(wifi_config);
                self->action_error.store(ret);
                self->refreshStaSnapshot(self->page_generation.load());
                if (ret != ESP_OK) {
                    ESP_UTILS_LOGW("Connect WiFi failed: %s", esp_err_to_name(ret));
                    if (self->wifi_enabled.load()) {
                        self->Wifi_state = DISCONNECT;
                        queue_lvgl_async(wifi_state_cb, self);
                    }
                }

                self->Wifi_state = self->wifi_enabled.load() ? DISCONNECT : WIFICLOSE;
            }

            const uint32_t revision = self->link_revision.load();
            if (self->page_active && self->wifi_enabled && measured_revision != revision &&
                self->pending_command.load() == WorkerCommand::NONE) {
                brookesia::system_status::Snapshot status{};
                if (brookesia::system_status::get_snapshot(status) && status.wifi_connected) {
                    self->measureLinkRate(revision);
                    measured_revision = revision;
                }
            }
            // Sleep indefinitely when the page is closed. run() and command
            // producers notify this persistent worker when more work arrives.
            const TickType_t wait_ticks = self->page_active
                                          ? pdMS_TO_TICKS(100) : portMAX_DELAY;
            ulTaskNotifyTake(pdTRUE, wait_ticks);
        }

        self->wifi_TaskHandle = nullptr;
        vTaskDelete(NULL);
    }

    // Load or create persisted page settings.
    bool WlanPage::loadNvsParam(void)
    {
        nvs_handle_t nvs_handle;
        esp_err_t err = nvs_open(NVS_STORAGE_NAMESPACE, NVS_READWRITE, &nvs_handle);
        if (err != ESP_OK) {
            ESP_LOGE("NVS", "Error (%s) opening NVS handle!", esp_err_to_name(err));
            return false;
        }

        for (auto& key_value : _nvs_param_map) {
            int32_t val = key_value.second;
            err = nvs_get_i32(nvs_handle, key_value.first.c_str(), &val);
            if (err == ESP_OK) {
                key_value.second = val;
                ESP_LOGI("NVS", "Load %s: %ld", key_value.first.c_str(), key_value.second);
            } else if (err == ESP_ERR_NVS_NOT_FOUND) {
                err = nvs_set_i32(nvs_handle, key_value.first.c_str(), val);
                if (err != ESP_OK) {
                    ESP_LOGE("NVS", "Error (%s) setting default for %s", esp_err_to_name(err), key_value.first.c_str());
                    nvs_close(nvs_handle);
                    return false;
                }
                ESP_LOGW("NVS", "Key %s not found, set default: %ld", key_value.first.c_str(), val);
            } else {
                ESP_LOGE("NVS", "Error (%s) reading key %s", esp_err_to_name(err), key_value.first.c_str());
                nvs_close(nvs_handle);
                return false;
            }
        }

        err = nvs_commit(nvs_handle);
        if (err != ESP_OK) {
            ESP_LOGE("NVS", "Error (%s) committing NVS changes", esp_err_to_name(err));
            nvs_close(nvs_handle);
            return false;
        }

        nvs_close(nvs_handle);
        return true;
    }

    bool WlanPage::setNvsParam(std::string key, int value)
    {
        nvs_handle_t nvs_handle;
        esp_err_t err = nvs_open(NVS_STORAGE_NAMESPACE, NVS_READWRITE, &nvs_handle);
        if (err != ESP_OK) {
            ESP_LOGE("NVS", "Error (%s) opening NVS handle!", esp_err_to_name(err));
            return false;
        }

        int32_t v = value;
        err = nvs_set_i32(nvs_handle, key.c_str(), v);
        if (err != ESP_OK) {
            ESP_LOGE("NVS", "Error (%s) setting %s", esp_err_to_name(err), key.c_str());
            nvs_close(nvs_handle);
            return false;
        }

        err = nvs_commit(nvs_handle);
        if (err != ESP_OK) {
            ESP_LOGE("NVS", "Error (%s) committing NVS changes", esp_err_to_name(err));
            nvs_close(nvs_handle);
            return false;
        }

        ESP_LOGI("NVS", "Set %s = %d", key.c_str(), value);
        nvs_close(nvs_handle);
        return true;
    }
} // namespace esp_brookesia::apps
