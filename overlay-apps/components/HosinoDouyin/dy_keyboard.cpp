// SPDX-License-Identifier: Apache-2.0
#include "dy_keyboard.h"
#include "hosino_chat_fonts.h"
#include <cstring>
#include <new>

namespace {
constexpr unsigned Limit = 24;
constexpr int Margin = 12;
constexpr uint32_t Surface = 0x26262e, Accent = 0xfe2c55;
enum Mode { Pinyin, Lower, Upper, Number, Clear };
struct Editor {
    lv_obj_t *root, *edit, *keyboard, *ime, *modes, *search;
    void (*done)(void *, const char *);
    void *context;
    int width, height;
    Mode mode;
    unsigned syllable;
};

void box(lv_obj_t *obj, int x, int y, int w, int h)
{
    lv_obj_set_align(obj, LV_ALIGN_TOP_LEFT);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, w, h);
}

void matrix(lv_obj_t *obj, int y, int w, int h, const lv_font_t *font)
{
    box(obj, Margin, y, w - Margin * 2, h);
    lv_obj_set_style_pad_all(obj, 0, 0);
    lv_obj_set_style_pad_gap(obj, 3, 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(obj, 0, 0);
    lv_obj_set_style_text_font(obj, font, LV_PART_ITEMS);
    lv_obj_set_style_text_color(obj, lv_color_white(), LV_PART_ITEMS);
    lv_obj_set_style_radius(obj, 9, LV_PART_ITEMS);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, LV_PART_ITEMS);
    lv_obj_set_style_bg_color(obj, lv_color_hex(Surface), LV_PART_ITEMS);
    const auto items = static_cast<lv_style_selector_t>(LV_PART_ITEMS);
    lv_obj_set_style_bg_color(obj, lv_color_hex(Accent), items | LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(obj, lv_color_hex(0x156063), items | LV_STATE_CHECKED);
}

void destroyKeys(Editor *e)
{
    // The LVGL Pinyin widget also owns its sibling keyboard and candidate row.
    if (e->ime) lv_obj_delete(e->ime);
    else if (e->keyboard) lv_obj_delete(e->keyboard);
    e->keyboard = e->ime = nullptr;
    e->syllable = 0;
}

Editor *editor(lv_event_t *event) { return static_cast<Editor *>(lv_event_get_user_data(event)); }

// Reject overflowing input before either the textarea or the Pinyin widget
// processes it. While composing, keep the cursor at the end of the syllable.
void beforeKey(lv_event_t *event)
{
    auto *e = editor(event);
    auto *obj = static_cast<lv_obj_t *>(lv_event_get_current_target(event));
    auto id = lv_buttonmatrix_get_selected_button(obj);
    const char *key = id == LV_BUTTONMATRIX_BUTTON_NONE ? nullptr : lv_buttonmatrix_get_button_text(obj, id);
    if (!key) return;
    if (obj != e->keyboard) {
        if (id && id <= LV_IME_PINYIN_CAND_TEXT_NUM) {
            if (*key == ' ') lv_event_stop_processing(event);
            else e->syllable = 0;
        }
        return;
    }
    if (!strcmp(key, LV_SYMBOL_BACKSPACE)) {
        if (e->syllable) --e->syllable;
    } else if (lv_textarea_get_cursor_pos(e->edit) >= Limit || e->syllable >= 7) {
        lv_event_stop_processing(event);
        return;
    } else if (e->ime) ++e->syllable;
    // Hide stale matches if an invalid syllable has no candidates.
    if (e->ime) lv_obj_add_flag(lv_ime_pinyin_get_cand_panel(e->ime), LV_OBJ_FLAG_HIDDEN);
}

bool makeKeys(Editor *e, Mode mode)
{
    static const char *const phonetic[] = {
        "q","w","e","r","t","y","u","i","o","p","\n",
        "a","s","d","f","g","h","j","k","l","\n",
        "z","x","c","v","b","n","m",LV_SYMBOL_BACKSPACE,""
    };
    static const char *const lowercase[] = {
        "q","w","e","r","t","y","u","i","o","p","\n",
        "a","s","d","f","g","h","j","k","l","\n",
        "z","x","c","v","b","n","m",LV_SYMBOL_BACKSPACE,"\n",
        "@","_"," ","-",".",""
    };
    static const char *const uppercase[] = {
        "Q","W","E","R","T","Y","U","I","O","P","\n",
        "A","S","D","F","G","H","J","K","L","\n",
        "Z","X","C","V","B","N","M",LV_SYMBOL_BACKSPACE,"\n",
        "@","_"," ","-",".",""
    };
    static const char *const digits[] = {
        "1","2","3","4","5","\n","6","7","8","9","0","\n",
        "#","-","."," ",LV_SYMBOL_BACKSPACE,""
    };
    static const char *const *const maps[] = {phonetic, lowercase, uppercase, digits};
    constexpr auto before = static_cast<lv_event_code_t>(LV_EVENT_VALUE_CHANGED | LV_EVENT_PREPROCESS);
    destroyKeys(e);
    e->mode = mode;
    lv_buttonmatrix_clear_button_ctrl_all(e->modes, LV_BUTTONMATRIX_CTRL_CHECKED);
    lv_buttonmatrix_set_button_ctrl(e->modes, mode, LV_BUTTONMATRIX_CTRL_CHECKED);
    auto *kbd = e->keyboard = lv_keyboard_create(e->root);
    if (!kbd) return false;
    const int y = mode == Pinyin ? 162 : 110;
    matrix(kbd, y, e->width, e->height - y - 28, &lv_font_montserrat_20);
    lv_keyboard_set_textarea(kbd, e->edit);
    // Per-instance maps. lv_keyboard_set_map would change every app's keyboard.
    lv_buttonmatrix_set_map(kbd, maps[mode]);
    if (mode == Lower || mode == Upper) lv_buttonmatrix_set_button_width(kbd, 29, 4);
    if (mode != Number) lv_buttonmatrix_set_button_width(kbd, 26, 2);
    if (!lv_obj_add_event_cb(kbd, beforeKey, before, e)) return false;
    if (mode != Pinyin) return true;
    e->ime = lv_ime_pinyin_create(e->root);
    if (!e->ime) return false;
    lv_obj_set_style_text_font(e->ime, &hosino_chat_font_16, 0);
    lv_ime_pinyin_set_keyboard(e->ime, kbd);
    lv_ime_pinyin_set_mode(e->ime, LV_IME_PINYIN_MODE_K26);
    auto *row = lv_ime_pinyin_get_cand_panel(e->ime);
    if (!row) return false;
    matrix(row, 110, e->width, 46, &hosino_chat_font_16);
    return lv_obj_add_event_cb(row, beforeKey, before, e) != nullptr;
}

void complete(Editor *e, const char *phrase)
{
    auto done = e->done;
    e->done = nullptr;
    if (done) done(e->context, phrase);
}

void switchMode(lv_event_t *event)
{
    auto *e = editor(event);
    const uint32_t id = lv_buttonmatrix_get_selected_button(e->modes);
    if (id > Clear || id == static_cast<unsigned>(e->mode)) return;
    if (id == Clear) lv_textarea_set_text(e->edit, "");
    if (!makeKeys(e, id == Clear ? e->mode : static_cast<Mode>(id))) complete(e, nullptr);
}

void finish(lv_event_t *event)
{
    auto *e = editor(event);
    const bool submit = lv_event_get_current_target(event) == e->search;
    const char *query = lv_textarea_get_text(e->edit);
    if (submit && !*query) return;
    complete(e, submit ? query : nullptr);
}
} // namespace

