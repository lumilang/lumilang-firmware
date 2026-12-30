cmake_minimum_required(VERSION 3.16)
# @req HW-64. The display buses, panel and touch drivers the panel drives too.
list(APPEND EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../components/board_io")
list(APPEND EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../components/board_fp")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# @req CI-59. The version is a hash of the image's inputs, not the commit: the same inputs build the same bytes.
if(NOT DEFINED PYTHON)
    set(PYTHON python3)
endif()
execute_process(COMMAND ${PYTHON} "${CMAKE_CURRENT_LIST_DIR}/../tools/probe_version.py"
                OUTPUT_VARIABLE PROJECT_VER OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE version_failed)
if(version_failed)
    message(FATAL_ERROR "probe: tools/probe_version.py failed, so the image has no version")
endif()
# board_io lies outside the project, so the reproducible build's maps (project, build directory, ESP-IDF) miss its
# paths in the ELF, whose sha256 the page compares.
get_filename_component(components_directory "${CMAKE_CURRENT_LIST_DIR}/../components" ABSOLUTE)
idf_build_set_property(COMPILE_OPTIONS "-ffile-prefix-map=${components_directory}=/components" APPEND)
if(DEFINED ENV{PROBE_QEMU})
    idf_build_set_property(INCLUDE_DIRECTORIES "${CMAKE_CURRENT_LIST_DIR}/main/qemu" APPEND)   # soc/reg_base.h (HW-8)
endif()
project(board-probe)
include(${CMAKE_CURRENT_LIST_DIR}/../tools/ccache_namespace.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/../tools/quiet_secrets.cmake)
# @req HW-98. The probe draws black and white only: board_io's tri-colour path (HW-46) stays out of its image.
idf_component_get_property(board_io_library board_io COMPONENT_LIB)
target_compile_definitions(${board_io_library} PRIVATE PANEL_EPD_COLOUR=0)
