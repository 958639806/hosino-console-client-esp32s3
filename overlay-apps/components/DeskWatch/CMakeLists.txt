idf_component_register(
    SRCS "DeskWatch.cpp" "DeskTransport.cpp" "StationApps.cpp" "StationLink.cpp" "StarSpeech.cpp"
    INCLUDE_DIRS "."
    REQUIRES brookesia_core lvgl
    PRIV_REQUIRES hosino_ui_fonts hosino_chat_fonts hosino_buttons
                  hosino_airmouse esp_http_client esp_timer freertos heap json
                  nvs_flash storage_service espressif__esp_new_jpeg mbedtls esp_hw_support bsp_extra)
target_compile_options(${COMPONENT_LIB} PRIVATE -Os -Wno-missing-field-initializers)
