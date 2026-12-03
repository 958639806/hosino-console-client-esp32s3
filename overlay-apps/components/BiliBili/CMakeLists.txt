idf_component_register(SRCS "BiliBili.cpp" "BiliClient.cpp" "BiliCover.cpp" "BiliDns.c" "BiliKeyShortcuts.cpp" "BiliWatchPrefs.cpp"
                            "BiliOffline.cpp" "BiliSmallScreen.cpp" "BiliSpeech.cpp" "bili_icon.c"
    INCLUDE_DIRS "."
    REQUIRES brookesia_core hosino_media_player hosino_ui_fonts hosino_chat_fonts
             esp_http_client esp_netif esp-tls esp_wifi lwip mbedtls json esp_timer heap freertos gmf_io hosino_bili_provision hosino_jpegdec hosino_buttons
    PRIV_REQUIRES esp32_s3_touch_amoled_2_16 esp_player nvs_flash storage_service hosino_console_client hosino_ui_motion VideoPlayer
    WHOLE_ARCHIVE)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-missing-field-initializers)
set_property(SOURCE BiliClient.cpp APPEND PROPERTY COMPILE_OPTIONS -Os)
