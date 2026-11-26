# The PIE blend kernels (panel/main/lvhook/lv_blend_pie.*) against LVGL's own scalar loops, on QEMU esp32s3:
# python3 panel/test/test_blend_pie.py
cmake_minimum_required(VERSION 3.22)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(MINIMAL_BUILD ON)
project(blend_pie)
include(${CMAKE_CURRENT_LIST_DIR}/../../../tools/ccache_namespace.cmake)
