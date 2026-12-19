// SPDX-License-Identifier: Apache-2.0
// Full-screen task switcher. The top inset clears the independent FPS overlay,
// and the clear button sits above the global bottom-edge gesture.
{
    auto &recent = desktop_style.display.recents_screen.data;
    recent.main.background_color = StyleColor::COLOR(0x111A31);
    recent.main.layout_top_pad = 38;
    recent.main.layout_row_pad = 4;
    recent.main.layout_bottom_pad = 30;
    recent.memory.main_size = StyleSize::RECT(346, 32);
    recent.memory.main_layout_x_right_offset = 0;
    recent.memory.label_text_font = StyleFont::CUSTOM_SIZE(16, &hosino_font_16);
    recent.memory.label_text_color = StyleColor::COLOR(0xDFE6FD);
    recent.snapshot_table.main_layout_column_pad = 20;
    auto &card = recent.snapshot_table.snapshot;
    card.main_size = StyleSize::RECT(256, 304);
    card.title.main_size = StyleSize::RECT(256, 48);
    card.title.main_layout_column_pad = 8;
    card.title.icon_size = StyleSize::SQUARE(36);
    card.title.text_font = StyleFont::CUSTOM_SIZE(16, &app_title_font);
    card.image.main_size = StyleSize::SQUARE(256);
    card.image.radius = 26;
    recent.trash_icon.default_size = StyleSize::SQUARE(56);
    recent.trash_icon.press_size = StyleSize::SQUARE(49);
    recent.flags.enable_table_scroll_anim = 1;
}
