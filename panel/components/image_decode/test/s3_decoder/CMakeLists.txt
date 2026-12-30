# @req HW-282. The shipped esp32s3 decoder build against the library's plain C, run in QEMU by run_qemu.py.
cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(s3_decoder)
