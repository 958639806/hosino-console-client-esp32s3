// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* GUI only. Copy the UTF-8 query during done(). A null query means cancel.
 * The caller owns the returned root and may delete it from done(). */
lv_obj_t *dy_keyboard_create(lv_obj_t *parent, void (*done)(void *, const char *), void *ctx);

lv_obj_t *dy_keyboard_create_note(lv_obj_t *parent, void (*done)(void *, const char *), void *ctx);

#ifdef __cplusplus
}
#endif
