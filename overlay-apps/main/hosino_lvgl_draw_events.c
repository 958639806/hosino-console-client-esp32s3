// SPDX-License-Identifier: Apache-2.0
#include "lvgl.h"

bool hosino_qa_events;
lv_result_t __real_lv_obj_send_event(lv_obj_t *, lv_event_code_t, void *);

lv_result_t __wrap_lv_obj_send_event(lv_obj_t *obj, lv_event_code_t code, void *param)
{
    if (!hosino_qa_events) return __real_lv_obj_send_event(obj,code,param);
#if LVGL_VERSION_MAJOR == 9 && LVGL_VERSION_MINOR == 4 && LVGL_VERSION_PATCH == 0
    // LVGL 9.4.0 calls all four boundary events for every visible object in
    // each tile. They neither bubble nor trickle. These exact stock classes
    // only draw on MAIN/POST, and custom classes can override any event.
    if (code == LV_EVENT_DRAW_MAIN_BEGIN || code == LV_EVENT_DRAW_MAIN_END ||
        code == LV_EVENT_DRAW_POST_BEGIN || code == LV_EVENT_DRAW_POST_END) {
        if (obj && lv_obj_get_event_count(obj) == 0) {
            const lv_obj_class_t *type = lv_obj_get_class(obj);
            if (type == &lv_obj_class || type == &lv_label_class ||
                type == &lv_image_class || type == &lv_button_class) {
                return LV_RESULT_OK;
            }
        }
    }
#endif
    return __real_lv_obj_send_event(obj, code, param);
}

extern bool hosino_qa_events;
static bool qa_align;
static void round_large(lv_event_t *event) {
    lv_area_t *a=lv_event_get_param(event);
    if (!qa_align) return;
    if (a->x1==0 && a->x2<=1 && a->y1==0 && a->y2>=7) {
        a->y2 |= 7;
    } else if (lv_area_get_width(a)>=64 && lv_area_get_height(a)>=16) {
        a->x1 &= ~7; a->x2 |= 7;
        a->y1 &= ~7; a->y2 |= 7;
    }
}
bool hosino_cadence_variant(unsigned mode);
bool hosino_cadence_variant(unsigned mode) {
    static bool installed;
    if (!installed) {
        unsigned before=lv_display_get_event_count(lv_display_get_default());
        lv_display_add_event_cb(lv_display_get_default(),round_large,LV_EVENT_INVALIDATE_AREA,NULL);
        installed=lv_display_get_event_count(lv_display_get_default())==before+1;
    }
    hosino_qa_events = mode>=5;
    qa_align = mode==6 || mode==7;
    if(!installed) return false;
    lv_display_set_tile_cnt(lv_display_get_default(),(mode==4 || mode==5 || mode==6)?1:2);
    return true;
}
