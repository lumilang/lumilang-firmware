idf_component_register(
    SRCS "cap_tcp.c" "tcp_posix.c"
    INCLUDE_DIRS "include"
    REQUIRES lwip esp_netif esp_eth esp_event
)

# The link this set is composed for. `idf.py -D...` sets a CMake variable, not
# a preprocessor define; turning one into the other is this component's job.
# Undefined, the capability initialises the stack and brings up no interface,
# which is correct on silicon where the link is somebody else's.
if(CAP_TCP_LINK_OPENETH)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CAP_TCP_LINK_OPENETH=1)
endif()
