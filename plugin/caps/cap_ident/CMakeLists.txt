idf_component_register(
    SRCS "cap_ident.c" "ident_backend_esp.c"
    INCLUDE_DIRS "include"
    REQUIRES cap_time nvs_flash mbedtls
    PRIV_REQUIRES cap_tcp hex_text
)
