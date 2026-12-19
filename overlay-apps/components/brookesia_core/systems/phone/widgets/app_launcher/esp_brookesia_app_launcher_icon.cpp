/*
 * SPDX-FileCopyrightText: 2024-2025 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "esp_brookesia_systems_internal.h"
#if !ESP_BROOKESIA_PHONE_APP_LAUNCHER_ENABLE_DEBUG_LOG
#   define ESP_BROOKESIA_UTILS_DISABLE_DEBUG_LOG
#endif
#include "phone/private/esp_brookesia_phone_utils.hpp"
#include "esp_brookesia_app_launcher.hpp"
#include "esp_brookesia_app_launcher_icon.hpp"
#include <cstring>

using namespace std;
using namespace esp_brookesia::gui;

namespace {

// Each icon is already at desktop size. LVGL can blend the RGB565 pixels and
// adjacent A8 plane directly from flash, including the antialiased shadow.
struct HomeArtwork {
    const char *name;
    lv_image_dsc_t image;
};

template<size_t Size>
constexpr lv_image_dsc_t descriptor(const uint8_t (&pixels)[Size])
{
    constexpr int side = 96;
    static_assert(Size == side * side * 3);
    lv_image_dsc_t image{};
    image.header.magic = LV_IMAGE_HEADER_MAGIC;
    image.header.cf = LV_COLOR_FORMAT_RGB565A8;
    image.header.w = side;
    image.header.h = side;
    image.header.stride = side * 2;
    image.data_size = Size;
    image.data = pixels;
    return image;
}

#include "hosino_home_icons.inc"
static_assert(sizeof(art) / sizeof(*art) == 26);
lv_point_t launch_center{};
int launch_id = -1;
uint32_t launch_tick = 0;

} // namespace

// Capture the tile centre before switching screens. An edge tap should not
// move the opening image away from its position in the grid.
extern "C" bool hosino_take_launch_center(int id, lv_point_t *point)
{
    const bool valid = id == launch_id && lv_tick_elaps(launch_tick) < 1500;
    launch_id = -1;
    if (valid) *point = launch_center;
    return valid;
}

// The launch transition uses the same descriptor as the grid. Apps supplied
// by other builds retain their own image and recolor settings.
extern "C" const lv_image_dsc_t *hosino_home_icon(const char *name)
{
    if (name) {
        for (const auto &entry : art) {
            if (std::strcmp(entry.name, name) == 0) return &entry.image;
        }
    }
    return nullptr;
}

namespace esp_brookesia::systems::phone {

AppLauncherIcon::AppLauncherIcon(base::Context &core, const Info &info, const Data &data):
    _system_context(core),
    _info(info),
    _data(data),
    _flags{},
    _image_default_zoom(LV_SCALE_NONE),
    _image_press_zoom(LV_SCALE_NONE),
    _main_obj(nullptr),
    _icon_main_obj(nullptr),
    _icon_image_obj(nullptr),
    _name_label(nullptr)
{
    if (const auto *image = hosino_home_icon(_info.name)) {
        _info.image = StyleImage::IMAGE(image);
        _info.image.recolor.opacity = LV_OPA_TRANSP;
    }
}

AppLauncherIcon::~AppLauncherIcon()
{
    ESP_UTILS_LOGD("Destroy(@0x%p)", this);
    if (!del()) {
        ESP_UTILS_LOGE("Delete failed");
    }
}

bool AppLauncherIcon::begin(lv_obj_t *parent, AppLauncher *swipe_launcher)
{
    gui::LvObjSharedPtr main_obj = nullptr;
    gui::LvObjSharedPtr icon_main_obj = nullptr;
    gui::LvObjSharedPtr icon_image_obj = nullptr;
    gui::LvObjSharedPtr name_label = nullptr;

    ESP_UTILS_LOGD("Begin(%d: @0x%p)", _info.id, this);
    ESP_UTILS_CHECK_NULL_RETURN(parent, false, "Invalid parent object");
    ESP_UTILS_CHECK_NULL_RETURN(_info.name, false, "Invalid name");
    ESP_UTILS_CHECK_NULL_RETURN(_info.image.resource, false, "Invalid image resource");
    ESP_UTILS_CHECK_FALSE_RETURN(!checkInitialized(), false, "Initialized");

    /* Create objects */
    // Main
    main_obj = ESP_BROOKESIA_LV_OBJ(obj, parent);
    ESP_UTILS_CHECK_NULL_RETURN(main_obj, false, "Create main_obj failed");
    // Icon
    icon_main_obj = ESP_BROOKESIA_LV_OBJ(obj, main_obj.get());
    ESP_UTILS_CHECK_NULL_RETURN(icon_main_obj.get(), false, "Create icon_main_obj failed");
    // Image
    icon_image_obj = ESP_BROOKESIA_LV_OBJ(img, icon_main_obj.get());
    ESP_UTILS_CHECK_NULL_RETURN(icon_image_obj, false, "Create icon_image_obj failed");
    // Name
    name_label = ESP_BROOKESIA_LV_OBJ(label, main_obj.get());
    ESP_UTILS_CHECK_NULL_RETURN(name_label, false, "Create name_label failed");

    /* Setup objects style */
    // Main
    lv_obj_add_style(main_obj.get(), _system_context.getDisplay().getCoreContainerStyle(), 0);
    lv_obj_set_flex_flow(main_obj.get(), LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(main_obj.get(), LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(main_obj.get(), LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(main_obj.get(), LV_OBJ_FLAG_EVENT_BUBBLE);
    // Icon
    lv_obj_add_style(icon_main_obj.get(), _system_context.getDisplay().getCoreContainerStyle(), 0);
    lv_obj_clear_flag(icon_main_obj.get(), LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(icon_main_obj.get(), LV_OBJ_FLAG_EVENT_BUBBLE);
    // Image
    lv_obj_add_style(icon_image_obj.get(), _system_context.getDisplay().getCoreContainerStyle(), 0);
    lv_obj_center(icon_image_obj.get());
    lv_img_set_src(icon_image_obj.get(), _info.image.resource);
    lv_obj_set_style_img_recolor(icon_image_obj.get(), lv_color_hex(_info.image.recolor.color), 0);
    lv_obj_set_style_img_recolor_opa(icon_image_obj.get(), _info.image.recolor.opacity, 0);
    // lv_obj_set_size(icon_image_obj.get(), LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_image_set_inner_align(icon_image_obj.get(), LV_IMAGE_ALIGN_CENTER);
    lv_obj_add_flag(icon_image_obj.get(), LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_clear_flag(icon_image_obj.get(), LV_OBJ_FLAG_PRESS_LOCK);
    if (swipe_launcher) lv_obj_clear_flag(icon_image_obj.get(), LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(icon_image_obj.get(), onIconTouchEventCallback, LV_EVENT_PRESSED, this);
    lv_obj_add_event_cb(icon_image_obj.get(), onIconTouchEventCallback, LV_EVENT_PRESS_LOST, this);
    lv_obj_add_event_cb(icon_image_obj.get(), onIconTouchEventCallback, LV_EVENT_RELEASED, this);
    lv_obj_add_event_cb(icon_image_obj.get(), onIconTouchEventCallback, LV_EVENT_CLICKED, this);
    // Name
    lv_obj_add_style(name_label.get(), _system_context.getDisplay().getCoreContainerStyle(), 0);
    lv_label_set_text_static(name_label.get(), _info.name);
    lv_obj_set_style_text_letter_space(name_label.get(), 1, 0);
    lv_obj_set_style_text_align(name_label.get(), LV_TEXT_ALIGN_CENTER, 0);
    if (swipe_launcher) {
        // Increase contrast on light areas without tinting the picture itself.
        // Horizontal padding keeps the flex column height and icon y unchanged.
        lv_obj_set_style_pad_hor(name_label.get(), 6, LV_PART_MAIN);
        lv_obj_set_style_radius(name_label.get(), 6, LV_PART_MAIN);
        lv_obj_set_style_bg_color(name_label.get(), lv_color_hex(0x09111E), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(name_label.get(), 145, LV_PART_MAIN);
    }

    /* Save objects */
    _main_obj = main_obj;
    _icon_main_obj = icon_main_obj;
    _icon_image_obj = icon_image_obj;
    _name_label = name_label;
    _swipe_launcher = swipe_launcher;

    /* Update style */
    ESP_UTILS_CHECK_FALSE_GOTO(updateByNewData(), err, "Update object style failed");

    return true;

err:
    ESP_UTILS_CHECK_FALSE_RETURN(del(), false, "Delete icon failed");

    return false;
}

bool AppLauncherIcon::del(void)
{
    ESP_UTILS_LOGD("Delete(%d: @0x%p)", _info.id, this);

    if (!checkInitialized()) {
        return true;
    }

    _main_obj.reset();
    _icon_main_obj.reset();
    _icon_image_obj.reset();
    _name_label.reset();
    _swipe_launcher = nullptr;

    return true;
}

bool AppLauncherIcon::toggleClickable(bool clickable)
{
    ESP_UTILS_LOGD("Toggle clickable(%d: @0x%p)", _info.id, this);
    ESP_UTILS_CHECK_FALSE_RETURN(checkInitialized(), false, "Icon is not initialized");

    if (clickable) {
        lv_obj_add_flag(_icon_image_obj.get(), LV_OBJ_FLAG_CLICKABLE);
    } else {
        lv_obj_clear_flag(_icon_image_obj.get(), LV_OBJ_FLAG_CLICKABLE);
    }
    _flags.is_click_disable = !clickable;

    return true;
}

bool AppLauncherIcon::updateByNewData(void)
{
    float h_factor = 0;
    float w_factor = 0;

    ESP_UTILS_LOGD("Update(%d: @0x%p)", _info.id, this);
    ESP_UTILS_CHECK_FALSE_RETURN(checkInitialized(), false, "Icon is not initialized");

    // Main
    lv_obj_set_size(_main_obj.get(), _data.main.size.width, _data.main.size.height);
    lv_obj_set_style_pad_row(_main_obj.get(), _data.main.layout_row_pad, 0);
    // Icon
    lv_obj_set_size(_icon_main_obj.get(), _data.image.default_size.width, _data.image.default_size.height);
    // Label
    lv_obj_set_style_text_font(_name_label.get(), (lv_font_t *)_data.label.text_font.font_resource, 0);
    lv_obj_set_style_text_color(_name_label.get(), lv_color_hex(_data.label.text_color.color), 0);
    lv_obj_set_style_text_opa(_name_label.get(), _data.label.text_color.opacity, 0);
    // Image
    // Calculate the multiple of the size between the target and the image.
    h_factor = (float)(_data.image.default_size.width) / ((lv_img_dsc_t *)_info.image.resource)->header.h;
    w_factor = (float)(_data.image.default_size.height) / ((lv_img_dsc_t *)_info.image.resource)->header.w;
    // Scale the image to a suitable size.
    // So you don’t have to consider the size of the source image.
    if (h_factor < w_factor) {
        _image_default_zoom = (int)(h_factor * LV_SCALE_NONE);
        lv_image_set_scale(_icon_image_obj.get(), _image_default_zoom);
    } else {
        _image_default_zoom = (int)(w_factor * LV_SCALE_NONE);
        lv_image_set_scale(_icon_image_obj.get(), _image_default_zoom);
    }
    lv_obj_set_size(_icon_image_obj.get(), _data.image.default_size.width, _data.image.default_size.height);
    lv_obj_refr_size(_icon_image_obj.get());
    // Calculate the multiple of the size between the target and the image.
    h_factor = (float)(_data.image.press_size.width) / ((lv_img_dsc_t *)_info.image.resource)->header.h;
    w_factor = (float)(_data.image.press_size.height) / ((lv_img_dsc_t *)_info.image.resource)->header.w;
    // Scale the image to a suitable size.
    // So you don’t have to consider the size of the source image.
    if (h_factor < w_factor) {
        _image_press_zoom = (int)(h_factor * LV_SCALE_NONE);
    } else {
        _image_press_zoom = (int)(w_factor * LV_SCALE_NONE);
    }

    return true;
}

void AppLauncherIcon::onIconTouchEventCallback(lv_event_t *event)
{
    AppLauncherIcon *icon = nullptr;
    lv_event_code_t event_code = _LV_EVENT_LAST;
    lv_obj_t *icon_image_obj = nullptr;
    lv_indev_t *input = lv_indev_active();
    base::Context::AppEventData app_event_data = {
        .type = base::Context::AppEventType::START,
    };

    ESP_UTILS_LOGD("Icon touch event callback");
    ESP_UTILS_CHECK_NULL_EXIT(event, "Invalid event object");

    icon = (AppLauncherIcon *)lv_event_get_user_data(event);
    event_code = lv_event_get_code(event);
    icon_image_obj = (lv_obj_t *)lv_event_get_current_target(event);
    ESP_UTILS_CHECK_NULL_EXIT(icon, "Invalid icon");
    ESP_UTILS_CHECK_NULL_EXIT(icon_image_obj, "Invalid icon image");

    switch (event_code) {
    case LV_EVENT_CLICKED:
        ESP_UTILS_LOGD("Clicked");
        if (icon->_flags.is_pressed_losted || icon->_flags.is_click_disable) {
            break;
        }
        if (icon->_swipe_launcher) {
            if (icon->_swipe_launcher->isSwipeInProgress()) break;
            if (input && lv_indev_get_type(input) == LV_INDEV_TYPE_POINTER) {
                lv_point_t point;
                lv_indev_get_point(input, &point);
                constexpr int click_slop = 18;
                if (LV_ABS(point.x - icon->_press_point.x) > click_slop ||
                        LV_ABS(point.y - icon->_press_point.y) > click_slop) break;
            }
            // Give the incoming app its PSRAM before its start callback allocates.
            // If it stays on the desktop, the idle cache timer will rebuild.
            icon->_swipe_launcher->resetPageCache();
        }
        {
            lv_area_t tile;
            lv_obj_get_coords(icon_image_obj, &tile);
            launch_center = {(tile.x1 + tile.x2 + 1) / 2, (tile.y1 + tile.y2 + 1) / 2};
            launch_tick = lv_tick_get();
            launch_id = icon->_info.id;
        }
        app_event_data.id = icon->_info.id;
        ESP_UTILS_CHECK_FALSE_EXIT(icon->_system_context.sendAppEvent(&app_event_data), "Send app event failed");
        break;
    case LV_EVENT_PRESSED:
        ESP_UTILS_LOGD("Pressed");
        if (icon->_flags.is_click_disable) {
            break;
        }
        if (icon->_swipe_launcher) {
            if (input && lv_indev_get_type(input) == LV_INDEV_TYPE_POINTER) {
                lv_indev_get_point(input, &icon->_press_point);
            }
            icon->_flags.is_pressed_losted = icon->_swipe_launcher->isSwipeInProgress();
            break;
        }
        // Zoom out icon
        lv_image_set_scale(icon_image_obj, icon->_image_press_zoom);
        lv_obj_set_size(icon_image_obj, icon->_data.image.press_size.width, icon->_data.image.press_size.height);
        lv_obj_refr_size(icon_image_obj);
        icon->_flags.is_pressed_losted = false;
        break;
    case LV_EVENT_PRESS_LOST:
        ESP_UTILS_LOGD("Press lost");
        icon->_flags.is_pressed_losted = true;
        [[fallthrough]];
    case LV_EVENT_RELEASED:
        ESP_UTILS_LOGD("Released");
        if (icon->_swipe_launcher) break;
        // Zoom in icon
        lv_image_set_scale(icon_image_obj, icon->_image_default_zoom);
        lv_obj_set_size(icon_image_obj, icon->_data.image.default_size.width, icon->_data.image.default_size.height);
        lv_obj_refr_size(icon_image_obj);
        break;
    default:
        ESP_UTILS_CHECK_FALSE_EXIT(false, "Invalid event code(%d)", event_code);
        break;
    }
}

} // namespace esp_brookesia::systems::phone
