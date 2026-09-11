idf_component_register(
    SRCS "json_stream.c" "json_stream_plug.c" "third_party/jsonsl/jsonsl.c"
    INCLUDE_DIRS "include" "third_party/jsonsl"
    REQUIRES plug
)

# jsonsl is a vendored third-party C library (see third_party/jsonsl/LICENSE),
# not this tree's own code - -Wall/-Werror on it would fight upstream's own
# style rather than catch a real bug here, the same reasoning cap_wasm's
# CMakeLists.txt gives for the managed WAMR component it pulls in.
set_source_files_properties(
    "third_party/jsonsl/jsonsl.c"
    PROPERTIES COMPILE_OPTIONS "-Wno-unused-parameter;-Wno-sign-compare"
)
