# The LVGL pool of the PSRAM tier (HW-55) on QEMU esp32s3, with and without PSRAM:
# python3 panel/test/test_pool_s3.py
cmake_minimum_required(VERSION 3.22)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(MINIMAL_BUILD ON)
project(pool_s3)
include(${CMAKE_CURRENT_LIST_DIR}/../../../tools/ccache_namespace.cmake)
