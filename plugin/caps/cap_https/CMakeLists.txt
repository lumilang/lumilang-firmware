idf_component_register(
    SRCS "cap_https.c" "whole_body.c"
    INCLUDE_DIRS "include"
    # mbedtls is here for the MBEDTLS_X509_BADCERT_* flags and the two
    # ALLOC_FAILED codes, which is how "the certificate was rejected" and "the
    # handshake could not allocate" are told apart from each other and from a
    # timeout - esp_http_client reports all three as ESP_ERR_HTTP_CONNECT.
    REQUIRES cap_tcp cap_tls esp_http_client http_parser esp-tls mbedtls esp_timer
)
# A few calls a request, and the TLS and the radio do the work: -Os in every image, as json_stream.
target_compile_options(${COMPONENT_LIB} PRIVATE -Os)
