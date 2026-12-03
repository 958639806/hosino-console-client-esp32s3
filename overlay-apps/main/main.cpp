/*
 * SPDX-FileCopyrightText: 2023-2025 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: CC0-1.0
 */

#include <algorithm>

#include "bsp/esp-bsp.h"
#include "esp_brookesia.hpp"
#include "boost/thread.hpp"
#include "esp_lv_adapter.h"
#include "esp_heap_caps.h"
#include "hosino_ui_fonts.h"
#include "hosino_chat_fonts.h"
#include "hosino_sdcard_override.h"
#include "nvs_flash.h"
#include "system_status.hpp"
#include "Drawpanel.hpp"
#include "Gallery.hpp"
#include "Settings.hpp"
#include "Recorder.hpp"
#include "SpecAnalyzer.hpp"
#include "MusicPlayer.hpp"
#include "CloudMusic.hpp"
#ifdef HOSINO_CODEX_WATCH
#include "CodexWatch.hpp"
#endif
#include "VideoPlayer.hpp"
extern "C" uint8_t hosino_touch_contact_count(void);
#include "BiliBili.hpp"
#include "hosino_bili_provision.h"
void hosino_bili_install_media_hooks(esp_brookesia::apps::BiliBili *);
#ifdef HOSINO_TE_GPIO_PROBE
#include "hosino_te_gpio_probe.h"
#endif
#ifdef HOSINO_TE_ASYNC
#include "hosino_lcd_te_present.h"
#include "hosino_lcd_video.h"
#endif
#if CONFIG_HOSINO_PERF_DEMO
#include "hosino_perf_overlay.h"
#endif
#ifdef ESP_UTILS_LOG_TAG
#   undef ESP_UTILS_LOG_TAG
#endif
#define ESP_UTILS_LOG_TAG "Main"
#include "esp_lib_utils.h"

using namespace esp_brookesia;
using namespace esp_brookesia::gui;
using namespace esp_brookesia::systems::phone;

#ifdef HOSINO_TE_ASYNC
extern "C" uint32_t __real_lv_timer_handler(void);
extern "C" uint32_t __wrap_lv_timer_handler(void)
{
    apps::VideoPlayer::schedulePendingFrame();
    apps::BiliBili::schedulePendingFrame();
    return __real_lv_timer_handler();
}
#endif

constexpr bool EXAMPLE_SHOW_MEM_INFO = false;

static constexpr int kLaunchStartSide = 96;
static constexpr int kLaunchEndSide = 152;
static constexpr int kLaunchSteps = 8;
static constexpr int kLaunchSideInset = 28;
static constexpr int kLaunchTopInset = 52;
static constexpr int kLaunchBottomInset = 60;

static struct {
    lv_obj_t *image;
    lv_point_t center;
    int start_side;
    int end_side;
} launch_icon{};

static void animate_launch_icon(void *target, int32_t step)
{
    auto *image = static_cast<lv_obj_t *>(target);
    const int side = launch_icon.start_side + (launch_icon.end_side - launch_icon.start_side) * step / kLaunchSteps;
    lv_obj_set_pos(image, launch_icon.center.x - side / 2, launch_icon.center.y - side / 2);
    lv_obj_set_size(image, side, side);
    // Hold the icon opaque through most of the growth, then reveal the app beneath it.
    if (step > 5) {
        lv_obj_set_style_image_opa(image, static_cast<lv_opa_t>(LV_OPA_COVER * (kLaunchSteps - step) / 3), LV_PART_MAIN);
    }
}

