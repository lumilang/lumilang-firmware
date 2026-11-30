# @req PLG-59. lwjson at lumilang/engine/deps/lwjson.json's pin (REG-7); json_stream.c compiles its own copy with its own limits and renamed symbols beside luminode.c's.
get_filename_component(HERE "${CMAKE_CURRENT_LIST_DIR}" REALPATH)
include(${HERE}/../../../tools/fetchdep.cmake)
fetchdep(${HERE}/../../../lumilang/engine/deps/lwjson.json)

idf_component_register(
    SRCS "json_stream.c" "json_pick.c"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "${lwjson_SOURCE_DIR}/lwjson/src/include"
)
# Short messages, no hot loop: -Os in every image, where s3's -O2 cost about 840 B more.
target_compile_options(${COMPONENT_LIB} PRIVATE -Os)
