/*
 * SPDX-FileCopyrightText: 2024-2025 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <algorithm>
#include <limits>
#include <memory>
#include "esp_heap_caps.h"
#include "src/misc/cache/instance/lv_image_cache.h"
#if __has_include("src/misc/lv_area.h")
#include "src/misc/lv_area.h"
#include "src/core/lv_obj_draw_private.h"
#else
#include "misc/lv_area.h"
#include "core/lv_obj_draw_private.h"
#endif
#include "esp_brookesia_systems_internal.h"
#if !ESP_BROOKESIA_PHONE_APP_LAUNCHER_ENABLE_DEBUG_LOG
#   define ESP_BROOKESIA_UTILS_DISABLE_DEBUG_LOG
#endif
#include "phone/private/esp_brookesia_phone_utils.hpp"
#include "systems/base/esp_brookesia_base_context.hpp"
#include "lvgl/esp_brookesia_lv_helper.hpp"
#include "esp_brookesia_app_launcher.hpp"

#define ESP_BROOKESIA_APP_LAUNCHER_SPOT_INACTIVE_STATE     LV_STATE_DEFAULT
#define ESP_BROOKESIA_APP_LAUNCHER_SPOT_ACTIVE_STATE       LV_STATE_USER_1

using namespace std;
using namespace esp_brookesia::gui;

namespace esp_brookesia::systems::phone {

static constexpr int32_t SWIPE_FRAME_MS = 28;

static bool hasPlainSwipeGeometry(const lv_obj_t *obj)
{
    return obj && !lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN) && !lv_obj_get_transform(obj) &&
           lv_obj_get_style_transform_rotation(obj, LV_PART_MAIN) == 0 &&
           lv_obj_get_style_transform_scale_x_safe(obj, LV_PART_MAIN) == LV_SCALE_NONE &&
           lv_obj_get_style_transform_scale_y_safe(obj, LV_PART_MAIN) == LV_SCALE_NONE &&
           lv_obj_get_style_transform_skew_x(obj, LV_PART_MAIN) == 0 &&
           lv_obj_get_style_transform_skew_y(obj, LV_PART_MAIN) == 0;
}

static bool isTransparentSwipeContainer(const lv_obj_t *obj)
{
    return hasPlainSwipeGeometry(obj) && lv_obj_get_ext_draw_size(obj) == 0 &&
           lv_obj_get_style_bg_opa(obj, LV_PART_MAIN) == LV_OPA_TRANSP &&
           !lv_obj_get_style_bg_image_src(obj, LV_PART_MAIN) &&
           lv_obj_get_style_border_width(obj, LV_PART_MAIN) == 0;
}

AppLauncher::AppLauncher(base::Context &core, const AppLauncherData &data):
    _system_context(core),
    _data(data),
    _table_current_page_index(-1),
    _table_page_icon_count_max(0),
    _table_page_pad_row(0),
    _table_page_pad_column(0),
    _main_obj(nullptr),
    _table_obj(nullptr),
    _indicator_obj(nullptr)
{
}

AppLauncher::~AppLauncher()
{
    ESP_UTILS_LOGD("Destroy(0x%p)", this);
    if (!del()) {
        ESP_UTILS_LOGE("Delete failed");
    }
}

bool AppLauncher::begin(lv_obj_t *parent)
{
    gui::LvObjSharedPtr main_obj = nullptr;
    gui::LvObjSharedPtr table_obj = nullptr;
    gui::LvObjSharedPtr indicator_obj = nullptr;
    vector <MixObject> mix_objs;

    ESP_UTILS_LOGD("Begin(0x%p)", this);
    ESP_UTILS_CHECK_NULL_RETURN(parent, false, "Invalid parent");
    ESP_UTILS_CHECK_FALSE_RETURN(!checkInitialized(), false, "Initialized");

    /* Create objects */
    // Main
    main_obj = ESP_BROOKESIA_LV_OBJ(obj, parent);
    ESP_UTILS_CHECK_NULL_RETURN(main_obj, false, "Create main_obj failed");
    // Table
    table_obj = ESP_BROOKESIA_LV_OBJ(obj, main_obj.get());
    ESP_UTILS_CHECK_NULL_RETURN(table_obj, false, "Create table_obj failed");
    // Spot
    indicator_obj = ESP_BROOKESIA_LV_OBJ(obj, main_obj.get());
    ESP_UTILS_CHECK_NULL_RETURN(indicator_obj, false, "Create indicator_obj failed");
    // Mix objects
    for (int i = 0; i < _data.table.default_num; i++) {
        ESP_UTILS_CHECK_FALSE_RETURN(createMixObject(table_obj, indicator_obj, mix_objs), false,
                                     "Create mix object failed");
    }

    /* Setup objects style */
    // Main
    lv_obj_add_style(main_obj.get(), _system_context.getDisplay().getCoreContainerStyle(), 0);
    // Table
    lv_obj_add_style(table_obj.get(), _system_context.getDisplay().getCoreContainerStyle(), 0);
    lv_obj_align(table_obj.get(), LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_flex_flow(table_obj.get(), LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(table_obj.get(), hasSwipePreview() ? LV_FLEX_ALIGN_START : LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollbar_mode(table_obj.get(), LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_scroll_snap_x(table_obj.get(), LV_SCROLL_SNAP_CENTER);
    lv_obj_clear_flag(table_obj.get(), LV_OBJ_FLAG_SCROLLABLE);
    if (!hasSwipePreview()) {
        lv_obj_add_event_cb(table_obj.get(), onPageTouchEventCallback, LV_EVENT_RELEASED, this);
    }
    // Indicator
    lv_obj_add_style(indicator_obj.get(), _system_context.getDisplay().getCoreContainerStyle(), 0);
    lv_obj_set_flex_flow(indicator_obj.get(), LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(indicator_obj.get(), LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    // Event
    ESP_UTILS_CHECK_FALSE_RETURN(_system_context.registerDateUpdateEventCallback(onDataUpdateEventCallback, this), false,
                                 "Register data update event callback failed");

    /* Save objects */
    _main_obj = main_obj;
    _table_obj = table_obj;
    _indicator_obj = indicator_obj;
    _mix_objs = mix_objs;

    /* Update */
    ESP_UTILS_CHECK_FALSE_GOTO(updateByNewData(), err, "Update failed");

    /* Other operations */
    ESP_UTILS_CHECK_FALSE_RETURN(scrollToPage(0), false, "Change to default screen failed");
    ESP_UTILS_CHECK_FALSE_RETURN(updateActiveSpot(), false, "Update active spot failed");

    if (hasSwipePreview()) {
        auto *display = lv_obj_get_display(table_obj.get());
        const auto count = lv_display_get_event_count(display);
        lv_display_add_event_cb(display, onDisplayRefreshStart, LV_EVENT_REFR_START, this);
        _swipe_refresh_hook = lv_display_get_event_count(display) > count;
    }
    setPageCacheVisible(true);
    return true;

err:
    ESP_UTILS_CHECK_FALSE_RETURN(del(), false, "Delete failed");

    return false;
}

bool AppLauncher::del(void)
{
    setPageCacheVisible(false);
    bool ret = true;

    ESP_UTILS_LOGD("Delete(0x%p)", this);

    if (!checkInitialized()) {
        return true;
    }

    if (_system_context.checkCoreInitialized() && !_system_context.unregisterDateUpdateEventCallback(onDataUpdateEventCallback, this)) {
        ESP_UTILS_LOGE("Unregister data update event callback failed");
        ret = false;
    }

    lv_anim_delete(this, onSwipeSettleFrame);
    if (_swipe_refresh_hook) {
        lv_display_remove_event_cb_with_user_data(lv_obj_get_display(_table_obj.get()), onDisplayRefreshStart, this);
        _swipe_refresh_hook = false;
    }
    _swipe_pending_x = -1;
    logSwipeRefresh();
    _main_obj.reset();
    _table_obj.reset();
    _indicator_obj.reset();
    _mix_objs.clear();
    _id_mix_icon_map.clear();
    _swipe_start_x = -1;

    return ret;
}

bool AppLauncher::addIcon(uint8_t page_index, const AppLauncherIcon::Info &info)
{
    resetPageCache();
    int table_last_page_index = _table_current_page_index;
    MixIcon mix_icon = {};

    ESP_UTILS_LOGD("Add icon(%d) to table(%d)", info.id, page_index);
    ESP_UTILS_CHECK_FALSE_RETURN(checkInitialized(), false, "Not initialized");
    ESP_UTILS_CHECK_NULL_RETURN(info.name, false, "Invalid icon name");
    ESP_UTILS_CHECK_FALSE_RETURN(page_index < _mix_objs.size(), false, "Table index out of range");

    mix_icon.target_page_index = page_index;
    if (_mix_objs[page_index].page_icon_count >= _table_page_icon_count_max) {
        for (size_t i = 0; i < _mix_objs.size(); i++) {
            if (!checkTableFull(i)) {
                page_index = i;
                break;
            }
        }
        if (_mix_objs[page_index].page_icon_count >= _table_page_icon_count_max) {
            ESP_UTILS_LOGW("All table pages are full, create a new page");
            page_index = _mix_objs.size();
            ESP_UTILS_CHECK_FALSE_RETURN(createMixObject(_table_obj, _indicator_obj, _mix_objs), false,
                                         "Create mix object failed");
            ESP_UTILS_CHECK_FALSE_RETURN(updateMixByNewData(page_index, _mix_objs), false,
                                         "Update mix object style failed");
            _table_current_page_index = page_index;
            ESP_UTILS_CHECK_FALSE_RETURN(scrollToPage(table_last_page_index), false, "Scroll to page failed");
        }
    }
    mix_icon.current_page_index = page_index;

    mix_icon.icon = make_shared<AppLauncherIcon>(_system_context, info, _data.icon);
    ESP_UTILS_CHECK_NULL_RETURN(mix_icon.icon, false, "Create icon failed");

    ESP_UTILS_CHECK_FALSE_RETURN(mix_icon.icon->begin(_mix_objs[page_index].page_obj.get(), hasSwipePreview() ? this : nullptr), false,
                                 "Begin icon failed");

    auto res = _id_mix_icon_map.insert(pair<int, MixIcon>(info.id, mix_icon));
    ESP_UTILS_CHECK_FALSE_RETURN(res.second, false, "Insert icon failed");

    _mix_objs[page_index].page_icon_count++;

    return true;
}

bool AppLauncher::removeIcon(int id)
{
    resetPageCache();
    uint8_t current_page_index = 0;

    ESP_UTILS_LOGD("Remove icon(%d)", id);
    ESP_UTILS_CHECK_FALSE_RETURN(checkInitialized(), false, "Not initialized");

    auto res = _id_mix_icon_map.find(id);
    ESP_UTILS_CHECK_FALSE_RETURN(res != _id_mix_icon_map.end(), false, "Icon not found");
    ESP_UTILS_CHECK_NULL_RETURN(res->second.icon, false, "Invalid icon");
    current_page_index = res->second.current_page_index;
    ESP_UTILS_CHECK_VALUE_RETURN(current_page_index, 0, (int)_mix_objs.size() - 1, false, "Table index out of range");

    _mix_objs[current_page_index].page_icon_count--;
    _id_mix_icon_map.erase(id);

    if ((_mix_objs[current_page_index].page_icon_count == 0) && (_mix_objs.size() > _data.table.default_num)) {
        ESP_UTILS_CHECK_FALSE_RETURN(destoryMixObject(current_page_index, _mix_objs), false, "Destroy mix object failed");
    }

    return true;
}

bool AppLauncher::changeIconTable(int id, uint8_t new_table_index)
{
    resetPageCache();
    ESP_UTILS_LOGD("Change icon(%d) table to %d", id, new_table_index);
    ESP_UTILS_CHECK_VALUE_RETURN(new_table_index, 0, (int)_mix_objs.size(), false, "Table index out of range");
    ESP_UTILS_CHECK_FALSE_RETURN(checkInitialized(), false, "Not initialized");

    auto res = _id_mix_icon_map.find(id);
    ESP_UTILS_CHECK_FALSE_RETURN(res != _id_mix_icon_map.end(), false, "Icon not found");
    ESP_UTILS_CHECK_NULL_RETURN(res->second.icon, false, "Invalid icon");

    ESP_UTILS_CHECK_FALSE_RETURN(res->second.icon->del(), false, "Delete icon failed");
    ESP_UTILS_CHECK_FALSE_RETURN(res->second.icon->begin(_mix_objs[new_table_index].page_obj.get(), hasSwipePreview() ? this : nullptr), false,
                                 "Begin icon failed");

    if (res->second.current_page_index < (int)_mix_objs.size()) {
        _mix_objs[res->second.current_page_index].page_icon_count--;
    }
    _mix_objs[new_table_index].page_icon_count++;
    res->second.current_page_index = new_table_index;

    return true;
}

bool AppLauncher::scrollToPage(uint8_t index)
{
    ESP_UTILS_LOGD("Scroll to page(%d)", index);
    ESP_UTILS_CHECK_FALSE_RETURN(checkInitialized(), false, "Not initialized");
    ESP_UTILS_CHECK_VALUE_RETURN(index, 0, (int)_mix_objs.size() - 1, false, "Table index out of range");

    if (hasSwipePreview()) {
        _swipe_start_x = -1;
        _swipe_pending_x = -1;
        lv_anim_delete(this, onSwipeSettleFrame);
        logSwipeRefresh();
        lv_obj_scroll_to_x(_table_obj.get(), index * _data.table.size.width, LV_ANIM_OFF);
        _table_current_page_index = index;
        return updateActiveSpot();
    }

    if (_table_current_page_index == index) {
        return true;
    }

    lv_obj_add_flag(_table_obj.get(), LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_scroll_to_view_recursive(_mix_objs[index].page_obj.get(), _data.flags.enable_table_scroll_anim ?
                                    LV_ANIM_ON : LV_ANIM_OFF);
    lv_obj_clear_flag(_table_obj.get(), LV_OBJ_FLAG_SCROLLABLE);

    _table_current_page_index = index;

    ESP_UTILS_CHECK_FALSE_RETURN(updateActiveSpot(), false, "Update active spot failed");

    return true;
}

bool AppLauncher::scrollToRightPage(void)
{
    ESP_UTILS_LOGD("Current page is %d, scroll to right page", _table_current_page_index);
    ESP_UTILS_CHECK_FALSE_RETURN(checkInitialized(), false, "Not initialized");

    int next_page_index = _table_current_page_index + 1;
    if (next_page_index >= (int)_mix_objs.size()) {
        ESP_UTILS_LOGD("The current page is the last page");
        return true;
    }

    // Avoid click the next page icon when the scroll is not finished
    ESP_UTILS_CHECK_FALSE_RETURN(
        togglePageIconClickable(next_page_index, false), false, "Toggle next page icon clickable failed"
    );

    return scrollToPage(next_page_index);
}

bool AppLauncher::scrollToLeftPage(void)
{
    ESP_UTILS_LOGD("Current page is %d, scroll to left page", _table_current_page_index);
    ESP_UTILS_CHECK_FALSE_RETURN(checkInitialized(), false, "Not initialized");

    int next_page_index = _table_current_page_index - 1;
    if (next_page_index < 0) {
        ESP_UTILS_LOGD("The current page is the last page");
        return true;
    }

    // Avoid click the next page icon when the scroll is not finished
    ESP_UTILS_CHECK_FALSE_RETURN(
        togglePageIconClickable(next_page_index, false), false, "Toggle next page icon clickable failed"
    );

    return scrollToPage(next_page_index);
}

bool AppLauncher::checkVisible(void) const
{
    ESP_UTILS_CHECK_FALSE_RETURN(checkInitialized(), false, "Not initialized");

    return lv_obj_is_visible(_main_obj.get());
}

bool AppLauncher::isSwipeInProgress() const
{
    return _table_obj && (_swipe_start_x >= 0 || lv_anim_get(const_cast<AppLauncher *>(this), onSwipeSettleFrame));
}

bool AppLauncher::collectSwipeBands(const lv_area_t &viewport, lv_area_t (&bands)[MaxSwipeBands], size_t &count) const
{
    auto *table = _table_obj.get();
    auto *display = lv_obj_get_display(table);
    const int width = lv_area_get_width(&viewport);
    const int height = lv_area_get_height(&viewport);
    if (!display || !lv_obj_is_visible(table) || !lv_display_is_invalidation_enabled(display) ||
            lv_display_get_rotation(display) != LV_DISPLAY_ROTATION_0 ||
            width != _data.table.size.width || height != _data.table.size.height || width <= 0 || height <= 0 ||
            viewport.x1 < 0 || viewport.y1 < 0 || viewport.x2 >= lv_display_get_horizontal_resolution(display) ||
            viewport.y2 >= lv_display_get_vertical_resolution(display) ||
            (viewport.x1 & 1) || (viewport.y1 & 1) || !(viewport.x2 & 1) || !(viewport.y2 & 1) ||
            lv_obj_get_scrollbar_mode(table) != LV_SCROLLBAR_MODE_OFF || lv_obj_get_event_count(table) != 0 ||
            lv_obj_has_flag_any(table, LV_OBJ_FLAG_EVENT_BUBBLE | LV_OBJ_FLAG_OVERFLOW_VISIBLE) ||
            !isTransparentSwipeContainer(table) ||
            lv_obj_get_child_count(table) != _mix_objs.size()) return false;

    for (auto *obj = lv_obj_get_parent(table); obj; obj = lv_obj_get_parent(obj)) {
        if (!hasPlainSwipeGeometry(obj)) return false;
    }
    size_t icons = 0;
    for (const auto &page : _mix_objs) {
        auto *wrapper = page.page_main_obj.get();
        auto *content = page.page_obj.get();
        if (!isTransparentSwipeContainer(wrapper) || !isTransparentSwipeContainer(content) ||
                lv_obj_get_parent(wrapper) != table || lv_obj_get_parent(content) != wrapper ||
                lv_obj_get_child_count(wrapper) != 1 || lv_obj_get_child_count(content) != page.page_icon_count) return false;
        icons += page.page_icon_count;
    }
    if (icons != _id_mix_icon_map.size()) return false;

    for (const auto &entry : _id_mix_icon_map) {
        const auto &mix = entry.second;
        const auto *icon = mix.icon.get();
        if (!icon || mix.current_page_index >= _mix_objs.size()) return false;
        auto *cell = icon->_main_obj.get();
        auto *frame = icon->_icon_main_obj.get();
        auto *image = icon->_icon_image_obj.get();
        auto *label = icon->_name_label.get();
        if (!isTransparentSwipeContainer(cell) || !isTransparentSwipeContainer(frame) ||
                lv_obj_get_parent(cell) != _mix_objs[mix.current_page_index].page_obj.get() ||
                lv_obj_get_parent(frame) != cell || lv_obj_get_child_count(cell) != 2 || lv_obj_get_child_count(frame) != 1 ||
                !hasPlainSwipeGeometry(image) || !hasPlainSwipeGeometry(label) ||
                lv_obj_get_parent(image) != frame || lv_obj_get_parent(label) != cell) return false;
        for (const auto *part : {image, label}) {
            lv_area_t area;
            lv_obj_get_coords(part, &area);
            const int extent = lv_obj_get_ext_draw_size(part);
            if (area.y1 > area.y2 || extent < 0 || extent > height || lv_obj_get_child_count(part) != 0) return false;
            int32_t top = area.y1 - extent;
            int32_t bottom = area.y2 + extent;
            // LVGL clips child drawing to each non-overflow ancestor. Image
            // transforms can reserve a much taller draw extent than this clip.
            for (auto *parent = lv_obj_get_parent(part); parent != table; parent = lv_obj_get_parent(parent)) {
                if (!parent) return false;
                if (lv_obj_has_flag(parent, LV_OBJ_FLAG_OVERFLOW_VISIBLE)) continue;
                lv_area_t clip;
                lv_obj_get_coords(parent, &clip);
                top = std::max(top, clip.y1);
                bottom = std::min(bottom, clip.y2);
            }
            if (top > bottom || bottom < viewport.y1 || top > viewport.y2) continue;
            // X can be off-screen on the other pages. Project only the drawn Y range.
            area.x1 = viewport.x1;
            area.x2 = viewport.x2;
            area.y1 = std::max(viewport.y1, top & ~1);
            area.y2 = std::min(viewport.y2, bottom | 1);
            for (size_t i = 0; i < count;) {
                if (area.y2 + 1 < bands[i].y1 || bands[i].y2 + 1 < area.y1) {
                    ++i;
                    continue;
                }
                area.y1 = std::min(area.y1, bands[i].y1);
                area.y2 = std::max(area.y2, bands[i].y2);
                bands[i] = bands[--count];
            }
            if (count == MaxSwipeBands) return false;
            bands[count++] = area;
        }
    }
    int rows = 0;
    for (size_t i = 0; i < count; ++i) rows += lv_area_get_height(&bands[i]);
    return count && rows < height;
}

void AppLauncher::setSwipeScrollX(int x)
{
    auto *table = _table_obj.get();
    if (!table || lv_obj_get_scroll_x(table) == x) return;
    if (!_data.flags.enable_swipe_band_refresh) {
        lv_obj_scroll_to_x(table, x, LV_ANIM_OFF);
        return;
    }

    // Finish pending layout with normal invalidation before narrow suppression.
    lv_obj_update_layout(table);
    lv_area_t viewport;
    lv_obj_get_coords(table, &viewport);
    lv_area_t bands[MaxSwipeBands];
    size_t count = 0;
    auto *display = lv_obj_get_display(table);
    bool sparse = false;
    if (!_cached_pages.empty() && _cached_pages.size() == _mix_objs.size()) {
        count = _cached_band_count;
        sparse = count && lv_display_is_invalidation_enabled(display) && lv_obj_get_event_count(table) == 0 &&
                 lv_display_get_rotation(display) == LV_DISPLAY_ROTATION_0 &&
                 lv_area_get_height(&viewport) == _data.table.size.height &&
                 lv_area_get_width(&viewport) == _data.table.size.width;
        if (sparse) {
            for (size_t i = 0; i < count; ++i) {
                bands[i] = {viewport.x1, viewport.y1 + _cached_bands[i].y1,
                            viewport.x2, viewport.y1 + _cached_bands[i].y2};
            }
        }
    } else {
        sparse = collectSwipeBands(viewport, bands, count);
    }
    const int start = lv_obj_get_scroll_x(table);
    if (sparse) lv_display_enable_invalidation(display, false);
    lv_obj_scroll_to_x(table, x, LV_ANIM_OFF);
    if (sparse) lv_display_enable_invalidation(display, true);
    const int end = lv_obj_get_scroll_x(table);
    if (end == start) return;

    const uint32_t viewport_pixels = lv_area_get_size(&viewport);
    _swipe_refresh.viewport_pixels += viewport_pixels;
    if (!sparse || end != x) {
        if (sparse) lv_obj_invalidate(table);
        ++_swipe_refresh.full_frames;
        ++_swipe_refresh.areas;
        _swipe_refresh.pixels += viewport_pixels;
        return;
    }
    // Send the dirty bands in display scan order even if they were merged out of order.
    for (size_t i = 1; i < count; ++i) {
        for (size_t j = i; j > 0 && bands[j - 1].y1 > bands[j].y1; --j) {
            std::swap(bands[j - 1], bands[j]);
        }
    }
    for (size_t i = 0; i < count; ++i) {
        lv_obj_invalidate_area(table, &bands[i]);
        _swipe_refresh.pixels += lv_area_get_size(&bands[i]);
    }
    _swipe_refresh.areas += count;
    ++_swipe_refresh.band_frames;
}

void AppLauncher::logSwipeRefresh()
{
    if (_swipe_refresh.band_frames || _swipe_refresh.full_frames) {
        ESP_UTILS_LOGI("Desktop swipe refresh: bands=%u full=%u areas=%u pixels=%llu viewport=%llu",
                       (unsigned)_swipe_refresh.band_frames, (unsigned)_swipe_refresh.full_frames,
                       (unsigned)_swipe_refresh.areas, (unsigned long long)_swipe_refresh.pixels,
                       (unsigned long long)_swipe_refresh.viewport_pixels);
        _swipe_refresh = {};
    }
}

void AppLauncher::previewSwipe(int displacement)
{
    auto *table = _table_obj.get();
    const int width = _data.table.size.width;
    if (!table || width <= 0 || _table_current_page_index < 0 || _mix_objs.empty()) return;

    const int current_x = lv_obj_get_scroll_x(table);
    const int last_page = static_cast<int>(_mix_objs.size()) - 1;
    if (_swipe_start_x < 0) {
        // A new drag can grab a page while it is still settling.
        if (lv_anim_delete(this, onSwipeSettleFrame)) {
            _table_current_page_index = std::clamp((current_x + width / 2) / width, 0, last_page);
            updateActiveSpot();
        }
        _swipe_start_x = current_x;
        _swipe_draw_tick = lv_tick_get() - SWIPE_FRAME_MS;
    }

    const int first_x = std::max(_table_current_page_index - 1, 0) * width;
    const int last_x = std::min(_table_current_page_index + 1, last_page) * width;
    const int next_x = std::clamp(_swipe_start_x - displacement, first_x, last_x);
    const bool refresh_requested = _swipe_pending_x >= 0;
    _swipe_pending_x = next_x == current_x ? -1 : next_x;
    if (_swipe_pending_x < 0) return;
    if (_data.flags.enable_fast_swipe && _swipe_refresh_hook) {
        // Touch and LCD refresh run at different rates. Apply the newest coordinate
        // immediately before LVGL joins its dirty areas and starts drawing.
        if (!refresh_requested) lv_display_send_event(lv_obj_get_display(table), LV_EVENT_REFR_REQUEST, nullptr);
    } else if (_data.flags.enable_fast_swipe || lv_tick_elaps(_swipe_draw_tick) >= SWIPE_FRAME_MS) {
        applyPendingSwipe();
        _swipe_draw_tick = lv_tick_get();
    }
}

void AppLauncher::applyPendingSwipe()
{
    if (_swipe_pending_x < 0) return;
    const int x = _swipe_pending_x;
    _swipe_pending_x = -1;
    setSwipeScrollX(x);
}

void AppLauncher::onDisplayRefreshStart(lv_event_t *event)
{
    auto *launcher = static_cast<AppLauncher *>(lv_event_get_user_data(event));
    if (launcher->_data.flags.enable_fast_swipe) launcher->applyPendingSwipe();
}

bool AppLauncher::finishSwipe(int page_step)
{
    if (!_table_obj || _table_current_page_index < 0 || (_swipe_start_x < 0 && !page_step)) return true;
    applyPendingSwipe();
    _swipe_start_x = -1;
    const int next = std::clamp(_table_current_page_index + page_step, 0, static_cast<int>(_mix_objs.size()) - 1);
    const int target = next * _data.table.size.width;
    const int start = lv_obj_get_scroll_x(_table_obj.get());
    lv_anim_delete(this, onSwipeSettleFrame);
    if (start != target) {
        lv_anim_t animation;
        lv_anim_init(&animation);
        lv_anim_set_var(&animation, this);
        lv_anim_set_values(&animation, start, target);
        lv_anim_set_duration(&animation, std::clamp(100 + LV_ABS(target - start) / 3, 130, 260));
        lv_anim_set_exec_cb(&animation, onSwipeSettleFrame);
        lv_anim_set_completed_cb(&animation, onSwipeSettleComplete);
        if (_data.flags.enable_fast_swipe) {
            lv_anim_set_path_cb(&animation, lv_anim_path_ease_out);
        } else {
            lv_anim_set_path_cb(&animation, [](const lv_anim_t *a) {
                if (a->act_time >= a->duration) return a->end_value;
                lv_anim_t sample = *a;
                sample.act_time = sample.act_time / SWIPE_FRAME_MS * SWIPE_FRAME_MS;
                return lv_anim_path_ease_out(&sample);
            });
        }
        if (!lv_anim_start(&animation)) {
            setSwipeScrollX(target);
            logSwipeRefresh();
        }
    } else {
        logSwipeRefresh();
    }
    if (next != _table_current_page_index) {
        _table_current_page_index = next;
        if (!updateActiveSpot()) return false;
        ESP_UTILS_LOGI("Desktop page %d/%d", next + 1, static_cast<int>(_mix_objs.size()));
    }
    return true;
}

void AppLauncher::cancelSwipe()
{
    if (!isSwipeInProgress()) return;
    _swipe_start_x = -1;
    _swipe_pending_x = -1;
    lv_anim_delete(this, onSwipeSettleFrame);
    setSwipeScrollX(_table_current_page_index * _data.table.size.width);
    logSwipeRefresh();
}

void AppLauncher::onSwipeSettleFrame(void *launcher, int32_t x)
{
    static_cast<AppLauncher *>(launcher)->setSwipeScrollX(x);
}

void AppLauncher::onSwipeSettleComplete(lv_anim_t *animation)
{
    static_cast<AppLauncher *>(animation->var)->logSwipeRefresh();
}

void AppLauncher::setPageCacheVisible(bool visible)
{
    if (_cache_visible == visible) return;
    _cache_visible = visible;
    resetPageCache();
}

void AppLauncher::resetPageCache()
{
    if (_cache_timer) {
        lv_timer_delete(_cache_timer);
        _cache_timer = nullptr;
    }
    for (auto &page : _cached_pages) {
        lv_obj_remove_local_style_prop(page->wrapper, LV_STYLE_BG_IMAGE_SRC, LV_PART_MAIN);
        lv_obj_remove_local_style_prop(page->content, LV_STYLE_OPA_LAYERED, LV_PART_MAIN);
        lv_image_cache_drop(&page->buffer);
        heap_caps_free(page->buffer.data);
    }
    _cached_pages.clear();
    _cached_band_count = 0;
    _next_cache_page = 0;
    if (_cache_visible && _data.flags.enable_page_cache && _table_obj) {
        _cache_timer = lv_timer_create([](lv_timer_t *timer) {
            auto *launcher = static_cast<AppLauncher *>(lv_timer_get_user_data(timer));
            if (!launcher->isSwipeInProgress()) launcher->cacheNextPage();
        }, 60, this);
    }
}

void AppLauncher::cacheNextPage()
{
    const auto &bg = _system_context.getData().display.background;
    if (_next_cache_page >= _mix_objs.size() || bg.wallpaper_image_resource.resource ||
            bg.color.opacity != LV_OPA_COVER) {
        lv_timer_delete(_cache_timer);
        _cache_timer = nullptr;
        return;
    }
    const auto &page = _mix_objs[_next_cache_page++];
    auto *wrapper = page.page_main_obj.get();
    auto *content = page.page_obj.get();
    lv_obj_update_layout(content);
    lv_area_t inner, outer;
    lv_obj_get_coords(content, &inner);
    lv_obj_get_coords(wrapper, &outer);
    if (inner.x1 != outer.x1 || inner.y1 != outer.y1 || inner.x2 != outer.x2 || inner.y2 != outer.y2 ||
            !isTransparentSwipeContainer(content) ||
            !isTransparentSwipeContainer(wrapper)) return;
    const int width = lv_area_get_width(&inner), height = lv_area_get_height(&inner);
    if (width != _data.table.size.width || height != _data.table.size.height || width <= 0 || height <= 0) return;

    auto entry = std::unique_ptr<CachedPage>(new (std::nothrow) CachedPage{});
    if (!entry) return;
    const uint32_t stride = lv_draw_buf_width_to_stride(width, LV_COLOR_FORMAT_RGB565);
    const size_t bytes = stride * height;
    constexpr auto caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    if (heap_caps_get_free_size(caps) < bytes + 1024U * 1024U) return;
    auto *pixels = heap_caps_aligned_alloc(32, bytes, caps);
    if (!pixels) return;
    if (lv_draw_buf_init(&entry->buffer, width, height, LV_COLOR_FORMAT_RGB565, stride, pixels, bytes) != LV_RESULT_OK) {
        heap_caps_free(pixels);
        return;
    }
    // Snapshot the same objects and font onto the actual solid desktop color.
    // The page background later draws those pixels; the original children still receive touches.
    lv_obj_set_style_bg_color(content, lv_color_hex(bg.color.color), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(content, LV_OPA_COVER, LV_PART_MAIN);
    const auto result = lv_snapshot_take_to_draw_buf(content, LV_COLOR_FORMAT_RGB565, &entry->buffer);
    lv_obj_remove_local_style_prop(content, LV_STYLE_BG_OPA, LV_PART_MAIN);
    lv_obj_remove_local_style_prop(content, LV_STYLE_BG_COLOR, LV_PART_MAIN);
    if (result != LV_RESULT_OK) {
        heap_caps_free(pixels);
        return;
    }
    entry->content = content;
    entry->wrapper = wrapper;
    lv_obj_set_style_bg_image_src(wrapper, &entry->buffer, LV_PART_MAIN);
    lv_obj_set_style_opa_layered(content, LV_OPA_TRANSP, LV_PART_MAIN);
    _cached_pages.push_back(std::move(entry));
    if (_cached_pages.size() == _mix_objs.size()) findCachedSwipeBands();
    ESP_UTILS_LOGD("Desktop page cached: %u, %u bytes", (unsigned)_next_cache_page, (unsigned)bytes);
}

void AppLauncher::findCachedSwipeBands()
{
    // A horizontal translation cannot change a row that is the same solid
    // color across every page. Derive these ranges from the actual RGB565
    // output so fonts, transparency and antialiasing are accounted for.
    const int width = _data.table.size.width, height = _data.table.size.height;
    lv_area_t viewport;
    lv_obj_get_coords(_table_obj.get(), &viewport);
    const int top = viewport.y1;
    size_t count = 0;
    for (int y = 0; y < height; ++y) {
        const auto &first = _cached_pages.front()->buffer;
        const uint16_t color = *reinterpret_cast<const uint16_t *>(first.data + y * first.header.stride);
        bool solid = true;
        for (const auto &page : _cached_pages) {
            const auto &buf = page->buffer;
            const auto *row = reinterpret_cast<const uint16_t *>(buf.data + y * buf.header.stride);
            if (!std::all_of(row, row + width, [color](uint16_t p) { return p == color; })) {
                solid = false;
                break;
            }
        }
        if (solid) continue;
        const int start = std::max(0, ((top + y) & ~7) - top);
        const int end = std::min(height - 1, ((top + y) | 7) - top);
        if (count && start <= _cached_bands[count - 1].y2 + 1) {
            _cached_bands[count - 1].y2 = end;
        } else {
            if (count == MaxSwipeBands) return; // fall back to a full viewport
            _cached_bands[count++] = {0, start, width - 1, end};
        }
    }
    _cached_band_count = count;
}

bool AppLauncher::checkPointInsideMain(lv_point_t &point) const
{
    lv_area_t area = {};

    ESP_UTILS_CHECK_FALSE_RETURN(checkInitialized(), false, "Not initialized");

    lv_obj_refr_pos(_main_obj.get());
    lv_obj_get_coords(_main_obj.get(), &area);

    return _lv_area_is_point_on(&area, &point, lv_obj_get_style_radius(_main_obj.get(), LV_PART_MAIN));
}

bool AppLauncher::calibrateData(const gui::StyleSize &screen_size, const base::Display &display, AppLauncherData &data)
{
    int parent_w = 0;
    int parent_h = 0;
    const gui::StyleSize *parent_size = nullptr;

    ESP_UTILS_LOGD("Calibrate data");

    /* Main */
    parent_size = &screen_size;
    parent_w = parent_size->width;
    parent_h = parent_size->height;
    ESP_UTILS_CHECK_FALSE_RETURN(display.calibrateCoreObjectSize(*parent_size, data.main.size), false,
                                 "Invalid main size");
    ESP_UTILS_CHECK_VALUE_RETURN(data.main.y_start, 0, parent_h - 1, false, "Invalid main y start");
    ESP_UTILS_CHECK_VALUE_RETURN(data.main.y_start + data.main.size.height, 1, parent_h, false,
                                 "Main height is out of range");

    /* Table */
    parent_size = &data.main.size;
    parent_w = parent_size->width;
    parent_h = parent_size->height;
    ESP_UTILS_CHECK_FALSE_RETURN(data.table.default_num > 0, false, "Invalid table default number");
    ESP_UTILS_CHECK_FALSE_RETURN(display.calibrateCoreObjectSize(*parent_size, data.table.size), false,
                                 "Invalid table size");

    /* Spot */
    parent_size = &data.main.size;
    parent_w = parent_size->width;
    parent_h = parent_size->height;
    // Main
    ESP_UTILS_CHECK_FALSE_RETURN(display.calibrateCoreObjectSize(*parent_size, data.indicator.main_size), false,
                                 "Invalid spot main size");
    ESP_UTILS_CHECK_VALUE_RETURN(data.indicator.main_layout_column_pad, 1, parent_w, false,
                                 "Invalid spot main layout column pad");
    ESP_UTILS_CHECK_VALUE_RETURN(data.indicator.main_layout_bottom_offset, 0, parent_h, false,
                                 "Invalid spot main layout bottom offset");
    // Icon
    parent_size = &data.indicator.main_size;
    parent_w = parent_size->width;
    parent_h = parent_size->height;
    ESP_UTILS_CHECK_FALSE_RETURN(display.calibrateCoreObjectSize(*parent_size, data.indicator.spot_inactive_size), false,
                                 "Invalid spot icon inactive size");
    ESP_UTILS_CHECK_FALSE_RETURN(display.calibrateCoreObjectSize(*parent_size, data.indicator.spot_active_size), false,
                                 "Invalid spot icon active size");

    /* Launcher Icon */
    // Main
    parent_size = &data.table.size;
    parent_w = parent_size->width;
    parent_h = parent_size->height;
    ESP_UTILS_CHECK_FALSE_RETURN(display.calibrateCoreObjectSize(*parent_size, data.icon.main.size), false,
                                 "Invalid launcher icon main size");
    ESP_UTILS_CHECK_VALUE_RETURN(data.icon.main.layout_row_pad, 1, data.icon.main.size.height, false,
                                 "Invalid launcher icon main layout row pad");
    // Image
    parent_size = &data.icon.main.size;
    parent_w = parent_size->width;
    parent_h = parent_size->height;
    ESP_UTILS_CHECK_FALSE_RETURN(display.calibrateCoreObjectSize(*parent_size, data.icon.image.default_size), false,
                                 "Invalid launcher icon image default size");
    ESP_UTILS_CHECK_FALSE_RETURN(display.calibrateCoreObjectSize(*parent_size, data.icon.image.press_size), false,
                                 "Invalid launcher icon image press size");
    // Label
    ESP_UTILS_CHECK_FALSE_RETURN(display.calibrateCoreFont(nullptr, data.icon.label.text_font), false,
                                 "Invalid label text font");

    return true;
}

bool AppLauncher::createMixObject(gui::LvObjSharedPtr &table_obj, gui::LvObjSharedPtr &indicator_obj,
                                  vector<MixObject> &mix_objs)
{
    gui::LvObjSharedPtr page_main_obj = nullptr;
    gui::LvObjSharedPtr page_obj = nullptr;
    gui::LvObjSharedPtr spot_obj = nullptr;

    ESP_UTILS_LOGD("Create mix object");
    ESP_UTILS_CHECK_NULL_RETURN(table_obj.get(), false, "Invalid table object");
    ESP_UTILS_CHECK_NULL_RETURN(indicator_obj.get(), false, "Invalid indicator object");

    page_main_obj = ESP_BROOKESIA_LV_OBJ(obj, table_obj.get());
    ESP_UTILS_CHECK_NULL_RETURN(page_main_obj, false, "Create page_main_obj failed");
    page_obj = ESP_BROOKESIA_LV_OBJ(obj, page_main_obj.get());
    ESP_UTILS_CHECK_NULL_RETURN(page_obj, false, "Create page_obj failed");
    spot_obj = ESP_BROOKESIA_LV_OBJ(obj, indicator_obj.get());
    ESP_UTILS_CHECK_NULL_RETURN(spot_obj, false, "Create spot_obj failed");

    lv_obj_add_style(page_main_obj.get(), _system_context.getDisplay().getCoreContainerStyle(), 0);
    lv_obj_add_flag(page_main_obj.get(), LV_OBJ_FLAG_EVENT_BUBBLE);

    lv_obj_center(page_obj.get());
    lv_obj_add_style(page_obj.get(), _system_context.getDisplay().getCoreContainerStyle(), 0);
    lv_obj_set_flex_flow(page_obj.get(), LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_flex_align(page_obj.get(), LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_clear_flag(page_obj.get(), LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(page_obj.get(), LV_OBJ_FLAG_EVENT_BUBBLE);

    lv_obj_add_style(spot_obj.get(), _system_context.getDisplay().getCoreContainerStyle(), 0);
    lv_obj_set_style_radius(spot_obj.get(), LV_RADIUS_CIRCLE, 0);

    mix_objs.push_back({0, page_main_obj, page_obj, spot_obj});

    return true;
}

bool AppLauncher::destoryMixObject(uint8_t index, vector <MixObject> &mix_objs)
{
    ESP_UTILS_LOGD("Destroy mix object(%d)", index);
    ESP_UTILS_CHECK_VALUE_RETURN(index, 0, (int)mix_objs.size() - 1, false, "Table page index out of range");
    ESP_UTILS_CHECK_FALSE_RETURN(checkInitialized(), false, "Not initialized");

    mix_objs.erase(mix_objs.begin() + index);

    return true;
}

bool AppLauncher::updateMixByNewData(uint8_t index, vector<MixObject> &mix_objs)
{
    ESP_UTILS_LOGD("Update mix object(%d) style", index);
    ESP_UTILS_CHECK_VALUE_RETURN(index, 0, (int)mix_objs.size() - 1, false, "Table page index out of range");

    gui::LvObjSharedPtr &page_main_obj = mix_objs[index].page_main_obj;
    gui::LvObjSharedPtr &page_obj = mix_objs[index].page_obj;
    gui::LvObjSharedPtr &spot_obj = mix_objs[index].spot_obj;

    // Table
    lv_obj_set_size(page_main_obj.get(), _data.table.size.width, _data.table.size.height);
    // lv_obj_set_size(page_obj.get(), _table_page_width, _table_page_height);
    lv_obj_set_style_pad_row(page_obj.get(), _table_page_pad_row, 0);
    lv_obj_set_style_pad_ver(page_obj.get(), _table_page_pad_row, 0);
    lv_obj_set_style_pad_column(page_obj.get(), _table_page_pad_column, 0);
    lv_obj_set_style_pad_hor(page_obj.get(), _table_page_pad_column, 0);
    lv_obj_set_size(page_obj.get(), _data.table.size.width, _data.table.size.height);
    // Indicator
    lv_obj_set_size(spot_obj.get(), _data.indicator.spot_inactive_size.width, _data.indicator.spot_inactive_size.height);
    lv_obj_set_style_bg_color(spot_obj.get(), lv_color_hex(_data.indicator.spot_active_background_color.color),
                              ESP_BROOKESIA_APP_LAUNCHER_SPOT_ACTIVE_STATE);
    lv_obj_set_style_bg_opa(spot_obj.get(), _data.indicator.spot_active_background_color.opacity,
                            ESP_BROOKESIA_APP_LAUNCHER_SPOT_ACTIVE_STATE);
    lv_obj_set_style_bg_color(spot_obj.get(), lv_color_hex(_data.indicator.spot_inactive_background_color.color),
                              ESP_BROOKESIA_APP_LAUNCHER_SPOT_INACTIVE_STATE);
    lv_obj_set_style_bg_opa(spot_obj.get(), _data.indicator.spot_inactive_background_color.opacity,
                            ESP_BROOKESIA_APP_LAUNCHER_SPOT_INACTIVE_STATE);

    return true;
}

bool AppLauncher::togglePageIconClickable(uint8_t page_index, bool clickable)
{
    ESP_UTILS_LOGD("Toggle page(%d) icon %s", page_index, clickable ? "clickable" : "unclickable");
    ESP_UTILS_CHECK_VALUE_RETURN(page_index, 0, (int)_mix_objs.size() - 1, false, "Table page index out of range");

    for (auto &icon : _id_mix_icon_map) {
        if (icon.second.current_page_index == page_index) {
            ESP_UTILS_CHECK_FALSE_RETURN(
                icon.second.icon->toggleClickable(clickable), false, "Toggle icon clickable failed"
            );
        }
    }

    return true;
}

bool AppLauncher::toggleCurrentPageIconClickable(bool clickable)
{
    ESP_UTILS_CHECK_FALSE_RETURN(checkInitialized(), false, "Not initialized");
    ESP_UTILS_LOGD("Toggle current page icon %s", clickable ? "clickable" : "unclickable");

    return togglePageIconClickable(_table_current_page_index, clickable);
}

bool AppLauncher::checkTableFull(uint8_t page_index) const
{
    ESP_UTILS_CHECK_FALSE_RETURN(checkInitialized(), false, "Not initialized");
    ESP_UTILS_CHECK_VALUE_RETURN(page_index, 0, (int)_mix_objs.size() - 1, false, "Table index out of range");

    return (_mix_objs[page_index].page_icon_count >= _table_page_icon_count_max);
}

bool AppLauncher::updateActiveSpot(void)
{
    ESP_UTILS_LOGD("Update active spot");
    ESP_UTILS_CHECK_FALSE_RETURN(checkInitialized(), false, "Not initialized");

    for (size_t i = 0; i < _mix_objs.size(); i++) {
        if ((int)i == _table_current_page_index) {
            lv_obj_add_state(_mix_objs[i].spot_obj.get(), ESP_BROOKESIA_APP_LAUNCHER_SPOT_ACTIVE_STATE);
            lv_obj_set_size(_mix_objs[i].spot_obj.get(), _data.indicator.spot_active_size.width,
                            _data.indicator.spot_active_size.height);
        } else {
            lv_obj_clear_state(_mix_objs[i].spot_obj.get(), ESP_BROOKESIA_APP_LAUNCHER_SPOT_ACTIVE_STATE);
            lv_obj_set_size(_mix_objs[i].spot_obj.get(), _data.indicator.spot_inactive_size.width,
                            _data.indicator.spot_inactive_size.height);
        }
    }

    return true;
}

bool AppLauncher::updateByNewData(void)
{
    resetPageCache();
    uint8_t app_num_hor = 0;
    uint8_t app_num_ver = 0;
    uint8_t new_table_num = 0;
    uint8_t old_table_num = 0;
    uint8_t new_table_icon_count_max = 0;
    uint8_t old_table_icon_count_max = 0;

    ESP_UTILS_LOGD("Update(0x%p)", this);
    ESP_UTILS_CHECK_FALSE_RETURN(checkInitialized(), false, "Not initialized");

    // Calculate the max amount of app's icons in column and row.
    app_num_hor = _data.table.size.width / _data.icon.main.size.width;
    app_num_ver = _data.table.size.height / _data.icon.main.size.height;
    ESP_UTILS_CHECK_FALSE_RETURN(app_num_hor > 0 && app_num_ver > 0, false, "Invalid app number");
    new_table_icon_count_max = app_num_hor * app_num_ver;
    new_table_num = max((int)_data.table.default_num, (int)(_id_mix_icon_map.size() + new_table_icon_count_max - 1) /
                        new_table_icon_count_max);
    old_table_num = _mix_objs.size();
    old_table_icon_count_max = _table_page_icon_count_max;

    // Save the new table pad size and icon count max
    _table_page_pad_column = (_data.table.size.width - app_num_hor * _data.icon.main.size.width) / (app_num_hor + 1);
    _table_page_pad_row = (_data.table.size.height - app_num_ver * _data.icon.main.size.height) / (app_num_ver + 1);
    _table_page_icon_count_max = new_table_icon_count_max;

    // Check if the table number is changed
    if (old_table_num > new_table_num) {
        ESP_UTILS_LOGW("The table number is too large, change: %d->%d", old_table_num, new_table_num);
        for (auto &id_icon : _id_mix_icon_map) {
            // Check if the icons need to be moved to the new tables
            if (id_icon.second.current_page_index >= new_table_num) {
                // Process the icons which table index is out of range
                for (int i = 0; i < new_table_num; i++) {
                    if (!checkTableFull(i)) {
                        ESP_UTILS_LOGD("Change icon(%d) table: %d->%d", id_icon.first, id_icon.second.current_page_index, i);
                        ESP_UTILS_CHECK_FALSE_RETURN(changeIconTable(id_icon.first, i), false, "Change icon table failed");
                        id_icon.second.current_page_index = i;
                        break;
                    }
                }
                ESP_UTILS_CHECK_FALSE_RETURN(id_icon.second.current_page_index < new_table_num, false,
                                             "Change icon table failed");
                continue;
            }
        }
        // If the new table number is less than the old table number, remove the old tables
        for (int i = new_table_num; i < old_table_num; i++) {
            ESP_UTILS_CHECK_FALSE_RETURN(destoryMixObject(i, _mix_objs), false, "Destroy mix object(%d) failed", i);
        }
    } else if (old_table_num < new_table_num) {
        ESP_UTILS_LOGW("The table number is insufficient, change: %d->%d", old_table_num, new_table_num);
        // If the new table number is greater than the old table number, add the new tables
        for (int i = old_table_num; i < new_table_num; i++) {
            ESP_UTILS_CHECK_FALSE_RETURN(createMixObject(_table_obj, _indicator_obj, _mix_objs), false,
                                         "Create mix object failed");
        }
    }
    // Check if the icon table is full
    if (old_table_icon_count_max > new_table_icon_count_max) {
        for (auto it = _id_mix_icon_map.rbegin(); it != _id_mix_icon_map.rend(); it++) {
            // Check if the icons need to be moved to the new tables
            if (_mix_objs[it->second.current_page_index].page_icon_count > new_table_icon_count_max) {
                // Move the redundant icons to other tables
                for (int i = 0; i < new_table_num; i++) {
                    if (!checkTableFull(i)) {
                        ESP_UTILS_LOGD("Change icon(%d) table: %d->%d", it->first, it->second.current_page_index, i);
                        ESP_UTILS_CHECK_FALSE_RETURN(changeIconTable(it->first, i), false, "Change icon table failed");
                        it->second.current_page_index = i;
                        break;
                    }
                    ESP_UTILS_CHECK_FALSE_RETURN(i < new_table_num - 1, false, "All tables are full");
                }
            }
        }
    }

    /* Update object style */
    // Main
    lv_obj_set_size(_main_obj.get(), _data.main.size.width, _data.main.size.height);
    lv_obj_align(_main_obj.get(), LV_ALIGN_TOP_MID, 0, _data.main.y_start);
    // Table
    lv_obj_set_size(_table_obj.get(), _data.table.size.width, _data.table.size.height);
    // Indicator
    lv_obj_set_size(_indicator_obj.get(), _data.indicator.main_size.width, _data.indicator.main_size.height);
    lv_obj_set_style_pad_column(_indicator_obj.get(), _data.indicator.main_layout_column_pad, 0);
    lv_obj_align(_indicator_obj.get(), LV_ALIGN_BOTTOM_MID, 0, -_data.indicator.main_layout_bottom_offset);
    // Mix
    for (size_t i = 0; i < _mix_objs.size(); i++) {
        ESP_UTILS_CHECK_FALSE_RETURN(updateMixByNewData(i, _mix_objs), false, "Update mix object(%d) style failed",
                                     (int)i);
    }
    ESP_UTILS_CHECK_FALSE_RETURN(updateActiveSpot(), false, "Update active spot failed");
    // Icon
    for (auto &id_icon : _id_mix_icon_map) {
        // Process the icons which current table index is not equal to target table index
        if (id_icon.second.target_page_index != id_icon.second.current_page_index) {
            ESP_UTILS_LOGD("Try to change icon(%d) table: %d->%d", id_icon.first, id_icon.second.current_page_index,
                           id_icon.second.target_page_index);
            if (!checkTableFull(id_icon.second.target_page_index)) {
                ESP_UTILS_CHECK_FALSE_RETURN(changeIconTable(id_icon.first, id_icon.second.target_page_index), false,
                                             "Change icon table failed");
                id_icon.second.current_page_index = id_icon.second.target_page_index;
                ESP_UTILS_LOGD("Change success");
                goto next;
            } else {
                ESP_UTILS_LOGD("Change icon table failed, table is full");
            }
        }
next:
        ESP_UTILS_CHECK_FALSE_RETURN(id_icon.second.icon->updateByNewData(), false, "Update icon style failed");
    }

    return true;
}

void AppLauncher::onDataUpdateEventCallback(lv_event_t *event)
{
    AppLauncher *app_launcher = nullptr;

    ESP_UTILS_LOGD("Data update event callback");
    ESP_UTILS_CHECK_NULL_EXIT(event, "Invalid event object");

    app_launcher = (AppLauncher *)lv_event_get_user_data(event);
    ESP_UTILS_CHECK_NULL_EXIT(app_launcher, "Invalid app launcher object");

    ESP_UTILS_CHECK_FALSE_EXIT(app_launcher->updateByNewData(), "Update object style failed");
}

void AppLauncher::onPageTouchEventCallback(lv_event_t *event)
{
    AppLauncher *app_launcher = nullptr;

    ESP_UTILS_CHECK_NULL_EXIT(event, "Invalid event object");

    app_launcher = (AppLauncher *)lv_event_get_user_data(event);
    ESP_UTILS_CHECK_NULL_EXIT(app_launcher, "Invalid app launcher object");

    ESP_UTILS_LOGD("On page touch event callback");

    // Reset the clickable of the current page icon
    ESP_UTILS_CHECK_FALSE_EXIT(
        app_launcher->toggleCurrentPageIconClickable(true), "Toggle current page icon clickable failed"
    );
}

} // namespace esp_brookesia::systems::phone
