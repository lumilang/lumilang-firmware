cmake_minimum_required(VERSION 3.16)
# @req HW-220. The one image that turns CONFIG_BOARD_IO_STORAGE on: a bench app, built by hand (idf.py -DIDF_TARGET=<chip> build) and run in QEMU or on a board.
list(APPEND EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/..")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(board-storage-bench)
include(${CMAKE_CURRENT_LIST_DIR}/../../../tools/ccache_namespace.cmake)
