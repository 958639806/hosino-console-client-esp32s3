idf_component_register(SRCS "hosino_console_client.cpp" "console_protocol.c" "console_voice_wav.c" "console_wireguard.cpp"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "."
    REQUIRES esp_common
    PRIV_REQUIRES esp_http_client esp-tls esp_netif mbedtls esp_timer freertos heap log lwip nvs_flash
                  bsp_extra hosino_console_auth_store hosino_bili_provision)
target_compile_features(${COMPONENT_LIB} PRIVATE cxx_std_17)
set_property(SOURCE hosino_console_client.cpp APPEND PROPERTY COMPILE_OPTIONS -Os)

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    function(hosino_wireguard_fix_allowed_ip)
        idf_component_get_property(wg_library esphome__wireguard COMPONENT_LIB)
        idf_component_get_property(wg_directory esphome__wireguard COMPONENT_DIR)
        set(wg_source "${wg_directory}/src/wireguardif.c")
        get_target_property(wg_sources "${wg_library}" SOURCES)
        list(FIND wg_sources "${wg_source}" wg_source_index)
        if(wg_source_index EQUAL -1)
            message(FATAL_ERROR "Cannot locate the pinned WireGuard 0.4.8 receive driver")
        endif()

        # 0.4.8 matches the incoming packet's destination against AllowedIPs.
        # Match the authenticated peer's inner IPv4 source instead.
        file(READ "${wg_source}" wg_driver)
        string(REGEX MATCHALL "ip_addr_copy_from_ip4\\(dest, iphdr->dest\\)" wg_anchors "${wg_driver}")
        list(LENGTH wg_anchors wg_anchor_count)
        if(NOT wg_anchor_count EQUAL 1)
            message(FATAL_ERROR "WireGuard 0.4.8 AllowedIPs patch no longer matches its receive driver")
        endif()
        string(REPLACE "ip_addr_copy_from_ip4(dest, iphdr->dest)" "ip_addr_copy_from_ip4(dest, iphdr->src)"
            wg_driver "${wg_driver}")
        set(wg_patched_source "${CMAKE_BINARY_DIR}/hosino-wireguard-fix/wireguardif.c")
        file(CONFIGURE OUTPUT "${wg_patched_source}" CONTENT "${wg_driver}" @ONLY)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${wg_source}")

        list(REMOVE_AT wg_sources ${wg_source_index})
        list(APPEND wg_sources "${wg_patched_source}")
        set_property(TARGET "${wg_library}" PROPERTY SOURCES "${wg_sources}")
    endfunction()
    cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL hosino_wireguard_fix_allowed_ip)
endif()
