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

namespace {
constexpr int HomeWidth = 480;
constexpr int HomeTop = 16;
constexpr int HomeGridHeight = 320;
constexpr int HomeFooterHeight = 96;
constexpr int MarkerPitch = 19;
constexpr int MarkerCenterY = 36;
alignas(16) const uint16_t homeWallpaper[] = {
#include "hosino_aurora.inc"
};
static_assert(sizeof(homeWallpaper) == 2 * HomeWidth * 480);
// The status bar and its lower margin already present rows 0..63.
constexpr auto *auroraPixels = homeWallpaper + (48 + HomeTop) * HomeWidth;
static_assert(48 + HomeTop + HomeGridHeight + HomeFooterHeight == 480);

// Status, grid and footer use one stationary RGB565 asset in flash.
lv_image_dsc_t auroraImage(int y, int height)
{
    lv_image_dsc_t image{};
    image.header.magic = LV_IMAGE_HEADER_MAGIC;
    image.header.cf = LV_COLOR_FORMAT_RGB565;
    image.header.w = HomeWidth;
    image.header.h = height;
    image.header.stride = HomeWidth * sizeof(uint16_t);
    image.data_size = image.header.stride * height;
    image.data = reinterpret_cast<const uint8_t *>(auroraPixels + y * HomeWidth);
    return image;
}
const auto auroraGrid = auroraImage(0, HomeGridHeight);
const auto auroraFooter = auroraImage(HomeGridHeight, HomeFooterHeight);

bool usesAurora(const AppLauncherData &data)
{
    return data.flags.enable_swipe_preview && data.main.y_start == 48 &&
           data.main.size.width == HomeWidth && data.table.size.width == HomeWidth &&
           data.main.size.height == HomeTop + HomeGridHeight + HomeFooterHeight;
}

bool fixedWallpaper(const AppLauncherData &data)
{
    return usesAurora(data);
}
} // namespace

extern "C" const uint16_t *hosino_home_wallpaper_pixels(void)
{
    return homeWallpaper;
}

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

static bool isPlainSwipeContainer(const lv_obj_t *obj, const lv_image_dsc_t *background = nullptr)
{
    return hasPlainSwipeGeometry(obj) && lv_obj_get_ext_draw_size(obj) == 0 &&
           lv_obj_get_style_bg_opa(obj, LV_PART_MAIN) == LV_OPA_TRANSP &&
           lv_obj_get_style_bg_image_src(obj, LV_PART_MAIN) == background &&
           lv_obj_get_style_border_width(obj, LV_PART_MAIN) == 0;
}

// A strip straddling two pages fails LVGL's per-object cover test. The
// launcher, however, knows that its contiguous RGB565 tiles cover the strip.
// Check the actual visible rectangles (also during cache warm-up) before
// bypassing the default transparent-container verdict. A gap, transform,
// fade, extra listener or unexpected source retains normal LVGL rendering.
static bool opaqueGridTile(const lv_obj_t *obj)
{
    return !lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN) &&
           lv_obj_get_layer_type(obj) == LV_LAYER_TYPE_NONE &&
           lv_obj_get_style_opa(obj, LV_PART_MAIN) == LV_OPA_COVER &&
           !lv_obj_get_style_clip_corner(obj, LV_PART_MAIN);
}

