# Main inherits every component's public include directories. Only this
# directory needs response files to stay below Windows CreateProcess's limit;
# keep other component command lines unchanged for incremental builds.
if(CMAKE_HOST_WIN32 AND CMAKE_GENERATOR MATCHES "Ninja")
    set(CMAKE_NINJA_FORCE_RESPONSE_FILE ON)
endif()

option(HOSINO_INSTALL_MEDIA_SAMPLES "Embed and install original SD test samples" OFF)
option(HOSINO_CODEX_WATCH "Install Codex on the Apps desktop" ON)
option(HOSINO_CO5300_SCANLINE_PROBE "Read CO5300 scanline at boot before starting LVGL" OFF)
option(HOSINO_TE_GPIO_PROBE "Measure the panel TE signal on GPIO44 without synchronizing display transfers" OFF)
option(HOSINO_TE_SYNC "Synchronize all LVGL updates to the CO5300 TE signal on GPIO44" OFF)
option(HOSINO_TE_ASYNC "Render into PSRAM while a separate task presents completed updates at TE" OFF)
option(HOSINO_TE_STOCK_SINGLE "Use the standard panel flush with one LVGL draw buffer and TE pacing" OFF)
option(HOSINO_APPS_BUFFER_64 "Test double 64-row buffers on the 480x480 Apps firmware" OFF)

if(HOSINO_TE_SYNC AND (HOSINO_TE_GPIO_PROBE OR CONFIG_HOSINO_DISPLAY_CORNERS OR NOT CONFIG_HOSINO_DISPLAY_BUFFERED))
    message(FATAL_ERROR "TE synchronization requires the buffered display and excludes GPIO probe and corner clipping")
endif()
if(HOSINO_TE_ASYNC AND NOT HOSINO_TE_SYNC)
    message(FATAL_ERROR "Asynchronous TE presentation requires HOSINO_TE_SYNC")
endif()
if(HOSINO_TE_STOCK_SINGLE AND (HOSINO_TE_SYNC OR HOSINO_TE_GPIO_PROBE OR CONFIG_HOSINO_DISPLAY_CORNERS OR NOT CONFIG_HOSINO_DISPLAY_BUFFERED))
    message(FATAL_ERROR "Single-buffer TE needs the buffered BSP setup and exclusive ownership of TE pacing")
endif()

idf_component_register(
    SRCS "main.cpp" "hosino_bili_media.cpp" "qspi_clock_override.c" "hosino_sdcard_override.c" "hosino_lvgl_memory.c" "hosino_touch_override.c"
    INCLUDE_DIRS ".")

if(HOSINO_CODEX_WATCH)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE HOSINO_CODEX_WATCH=1)
    if(CMAKE_HOST_WIN32 AND CMAKE_C_COMPILER_ID STREQUAL "GNU")
        # Xtensa GCC 14.2 can crash compiling the console's variadic parser at -O2.
        idf_component_get_property(console_dir console COMPONENT_DIR)
        idf_component_get_property(console_lib console COMPONENT_LIB)
        set_property(SOURCE "${console_dir}/argtable3/argtable3.c" TARGET_DIRECTORY "${console_lib}"
                     APPEND PROPERTY COMPILE_OPTIONS -O0 -fno-ipa-cp)
    endif()
endif()

# Keep the UI in the current factory partition, without slowing the shared
# video decoder or display. Some app targets register after main.
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    function(hosino_compact_ui)
        foreach(ui_component HosinoConsole CodexWatch Settings BiliBili MusicPlayer)
            idf_component_get_property(ui_lib ${ui_component} COMPONENT_LIB)
            if(TARGET ${ui_lib})
                target_compile_options(${ui_lib} PRIVATE -Os)
            endif()
        endforeach()
    endfunction()
    cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL hosino_compact_ui)
endif()

if(HOSINO_TE_GPIO_PROBE OR HOSINO_TE_SYNC OR HOSINO_TE_STOCK_SINGLE)
    target_sources(${COMPONENT_LIB} PRIVATE "hosino_te_gpio_probe.c")
endif()
if(HOSINO_TE_SYNC OR HOSINO_TE_STOCK_SINGLE)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE HOSINO_TE_GPIO_WAIT=1)
endif()
if(HOSINO_TE_GPIO_PROBE)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE HOSINO_TE_GPIO_PROBE=1)
endif()

if(HOSINO_INSTALL_MEDIA_SAMPLES)
    target_sources(${COMPONENT_LIB} PRIVATE "hosino_media_samples.c")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE HOSINO_INSTALL_MEDIA_SAMPLES=1)
    target_add_binary_data(${COMPONENT_LIB} "media_samples/generated-motion480.avi" BINARY)
    target_add_binary_data(${COMPONENT_LIB} "media_samples/generated-tone.flac" BINARY)
    target_add_binary_data(${COMPONENT_LIB} "media_samples/generated-tone24.flac" BINARY)
endif()

# Force extraction from libmain.a even when the wrapped caller is linked later.
target_link_libraries(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=spi_bus_add_device"
    "-Wl,--undefined=__wrap_spi_bus_add_device")

target_link_libraries(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=bsp_sdcard_mount"
    "-Wl,--undefined=__wrap_bsp_sdcard_mount"
    "-Wl,--wrap=bsp_sdcard_unmount"
    "-Wl,--undefined=__wrap_bsp_sdcard_unmount")

