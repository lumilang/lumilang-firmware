# wol_frame.c is the packet without the socket, so a host test can check
# the bytes; cap_wol.c is the two sends and the reason for each.
idf_component_register(
    SRCS "cap_wol.c" "wol_frame.c"
    INCLUDE_DIRS "include"
    REQUIRES cap_tcp lwip
)
