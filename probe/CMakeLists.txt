cmake_minimum_required(VERSION 3.16)
# @req HW-64. The display buses, panel and touch drivers the panel drives too.
list(APPEND EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../components/board_io")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(board-probe)
