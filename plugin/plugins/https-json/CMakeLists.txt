idf_component_register(
    SRCS "https_json.c" "https_json_plug.c"
    INCLUDE_DIRS "include"
    REQUIRES plug cap_https json_stream
)
