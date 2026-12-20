# @req PLG-59. lwjson is the lwjson component (lumilang/ports/esp-idf/lwjson): one copy an image links, shared with luminode.c.
idf_component_register(
    SRCS "json_stream.c" "json_pick.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES lwjson
)
# Short messages, no hot loop: -Os in every image, where s3's -O2 cost about 840 B more.
target_compile_options(${COMPONENT_LIB} PRIVATE -Os)
