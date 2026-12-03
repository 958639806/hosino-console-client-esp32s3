idf_component_register(
    SRCS "CodexWatch.cpp" "CodexWatchTransport.cpp"
    INCLUDE_DIRS "."
    REQUIRES brookesia_core
    PRIV_REQUIRES esp_http_client esp_hw_support freertos heap json
                  nvs_flash storage_service hosino_ui_fonts hosino_chat_fonts
)
set_property(SOURCE CodexWatch.cpp APPEND PROPERTY COMPILE_OPTIONS -Os)
