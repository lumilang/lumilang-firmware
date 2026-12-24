cmake_minimum_required(VERSION 3.16)
# @req AUD-1 @req AUD-9. The one image that links board_audio: a bench app for the board BENCH_BOARD names, built by hand (idf.py set-target esp32p4|esp32s3|esp32 build) and flashed by the owner.
list(APPEND EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/.." "${CMAKE_CURRENT_LIST_DIR}/../../board_io")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(board-audio-bench)
include(${CMAKE_CURRENT_LIST_DIR}/../../../tools/ccache_namespace.cmake)
