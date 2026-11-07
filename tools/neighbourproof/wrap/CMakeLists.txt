# tools/neighbourproof's QEMU proof only (plugc's PLUG_DEBUG_COMPONENTS): pulls cap_neighbours and cap_tcp into the image,
# counts which task each etharp call comes from, and, when NEIGHBOURS_PROOF_MODE=deadline, makes every port check
# take 2.5 s (a stack that does not honour its timeout). No release build names this directory. @req NET-8
idf_component_register(SRCS "proof_wrap.c" REQUIRES cap_neighbours cap_tcp lwip freertos)
target_compile_definitions(${COMPONENT_LIB} PRIVATE NEIGHBOURS_PROOF_MODE_TEXT="$ENV{NEIGHBOURS_PROOF_MODE}")
target_link_libraries(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=etharp_request" "-Wl,--wrap=etharp_find_addr" "-Wl,--wrap=cap_tcp_probe" "-Wl,--wrap=vTaskDelete"
    "-Wl,-u,__wrap_etharp_request" "-Wl,-u,__wrap_etharp_find_addr" "-Wl,-u,__wrap_cap_tcp_probe" "-Wl,-u,__wrap_vTaskDelete")
