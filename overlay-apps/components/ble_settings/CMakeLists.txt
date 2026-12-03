idf_component_register(
    SRCS "ble_settings.c" "hosino_ble_mouse.c" "mouse_battery.cpp"
    INCLUDE_DIRS "include"
    REQUIRES bt nvs_flash esp_timer
    PRIV_REQUIRES system_status
)
