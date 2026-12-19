/*
 * SPDX-FileCopyrightText: 2024-2025 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "esp_brookesia_systems_internal.h"
#if !ESP_BROOKESIA_PHONE_RECENTS_SCREEN_ENABLE_DEBUG_LOG
#   define ESP_BROOKESIA_UTILS_DISABLE_DEBUG_LOG
#endif
#include "phone/private/esp_brookesia_phone_utils.hpp"
#include "esp_brookesia_recents_screen_snapshot.hpp"

extern "C" const lv_image_dsc_t *hosino_home_icon(const char *name);

using namespace std;
using namespace esp_brookesia::gui;

namespace esp_brookesia::systems::phone {

RecentsScreenSnapshot::RecentsScreenSnapshot(
    base::Context &core,
    const RecentsScreenSnapshot::Conf &conf,
    const RecentsScreenSnapshot::Data &data
)
    : _system_context(core)
    , _conf(conf)
    , _data(data)
{
}

RecentsScreenSnapshot::~RecentsScreenSnapshot()
{
    ESP_UTILS_LOGD("Destroy(@0x%p)", this);
    if (!del()) {
        ESP_UTILS_LOGE("Delete failed");
    }
}

bool RecentsScreenSnapshot::begin(lv_obj_t *parent)
{
    ESP_Brookesia_LvObj_t main_obj = NULL;
    ESP_Brookesia_LvObj_t drag_obj = NULL;
    ESP_Brookesia_LvObj_t title_obj = NULL;
    ESP_Brookesia_LvObj_t title_icon = NULL;
    ESP_Brookesia_LvObj_t title_label = NULL;
    ESP_Brookesia_LvObj_t snapshot_obj = NULL;
    ESP_Brookesia_LvObj_t snapshot_image = NULL;

    ESP_UTILS_LOGD("Begin@0x%p)", this);
    ESP_UTILS_CHECK_NULL_RETURN(parent, false, "Invalid parent object");
    ESP_UTILS_CHECK_NULL_RETURN(_conf.name, false, "Invalid name");
    ESP_UTILS_CHECK_NULL_RETURN(_conf.snapshot_image_resource, false, "Invalid snapshot image");
    ESP_UTILS_CHECK_NULL_RETURN(_conf.icon_image_resource, false, "Invalid icon image");
    ESP_UTILS_CHECK_FALSE_RETURN(!checkInitialized(), false, "Snapshot is already initialized");

    /* Create objects */
    main_obj = ESP_BROOKESIA_LV_OBJ(obj, parent);
    ESP_UTILS_CHECK_NULL_RETURN(main_obj, false, "Create main_obj failed");
    drag_obj = ESP_BROOKESIA_LV_OBJ(obj, main_obj.get());
    ESP_UTILS_CHECK_NULL_RETURN(drag_obj, false, "Create drag obj failed");
    title_obj = ESP_BROOKESIA_LV_OBJ(obj, drag_obj.get());
    ESP_UTILS_CHECK_NULL_RETURN(title_obj, false, "Create title obj failed");
    title_icon = ESP_BROOKESIA_LV_OBJ(img, title_obj.get());
    ESP_UTILS_CHECK_NULL_RETURN(title_icon, false, "Create title icon failed");
    title_label = ESP_BROOKESIA_LV_OBJ(label, title_obj.get());
    ESP_UTILS_CHECK_NULL_RETURN(title_label, false, "Create title label failed");
    snapshot_obj = ESP_BROOKESIA_LV_OBJ(obj, drag_obj.get());
    ESP_UTILS_CHECK_NULL_RETURN(snapshot_obj, false, "Create snapshot obj failed");
    snapshot_image = ESP_BROOKESIA_LV_OBJ(img, snapshot_obj.get());
    ESP_UTILS_CHECK_NULL_RETURN(snapshot_image, false, "Create snapshot image failed");

    /* Setup objects style */
    // Main
    lv_obj_add_style(main_obj.get(), _system_context.getDisplay().getCoreContainerStyle(), 0);
    lv_obj_clear_flag(main_obj.get(), LV_OBJ_FLAG_SCROLLABLE);
    // Drag
    lv_obj_add_style(drag_obj.get(), _system_context.getDisplay().getCoreContainerStyle(), 0);
    lv_obj_center(drag_obj.get());
    lv_obj_clear_flag(drag_obj.get(), LV_OBJ_FLAG_SCROLLABLE);
    // Title
    lv_obj_add_style(title_obj.get(), _system_context.getDisplay().getCoreContainerStyle(), 0);
    lv_obj_align(title_obj.get(), LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_flex_flow(title_obj.get(), LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(title_obj.get(), LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(title_obj.get(), LV_OBJ_FLAG_SCROLLABLE);
    // Title icon
    lv_obj_add_style(title_icon.get(), _system_context.getDisplay().getCoreContainerStyle(), 0);
    // lv_obj_set_size(title_icon.get(), LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_image_set_inner_align(title_icon.get(), LV_IMAGE_ALIGN_CENTER);
    lv_obj_set_style_pad_left(title_obj.get(), 5, 0);
    lv_label_set_long_mode(title_label.get(), LV_LABEL_LONG_DOT);
    // Tile label
    lv_obj_add_style(title_label.get(), _system_context.getDisplay().getCoreContainerStyle(), 0);
    lv_label_set_text_static(title_label.get(), _conf.name);
    // Snapshot
    lv_obj_add_style(snapshot_obj.get(), _system_context.getDisplay().getCoreContainerStyle(), 0);
    lv_obj_align(snapshot_obj.get(), LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_clear_flag(snapshot_obj.get(), LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_clip_corner(snapshot_obj.get(), true, 0);
    // Rounded frame, with an inset translucent keyline. The existing
    // snapshot stays in place; no second frame buffer or blur pass.
    lv_obj_set_style_bg_color(snapshot_obj.get(), lv_color_hex(0x161D30), 0);
    lv_obj_set_style_bg_opa(snapshot_obj.get(), LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(snapshot_obj.get(), 1, 0);
    lv_obj_set_style_border_color(snapshot_obj.get(), lv_color_hex(0xcbd6ff), 0);
    lv_obj_set_style_border_opa(snapshot_obj.get(), 67, 0);
    lv_obj_set_style_border_post(snapshot_obj.get(), true, 0);
    // Snapshot image
    lv_obj_add_style(snapshot_image.get(), _system_context.getDisplay().getCoreContainerStyle(), 0);
    lv_obj_center(snapshot_image.get());
    lv_image_set_inner_align(snapshot_image.get(), LV_IMAGE_ALIGN_CENTER);
    lv_obj_clear_flag(snapshot_image.get(), LV_OBJ_FLAG_SCROLLABLE);

    /* Save objects */
    _main_obj = main_obj;
    _drag_obj = drag_obj;
    _title_obj = title_obj;
    _title_icon = title_icon;
    _title_label = title_label;
    _snapshot_obj = snapshot_obj;
    _snapshot_image = snapshot_image;

    // Update style
    ESP_UTILS_CHECK_FALSE_GOTO(updateByNewData(), err, "Update failed");

    // Other operations
    _origin_y = getCurrentY();

    return true;

err:
    ESP_UTILS_CHECK_FALSE_RETURN(del(), false, "Delete failed");

    return false;
}

bool RecentsScreenSnapshot::del(void)
{
    ESP_UTILS_LOGD("Delete@0x%p)", this);

    if (!checkInitialized()) {
        return true;
    }

    _main_obj.reset();
    _drag_obj.reset();
    _title_obj.reset();
    _title_icon.reset();
    _title_label.reset();
    _snapshot_obj.reset();
    _snapshot_image.reset();

    return true;
}

int RecentsScreenSnapshot::getCurrentY(void) const
{
    ESP_UTILS_CHECK_FALSE_RETURN(checkInitialized(), 0, "Not initialized");

    lv_obj_update_layout(_drag_obj.get());
    lv_obj_refr_pos(_drag_obj.get());

    return lv_obj_get_y(_drag_obj.get());
}

bool RecentsScreenSnapshot::updateByNewData(void)
{
    int app_img_zoom = 0;
    float h_factor = 0;
    float w_factor = 0;

    ESP_UTILS_LOGD("Update(@0x%p)", this);
    ESP_UTILS_CHECK_FALSE_RETURN(checkInitialized(), false, "Not initialized");

    // Main
    lv_obj_set_size(_main_obj.get(), _data.main_size.width, _data.main_size.height);
    // Drag
    lv_obj_set_size(_drag_obj.get(), _data.main_size.width, _data.main_size.height);
    // Title
    lv_obj_set_size(_title_obj.get(), _data.title.main_size.width, _data.title.main_size.height);
    lv_obj_set_style_pad_column(_title_obj.get(), _data.title.main_layout_column_pad, 0);
    // Match the launcher artwork for the title and first-frame fallback.
    const auto *icon = hosino_home_icon(_conf.name);
    if (icon == nullptr) icon = static_cast<const lv_image_dsc_t *>(_conf.icon_image_resource);
    lv_image_set_src(_title_icon.get(), icon);
    h_factor = (float)(_data.title.icon_size.height) / icon->header.h;
    w_factor = (float)(_data.title.icon_size.width) / icon->header.w;
    if (h_factor < w_factor) {
        lv_image_set_scale(_title_icon.get(), (int)(h_factor * LV_SCALE_NONE));
    } else {
        lv_image_set_scale(_title_icon.get(), (int)(w_factor * LV_SCALE_NONE));
    }
    lv_obj_set_size(_title_icon.get(), _data.title.icon_size.width, _data.title.icon_size.height);
    lv_obj_refr_size(_title_icon.get());
    // Title label
    lv_obj_set_width(_title_label.get(), _data.title.main_size.width - _data.title.icon_size.width -
                       _data.title.main_layout_column_pad - 10);
    lv_obj_set_height(_title_label.get(), static_cast<const lv_font_t *>(_data.title.text_font.font_resource)->line_height + 2);
    lv_obj_set_style_text_font(_title_label.get(), (lv_font_t *)_data.title.text_font.font_resource, 0);
    lv_obj_set_style_text_color(_title_label.get(), lv_color_hex(_data.title.text_color.color), 0);
    lv_obj_set_style_text_opa(_title_label.get(), _data.title.text_color.opacity, 0);
    // Snapshot
    lv_obj_set_size(_snapshot_obj.get(), _data.image.main_size.width, _data.image.main_size.height);
    lv_obj_set_style_radius(_snapshot_obj.get(), _data.image.radius, 0);
    // Snapshot image
    const bool has_preview = _conf.snapshot_image_resource != _conf.icon_image_resource;
    if (has_preview) {
        h_factor = (float)(_data.image.main_size.height) / ((const lv_img_dsc_t *)_conf.snapshot_image_resource)->header.h;
        w_factor = (float)(_data.image.main_size.width) / ((const lv_img_dsc_t *)_conf.snapshot_image_resource)->header.w;
        if (h_factor < w_factor) {
            app_img_zoom = (int)(h_factor * LV_SCALE_NONE);
        } else {
            app_img_zoom = (int)(w_factor * LV_SCALE_NONE);
        }
        lv_image_set_scale(_snapshot_image.get(), app_img_zoom);
        lv_obj_align(_snapshot_image.get(), LV_ALIGN_TOP_MID, 0, 0);
    } else {
        lv_image_set_scale(_snapshot_image.get(), LV_SCALE_NONE);
        lv_obj_center(_snapshot_image.get());
    }
    lv_obj_set_size(_snapshot_image.get(), _data.image.main_size.width, _data.image.main_size.height);
    lv_img_set_src(_snapshot_image.get(), has_preview ? _conf.snapshot_image_resource : icon);

    return true;
}

} // namespace esp_brookesia::systems::phone
