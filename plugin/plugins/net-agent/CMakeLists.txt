idf_component_register(
    SRCS "net_agent.c"
    REQUIRES plug cap_control cap_tcp cap_tls cap_https cap_ssdp
             esp_netif esp_wifi mbedtls
)

# How much one frame carries. A build knob because the right answer is a
# property of the board: two buffers this size live in .bss for the life of the
# image, which is real money on a C3 next to the LVGL buffers and nothing at
# all on an S3 with PSRAM. plugc passes it from the target.
if(NET_AGENT_IO_CAP)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE
                               NET_AGENT_IO_CAP=${NET_AGENT_IO_CAP})
endif()
