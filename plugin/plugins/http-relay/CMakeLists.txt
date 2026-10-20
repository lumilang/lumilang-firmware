idf_component_register(
    SRCS "http_relay.c" "http_relay_frames.c"
    INCLUDE_DIRS "include"
    REQUIRES plug cap_control cap_https
)
