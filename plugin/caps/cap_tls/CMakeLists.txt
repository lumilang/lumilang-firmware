idf_component_register(
    SRCS "cap_tls.c"
    INCLUDE_DIRS "include"
    REQUIRES cap_tcp esp-tls mbedtls
)
