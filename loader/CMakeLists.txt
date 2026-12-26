# @req OTA-11 @req OTA-12
# The chain loader: the small image in a 4 MB board's `loader` slot. No LVGL, no display.
cmake_minimum_required(VERSION 3.16)
if(DEFINED ENV{LOADER_VERSION})
    set(PROJECT_VER "$ENV{LOADER_VERSION}")
else()
    set(PROJECT_VER "0.1.0+dev")
endif()
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../panel/components/chainload" "${CMAKE_CURRENT_LIST_DIR}/../panel/components/hex_text")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(chainload)
include(${CMAKE_CURRENT_LIST_DIR}/../tools/ccache_namespace.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/../tools/quiet_secrets.cmake)
