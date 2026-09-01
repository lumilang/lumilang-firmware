idf_component_register(
    SRCS "upnp_av.c" "upnp_av_text.c"
    INCLUDE_DIRS "include"
    REQUIRES plug cap_ssdp cap_https
)
