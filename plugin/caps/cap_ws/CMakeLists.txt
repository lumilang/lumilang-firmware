# ws_wire.c is the frame layout and the pin decision with no socket and no
# mbedTLS in it, so plugin/test/test_ws_wire.c can compile it on a host;
# cap_ws.c is the TLS, the upgrade and the I/O around it.
idf_component_register(
    SRCS "cap_ws.c" "ws_wire.c"
    INCLUDE_DIRS "include"
    REQUIRES cap_tcp esp-tls mbedtls lwip esp_hw_support
)
