# @req HW-1
# @req PLG-5
cmake_minimum_required(VERSION 3.16)
include("${CMAKE_CURRENT_LIST_DIR}/../tools/emulator_broker.cmake")   # before any component reads the environment

# The plugin set identifier travels in the app version string, so the
# hourly manifest check in panel_ota.c compares plugin sets with the
# version comparison it already has (OTA-3) instead of growing a second update
# path. plugc.py sets this; a hand-run `idf.py build` gets the default and says
# so, which is what an uncomposed panel application is.
#
# The elseif is not a nicety. A plain `set()` shadows the cache, so it also ate
# the -DPROJECT_VER the build workflow passes - and an image that calls itself
# 0.1.0+uncomposed while the manifest beside it names a commit is an image
# every panel in the field downloads again, every minute, forever. Whoever
# names a version explicitly means it; the default is only a default.
#
# `.dev` after the set is OTA-5's mark of a hand build, and an uncomposed
# image is one by definition: mksite.py refuses to publish it, so the only
# place it runs is a bench, where the store replacing it a minute after it
# boots is the thing that requirement exists to stop. @req OTA-5
if(DEFINED ENV{PLUG_SET_VERSION})
    set(PROJECT_VER "$ENV{PLUG_SET_VERSION}")
elseif(NOT PROJECT_VER)
    set(PROJECT_VER "0.1.0+uncomposed.dev")
endif()

# @req HW-34. The fingerprint and the screen proof are one module with the probe's.
list(APPEND EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../components/board_fp")
list(APPEND EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../lumilang/ports/esp-idf/lumilang")   # the engine (FMT-12)
list(APPEND EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../lumilang/ports/esp-idf/lwjson")   # one JSON stream parser for luminode and json_stream
# @req HW-64. So are the display buses, the panel and touch drivers and the I2C buses.
list(APPEND EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../components/board_io")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# @req UI-90. PANEL_STACK_GRAPH=1 has every object write its call graph with
# each function's stack frame (<obj>.ci), which tools/stackbound.py walks to
# bound a task's worst-case stack. Code generation is unchanged. A ccache hit
# before 4.10 restores the object without its .ci, so below 4.10 this build
# skips ccache (project() is a macro, so this shadows idf.py's -DCCACHE_ENABLE);
# stackbound fails on a missing or stale .ci either way.
if(DEFINED ENV{PANEL_STACK_GRAPH})
    idf_build_set_property(COMPILE_OPTIONS "-fcallgraph-info=su" APPEND)
    execute_process(COMMAND ccache --version OUTPUT_VARIABLE ccache_banner ERROR_QUIET)
    string(REGEX MATCH "version ([0-9]+\\.[0-9]+)" ccache_banner "${ccache_banner}")
    if(NOT CMAKE_MATCH_1 OR CMAKE_MATCH_1 VERSION_LESS 4.10)
        set(CCACHE_ENABLE OFF)
    endif()
endif()
project(panel)
include(${CMAKE_CURRENT_LIST_DIR}/../tools/ccache_namespace.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/../tools/quiet_secrets.cmake)
idf_build_get_property(chip IDF_TARGET)
if(chip STREQUAL "esp32p4")   # 16 KB of the JPEG driver's own error texts: image_decode logs the esp_err_t of a refused picture (HW-185)
    idf_component_get_property(codec_library esp_driver_jpeg COMPONENT_LIB)
    target_compile_definitions(${codec_library} PRIVATE LOG_LOCAL_LEVEL=0)
endif()
# What runs once a message, a tap, a start or an update, never per frame or pixel: -Os, where the PSRAM images' -O2 spent
# flash on it. `hot` names a component's sources that stay at the image's level: the way of a touch and of a picture to the glass.
function(built_for_size component)
    cmake_parse_arguments(PARSE_ARGV 1 cold "" "" "HOT")
    idf_build_get_property(build_components BUILD_COMPONENTS)
    if(NOT component IN_LIST build_components)
        return()
    endif()
    idf_component_get_property(library ${component} COMPONENT_LIB)
    get_target_property(sources ${library} SOURCES)
    foreach(source IN LISTS sources)
        get_filename_component(name "${source}" NAME)
        if(name MATCHES "[.]c$" AND NOT name IN_LIST cold_HOT)
            set_property(SOURCE "${source}" TARGET_DIRECTORY ${library} APPEND PROPERTY COMPILE_OPTIONS -Os)
        endif()
    endforeach()
endfunction()
if(CONFIG_COMPILER_OPTIMIZATION_PERF)
    foreach(component board_fp calculator cap_control cap_ident cap_keep cap_network cap_plugins cap_ssdp cap_tcp cap_time cap_wol cap_ws
                      chainload clock_faces example_browser hex_text launcher local_edit lumilang_remote mqtt_link plug plugin_manager pluginfs pluginfs_esp python_host)
        built_for_size(${component})
    endforeach()
    built_for_size(main HOT dma_chunk.c fps_overlay.c gesture.c panel_brightness.c panel_display.c panel_gesture.c panel_input.c panel_rotation.c panel_xpt2046.c pass_gauge.c)
    built_for_size(board_io HOT board_io_dsi.c board_io_flush_cost.c board_io_frame_gate.c board_io_orient.c board_io_panel.c board_io_rgb.c board_io_rgb666.c
                                board_io_touch.c board_io_touch_spi.c dcs_panel.c epd_colour.c epd_panel.c epd_parallel.c)
    # ESP-IDF's: once a connection, a request, a stored setting or an update. Wi-Fi's password hash keeps its speed.
    foreach(component app_update bootloader_support efuse esp_adc esp_driver_ledc esp_event esp_http_client esp_http_server esp_https_ota
                      esp_netif esp-tls espressif__mqtt http_parser nvs_flash tcp_transport)
        built_for_size(${component})
    endforeach()
    built_for_size(wpa_supplicant HOT fastpbkdf2.c fastpsk.c crypto_mbedtls.c crypto_mbedtls-rsa.c sha1-pbkdf2.c)
endif()