static lv_obj_t *makeEditor(lv_obj_t *parent, void (*done)(void *, const char *), void *ctx, bool note)
{
    if (!parent || !done) return nullptr;
    lv_obj_update_layout(parent);
    const int w = lv_obj_get_content_width(parent), h = lv_obj_get_content_height(parent);
    if (w < 320 || h < 320) return nullptr;
    Editor *e = new (std::nothrow) Editor{};
    if (!e) return nullptr;
    auto root = e->root = lv_obj_create(parent);
    if (!root || !lv_obj_add_event_cb(root, [](lv_event_t *ev) {
            auto *state = editor(ev);
            destroyKeys(state);
            delete state;
        }, LV_EVENT_DELETE, e)) {
        if (root) lv_obj_delete(root);
        delete e;
        return nullptr;
    }
    e->width = w; e->height = h; e->done = done; e->context = ctx;
    lv_obj_remove_style_all(root);
    lv_obj_remove_flag(root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(root, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_flag(root, LV_OBJ_FLAG_FLOATING);
    lv_obj_add_flag(root, LV_OBJ_FLAG_CLICKABLE);
    box(root, 0, 0, w, h);
    lv_obj_set_style_bg_color(root, lv_color_hex(0x101016), 0);
    lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
    auto ta = e->edit = lv_textarea_create(root);
    if (!ta) { lv_obj_delete(root); return nullptr; }
    lv_textarea_set_one_line(ta, true);
    lv_textarea_set_max_length(ta, Limit);
    lv_textarea_set_cursor_click_pos(ta, false);
    lv_textarea_set_placeholder_text(ta, note ? "写下此刻的想法" : "输入关键词");
    lv_obj_set_style_text_font(ta, &hosino_chat_font_16, 0);
    lv_obj_set_style_bg_color(ta, lv_color_hex(Surface), 0);
    lv_obj_set_style_text_color(ta, lv_color_white(), 0);
    box(ta, 86, 6, w - 172, 46);
    for (int i = 0; i < 2; ++i) {
        auto *button = lv_button_create(root);
        auto *text = button ? lv_label_create(button) : nullptr;
        if (!text || !lv_obj_add_event_cb(button, finish, LV_EVENT_CLICKED, e)) {
            lv_obj_delete(root); return nullptr;
        }
        if (i) e->search = button;
        box(button, i ? w - 80 : Margin, 6, 68, 46);
        lv_obj_set_style_bg_color(button, lv_color_hex(i ? Accent : Surface), 0);
        lv_obj_set_style_text_font(text, &hosino_chat_font_16, 0);
        lv_obj_set_style_text_color(text, lv_color_white(), 0);
        lv_label_set_text_static(text, i ? (note ? "保存" : "搜索") : "取消");
        lv_obj_center(text);
    }
    static const char *const modes[] = {"拼音", "abc", "ABC", "123", "清空", ""};
    e->modes = lv_buttonmatrix_create(root);
    if (!e->modes) { lv_obj_delete(root); return nullptr; }
    matrix(e->modes, 58, w, 46, &hosino_chat_font_16);
    lv_buttonmatrix_set_map(e->modes, modes);
    lv_buttonmatrix_set_button_ctrl_all(e->modes, LV_BUTTONMATRIX_CTRL_NO_REPEAT);
    if (!lv_obj_add_event_cb(e->modes, switchMode, LV_EVENT_VALUE_CHANGED, e) || !makeKeys(e, Pinyin)) {
        lv_obj_delete(root); return nullptr;
    }
    return root;
}

lv_obj_t *dy_keyboard_create(lv_obj_t *parent, void (*done)(void *, const char *), void *ctx)
{
    return makeEditor(parent, done, ctx, false);
}

lv_obj_t *dy_keyboard_create_note(lv_obj_t *parent, void (*done)(void *, const char *), void *ctx)
{
    return makeEditor(parent, done, ctx, true);
}