static void on_app_started(lv_event_t *event)
{
    using AppEvent = systems::base::Context;
    const auto *data = static_cast<const AppEvent::AppEventData *>(lv_event_get_param(event));
    if (!data || data->type != AppEvent::AppEventType::START) return;

    auto *phone = static_cast<Phone *>(lv_event_get_user_data(event));
    const auto *app = phone->getManager().getActiveApp();
    auto *screen = lv_screen_active();
    if (!app || app->getId() != data->id || !screen || screen == phone->getDisplay().getMainScreen()) return;
    const auto &source = app->getLauncherIcon();
    if (!source.resource) return;

    auto *display = lv_obj_get_display(screen);
    if (!display) return;
    lv_obj_update_layout(screen);
    lv_area_t area{};
    lv_obj_get_content_coords(screen, &area);
    const auto &visual = app->getVisualArea();
    // Keep the entire largest icon inside the rounded display and system bars.
    const int left = std::max<int>({area.x1, visual.x1, kLaunchSideInset});
    const int right = std::min<int>({area.x2, visual.x2, lv_display_get_horizontal_resolution(display) - 1 - kLaunchSideInset});
    const int top = std::max<int>({area.y1, visual.y1, kLaunchTopInset});
    const int bottom = std::min<int>({area.y2, visual.y2, lv_display_get_vertical_resolution(display) - 1 - kLaunchBottomInset});
    const int end_side = std::min({kLaunchEndSide, right - left + 1, bottom - top + 1});
    if (end_side < 64) return;
    lv_point_t origin{(left + right) / 2, (top + bottom) / 2};
    auto *pointer = lv_indev_active();
    if (pointer && lv_indev_get_type(pointer) == LV_INDEV_TYPE_POINTER && lv_indev_get_display(pointer) == display) {
        lv_indev_get_point(pointer, &origin);
    }
    const int half = end_side / 2;
    const lv_point_t center{
        std::clamp<int>(origin.x, left + half, right - (end_side - half - 1)) - area.x1,
        std::clamp<int>(origin.y, top + half, bottom - (end_side - half - 1)) - area.y1,
    };

    if (launch_icon.image) lv_obj_delete(launch_icon.image);
    auto *image = lv_image_create(screen);
    if (!image) return;
    launch_icon = {image, center, std::min(kLaunchStartSide, end_side * 2 / 3), end_side};
    lv_obj_add_event_cb(image, [](lv_event_t *delete_event) {
        if (lv_event_get_current_target(delete_event) == launch_icon.image) launch_icon.image = nullptr;
    }, LV_EVENT_DELETE, nullptr);
    lv_obj_remove_style_all(image);
    lv_obj_remove_flag(image, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICK_FOCUSABLE);
    lv_obj_add_flag(image, LV_OBJ_FLAG_FLOATING);
    lv_image_set_src(image, source.resource);
    lv_image_set_inner_align(image, LV_IMAGE_ALIGN_CONTAIN);
    if (source.flags.enable_recolor) {
        lv_obj_set_style_image_recolor(image, lv_color_hex(source.recolor.color), LV_PART_MAIN);
        lv_obj_set_style_image_recolor_opa(image, source.recolor.opacity, LV_PART_MAIN);
    }
    lv_anim_t animation;
    lv_anim_init(&animation);
    lv_anim_set_var(&animation, image);
    lv_anim_set_exec_cb(&animation, animate_launch_icon);
    lv_anim_set_path_cb(&animation, lv_anim_path_linear);
    lv_anim_set_values(&animation, 0, kLaunchSteps);
    lv_anim_set_duration(&animation, 180);
    lv_anim_set_completed_cb(&animation, [](lv_anim_t *finished) {
        lv_obj_delete(static_cast<lv_obj_t *>(finished->var));
    });
    if (!lv_anim_start(&animation)) lv_obj_delete(image);
}

// Run under the existing GUI lock/timer; no extra task or display access.
static void update_recents_memory(Phone *phone)
{
    const size_t internal_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    const size_t internal_total = heap_caps_get_total_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    const size_t external_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    const size_t external_total = heap_caps_get_total_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    ESP_UTILS_CHECK_FALSE_EXIT(phone->getDisplay().getRecentsScreen()->setMemoryLabel(
        internal_free / 1024, internal_total / 1024, external_free / 1024, external_total / 1024
    ), "Set live memory label failed");
    static unsigned samples;
    if (samples++ % 5 == 0) {
        ESP_UTILS_LOGI("Live memory: internal_free=%u internal_total=%u external_free=%u external_total=%u bytes",
                      (unsigned)internal_free, (unsigned)internal_total,
                      (unsigned)external_free, (unsigned)external_total);
    }
}