void AppLauncher::checkGridCover(lv_event_t *event)
{
    auto *launcher = static_cast<AppLauncher *>(lv_event_get_user_data(event));
    auto *table = static_cast<lv_obj_t *>(lv_event_get_current_target(event));
    const auto *area = lv_event_get_cover_area(event);
    if (!area || !usesAurora(launcher->_data) || lv_obj_get_event_count(table) != 1 ||
            lv_obj_get_style_clip_corner(table, LV_PART_MAIN)) return;
    if (fixedWallpaper(launcher->_data)) {
        // No page is opaque. Only the viewport's native, unscaled RGB565
        // backing can cover a strip. Preserve normal LVGL checks on a fade,
        // missing image, transformed widget or unexpected size.
        lv_area_t rect;
        lv_obj_get_coords(table, &rect);
        if (opaqueGridTile(table) && isPlainSwipeContainer(table, &auroraGrid) &&
                lv_obj_get_style_bg_image_opa(table, LV_PART_MAIN) == LV_OPA_COVER &&
                lv_obj_get_style_radius(table, LV_PART_MAIN) == 0 &&
                lv_area_get_width(&rect) == HomeWidth && lv_area_get_height(&rect) == HomeGridHeight &&
                rect.x1 <= area->x1 && rect.x2 >= area->x2 && rect.y1 <= area->y1 && rect.y2 >= area->y2)
            lv_event_stop_processing(event);
        return;
    }
    int needed = area->x1;
    for (const auto &page : launcher->_mix_objs) {
        auto *wrapper = page.page_main_obj.get();
        lv_area_t rect;
        lv_obj_get_coords(wrapper, &rect);
        if (rect.x2 < needed) continue;
        if (rect.x1 > needed || rect.y1 > area->y1 || rect.y2 < area->y2 ||
                lv_area_get_width(&rect) != HomeWidth || lv_area_get_height(&rect) != HomeGridHeight ||
                !opaqueGridTile(wrapper)) return;
        auto *paint = wrapper;
        const auto *image = lv_obj_get_style_bg_image_src(wrapper, LV_PART_MAIN);
        if (image) {
            const auto &cache = launcher->_cached_pages;
            if (std::none_of(cache.begin(), cache.end(), [=](const auto &entry) {
                    return entry->wrapper == wrapper && image == &entry->buffer;
                })) return;
        } else {
            paint = page.page_obj.get();
            lv_area_t inner;
            lv_obj_get_coords(paint, &inner);
            if (inner.x1 != rect.x1 || inner.x2 != rect.x2 || inner.y1 != rect.y1 || inner.y2 != rect.y2 ||
                    !opaqueGridTile(paint) || lv_obj_get_style_bg_image_src(paint, LV_PART_MAIN) != &auroraGrid)
                return;
        }
        if (lv_obj_get_style_bg_image_opa(paint, LV_PART_MAIN) != LV_OPA_COVER) return;
        needed = rect.x2 + 1;
        if (needed > area->x2) {
            // COVER_CHECK starts with COVER. Only skip this widget's default
            // check; the normal draw code, clipping and system layers remain.
            lv_event_stop_processing(event);
            return;
        }
    }
}

