idf_component_register(
    SRCS "cap_tcp.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_netif lwip
)