#ifdef HOSINO_INSTALL_MEDIA_SAMPLES
#include "hosino_media_samples.h"
#endif

extern "C" void app_main(void)
{
    ESP_UTILS_LOGI("Xingye localized application pack");
#if CONFIG_SPIRAM_SPEED_120M
    // Make room in DMA-capable SRAM for SPI commands and I2S while the
    // high-speed Flash support and PSRAM temperature task are resident.
    // Drivers that explicitly require internal memory keep their capability flags.
    heap_caps_malloc_extmem_enable(32);
#endif
    // Allocate native Wi-Fi control buffers before GUI objects fragment SRAM.
    const esp_err_t nvs_result = nvs_flash_init();
    // Keep existing user settings intact if NVS needs recovery.
    esp_err_t wifi_result = nvs_result == ESP_OK
        ? brookesia::system_status::init_wifi_stack() : nvs_result;
    ESP_UTILS_LOGI("Wi-Fi initialization: %s", esp_err_to_name(wifi_result));
    // Reserve SD's bounce buffer once, before GUI allocations fragment SRAM.
    const esp_err_t sd_dma_result = hosino_sdcard_dma_init();
    ESP_UTILS_LOGI("SD DMA initialization: %s", esp_err_to_name(sd_dma_result));
    if (nvs_result == ESP_OK) {
        const esp_err_t config_result = hosino_bili_provision_start();
        ESP_UTILS_LOGI("Bili USB configuration: %s", esp_err_to_name(config_result));
    }
    ESP_UTILS_CHECK_NULL_EXIT(bsp_display_start(), "Start display failed");
    ESP_UTILS_LOGI("Display started; preparing desktop");
#ifdef HOSINO_TE_GPIO_PROBE
    const esp_err_t te_result = hosino_te_gpio_probe_start();
    ESP_UTILS_LOGI("GPIO44 TE input diagnostics: %s", esp_err_to_name(te_result));
#endif

    /* Configure GUI lock */
    LvLock::registerCallbacks([](int timeout_ms) {
        esp_err_t ret = esp_lv_adapter_lock(timeout_ms);
        ESP_UTILS_CHECK_FALSE_RETURN(ret == ESP_OK, false, "Lock failed (timeout_ms: %d)", timeout_ms);

        return true;
    }, []() {
        bsp_display_unlock();
        return true;
    });

    /* Create a phone object */
    Phone *phone = new (std::nothrow) Phone();
    ESP_UTILS_CHECK_NULL_EXIT(phone, "Create phone failed");
    ESP_UTILS_LOGI("Phone created; acquiring GUI lock");

    {
        // When operating on non-GUI tasks, should acquire a lock before operating on LVGL
        LvLockGuard gui_guard;
        ESP_UTILS_LOGI("GUI lock acquired; configuring display brightness");
        // The adapter has already started its refresh task. Serialize this
        // panel command with LVGL flushes; LCD SPI IO has shared transaction
        // bookkeeping and must not be accessed concurrently by these tasks.
        ESP_UTILS_CHECK_ERROR_EXIT(bsp_display_backlight_on(), "Turn on display backlight failed");

        // Customize the launcher and system surfaces for this display.
        static Stylesheet desktop_style = STYLESHEET_DEFAULT_DARK;
        desktop_style.core.name = "Xingye Chinese";
        desktop_style.display.status_bar.data.area.data[0].layout_column_start_offset = 40;
        desktop_style.display.status_bar.data.area.data[1].layout_column_start_offset = 40;
        desktop_style.display.status_bar.data.flags.enable_battery_label = 1;
        static const lv_font_t app_title_font = [] {
            auto font = hosino_font_16;
            font.fallback = &hosino_chat_font_16;
            return font;
        }();
        desktop_style.display.app_launcher.data.icon.label.text_font =
            StyleFont::CUSTOM_SIZE(16, &app_title_font);
        desktop_style.display.app_launcher.data.flags.enable_swipe_preview = 1;
        desktop_style.display.app_launcher.data.flags.enable_swipe_band_refresh = 1;
#ifdef HOSINO_TE_ASYNC
        desktop_style.display.app_launcher.data.flags.enable_fast_swipe = hosino_lcd_te_present_async_active();
        desktop_style.display.app_launcher.data.flags.enable_page_cache = desktop_style.display.app_launcher.data.flags.enable_fast_swipe;
#elif defined(HOSINO_TE_STOCK_SINGLE)
        desktop_style.display.app_launcher.data.flags.enable_fast_swipe = 1;
#endif
#if defined(HOSINO_TE_ASYNC) || defined(HOSINO_TE_STOCK_SINGLE)
        ESP_UTILS_LOGI("Desktop fast swipe enabled=%d", desktop_style.display.app_launcher.data.flags.enable_fast_swipe);
#endif
        auto &recents_style = desktop_style.display.recents_screen.data;
        recents_style.snapshot_table.snapshot.title.text_font =
            StyleFont::CUSTOM_SIZE(16, &app_title_font);
        recents_style.memory.label_text_font = StyleFont::CUSTOM_SIZE(16, &hosino_font_16);
        recents_style.main.layout_top_pad = 40;
        recents_style.memory.main_size = StyleSize::RECT(400, hosino_font_16.line_height);
        recents_style.memory.main_layout_x_right_offset = 0;
        // The original title and memory containers are only 16 px high.
        // Accommodate the font's actual line height without scaling its glyphs.
        if (hosino_font_16.line_height > 16) {
            recents_style.snapshot_table.snapshot.title.main_size.height = hosino_font_16.line_height;
            recents_style.snapshot_table.snapshot.title.icon_size = StyleSize::SQUARE(16);
            recents_style.memory.main_size.height = hosino_font_16.line_height;
        }
        ESP_UTILS_CHECK_FALSE_EXIT(phone->addStylesheet(desktop_style), "Add desktop stylesheet failed");
        ESP_UTILS_CHECK_FALSE_EXIT(phone->activateStylesheet(desktop_style), "Activate desktop stylesheet failed");

        /* Begin the phone */
        ESP_UTILS_CHECK_FALSE_EXIT(phone->begin(), "Begin failed");
        // Register after the manager, which loads the foreground app synchronously.
        if (!phone->registerAppEventCallback(on_app_started, phone)) {
            ESP_UTILS_LOGW("App launch animation unavailable");
        }
        ESP_UTILS_LOGI("Brookesia desktop initialized");
        ESP_UTILS_LOGI("Chinese UI enabled; status bar left/right inset=40px");
        // assert(phone->getDisplay().showContainerBorder() && "Show container border failed");

        /* Init and install apps from registry */
        std::vector<systems::base::Manager::RegistryAppInfo> inited_apps;
        ESP_UTILS_CHECK_FALSE_EXIT(phone->initAppFromRegistry(inited_apps), "Init app registry failed");
        ESP_UTILS_CHECK_FALSE_EXIT(phone->installAppFromRegistry(inited_apps), "Install app registry failed");
        ESP_UTILS_LOGI("Application registry installed (%u apps)", (unsigned)inited_apps.size());
        auto install_app = [phone](systems::base::App *app, const char *name) {
            if (app == nullptr) { ESP_UTILS_LOGE("Allocation failed: %s", name); return; }
            const int id = phone->getManager().installApp(app);
            ESP_UTILS_LOGI("Installed %s id=%d", name, id);
        };
        install_app(apps::Drawpanel::requestInstance(true, false), "Drawpanel");
        install_app(apps::Gallery::requestInstance(true, false), "Gallery");
        install_app(apps::Settings::requestInstance(true, false), "Settings");
        install_app(apps::Recorder::requestInstance(true, false), "Recorder");
        install_app(apps::SpecAnalyzer::requestInstance(true, false), "SpecAnalyzer");
        install_app(apps::MusicPlayer::requestInstance(true, false), "MusicPlayer");
        install_app(apps::CloudMusic::requestInstance(), "CloudMusic");
        auto *video_player = apps::VideoPlayer::requestInstance(true, false);
        if (video_player) video_player->setTouchCountReader(hosino_touch_contact_count);
#ifdef HOSINO_TE_ASYNC
        if (video_player) video_player->setFramePresenter(hosino_lcd_video_frame);
#endif
        install_app(video_player, "VideoPlayer");
        auto *bilibili = apps::BiliBili::requestInstance(true, false);
#ifdef HOSINO_TE_ASYNC
        if (bilibili) bilibili->setFramePresenter(hosino_lcd_video_frame);
#endif
        hosino_bili_install_media_hooks(bilibili);
        install_app(bilibili, "BiliBili");
#ifdef HOSINO_CODEX_WATCH
        install_app(apps::CodexWatch::requestInstance(), "CodexWatch");
#endif
        const esp_err_t status_result = brookesia::system_status::start(phone->getDisplay().getStatusBar());
        ESP_UTILS_LOGI("Real system status: %s", esp_err_to_name(status_result));

#if CONFIG_HOSINO_PERF_DEMO
        hosino_perf_overlay_init(lv_display_get_default());
#endif
        update_recents_memory(phone);

        /* Create a timer to update the clock */
        lv_timer_create([](lv_timer_t *t) {
            time_t now;
            struct tm timeinfo;
            Phone *phone = (Phone *)t->user_data;

            ESP_UTILS_CHECK_NULL_EXIT(phone, "Invalid phone");

            time(&now);
            localtime_r(&now, &timeinfo);

            ESP_UTILS_CHECK_FALSE_EXIT(
                phone->getDisplay().getStatusBar()->setClock(timeinfo.tm_hour, timeinfo.tm_min),
                "Refresh status bar failed"
            );
            if (phone->getDisplay().getRecentsScreen()->checkVisible()) {
                update_recents_memory(phone);
            }
        }, 1000, phone);
    }

#ifdef HOSINO_INSTALL_MEDIA_SAMPLES
    hosino_media_samples_start();
#endif

    if constexpr (EXAMPLE_SHOW_MEM_INFO) {
        esp_utils::thread_config_guard thread_config({
            .name = "mem_info",
            .stack_size = 4096,
        });
        boost::thread([ = ]() {
            char buffer[128];    /* Make sure buffer is enough for `sprintf` */
            size_t internal_free = 0;
            size_t internal_total = 0;
            size_t external_free = 0;
            size_t external_total = 0;

            while (1) {
                internal_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
                internal_total = heap_caps_get_total_size(MALLOC_CAP_INTERNAL);
                external_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
                external_total = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
                sprintf(buffer,
                        "\t           Biggest /     Free /    Total\n"
                        "\t  SRAM : [%8d / %8d / %8d]\n"
                        "\t PSRAM : [%8d / %8d / %8d]",
                        heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL), internal_free, internal_total,
                        heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM), external_free, external_total);
                ESP_UTILS_LOGI("\n%s", buffer);

                {
                    LvLockGuard gui_guard;
                    ESP_UTILS_CHECK_FALSE_EXIT(
                        phone->getDisplay().getRecentsScreen()->setMemoryLabel(
                            internal_free / 1024, internal_total / 1024, external_free / 1024, external_total / 1024
                        ), "Set memory label failed"
                    );
                }

                boost::this_thread::sleep_for(boost::chrono::seconds(5));
            }
        }).detach();
    }
}
