# The pixel kernels (panel/main/pixel_kernels) against their scalar references, on QEMU esp32s3 and esp32c3:
# python3 panel/test/test_vector_kernels.py [--target esp32s3|esp32c3]
cmake_minimum_required(VERSION 3.22)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(MINIMAL_BUILD ON)
project(vector_kernels)
