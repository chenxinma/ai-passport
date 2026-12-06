# 伴读 bandu 设备端应用。
# 基线 demo 源文件(main/demo_*.c、ui_pixel*.c)保留在树上作参考并支撑 host 测试,
# 但不参与本应用固件编译(见 AGENTS.md 强制 UI 重设计要求)。
if(NOT EXISTS "${CMAKE_CURRENT_LIST_DIR}/app_config.h")
    message(FATAL_ERROR
        "main/app_config.h is missing. Copy main/app_config.example.h to "
        "main/app_config.h and fill in your Wi-Fi credentials and backend URI. "
        "app_config.h holds credentials and must never be committed.")
endif()

idf_component_register(
    SRCS "main.c"
         "voice_proto.c"
         "voice_turn.c"
         "app_net.c"
         "app_audio_io.c"
         "app_ui.c"
    INCLUDE_DIRS "."
    REQUIRES bsp esp_event esp_http_client esp_hw_support esp_netif esp_timer esp_wifi nvs_flash esp_websocket_client
)

# 应用字库(生成命令与字符清单见 assets/fonts/README.md)。
target_sources(${COMPONENT_LIB} PRIVATE
    "${CMAKE_CURRENT_LIST_DIR}/../assets/fonts/app_font_16.c"
    "${CMAKE_CURRENT_LIST_DIR}/../assets/fonts/app_font_24.c"
)
