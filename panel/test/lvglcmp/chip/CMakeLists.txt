# The two arms of panel/test/lvglcmp linked as ESP-IDF images, for the flash and RAM of each arm per chip
# (tools/lvglcensus.py, tools/lumilangcensus.py). LVGLCMP_ARM raw|lumilang, LVGLCMP_TIER 0|1|2: the flashcompare tool builds them.
cmake_minimum_required(VERSION 3.22)
if(NOT DEFINED ENV{LVGLCMP_ARM})
    message(FATAL_ERROR "set LVGLCMP_ARM to raw or lumilang")
endif()
if("$ENV{LVGLCMP_ARM}" STREQUAL "lumilang")
    list(APPEND EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../../../../lumilang/ports/esp-idf/lumilang"
                                     "${CMAKE_CURRENT_LIST_DIR}/../../../../lumilang/ports/esp-idf/lwjson")
endif()
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(MINIMAL_BUILD ON)
project(panel)
include(${CMAKE_CURRENT_LIST_DIR}/../../../../tools/ccache_namespace.cmake)
