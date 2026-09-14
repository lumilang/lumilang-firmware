# mnunberg/jsonsl at deps/jsonsl.json's pin, with patches/ applied (REG-7).
get_filename_component(HERE "${CMAKE_CURRENT_LIST_DIR}" REALPATH)
include(${HERE}/../../../tools/fetchdep.cmake)
fetchdep(${HERE}/deps/jsonsl.json)

idf_component_register(
    SRCS "json_stream.c" "json_stream_plug.c" "${jsonsl_SOURCE_DIR}/jsonsl.c"
    INCLUDE_DIRS "include" "${jsonsl_SOURCE_DIR}"
    REQUIRES plug
)

# Upstream's code, held to upstream's warnings rather than this tree's.
set_source_files_properties(
    "${jsonsl_SOURCE_DIR}/jsonsl.c"
    PROPERTIES COMPILE_OPTIONS "-Wno-unused-parameter;-Wno-sign-compare"
)
