idf_component_register(
    SRCS "net_scan.c" "net_scan_scope.c"
    INCLUDE_DIRS "include"
    REQUIRES plug cap_control cap_tcp esp_timer esp_hw_support
)
