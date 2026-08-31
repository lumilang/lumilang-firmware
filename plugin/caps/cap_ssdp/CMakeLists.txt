idf_component_register(
    SRCS "cap_ssdp.c"
    INCLUDE_DIRS "include"
    REQUIRES cap_tcp lwip esp_timer
)

# Where discovery is sent. `idf.py -DCAP_SSDP_ADDR=...` sets a CMake variable,
# which is not a preprocessor define - turning one into the other is this
# component's job, and forgetting it is a build that succeeds and searches the
# multicast group anyway. plugc passes these when SSDP_TARGET is set; with
# neither defined the defaults in cap_ssdp.c win, which is what ships.
if(DEFINED CAP_SSDP_ADDR)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CAP_SSDP_ADDR=${CAP_SSDP_ADDR})
endif()
if(DEFINED CAP_SSDP_PORT)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CAP_SSDP_PORT=${CAP_SSDP_PORT})
endif()
