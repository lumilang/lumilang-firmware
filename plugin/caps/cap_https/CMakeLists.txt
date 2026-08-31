idf_component_register(
    SRCS "cap_https.c"
    INCLUDE_DIRS "include"
    REQUIRES cap_tcp cap_tls esp_http_client esp-tls
)