target_link_libraries(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=lv_malloc_core"
    "-Wl,--undefined=__wrap_lv_malloc_core"
    "-Wl,--wrap=lv_realloc_core"
    "-Wl,--undefined=__wrap_lv_realloc_core")

target_link_libraries(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=esp_lcd_new_panel_io_i2c_v2"
    "-Wl,--undefined=__wrap_esp_lcd_new_panel_io_i2c_v2"
    "-Wl,--wrap=esp_lv_adapter_register_touch"
    "-Wl,--undefined=__wrap_esp_lv_adapter_register_touch"
    "-Wl,--wrap=esp_lv_adapter_unregister_touch"
    "-Wl,--undefined=__wrap_esp_lv_adapter_unregister_touch")

if(CONFIG_HOSINO_PERF_DEMO)
    target_sources(${COMPONENT_LIB} PRIVATE "hosino_perf_overlay.c")
    target_link_libraries(${COMPONENT_LIB} INTERFACE
        "-Wl,--wrap=lv_display_flush_ready"
        "-Wl,--undefined=__wrap_lv_display_flush_ready")
endif()

if(CONFIG_HOSINO_DISPLAY_BUFFERED)
    target_sources(${COMPONENT_LIB} PRIVATE "display_buffer_override.c" "hosino_lcd_staging.c")
    if(HOSINO_TE_SYNC)
        target_sources(${COMPONENT_LIB} PRIVATE "hosino_lcd_te_present.c")
        target_compile_definitions(${COMPONENT_LIB} PRIVATE HOSINO_TE_SYNC=1)
    endif()
    if(HOSINO_TE_STOCK_SINGLE)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE HOSINO_TE_STOCK_SINGLE=1)
    endif()
    if(HOSINO_TE_ASYNC)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE HOSINO_TE_ASYNC=1)
        target_sources(${COMPONENT_LIB} PRIVATE "hosino_lcd_video.c")
        target_link_libraries(${COMPONENT_LIB} INTERFACE
            "-Wl,--wrap=lv_draw_finalize_task_creation" "-Wl,--wrap=lv_timer_handler"
            "-Wl,--wrap=spi_bus_initialize")
        if(CONFIG_IDF_TARGET_ESP32S3)
            target_sources(${COMPONENT_LIB} PRIVATE "hosino_lcd_native_copy_s3.S")
        endif()
        target_link_libraries(${COMPONENT_LIB} INTERFACE
            "-Wl,--wrap=esp_lcd_panel_io_tx_param"
            "-Wl,--wrap=spi_device_queue_trans"
            "-Wl,--undefined=__wrap_esp_lcd_panel_io_tx_param")
    endif()
    if(HOSINO_APPS_BUFFER_64)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE HOSINO_APPS_BUFFER_64=1)
    endif()
    if(HOSINO_CO5300_SCANLINE_PROBE)
        target_sources(${COMPONENT_LIB} PRIVATE "hosino_co5300_scanline.c")
        target_compile_definitions(${COMPONENT_LIB} PRIVATE HOSINO_CO5300_SCANLINE_PROBE=1)
    endif()
    target_link_libraries(${COMPONENT_LIB} INTERFACE
        "-Wl,--wrap=esp_lcd_panel_io_tx_color"
        "-Wl,--undefined=__wrap_esp_lcd_panel_io_tx_color")
    target_link_libraries(${COMPONENT_LIB} INTERFACE
        "-Wl,--wrap=esp_lcd_new_panel_io_spi"
        "-Wl,--undefined=__wrap_esp_lcd_new_panel_io_spi"
        "-Wl,--wrap=esp_lv_adapter_register_display"
        "-Wl,--undefined=__wrap_esp_lv_adapter_register_display"
        "-Wl,--wrap=esp_lv_adapter_init"
        "-Wl,--undefined=__wrap_esp_lv_adapter_init")
endif()

if(CONFIG_HOSINO_DISPLAY_CORNERS)
    target_sources(${COMPONENT_LIB} PRIVATE "hosino_corner_clip.c")
endif()

target_compile_options(${COMPONENT_LIB} PUBLIC -Wno-missing-field-initializers)

# Function to get component library
function(get_component_library component_name output_var)
    # Get the exact component name
    idf_build_get_property(build_components BUILD_COMPONENTS)
    set(TARGET_COMPONENT "")
    foreach(COMPONENT ${build_components})
        if(COMPONENT STREQUAL "${component_name}" OR COMPONENT MATCHES "^[^/]+__${component_name}$")
            set(TARGET_COMPONENT ${COMPONENT})
            break()
        endif()
    endforeach()

    # Get the component library
    if(TARGET_COMPONENT STREQUAL "")
        message(FATAL_ERROR "Component '${component_name}' not found.")
    else()
        idf_component_get_property(COMPONENT_LIB ${TARGET_COMPONENT} COMPONENT_LIB)
        set(${output_var} ${COMPONENT_LIB} PARENT_SCOPE)
    endif()
endfunction()

get_component_library("lvgl" LVGL_LIB)
target_compile_options(
    ${LVGL_LIB}
    PUBLIC
        "-Wno-attributes"
)
