idf_component_register(
    SRCS "ld2410_presence.c" "ld2410.c"
    REQUIRES plug cap_control cap_reading cap_uart esp_timer
)
