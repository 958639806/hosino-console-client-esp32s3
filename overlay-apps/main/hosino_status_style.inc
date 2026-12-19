// SPDX-License-Identifier: Apache-2.0
// The 48px top bar leaves 40px of horizontal clearance at both rounded
// corners. The central 100px belong to the non-interactive performance HUD.
{
    auto &bar = desktop_style.display.status_bar.data;
    bar.main.text_font = StyleFont::CUSTOM_SIZE(20, &lv_font_montserrat_20);
    bar.main.text_color = StyleColor::COLOR(0xf4f7ff);
    bar.icon_common_size = StyleSize::SQUARE(28);
    bar.area.data[0].layout_column_pad = 7;
    bar.area.data[1].layout_column_pad = 6;
    // Reserve the native-size outline for the battery cap and lightning bolt.
    bar.flags.enable_battery_icon_common_size = 0;
    bar.battery.icon_data.size = StyleSize::RECT(34, 28);

    // Visual dimensions only. Keep the existing 20px gesture detection strip
    // and motion thresholds, including bottom swipe-and-hold for Recents.
    auto &home_bar = desktop_style.manager.gesture.indicator_bars[static_cast<int>(Gesture::IndicatorBarType::BOTTOM)];
    home_bar.main.size_min = StyleSize::RECT(100, 10);
    home_bar.main.size_max = StyleSize::RECT(164, 10);
    home_bar.main.radius = 5;
    home_bar.main.layout_pad_all = 2;
    home_bar.main.color = StyleColor::COLOR_WITH_OPACITY(0x060914, 50);
    home_bar.indicator.radius = 3;
    home_bar.indicator.color = StyleColor::COLOR_WITH_OPACITY(0xf6f8ff, 232);
    home_bar.animation.scale_back_path_type = StyleAnimation::ANIM_PATH_TYPE_EASE_OUT;
    home_bar.animation.scale_back_time_ms = 192;
}
