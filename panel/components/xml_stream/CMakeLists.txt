# @req PLG-121. yxml at deps/yxml.json's pin (REG-7), compiled here beside xml_stream.c.
get_filename_component(HERE "${CMAKE_CURRENT_LIST_DIR}" REALPATH)
include(${HERE}/../../../tools/fetchdep.cmake)
fetchdep(${HERE}/deps/yxml.json)

idf_component_register(
    SRCS "xml_stream.c"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "${yxml_SOURCE_DIR}"
)
# Short messages, no hot loop: -Os in every image, as json_stream.
target_compile_options(${COMPONENT_LIB} PRIVATE -Os)
