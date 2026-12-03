// SPDX-License-Identifier: Apache-2.0
#include "hosino_chat_fonts.h"

// Use the existing 16 px CJK and monochrome symbol bitmaps at the label's
// requested size. Latin and LVGL icons already have native Montserrat faces.
static int scaled(int value, unsigned px)
{
    return (value * (int)px + (value < 0 ? -8 : 8)) / 16;
}

static bool fallback_metrics(const lv_font_t *font, lv_font_glyph_dsc_t *out,
                             uint32_t code, uint32_t next)
{
    if(code < 128 || (code >= 0xf000 && code <= 0xf8ff &&
       font->fallback->get_glyph_dsc(font->fallback, out, code, next)))return false;
    lv_font_glyph_dsc_t src;
    if(!lv_font_get_glyph_dsc(&hosino_chat_font_16, &src, code, next) || src.is_placeholder)
        return false;
    const unsigned px = *(const uint8_t *)font->dsc;
    *out = (lv_font_glyph_dsc_t){0};
    out->adv_w = scaled(src.adv_w, px);
    out->ofs_x = scaled(src.ofs_x, px);
    out->ofs_y = scaled(src.ofs_y, px);
    out->box_w = scaled(src.ofs_x + src.box_w, px) - out->ofs_x;
    out->box_h = scaled(src.ofs_y + src.box_h, px) - out->ofs_y;
    // Rounding a one-pixel combining or punctuation stroke must preserve its ink.
    if(src.box_w && !out->box_w)out->box_w = 1;
    if(src.box_h && !out->box_h)out->box_h = 1;
    out->format = LV_FONT_GLYPH_FORMAT_A8;
    out->gid.index = code;
    return true;
}

static const void *fallback_bitmap(lv_font_glyph_dsc_t *glyph, lv_draw_buf_t *output)
{
    if(!output || !output->data || !glyph->box_w || !glyph->box_h ||
       output->header.stride < glyph->box_w || output->data_size < output->header.stride * glyph->box_h)
        return NULL;
    lv_font_glyph_dsc_t src;
    if(!lv_font_get_glyph_dsc(&hosino_chat_font_16, &src, glyph->gid.index, 0) || src.is_placeholder)
        return NULL;
    // On this panel the largest source mask is 29x18. Keeping the scratch
    // local also allows the two LVGL drawing tasks to rasterize independently.
    _Alignas(LV_DRAW_BUF_ALIGN) uint8_t pixels[640];
    lv_draw_buf_t small;
    const unsigned stride = lv_draw_buf_width_to_stride(src.box_w, LV_COLOR_FORMAT_A8);
    if(!src.box_w || !src.box_h || lv_draw_buf_init(&small, src.box_w, src.box_h,
       LV_COLOR_FORMAT_A8, stride, pixels, sizeof(pixels)) != LV_RESULT_OK)return NULL;
    const bool decoded = lv_font_get_glyph_bitmap(&src, &small) == &small;
    lv_font_glyph_release_draw_data(&src);
    if(!decoded)return NULL;

    const unsigned dx = glyph->box_w > 1 ? ((src.box_w - 1U) << 16) / (glyph->box_w - 1U) : 0;
    const unsigned dy = glyph->box_h > 1 ? ((src.box_h - 1U) << 16) / (glyph->box_h - 1U) : 0;
    for(unsigned y = 0; y < glyph->box_h; ++y) {
        const unsigned sy = y * dy, iy = sy >> 16, fy = (sy >> 8) & 255;
        const uint8_t *top = pixels + iy * stride;
        const uint8_t *bottom = iy + 1U < src.box_h ? top + stride : top;
        uint8_t *dst = output->data + y * output->header.stride;
        for(unsigned x = 0; x < glyph->box_w; ++x) {
            const unsigned sx = x * dx, ix = sx >> 16, fx = (sx >> 8) & 255;
            const unsigned right = ix + 1U < src.box_w ? ix + 1U : ix;
            const unsigned a = top[ix] * (256U - fx) + top[right] * fx;
            const unsigned b = bottom[ix] * (256U - fx) + bottom[right] * fx;
            dst[x] = (a * (256U - fy) + b * fy + 32768U) >> 16;
        }
    }
    lv_draw_buf_flush_cache(output, NULL);
    return output;
}

#define DEFINE_FALLBACK(px) \
    static const uint8_t pixels_##px = px; \
    const lv_font_t hosino_fallback_##px = { \
        .get_glyph_dsc = fallback_metrics, .get_glyph_bitmap = fallback_bitmap, \
        .line_height = px, .dsc = &pixels_##px, .fallback = &lv_font_montserrat_##px \
    }
DEFINE_FALLBACK(14);
DEFINE_FALLBACK(18);
DEFINE_FALLBACK(20);
