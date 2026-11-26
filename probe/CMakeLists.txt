cmake_minimum_required(VERSION 3.16)
# @req HW-64. The display buses, panel and touch drivers the panel drives too.
list(APPEND EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../components/board_io")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(board-probe)
include(${CMAKE_CURRENT_LIST_DIR}/../tools/ccache_namespace.cmake)
# @req HW-98. The probe draws black and white only: board_io's tri-colour path (HW-46) stays out of its image.
idf_component_get_property(board_io_library board_io COMPONENT_LIB)
target_compile_definitions(${board_io_library} PRIVATE PANEL_EPD_COLOUR=0)
