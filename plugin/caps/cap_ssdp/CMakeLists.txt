idf_component_register(
    SRCS "cap_ssdp.c"
    INCLUDE_DIRS "include"
    REQUIRES cap_tcp lwip esp_timer
)
