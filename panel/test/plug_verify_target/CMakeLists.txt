# plug_verify.c on QEMU esp32s3 against the target's PSA crypto: python3 panel/test/test_plug_verify.py --qemu
cmake_minimum_required(VERSION 3.22)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(MINIMAL_BUILD ON)
project(plug_verify_target)
include(${CMAKE_CURRENT_LIST_DIR}/../../../tools/ccache_namespace.cmake)
