// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "lvgl.h"

// Native-size shapes avoid scaled bitmap edges. Each indicator only draws
// inside the original status bar cell and never owns an input listener.
namespace esp_brookesia::systems::phone::status_glyphs {

inline void rect(lv_layer_t *layer, int x, int y, int w, int h, int radius, uint32_t ink)
{
    if (w <= 0 || h <= 0) return;
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = lv_color_hex(ink);
    d.radius = radius;
    const lv_area_t a = {x, y, x + w - 1, y + h - 1};
    lv_draw_rect(layer, &d, &a);
}

inline void line(lv_layer_t *layer, int x1, int y1, int x2, int y2, int w, uint32_t ink)
{
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.p1.x = x1; d.p1.y = y1;
    d.p2.x = x2; d.p2.y = y2;
    d.width = w;
    d.round_start = d.round_end = true;
    d.color = lv_color_hex(ink);
    lv_draw_line(layer, &d);
}

inline void wifi(lv_layer_t *layer, int cx, int cy, int state)
{
    constexpr uint32_t lit = 0xf4f7ff;
    constexpr uint32_t shadow = 0x586277;
    for (int i = 0; i < 3; ++i) {
        lv_draw_arc_dsc_t arc;
        lv_draw_arc_dsc_init(&arc);
        arc.center.x = cx;
        arc.center.y = cy + 8;
        arc.radius = 8 + 5 * i;
        arc.width = 3;
        arc.start_angle = 227;
        arc.end_angle = 313;
        arc.rounded = 1;
        arc.color = lv_color_hex(state > i ? lit : shadow);
        lv_draw_arc(layer, &arc);
    }
    rect(layer, cx - 2, cy + 5, 4, 4, 2, state ? lit : shadow);
    if (!state) {
        line(layer, cx - 9, cy - 9, cx + 9, cy + 9, 4, 0x0a1127);
        line(layer, cx - 9, cy - 9, cx + 9, cy + 9, 2, 0xb8c0d2);
    }
}

inline void battery(lv_layer_t *layer, int cx, int cy, int percent, bool charging)
{
    const int x = cx - 16, y = cy - 9;
    const uint32_t color = charging ? 0x50e99e : percent <= 15 ? 0xff6878 : 0xf4f7ff;
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_opa = LV_OPA_TRANSP;
    d.border_color = lv_color_hex(charging ? 0x50e99e : percent <= 15 ? color : 0xbdc7dc);
    d.border_width = 2;
    d.radius = 6;
    const lv_area_t a = {x, y, x + 28, y + 17};
    lv_draw_rect(layer, &d, &a);
    rect(layer, x + 30, y + 6, 2, 6, 1, 0xbdc7dc);
    if (charging) {
        // A bolt in its own clear area stays legible at every charge level.
        line(layer, x + 16, y + 4, x + 12, y + 9, 3, color);
        line(layer, x + 12, y + 9, x + 17, y + 9, 3, color);
        line(layer, x + 17, y + 9, x + 13, y + 14, 3, color);
    } else if (percent > 0) {
        const int width = (percent * 21 + 50) / 100;
        rect(layer, x + 4, y + 4, width < 1 ? 1 : width, 10, 2, color);
    }
}

} // namespace esp_brookesia::systems::phone::status_glyphs
