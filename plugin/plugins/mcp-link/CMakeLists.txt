idf_component_register(
    SRCS "mcp_link.c" "mcp_core.c" "mcp_request.c" "mcp_permission.c" "mcp_reply.c" "mcp_wrap.c"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "."
    REQUIRES plug cap_control cap_https cap_tcp cap_time cap_account mqtt_link hex_text mbedtls json_stream esp_timer esp_app_format
)
# Keys, signatures and certificates (PSA, X.509): the host harness links fakes/fake_mcp_frame.c, test_mcp_link.py the real one.
target_sources(${COMPONENT_LIB} PRIVATE "mcp_frame.c")
set_source_files_properties("mcp_frame.c" PROPERTIES COMPILE_OPTIONS "-Os")

# The pairing listener of the MCP service, `mqtts://host:port`; an image built without it says on its page that it offers no pairing.
if(DEFINED ENV{MCP_PAIRING_ADDRESS})
    target_compile_definitions(${COMPONENT_LIB} PRIVATE MCP_PAIRING_ADDRESS="$ENV{MCP_PAIRING_ADDRESS}")
endif()
# The defaults of mcp_values.h that may still change: whether a person is asked, whether the panel's messages are encrypted, and whether an
# agent's screen may be shown on a panel that has a server.
foreach(setting MCP_ASK_ON_PANEL MCP_ENCRYPT_UP MCP_SCREEN_BESIDE_SERVER)
    if(DEFINED ENV{${setting}})
        target_compile_definitions(${COMPONENT_LIB} PRIVATE ${setting}=$ENV{${setting}})
    endif()
endforeach()
# A lab's broker with an authority of its own; without it only the public authorities count.
if(DEFINED ENV{MCP_BROKER_CA})
    configure_file("$ENV{MCP_BROKER_CA}" "${CMAKE_CURRENT_BINARY_DIR}/mcp_broker_ca.pem" COPYONLY)
    target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_BINARY_DIR}/mcp_broker_ca.pem" TEXT)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE MCP_BROKER_CA=1)
endif()

# The core tells a press by hand from an injected one only in an image that asks who pressed. @req SEC-29
idf_build_set_property(COMPILE_DEFINITIONS "-DPANEL_HAND_PRESS=1" APPEND)
# And there every layer of the panel is opened and closed through ctrl_guest.c, whoever opens it: the agent is out while one is up.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=lumilang_layer_load" "-Wl,--wrap=lumilang_overlay_load"
                      "-Wl,--wrap=lumilang_layer_close" "-Wl,--wrap=lumilang_overlay_close")
