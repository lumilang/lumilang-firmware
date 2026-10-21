# MaJerle/lwjson, this plugin's streaming JSON parser - the same pin lumilang's
# luminode.c reads LumiLang documents with (lumilang/engine/deps/lwjson.json, REG-7),
# fetched here rather than a second copy vendored. json_stream.c compiles
# lwjson's one-file stream parser into its own translation unit with its own
# limits and its public symbols renamed (see json_stream.c's header), so
# lumilang's copy and this one coexist in one image.
get_filename_component(HERE "${CMAKE_CURRENT_LIST_DIR}" REALPATH)
include(${HERE}/../../../tools/fetchdep.cmake)
fetchdep(${HERE}/../../../lumilang/engine/deps/lwjson.json)

idf_component_register(
    SRCS "json_stream.c" "json_stream_plug.c"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "${lwjson_SOURCE_DIR}/lwjson/src/include"
    REQUIRES plug
)
