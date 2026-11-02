# cap_neighbours.c is the logic a host test runs unchanged; neighbours_backend_lwip.c is lwIP. @req NET-8
idf_component_register(
    SRCS "cap_neighbours.c" "neighbours_backend_lwip.c"
    INCLUDE_DIRS "include"
    REQUIRES cap_tcp
    PRIV_REQUIRES esp_netif esp_timer freertos heap log lwip
)
