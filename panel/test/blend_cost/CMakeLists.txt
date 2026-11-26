# LumiLang's blend functions, cut verbatim from the engine and run on QEMU (esp32s3 at -O2, esp32c3 at -Os), counting retired instructions a pixel:
# python3 panel/test/test_blend_cost.py [esp32s3|esp32c3]
cmake_minimum_required(VERSION 3.22)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(MINIMAL_BUILD ON)
project(blend_cost)
include(${CMAKE_CURRENT_LIST_DIR}/../../../tools/ccache_namespace.cmake)
