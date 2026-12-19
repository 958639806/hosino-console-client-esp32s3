idf_component_register(SRCS "HosinoDouyin.cpp" "DyIcons.c" "dy_library.cpp" "HosinoHongguo.cpp" "hg_progress.cpp" "hg_journal.cpp" "dy_media.cpp" "dy_control.cpp" "dy_keyboard.cpp"
    INCLUDE_DIRS "."
    REQUIRES brookesia_core hosino_media_player lvgl freertos esp_wifi heap
    PRIV_REQUIRES storage_service BiliBili VideoPlayer hosino_ui_fonts hosino_chat_fonts hosino_buttons
                  hosino_bili_provision gmf_io esp_http_client mbedtls json esp_timer bsp_extra nvs_flash
                  esp32_s3_touch_amoled_2_16)
target_compile_options(${COMPONENT_LIB} PRIVATE -Os -Wno-missing-field-initializers)
