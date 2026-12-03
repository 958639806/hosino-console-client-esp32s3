// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "lvgl.h"

enum { BILI_COVER_WIDTH=128, BILI_COVER_HEIGHT=72, BILI_COVER_ROW_HEIGHT=84, BILI_COVER_ROW_STEP=90 };

/* Called only on the LVGL thread. Detach first, then release the immutable
 * pixel lease in the caller. Canvas owns its descriptor; no stack image dsc. */
static inline void bili_cover_canvas_set(lv_obj_t *canvas, const void *pixels, void *placeholder)
{
    if(pixels) {
        lv_canvas_set_buffer(canvas,(void *)pixels,BILI_COVER_WIDTH,BILI_COVER_HEIGHT,LV_COLOR_FORMAT_RGB565);
        lv_obj_remove_flag(canvas,LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(canvas,LV_OBJ_FLAG_HIDDEN);
        lv_canvas_set_buffer(canvas,placeholder,1,1,LV_COLOR_FORMAT_RGB565);
    }
    lv_obj_invalidate(canvas);
}

static inline bool bili_cover_row_visible(const lv_area_t *row, const lv_area_t *body)
{
    /* One short look-ahead, bounded by the caller's six-image demand list. */
    return row->y2>=body->y1-64 && row->y1<=body->y2+64;
}

static inline void bili_cover_row_widgets(lv_obj_t *card, lv_obj_t *title, int width,
        void *placeholder, lv_obj_t **canvas, lv_obj_t **hint)
{
    lv_obj_set_style_pad_all(card,0,0);
    lv_obj_set_align(title,LV_ALIGN_TOP_LEFT);
    lv_obj_set_pos(title,148,7);
    lv_obj_set_size(title,width-156,44);
    lv_obj_set_style_text_align(title,LV_TEXT_ALIGN_LEFT,0);
    lv_label_set_long_mode(title,LV_LABEL_LONG_MODE_DOTS);
    lv_obj_remove_flag(title,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *frame=lv_obj_create(card);
    lv_obj_remove_style_all(frame);
    lv_obj_set_pos(frame,8,6);
    lv_obj_set_size(frame,BILI_COVER_WIDTH,BILI_COVER_HEIGHT);
    lv_obj_set_style_bg_color(frame,lv_color_hex(0x171a22),0);
    lv_obj_set_style_bg_opa(frame,LV_OPA_COVER,0);
    // A rectangular thumbnail can be drawn directly into the scrolling row.
    // The surrounding card still supplies its own rounded background.
    lv_obj_remove_flag(frame,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
    *hint=lv_label_create(frame);
    lv_label_set_text(*hint,LV_SYMBOL_VIDEO);
    lv_obj_set_style_text_font(*hint,LV_FONT_DEFAULT,0);
    lv_obj_set_style_text_color(*hint,lv_color_hex(0xabb0c0),0);
    lv_obj_center(*hint);
    lv_obj_remove_flag(*hint,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
    *canvas=lv_canvas_create(frame);
    lv_obj_set_pos(*canvas,0,0);
    lv_obj_remove_flag(*canvas,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
    bili_cover_canvas_set(*canvas,NULL,placeholder);
}
