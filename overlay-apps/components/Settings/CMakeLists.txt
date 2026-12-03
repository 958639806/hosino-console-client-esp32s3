set(PROJ_SRC ${CMAKE_CURRENT_LIST_DIR})

file(GLOB_RECURSE PROJ_SRCS_C ${PROJ_SRC}/*.c)
file(GLOB_RECURSE PROJ_SRCS_CPP ${PROJ_SRC}/*.cpp)

idf_component_register(
    SRCS  ${PROJ_SRCS_C} ${PROJ_SRCS_CPP}
    INCLUDE_DIRS ${PROJ_SRC}
    REQUIRES hosino_ui_fonts brookesia_core esp32_s3_touch_amoled_2_16 driver esp_wifi lwip bsp_extra
             system_status storage_service esp_system esp_hw_support heap esp_timer
             ble_settings app_update esp_app_format spi_flash esp_psram bootloader_support esp_partition nvs_flash
    PRIV_REQUIRES espressif__esp_lvgl_adapter hosino_ui_motion hosino_chat_fonts
)

file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/../brookesia_core/idf_component.yml"
     HOSINO_BROOKESIA_VERSION_LINE REGEX "^version:")
string(REGEX REPLACE "^version:[ \t]*[\"']?([^\"' \r\n]+).*" "\\1"
       HOSINO_BROOKESIA_VERSION "${HOSINO_BROOKESIA_VERSION_LINE}")
target_compile_definitions(${COMPONENT_LIB} PRIVATE
    HOSINO_BROOKESIA_VERSION="${HOSINO_BROOKESIA_VERSION}")

set_source_files_properties(
    ${PROJ_SRCS_CPP}
    PROPERTIES
        COMPILE_FLAGS "-Wno-missing-field-initializers"
)
