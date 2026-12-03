idf_component_register(
    SRCS "hosino_airmouse.cpp" "airmouse_motion.c"
    INCLUDE_DIRS "."
    REQUIRES brookesia_core
    PRIV_REQUIRES ble_settings hosino_buttons hosino_ui_fonts hosino_gravity_app nvs_flash
                  waveshare__esp32_s3_touch_amoled_2_16 waveshare__qmi8658 esp_driver_i2c esp_timer
    WHOLE_ARCHIVE
)
