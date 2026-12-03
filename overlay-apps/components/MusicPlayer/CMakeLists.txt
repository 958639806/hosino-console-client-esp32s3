idf_component_register(
    SRCS "MusicPlayer.cpp" "gui_music/lv_demo_music.cpp" "assets/img_app_musicplayer.c"
         "CloudMusic.cpp" "CloudMusicClient.cpp" "CloudMusicOffline.cpp" "assets/cloud_music_icon.c"
    INCLUDE_DIRS "."
    REQUIRES brookesia_core bsp_extra storage_service hosino_ui_fonts hosino_media_player
             hosino_chat_fonts esp_http_client mbedtls json nvs_flash esp_timer hosino_bili_provision
    PRIV_REQUIRES gmf_io hosino_jpegdec
)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-missing-field-initializers)
set_property(SOURCE CloudMusicClient.cpp CloudMusicOffline.cpp APPEND PROPERTY COMPILE_OPTIONS -Os)