bool AppLauncher::hasOnlyGridListener(lv_obj_t *table)
{
    const auto count = lv_obj_get_event_count(table);
    return !count || (count == 1 && lv_event_dsc_get_cb(lv_obj_get_event_dsc(table, 0)) == checkGridCover);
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
    lv_obj_add_event_cb(indicator_obj.get(), drawPageMarker, LV_EVENT_DRAW_POST, this);
    // Event
    ESP_UTILS_CHECK_FALSE_RETURN(_system_context.registerDateUpdateEventCallback(onDataUpdateEventCallback, this), false,
                                 "Register data update event callback failed");

    /* Save objects */
    _main_obj = main_obj;
    _table_obj = table_obj;
    _indicator_obj = indicator_obj;
    _mix_objs = mix_objs;

    if (usesAurora(_data)) {
        // This non-interactive strip belongs to the desktop screen, below
        // the global status layer. The launcher's own hit box still starts
        // at y=48, so notification and control centre gestures are unchanged.
        _wallpaper_top = ESP_BROOKESIA_LV_OBJ(obj, parent);
        ESP_UTILS_CHECK_NULL_GOTO(_wallpaper_top, err, "Create wallpaper top failed");
        auto *top = _wallpaper_top.get();
        lv_obj_remove_style_all(top);
        lv_obj_remove_flag(top, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_size(top, HomeWidth, 48 + HomeTop);
        lv_obj_align(top, LV_ALIGN_TOP_MID, 0, 0);
        lv_obj_add_event_cb(top, drawWallpaperTop, LV_EVENT_DRAW_MAIN, this);
    }
    /* Update */
    ESP_UTILS_CHECK_FALSE_GOTO(updateByNewData(), err, "Update failed");

    /* Other operations */
    ESP_UTILS_CHECK_FALSE_RETURN(scrollToPage(0), false, "Change to default screen failed");
    ESP_UTILS_CHECK_FALSE_RETURN(updateActiveSpot(), false, "Update active spot failed");

    if (hasSwipePreview()) {
        auto *display = lv_obj_get_display(table_obj.get());
        lv_obj_add_event_cb(table_obj.get(), checkGridCover,
                            static_cast<lv_event_code_t>(LV_EVENT_COVER_CHECK | LV_EVENT_PREPROCESS), this);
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
    if (_restore_parent_clip) {
        if (auto *parent = lv_obj_get_parent(_main_obj.get()))
            lv_obj_set_style_clip_corner(parent, true, LV_PART_MAIN);
        _restore_parent_clip = false;
    }
    _wallpaper_top.reset();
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
    const bool stationary = fixedWallpaper(_data);
    const int width = lv_area_get_width(&viewport);
    const int height = lv_area_get_height(&viewport);
    if (!display || !lv_obj_is_visible(table) || !lv_display_is_invalidation_enabled(display) ||
            lv_display_get_rotation(display) != LV_DISPLAY_ROTATION_0 ||
            width != _data.table.size.width || height != _data.table.size.height || width <= 0 || height <= 0 ||
            viewport.x1 < 0 || viewport.y1 < 0 || viewport.x2 >= lv_display_get_horizontal_resolution(display) ||
            viewport.y2 >= lv_display_get_vertical_resolution(display) ||
            (viewport.x1 & 1) || (viewport.y1 & 1) || !(viewport.x2 & 1) || !(viewport.y2 & 1) ||
            lv_obj_get_scrollbar_mode(table) != LV_SCROLLBAR_MODE_OFF || !hasOnlyGridListener(table) ||
            lv_obj_has_flag_any(table, LV_OBJ_FLAG_EVENT_BUBBLE | LV_OBJ_FLAG_OVERFLOW_VISIBLE) ||
            !isPlainSwipeContainer(table, stationary ? &auroraGrid : nullptr) ||
            lv_obj_get_child_count(table) != _mix_objs.size()) return false;

    for (auto *obj = lv_obj_get_parent(table); obj; obj = lv_obj_get_parent(obj)) {
        if (!hasPlainSwipeGeometry(obj)) return false;
    }
    const bool aurora = usesAurora(_data);
    if (aurora && !stationary) {
        // The generator guarantees 24 constant-color rows at either edge.
        // Union that changing background with the actual icon bounds below.
        bands[count++] = {viewport.x1, viewport.y1 + 24, viewport.x2, viewport.y2 - 24};
    }
    size_t icons = 0;
    for (const auto &page : _mix_objs) {
        auto *wrapper = page.page_main_obj.get();
        auto *content = page.page_obj.get();
        // Some pages can already be cached while the remaining snapshots
        // are deferred or PSRAM is too low. They have identical row bounds.
        const auto *cached = lv_obj_get_style_bg_image_src(wrapper, LV_PART_MAIN);
        if (cached && (stationary || !aurora || std::none_of(_cached_pages.begin(), _cached_pages.end(),
                [=](const auto &p) { return p->wrapper == wrapper && cached == &p->buffer; }))) return false;
        if (!isPlainSwipeContainer(wrapper, static_cast<const lv_image_dsc_t *>(cached)) ||
                !isPlainSwipeContainer(content, aurora && !stationary ? &auroraGrid : nullptr) ||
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
        if (!isPlainSwipeContainer(cell) || !isPlainSwipeContainer(frame) ||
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
        updatePageMarker(lv_obj_get_scroll_x(table));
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
    const bool stationary = fixedWallpaper(_data);
    if ((stationary && _cached_band_count) ||
            (!_cached_pages.empty() && _cached_pages.size() == _mix_objs.size())) {
        count = _cached_band_count;
        sparse = count && lv_display_is_invalidation_enabled(display) && hasOnlyGridListener(table) &&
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
        if (sparse && stationary) {
            // Geometry changes, app registration and leaving the desktop all
            // call resetPageCache(). Cache just the row bounds in between.
            for (size_t i = 0; i < count; ++i)
                _cached_bands[i] = {0, bands[i].y1 - viewport.y1, HomeWidth - 1, bands[i].y2 - viewport.y1};
            _cached_band_count = count;
        }
    }
    const int start = lv_obj_get_scroll_x(table);
    if (sparse) lv_display_enable_invalidation(display, false);
    lv_obj_scroll_to_x(table, x, LV_ANIM_OFF);
    if (sparse) lv_display_enable_invalidation(display, true);
    const int end = lv_obj_get_scroll_x(table);
    if (end == start) return;
    updatePageMarker(end);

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
            if (!usesAurora(_data)) updateActiveSpot();
        }
        _swipe_start_x = current_x;
        _swipe_draw_tick = lv_tick_get() - SWIPE_FRAME_MS;
        _swipe_sample_tick = lv_tick_get();
        _swipe_velocity = 0;
        _swipe_sample_x = _swipe_start_x - displacement;
    }

    const int first_x = std::max(_table_current_page_index - 1, 0) * width;
    const int last_x = std::min(_table_current_page_index + 1, last_page) * width;
    const int next_x = std::clamp(_swipe_start_x - displacement, first_x, last_x);
    const uint32_t elapsed = lv_tick_elaps(_swipe_sample_tick);
    // The release sample often repeats the last contact point. Keep the
    // measured speed for one input interval, but discard it after a hold.
    const int delta = next_x - _swipe_sample_x;
    if (elapsed >= 5 && (delta != 0 || elapsed >= 32)) {
        // Estimate velocity from touch samples, independent of the LCD cadence.
        // A held finger or a long pause should release without stale momentum.
        const int velocity = elapsed > 72 ? 0 : std::clamp(delta * 1000 / int(elapsed), -4500, 4500);
        // Reversals must not inherit the preceding flick's momentum.
        if (!velocity || !_swipe_velocity || (velocity > 0) != (_swipe_velocity > 0))
            _swipe_velocity = velocity;
        else
            _swipe_velocity = (_swipe_velocity + velocity) / 2;
        _swipe_sample_tick = lv_tick_get();
        _swipe_sample_x = next_x;
    }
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
        const int distance = LV_ABS(target - start);
        const int speed = std::max(0, (target > start) ? _swipe_velocity : -_swipe_velocity);
        // A nearly complete drag should not spend an extra quarter second
        // traversing its last few pixels. Keep long flicks legible.
        const int duration = std::clamp(92 + distance * 2 / 5 - speed / 52, 76, 242);
        lv_anim_set_duration(&animation, duration);
        lv_anim_set_exec_cb(&animation, onSwipeSettleFrame);
        lv_anim_set_completed_cb(&animation, onSwipeSettleComplete);
        if (_data.flags.enable_fast_swipe) {
            // Match a flick's initial speed and settle with zero velocity.
            // A bounded Hermite slope keeps every sample inside this page pair.
            _settle_slope = std::clamp(speed * duration * 1024 / (distance * 1000), 900, 2950);
            lv_anim_set_path_cb(&animation, [](const lv_anim_t *a) -> int32_t {
                if (a->act_time >= a->duration) return a->end_value;
                if (a->act_time <= 0) return a->start_value;
                const int slope = static_cast<AppLauncher *>(a->var)->_settle_slope;
                const int t = a->act_time * 1024 / a->duration;
                const int v = 1024 - t;
                const int progress = (t * (t * (1024 + 2 * v) + (slope * v / 1024) * v) + 524288) >> 20;
                return a->start_value + (a->end_value - a->start_value) * progress / 1024;
            });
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
        // Aurora's moving marker follows the actual scroll position already.
        // Updating all spots here would dirty the entire 480 x 96 footer.
        if (!usesAurora(_data) && !updateActiveSpot()) return false;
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
    // An RGB565 page snapshot would bake the photo into moving icons.
    // Render their native RGB565A8 sprites over the fixed image instead.
    if (fixedWallpaper(_data)) return;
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
    // On return from an app, cache the visible page first, then its nearest
    // neighbours. A low-memory desktop still accelerates the next gesture.
    size_t chosen = _mix_objs.size();
    int best = std::numeric_limits<int>::max();
    for (size_t i = 0; i < _mix_objs.size(); ++i) {
        const int distance = std::abs(static_cast<int>(i) - _table_current_page_index);
        if (distance >= best) continue;
        auto *candidate = _mix_objs[i].page_main_obj.get();
        if (std::any_of(_cached_pages.begin(), _cached_pages.end(),
                        [=](const auto &entry) { return entry->wrapper == candidate; })) continue;
        best = distance;
        chosen = i;
    }
    ++_next_cache_page;
    if (chosen == _mix_objs.size()) return;
    const auto &page = _mix_objs[chosen];
    const bool aurora = usesAurora(_data);
    auto *wrapper = page.page_main_obj.get();
    auto *content = page.page_obj.get();
    lv_obj_update_layout(content);
    lv_area_t inner, outer;
    lv_obj_get_coords(content, &inner);
    lv_obj_get_coords(wrapper, &outer);
    if (inner.x1 != outer.x1 || inner.y1 != outer.y1 || inner.x2 != outer.x2 || inner.y2 != outer.y2 ||
            !isPlainSwipeContainer(content, aurora ? &auroraGrid : nullptr) ||
            !isPlainSwipeContainer(wrapper)) return;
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
    // The wallpaper already covers the entire page. Legacy pages need a solid
    // backing before snapshotting. In either case the original objects keep hit testing.
    if (!aurora) {
        lv_obj_set_style_bg_color(content, lv_color_hex(bg.color.color), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(content, LV_OPA_COVER, LV_PART_MAIN);
    }
    const auto result = lv_snapshot_take_to_draw_buf(content, LV_COLOR_FORMAT_RGB565, &entry->buffer);
    if (!aurora) {
        lv_obj_remove_local_style_prop(content, LV_STYLE_BG_OPA, LV_PART_MAIN);
        lv_obj_remove_local_style_prop(content, LV_STYLE_BG_COLOR, LV_PART_MAIN);
    }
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
    if (usesAurora(data)) {
        data.table.size = gui::StyleSize::RECT(HomeWidth, HomeGridHeight);
        data.icon.main.layout_row_pad = 3;
        data.icon.image.default_size = gui::StyleSize::SQUARE(96);
    }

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
    if (usesAurora(_data)) {
        if (fixedWallpaper(_data))
            lv_obj_remove_local_style_prop(page_obj.get(), LV_STYLE_BG_IMAGE_SRC, LV_PART_MAIN);
        else
            lv_obj_set_style_bg_image_src(page_obj.get(), &auroraGrid, LV_PART_MAIN);
        lv_obj_add_flag(spot_obj.get(), LV_OBJ_FLAG_HIDDEN);
        return true;
    }
    lv_obj_remove_local_style_prop(page_obj.get(), LV_STYLE_BG_IMAGE_SRC, LV_PART_MAIN);
    lv_obj_clear_flag(spot_obj.get(), LV_OBJ_FLAG_HIDDEN);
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

void AppLauncher::updatePageMarker(int scroll_x)
{
    if (!usesAurora(_data) || !_indicator_obj || _mix_objs.empty()) return;
    const int offset = (scroll_x * MarkerPitch + HomeWidth / 2) / HomeWidth;
    if (_marker_offset == offset) return;
    const int previous = _marker_offset;
    _marker_offset = offset;
    // Only the thumb moves. Keep the much wider footer out of the dirty areas.
    lv_area_t area;
    lv_obj_get_coords(_indicator_obj.get(), &area);
    const int first = area.x1 + HomeWidth / 2 - (int(_mix_objs.size()) - 1) * MarkerPitch / 2;
    area.x1 = (first + std::min(previous, offset) - 10) & ~7;
    area.x2 = (first + std::max(previous, offset) + 9) | 7;
    area.y1 += MarkerCenterY - 4;
    area.y2 = area.y1 + 7;
    lv_obj_invalidate_area(_indicator_obj.get(), &area);
}

void AppLauncher::drawWallpaperTop(lv_event_t *event)
{
    auto *launcher = static_cast<AppLauncher *>(lv_event_get_user_data(event));
    if (!launcher->_wallpaper_top || !launcher->_table_obj) return;
    static const lv_image_dsc_t header = [] {
        auto d = auroraImage(0, 48 + HomeTop);
        d.data = reinterpret_cast<const uint8_t *>(hosino_home_wallpaper_pixels());
        return d;
    }();
    lv_area_t bounds;
    lv_obj_get_coords(launcher->_wallpaper_top.get(), &bounds);
    auto *layer = lv_event_get_layer(event);
    lv_draw_image_dsc_t image;
    lv_draw_image_dsc_init(&image);
    image.src = &header;
    lv_draw_image(layer, &image, &bounds);
    // Fade to the unmodified grid before row 64.
    lv_draw_rect_dsc_t shade;
    lv_draw_rect_dsc_init(&shade);
    shade.bg_color = lv_color_hex(0x050917);
    shade.bg_grad.dir = LV_GRAD_DIR_VER;
    shade.bg_grad.stops_count = 2;
    shade.bg_grad.stops[0].color = shade.bg_grad.stops[1].color = shade.bg_color;
    shade.bg_grad.stops[0].frac = 128;
    shade.bg_grad.stops[0].opa = 132;
    shade.bg_grad.stops[1].frac = 255;
    shade.bg_grad.stops[1].opa = 0;
    lv_draw_rect(layer, &shade, &bounds);
}

void AppLauncher::drawPageMarker(lv_event_t *event)
{
    auto *launcher = static_cast<AppLauncher *>(lv_event_get_user_data(event));
    if (!usesAurora(launcher->_data)) return;
    lv_area_t bounds;
    lv_obj_get_coords(launcher->_indicator_obj.get(), &bounds);
    auto *layer = lv_event_get_layer(event);
    if (launcher->_mix_objs.size() < 2) return;
    const int middle = bounds.x1 + HomeWidth / 2;
    const int y = bounds.y1 + MarkerCenterY;
    const int count = int(launcher->_mix_objs.size());
    const int first = middle - (count - 1) * MarkerPitch / 2;
    lv_draw_rect_dsc_t paint;
    lv_draw_rect_dsc_init(&paint);
    paint.radius = LV_RADIUS_CIRCLE;
    auto capsule = [&](int cx, int width, int height, uint32_t color, lv_opa_t opacity) {
        lv_area_t area{cx - width / 2, y - height / 2, cx + width / 2 - 1, y + height / 2 - 1};
        paint.bg_color = lv_color_hex(color);
        paint.bg_opa = opacity;
        lv_draw_rect(layer, &paint, &area);
    };
    capsule(middle, (count - 1) * MarkerPitch + 40, 28, 0x070E25, LV_OPA_50);
    for (int i = 0; i < count; ++i) {
        capsule(first + i * MarkerPitch, 6, 6, 0xE0E9FF, LV_OPA_50);
    }
    capsule(first + launcher->_marker_offset, 18, 8, 0xFFFFFF, LV_OPA_COVER);
}

bool AppLauncher::updateActiveSpot(void)
{
    ESP_UTILS_LOGD("Update active spot");
    ESP_UTILS_CHECK_FALSE_RETURN(checkInitialized(), false, "Not initialized");

    if (usesAurora(_data)) {
        updatePageMarker(lv_obj_get_scroll_x(_table_obj.get()));
        lv_obj_invalidate(_indicator_obj.get());
        return true;
    }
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
    // An always-on clip-corner flag blocks LVGL's opaque cover search
    // before reaching the table, even with a zero radius. Keep real rounded
    // clipping and every non-desktop layer unmodified.
    auto *parent = lv_obj_get_parent(_main_obj.get());
    if (parent && usesAurora(_data) && lv_obj_get_style_radius(parent, LV_PART_MAIN) == 0) {
        if (lv_obj_get_style_clip_corner(parent, LV_PART_MAIN)) {
            lv_obj_set_style_clip_corner(parent, false, LV_PART_MAIN);
            _restore_parent_clip = true;
        }
    } else if (_restore_parent_clip && parent) {
        lv_obj_set_style_clip_corner(parent, true, LV_PART_MAIN);
        _restore_parent_clip = false;
    }

    // Main
    lv_obj_set_size(_main_obj.get(), _data.main.size.width, _data.main.size.height);
    lv_obj_align(_main_obj.get(), LV_ALIGN_TOP_MID, 0, _data.main.y_start);
    // Table
    lv_obj_set_size(_table_obj.get(), _data.table.size.width, _data.table.size.height);
    // Indicator
    if (usesAurora(_data)) {
        lv_obj_set_style_bg_color(_main_obj.get(), lv_color_hex(0x0A1127), 0);
        lv_obj_set_style_bg_opa(_main_obj.get(), LV_OPA_COVER, 0);
        lv_obj_align(_table_obj.get(), LV_ALIGN_TOP_MID, 0, HomeTop);
        lv_obj_set_size(_indicator_obj.get(), HomeWidth, HomeFooterHeight);
        lv_obj_align(_indicator_obj.get(), LV_ALIGN_BOTTOM_MID, 0, 0);
        if (fixedWallpaper(_data))
            lv_obj_set_style_bg_image_src(_table_obj.get(), &auroraGrid, LV_PART_MAIN);
        lv_obj_set_style_bg_image_src(_indicator_obj.get(), &auroraFooter, 0);
        lv_obj_clear_flag(_indicator_obj.get(), LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    } else {
        lv_obj_remove_local_style_prop(_main_obj.get(), LV_STYLE_BG_COLOR, 0);
        lv_obj_remove_local_style_prop(_main_obj.get(), LV_STYLE_BG_OPA, 0);
        lv_obj_remove_local_style_prop(_table_obj.get(), LV_STYLE_BG_IMAGE_SRC, LV_PART_MAIN);
        lv_obj_remove_local_style_prop(_indicator_obj.get(), LV_STYLE_BG_IMAGE_SRC, 0);
        lv_obj_align(_table_obj.get(), LV_ALIGN_TOP_MID, 0, 0);
        lv_obj_set_size(_indicator_obj.get(), _data.indicator.main_size.width, _data.indicator.main_size.height);
        lv_obj_set_style_pad_column(_indicator_obj.get(), _data.indicator.main_layout_column_pad, 0);
        lv_obj_align(_indicator_obj.get(), LV_ALIGN_BOTTOM_MID, 0, -_data.indicator.main_layout_bottom_offset);
    }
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
