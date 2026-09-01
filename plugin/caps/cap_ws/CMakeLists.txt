idf_component_register(
    SRCS "cap_ws.c"
    INCLUDE_DIRS "include"
    REQUIRES cap_tcp esp-tls mbedtls lwip esp_hw_support
)
