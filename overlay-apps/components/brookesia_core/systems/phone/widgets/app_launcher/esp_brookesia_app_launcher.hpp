/*
 * SPDX-FileCopyrightText: 2024-2025 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "systems/base/esp_brookesia_base_context.hpp"
#include "lvgl/esp_brookesia_lv_helper.hpp"
#include "esp_brookesia_app_launcher_icon.hpp"

namespace esp_brookesia::systems::phone {

struct AppLauncherData {
    struct {
        int y_start;
        gui::StyleSize size;
    } main;
    struct {
        uint8_t default_num;
        gui::StyleSize size;
    } table;
    struct {
        gui::StyleSize main_size;
        uint8_t main_layout_column_pad;
        int main_layout_bottom_offset;
        gui::StyleSize spot_inactive_size;
        gui::StyleSize spot_active_size;
        gui::StyleColor spot_inactive_background_color;
        gui::StyleColor spot_active_background_color;
    } indicator;
    AppLauncherIcon::Data icon;
    struct {
        uint8_t enable_table_scroll_anim: 1;
        uint8_t enable_swipe_preview: 1;
        uint8_t enable_swipe_band_refresh: 1; // Transparent icon pages over a stationary background.
        uint8_t enable_fast_swipe: 1; // Enabled when the async display worker is active.
        uint8_t enable_page_cache: 1; // Cache complete, opaque launcher pages.
    } flags;
};

class AppLauncher {
public:
    AppLauncher(base::Context &core, const AppLauncherData &data);
    ~AppLauncher();

    bool begin(lv_obj_t *parent);
    bool del(void);

    bool addIcon(uint8_t page_index, const AppLauncherIcon::Info &info);
    bool removeIcon(int id);
    bool changeIconTable(int id, uint8_t new_table_index);
    bool scrollToPage(uint8_t index);
    bool scrollToRightPage(void);
    bool scrollToLeftPage(void);

    bool checkInitialized(void) const
    {
        return (_main_obj != nullptr);
    }
    bool checkTableFull(uint8_t page_index) const;
    bool checkVisible(void) const;
    bool checkPointInsideMain(lv_point_t &point) const;
    bool hasSwipePreview() const { return _data.flags.enable_swipe_preview; }
    bool isSwipeInProgress() const;
    void previewSwipe(int displacement);
    bool finishSwipe(int page_step);
    void cancelSwipe();
    void setPageCacheVisible(bool visible);
    uint8_t getActiveScreenIndex(void) const
    {
        return _table_current_page_index;
    }

    static bool calibrateData(const gui::StyleSize &screen_size, const base::Display &display, AppLauncherData &data);

private:
    friend class AppLauncherIcon;
    struct MixObject {
        uint8_t page_icon_count;
        gui::LvObjSharedPtr page_main_obj;
        gui::LvObjSharedPtr page_obj;
        gui::LvObjSharedPtr spot_obj;
    };
    struct MixIcon {
        uint8_t current_page_index;
        uint8_t target_page_index;
        std::shared_ptr<AppLauncherIcon> icon;
    };

    bool createMixObject(gui::LvObjSharedPtr &table_obj, gui::LvObjSharedPtr &indicator_obj,
                         std::vector<MixObject> &mix_objs);
    bool destoryMixObject(uint8_t index, std::vector<MixObject> &mix_objs);
    bool updateMixByNewData(uint8_t index, std::vector<MixObject> &mix_objs);
    bool togglePageIconClickable(uint8_t page_index, bool clickable);
    bool toggleCurrentPageIconClickable(bool clickable);
    bool updateActiveSpot(void);
    void updatePageMarker(int scroll_x);
    static void drawPageMarker(lv_event_t *event);
    static void drawWallpaperTop(lv_event_t *event);
    bool updateByNewData(void);
    static constexpr size_t MaxSwipeBands = 8;
    bool collectSwipeBands(const lv_area_t &viewport, lv_area_t (&bands)[MaxSwipeBands], size_t &count) const;
    void setSwipeScrollX(int x);
    void applyPendingSwipe();
    void logSwipeRefresh();
    void resetPageCache();
    void cacheNextPage();
    void findCachedSwipeBands();
    lv_area_t _cached_bands[MaxSwipeBands]{};
    size_t _cached_band_count = 0;
    struct CachedPage {
        lv_draw_buf_t buffer{};
        lv_obj_t *wrapper = nullptr;
        lv_obj_t *content = nullptr;
    };
    std::vector<std::unique_ptr<CachedPage>> _cached_pages;
    lv_timer_t *_cache_timer = nullptr;
    size_t _next_cache_page = 0;
    bool _cache_visible = false;

    static void onDataUpdateEventCallback(lv_event_t *event);
    static void onPageTouchEventCallback(lv_event_t *event);
    static void onDisplayRefreshStart(lv_event_t *event);
    static void checkGridCover(lv_event_t *event);
    static bool hasOnlyGridListener(lv_obj_t *table);
    static void onSwipeSettleFrame(void *launcher, int32_t x);
    static void onSwipeSettleComplete(lv_anim_t *animation);

    // Core
    base::Context &_system_context;
    const AppLauncherData &_data;

    int _table_current_page_index;
    uint8_t _table_page_icon_count_max;
    int _table_page_pad_row;
    int _table_page_pad_column;
    int _swipe_start_x = -1;
    int _swipe_pending_x = -1;
    uint32_t _swipe_draw_tick = 0;
    uint32_t _swipe_sample_tick = 0;
    int _swipe_sample_x = 0;
    int _swipe_velocity = 0; // signed pixels per second
    int _settle_slope = 0; // initial slope of normalized cubic, Q10
    int _marker_offset = 0;
    bool _swipe_refresh_hook = false;
    bool _restore_parent_clip = false;
    struct {
        uint64_t pixels, viewport_pixels;
        uint32_t areas, band_frames, full_frames;
    } _swipe_refresh{};
    gui::LvObjSharedPtr _main_obj;
    gui::LvObjSharedPtr _table_obj;
    gui::LvObjSharedPtr _indicator_obj;
    gui::LvObjSharedPtr _wallpaper_top;
    std::vector <MixObject> _mix_objs;
    std::map <int, MixIcon> _id_mix_icon_map;
};

} // namespace esp_brookesia::systems::phone

using ESP_Brookesia_AppLauncherData_t [[deprecated("Use `esp_brookesia::systems::phone::AppLauncherData` instead")]] =
    esp_brookesia::systems::phone::AppLauncherData;
using ESP_Brookesia_AppLauncher [[deprecated("Use `esp_brookesia::systems::phone::AppLauncher` instead")]] =
    esp_brookesia::systems::phone::AppLauncher;
