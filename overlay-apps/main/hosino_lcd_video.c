// SPDX-License-Identifier: Apache-2.0
#include "hosino_lcd_video.h"
#include "src/draw/lv_draw_private.h"
#include "src/misc/lv_area_private.h"
#include <string.h>

/* A full normal LVGL render proves which rows were painted last by the
 * unmodified RGB565 video. This includes top/sys layers and translucent
 * overlays, without assuming anything about Brookesia's widget hierarchy. */
static struct {
    lv_display_t *display;
    lv_obj_t *canvas;
    lv_area_t area;
    bool approved, observing, touched;
    uint8_t video_rows[480];
} view;

static bool same_area(const lv_area_t *a, const lv_area_t *b)
{
    return a->x1 == b->x1 && a->y1 == b->y1 && a->x2 == b->x2 && a->y2 == b->y2;
}

static void display_event(lv_event_t *event)
{
    if (!view.canvas) return;
    switch (lv_event_get_code(event)) {
    case LV_EVENT_INVALIDATE_AREA: {
        lv_area_t intersection;
        if (lv_area_intersect(&intersection, &view.area, lv_event_get_param(event))) {
            view.approved = false;
        }
        break;
    }
    case LV_EVENT_REFR_START:
        view.observing = lv_obj_get_screen(view.canvas) == lv_display_get_screen_active(view.display);
        view.touched = false;
        if (view.observing) memset(view.video_rows, 0, lv_area_get_height(&view.area));
        else view.approved = false;
        break;
    case LV_EVENT_REFR_READY:
        view.observing = false;
        if (view.touched) view.approved = !memchr(view.video_rows, 0, lv_area_get_height(&view.area));
        break;
    default: break;
    }
}

static void forget_canvas(lv_event_t *event)
{
    if (lv_event_get_current_target(event) == view.canvas) {
        view.canvas = NULL;
        view.approved = view.observing = false;
    }
}

void hosino_lcd_video_init(lv_display_t *display)
{
    if (view.display) return;
    uint32_t previous = lv_display_get_event_count(display);
    lv_display_add_event_cb(display, display_event, LV_EVENT_INVALIDATE_AREA, NULL);
    lv_display_add_event_cb(display, display_event, LV_EVENT_REFR_START, NULL);
    lv_display_add_event_cb(display, display_event, LV_EVENT_REFR_READY, NULL);
    if (lv_display_get_event_count(display) == previous + 3) view.display = display;
    else lv_display_remove_event_cb_with_user_data(display, display_event, NULL);
}

static void observe_task(lv_layer_t *layer, lv_draw_task_t *task)
{
    if (layer->parent || layer->draw_buf != lv_display_get_buf_active(view.display)) return;
    lv_area_t hit;
    if (!lv_area_intersect(&hit, &task->_real_area, &task->clip_area) ||
        !lv_area_intersect(&hit, &hit, &view.area)) return;
    view.touched = true;
    bool opaque = false;
    if (task->type == LV_DRAW_TASK_TYPE_IMAGE && hit.x1 == view.area.x1 && hit.x2 == view.area.x2) {
        const lv_draw_image_dsc_t *d = task->draw_dsc;
        opaque = d->base.obj == view.canvas && d->src == lv_canvas_get_draw_buf(view.canvas) &&
                 same_area(&task->area, &view.area) && same_area(&d->image_area, &view.area) &&
                 !lv_obj_has_flag(view.canvas, LV_OBJ_FLAG_SEND_DRAW_TASK_EVENTS) &&
                 d->header.cf == LV_COLOR_FORMAT_RGB565 && d->opa == LV_OPA_COVER && task->opa == LV_OPA_COVER &&
                 d->scale_x == LV_SCALE_NONE && d->scale_y == LV_SCALE_NONE && !d->rotation &&
                 !d->skew_x && !d->skew_y && !d->recolor_opa && !d->clip_radius && !d->bitmap_mask_src &&
                 !d->colorkey && !d->tile && d->blend_mode == LV_BLEND_MODE_NORMAL && !layer->recolor.alpha;
    }
    memset(view.video_rows + hit.y1 - view.area.y1, opaque ? 1 : 0, lv_area_get_height(&hit));
}

void __real_lv_draw_finalize_task_creation(lv_layer_t *, lv_draw_task_t *);
void __wrap_lv_draw_finalize_task_creation(lv_layer_t *layer, lv_draw_task_t *task)
{
    if (view.observing) observe_task(layer, task);
    __real_lv_draw_finalize_task_creation(layer, task);
}

bool hosino_lcd_video_frame(lv_obj_t *canvas, uint8_t *pixels)
{
    if (!pixels && canvas && canvas == view.canvas) {
        lv_obj_remove_event_cb(canvas, forget_canvas);
        view.canvas = NULL;
        view.approved = view.observing = false;
    }
    lv_display_t *disp = view.display;
    if (!disp || !canvas || !pixels || view.observing || lv_display_get_screen_prev(disp) ||
        lv_obj_get_display(canvas) != disp || lv_obj_get_screen(canvas) != lv_display_get_screen_active(disp)) return false;
    lv_area_t bounds;
    lv_obj_get_coords(canvas, &bounds);
    lv_draw_buf_t *buf = lv_canvas_get_draw_buf(canvas);
    if (!buf || buf->header.cf != LV_COLOR_FORMAT_RGB565 || bounds.x1 < 0 || bounds.y1 < 0 ||
        bounds.x2 >= lv_display_get_horizontal_resolution(disp) || bounds.y2 >= (int)sizeof(view.video_rows) ||
        buf->header.w != lv_area_get_width(&bounds) || buf->header.h != lv_area_get_height(&bounds) ||
        !buf->header.h || !buf->header.w || buf->header.stride != buf->header.w * sizeof(uint16_t)) return false;
    if (view.canvas != canvas || !same_area(&view.area, &bounds)) {
        if (view.canvas != canvas) {
            if (!lv_obj_add_event_cb(canvas, forget_canvas, LV_EVENT_DELETE, NULL)) return false;
            if (view.canvas) lv_obj_remove_event_cb(view.canvas, forget_canvas);
        }
        view.canvas = canvas;
        view.area = bounds;
        view.approved = false;
    }
    if (!view.approved || !hosino_lcd_present_video_pixels(&bounds, (const uint16_t *)pixels)) return false;
    /* The synchronous CPU copy is complete and the TE worker owns a distinct
     * snapshot. Keep subsequent LVGL overlays and pause redraws on this frame. */
    lv_image_cache_drop(buf);
    buf->data = buf->unaligned_data = pixels;
    return true;
}
