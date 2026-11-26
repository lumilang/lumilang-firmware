cmake_minimum_required(VERSION 3.16)
# @req AUD-2. The one image that links board_wakeword: a bench app for the Tab5, built by hand (idf.py -DIDF_TARGET=esp32p4 build) and flashed by the owner.
list(APPEND EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/.." "${CMAKE_CURRENT_LIST_DIR}/../../board_audio" "${CMAKE_CURRENT_LIST_DIR}/../../board_io")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(board-wakeword-bench)
include(${CMAKE_CURRENT_LIST_DIR}/../../../tools/ccache_namespace.cmake)
