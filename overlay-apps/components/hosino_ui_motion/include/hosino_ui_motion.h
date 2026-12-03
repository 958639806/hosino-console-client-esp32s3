// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "lvgl.h"

/* Limit a 12 px entry to five positions even when LVGL ticks faster. */
static inline int32_t hosino_ui_motion_offset(int32_t value)
{
    return (value + (value < 0 ? -1 : 1)) / 3 * 3;
}

static inline void hosino_ui_motion_set_x(void *target, int32_t value)
{
    lv_obj_t *object = (lv_obj_t *)target;
    const int32_t offset = hosino_ui_motion_offset(value);
    if (lv_obj_get_style_translate_x(object, LV_PART_MAIN) != offset) {
        lv_obj_set_style_translate_x(object, offset, LV_PART_MAIN);
    }
}

static inline void hosino_ui_motion_set_y(void *target, int32_t value)
{
    lv_obj_t *object = (lv_obj_t *)target;
    const int32_t offset = hosino_ui_motion_offset(value);
    if (lv_obj_get_style_translate_y(object, LV_PART_MAIN) != offset) {
        lv_obj_set_style_translate_y(object, offset, LV_PART_MAIN);
    }
}

/* Owners reserve horizontal translation for page motion. Lift targets also
 * reserve vertical translation while their animation is active. */
static inline void hosino_ui_motion_stop(lv_obj_t *object)
{
    if (!object) return;
    lv_anim_delete(object, hosino_ui_motion_set_x);
    hosino_ui_motion_set_x(object, 0);
    if (lv_anim_delete(object, hosino_ui_motion_set_y)) hosino_ui_motion_set_y(object, 0);
}

static inline void hosino_ui_motion_enter(lv_obj_t *object, lv_anim_exec_xcb_t move,
                                         int32_t from, uint32_t duration)
{
    if (!object) return;
    hosino_ui_motion_stop(object);
    lv_anim_t animation;
    lv_anim_init(&animation);
    lv_anim_set_var(&animation, object);
    lv_anim_set_exec_cb(&animation, move);
    lv_anim_set_path_cb(&animation, lv_anim_path_linear);
    lv_anim_set_values(&animation, from, 0);
    lv_anim_set_duration(&animation, duration);
    lv_anim_start(&animation);
}

static inline void hosino_ui_motion_slide_in(lv_obj_t *object, int direction)
{
    if (direction) hosino_ui_motion_enter(object, hosino_ui_motion_set_x, direction > 0 ? 12 : -12, 120);
}

static inline void hosino_ui_motion_lift_in(lv_obj_t *object)
{
    hosino_ui_motion_enter(object, hosino_ui_motion_set_y, 12, 150);
}
