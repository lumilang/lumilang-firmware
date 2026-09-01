idf_component_register(
    SRCS "cap_wol.c"
    INCLUDE_DIRS "include"
    REQUIRES cap_tcp lwip
)
