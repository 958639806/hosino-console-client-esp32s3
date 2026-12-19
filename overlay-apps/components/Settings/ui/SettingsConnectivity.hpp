// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "SettingsUI.hpp"
#include "hosino_chat_fonts.h"

namespace esp_brookesia::apps::settings_ui {

// A status line sits beside the actual switch, so a changed state never
// moves the user's touch target. Longer driver errors can wrap below it.
inline lv_obj_t *connectivity_header(lv_obj_t *list, lv_style_t &style, const char *symbol,
                                     const char *title, lv_obj_t *&status)
{
    auto *row = lv_list_add_button(list, nullptr, nullptr);
    lv_obj_add_style(row, &style, LV_PART_MAIN);
    lv_obj_set_height(row, LV_SIZE_CONTENT);
    lv_obj_set_style_min_height(row, 80, 0);
    lv_obj_set_style_pad_ver(row, 15, 0);
    lv_obj_set_style_pad_column(row, 13, 0);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

    auto *badge = lv_obj_create(row);
    lv_obj_remove_style_all(badge);
    lv_obj_set_size(badge, 40, 40);
    lv_obj_set_style_radius(badge, 13, 0);
    lv_obj_set_style_bg_opa(badge, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(badge, lv_color_hex(0x5b9bff), 0);
    lv_obj_set_style_bg_grad_color(badge, lv_color_hex(0x2867ed), 0);
    lv_obj_set_style_bg_grad_dir(badge, LV_GRAD_DIR_VER, 0);
    lv_obj_remove_flag(badge, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    auto *icon = lv_label_create(badge);
    lv_label_set_text(icon, symbol);
    lv_obj_set_style_text_font(icon, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(icon, lv_color_white(), 0);
    lv_obj_center(icon);

    auto *details = lv_obj_create(row);
    lv_obj_remove_style_all(details);
    lv_obj_set_height(details, LV_SIZE_CONTENT);
    lv_obj_set_flex_grow(details, 1);
    lv_obj_set_flex_flow(details, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(details, 5, 0);
    lv_obj_remove_flag(details, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    auto *name = lv_label_create(details);
    lv_label_set_text(name, title);
    lv_obj_set_style_text_font(name, &hosino_font_20, 0);
    status = lv_label_create(details);
    lv_obj_set_width(status, lv_pct(100));
    lv_label_set_text(status, "正在读取…");
    lv_label_set_long_mode(status, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_text_font(status, &hosino_chat_font_16, 0);
    lv_obj_set_style_text_color(status, lv_color_hex(COLOR_SECONDARY_TEXT), 0);
    auto *toggle = lv_switch_create(row);
    style_switch(toggle);
    return toggle;
}

inline void apply_connection_tint(lv_obj_t *status, bool enabled, bool failed)
{
    const auto ink = lv_color_hex(failed ? 0xff8286 : enabled ? 0x81b3ff : COLOR_SECONDARY_TEXT);
    if (!lv_color_eq(lv_obj_get_style_text_color(status, LV_PART_MAIN), ink)) lv_obj_set_style_text_color(status, ink, 0);
}

} // namespace esp_brookesia::apps::settings_ui
