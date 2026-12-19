// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "SettingsUI.hpp"
#include <algorithm>

namespace esp_brookesia::apps::settings_ui::meters {

inline lv_obj_t *surface(lv_obj_t *parent, int height, uint32_t color = COLOR_SURFACE)
{
    auto *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_set_size(obj, lv_pct(100), height);
    lv_obj_set_style_bg_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(obj, 22, 0);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    return obj;
}

inline lv_obj_t *caption(lv_obj_t *parent, const char *text, const lv_font_t *font,
                         lv_align_t align, int x, int y, uint32_t color = COLOR_PRIMARY_TEXT)
{
    auto *label = lv_label_create(parent);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    lv_obj_align(label, align, x, y);
    return label;
}

inline void stroke(lv_layer_t *layer, int x, int y, int x2, int y2, int width, uint32_t color)
{
    lv_draw_line_dsc_t line;
    lv_draw_line_dsc_init(&line);
    line.color = lv_color_hex(color);
    line.width = width;
    line.round_start = line.round_end = true;
    line.p1.x = x;
    line.p1.y = y;
    line.p2.x = x2;
    line.p2.y = y2;
    lv_draw_line(layer, &line);
}

inline void arc(lv_layer_t *layer, int x, int y, int radius, int width, int start, int end, uint32_t color)
{
    lv_draw_arc_dsc_t arc;
    lv_draw_arc_dsc_init(&arc);
    arc.center.x = x;
    arc.center.y = y;
    arc.radius = radius;
    arc.width = width;
    arc.start_angle = start;
    arc.end_angle = end;
    arc.color = lv_color_hex(color);
    arc.rounded = true;
    lv_draw_arc(layer, &arc);
}

inline void draw_control_icon(lv_event_t *e)
{
    auto *obj = static_cast<lv_obj_t *>(lv_event_get_current_target(e));
    auto *layer = lv_event_get_layer(e);
    lv_area_t area;
    lv_obj_get_coords(obj, &area);
    const int x = area.x1 + 20, y = area.y1 + 20;
    constexpr uint32_t white = 0xffffff;
    if (lv_event_get_user_data(e)) {
        arc(layer, x, y, 7, 3, 0, 360, white);
        for (int dx = -1; dx <= 1; ++dx) {
            for (int dy = -1; dy <= 1; ++dy) {
                if (!dx && !dy) continue;
                const int a = dx && dy ? 7 : 10;
                const int b = dx && dy ? 9 : 13;
                stroke(layer, x + dx * a, y + dy * a, x + dx * b, y + dy * b, 2, white);
            }
        }
    } else {
        stroke(layer, x - 9, y - 2, x - 9, y + 2, 6, white);
        for (int i = 0; i < 7; ++i) {
            stroke(layer, x - 7 + i, y - 4 - i, x - 7 + i, y + 4 + i, 2, white);
        }
        arc(layer, x - 1, y, 8, 2, 313, 47, white);
        arc(layer, x - 1, y, 13, 2, 315, 45, white);
    }
}

inline void draw_grip(lv_event_t *e)
{
    auto *slider = static_cast<lv_obj_t *>(lv_event_get_current_target(e));
    const int lo = lv_slider_get_min_value(slider), hi = lv_slider_get_max_value(slider);
    if (hi <= lo) return;
    lv_area_t a;
    lv_obj_get_coords(slider, &a);
    const int width = lv_area_get_width(&a);
    if (width < 40) return;
    const int fill = width * (lv_slider_get_value(slider) - lo) / (hi - lo);
    const int x = a.x1 + std::clamp(fill - 15, 16, width - 16);
    stroke(lv_event_get_layer(e), x, a.y1 + 17, x, a.y2 - 17, 4, 0xf8fbff);
}

inline void adjust(lv_obj_t *slider, int delta)
{
    const int old = lv_slider_get_value(slider);
    lv_slider_set_value(slider, delta ? old + delta : lv_slider_get_min_value(slider), LV_ANIM_OFF);
    if (old != lv_slider_get_value(slider)) lv_obj_send_event(slider, LV_EVENT_VALUE_CHANGED, nullptr);
}

// The actual LVGL slider owns input and min/max clamping. The shortcuts
// dispatch the same event so that both paths use the existing BSP setters.
inline lv_obj_t *level(lv_obj_t *list, bool brightness, int value, lv_obj_t *&readout)
{
    auto *card = surface(list, 202);
    auto *symbol = surface(card, 40, brightness ? 0xf59f32 : 0xfd526d);
    lv_obj_set_width(symbol, 40);
    lv_obj_set_style_radius(symbol, 13, 0);
    lv_obj_set_pos(symbol, 21, 21);
    lv_obj_add_event_cb(symbol, draw_control_icon, LV_EVENT_DRAW_MAIN_END, brightness ? symbol : nullptr);
    caption(card, brightness ? "亮度" : "媒体音量", &hosino_font_20, LV_ALIGN_TOP_LEFT, 75, 29);
    readout = caption(card, "", &lv_font_montserrat_32, LV_ALIGN_TOP_RIGHT, -22, 21);
    lv_label_set_text_fmt(readout, "%d%%", value);

    const int low = brightness ? 20 : 0, high = brightness ? 100 : 95;
    auto *slider = lv_slider_create(card);
    lv_obj_remove_style_all(slider);
    lv_obj_set_size(slider, lv_pct(90), 62);
    lv_obj_align(slider, LV_ALIGN_TOP_MID, 0, 83);
    lv_slider_set_range(slider, low, high);
    lv_slider_set_value(slider, value, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(slider, lv_color_hex(0x363943), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(slider, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(slider, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_color(slider, lv_color_hex(COLOR_ACCENT), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(slider, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_radius(slider, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(slider, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_add_event_cb(slider, draw_grip, LV_EVENT_DRAW_MAIN_END, nullptr);
    caption(card, brightness ? "20%" : "0%", &lv_font_montserrat_16,
            LV_ALIGN_BOTTOM_LEFT, 24, -20, COLOR_SECONDARY_TEXT);
    caption(card, brightness ? "100%" : "95%", &lv_font_montserrat_16,
            LV_ALIGN_BOTTOM_RIGHT, -24, -20, COLOR_SECONDARY_TEXT);

    auto *keys = surface(list, 80);
    lv_obj_set_style_bg_opa(keys, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(keys, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(keys, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    for (int i = 0; i < 3; ++i) {
        auto *btn = surface(keys, 74);
        lv_obj_set_width(btn, lv_pct(i == 1 ? 34 : 31));
        lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_bg_color(btn, lv_color_hex(0x343e56), LV_STATE_PRESSED);
        const char *s = i == 0 ? "-5" : i == 2 ? "+5" : brightness ? "最低" : "静音";
        caption(btn, s, i == 1 ? &hosino_font_20 : &lv_font_montserrat_22,
                LV_ALIGN_CENTER, 0, 0, i == 1 ? 0x78adff : COLOR_PRIMARY_TEXT);
        lv_obj_set_user_data(btn, slider);
        lv_obj_add_event_cb(btn, [](lv_event_t *event) {
            auto *key = static_cast<lv_obj_t *>(lv_event_get_current_target(event));
            auto *target = static_cast<lv_obj_t *>(lv_obj_get_user_data(key));
            adjust(target, (lv_obj_get_index(key) - 1) * 5);
        }, LV_EVENT_CLICKED, nullptr);
    }
    return slider;
}

} // namespace esp_brookesia::apps::settings_ui::meters
