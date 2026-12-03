// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "esp_attr.h"
#include "lvgl.h"

namespace esp_brookesia::apps::airmouse_art {
constexpr unsigned size = 64;
constexpr uint32_t palette[] = {0,0x173543,0x194350,0x1b515e,0x205f69,0x296e76,
                                0x327d81,0x40918d,0x85eee1,0x123b4a,0x8ec6c9,0xc6e5e4,
                                0xe9f7f3,0xf6fffa,0x327784,0x54b7b4};

constexpr unsigned colorAt(int x, int y)
{
    int rx = x < 15 ? 15 - x : x > 48 ? x - 48 : 0;
    int ry = y < 15 ? 15 - y : y > 48 ? y - 48 : 0;
    if (rx*rx + ry*ry > 225) return 0;
    unsigned colour = 1 + (63-y+x)/21;
    const int arc = (x-44)*(x-44) + (y-22)*(y-22);
    if (x>=45 && y<=21 && ((arc>=42 && arc<=72) || (arc>=135 && arc<=180))) colour=8;
    const int u = ((x-31)*15 + (y-34)*6)/16;
    const int v = (-(x-31)*6 + (y-34)*15)/16;
    const int cap = v < -8 ? -8-v : v>8 ? v-8 : 0;
    const int shell = u*u+cap*cap;
    if (shell<=168) {
        colour = shell>142 ? 9 : u>8 ? 10 : u< -7 ? 11 : v< -3 ? 13 : 12;
        if (shell<125 && v== -3) colour=10;
        if (u==0 && v < -2) colour=14;
        if (u>=-2 && u<=2 && v>=-13 && v<=-6) colour=(u==0 ? 8 : 9);
    }
    return colour;
}

inline const lv_image_dsc_t *icon()
{
    // The launcher scales its images. Give LVGL both complete planes even
    // when its indexed decoder is configured to return only one row at a time.
    alignas(16) static EXT_RAM_BSS_ATTR uint8_t pixels[size * size * 3];
    static const lv_image_dsc_t image = [] {
        for (unsigned y = 0; y < size; ++y) {
            for (unsigned x = 0; x < size; ++x) {
                const unsigned i = y * size + x;
                const unsigned color = colorAt(x, y);
                const uint32_t rgb = palette[color];
                const uint16_t rgb565 = ((rgb >> 8) & 0xf800) | ((rgb >> 5) & 0x07e0) | ((rgb >> 3) & 0x1f);
                pixels[2*i] = static_cast<uint8_t>(rgb565);
                pixels[2*i+1] = static_cast<uint8_t>(rgb565 >> 8);
                pixels[2*size*size+i] = color ? 255 : 0;
            }
        }
        lv_image_dsc_t dsc{};
        dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
        dsc.header.cf = LV_COLOR_FORMAT_RGB565A8;
        dsc.header.w = dsc.header.h = size;
        dsc.header.stride = size * 2;
        dsc.data = pixels;
        dsc.data_size = sizeof(pixels);
        return dsc;
    }();
    return &image;
}
} // namespace esp_brookesia::apps::airmouse_art
