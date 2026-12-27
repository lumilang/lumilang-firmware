# An emulator image dials no broker unless the build says so: a lab's login shell sets its own broker, and plugc builds under one.
# panel/CMakeLists.txt includes it before any component reads one; PANEL_SIM_BROKER=1 keeps what the caller set, and
# PANEL_SIM_BROKER=mcp the address of mcp-link alone, never the shell's own broker. @req DEV-13
if(DEFINED ENV{PANEL_SIM} AND NOT "$ENV{PANEL_SIM_BROKER}" MATCHES "^(1|mcp)$")
    unset(ENV{MCP_PAIRING_ADDRESS})
endif()
if(DEFINED ENV{PANEL_SIM} AND NOT "$ENV{PANEL_SIM_BROKER}" STREQUAL "1")
    foreach(setting PANEL_MQTT_URI PANEL_MQTT_USER PANEL_MQTT_PASS PANEL_MQTT_CN PANEL_MQTT_CA
                    MQTT_LINK_URI MQTT_LINK_ID MQTT_LINK_PASS MQTT_LINK_CN MQTT_LINK_CA MQTT_LINK_BUILD_WINS)
        if(DEFINED ENV{${setting}})
            unset(ENV{${setting}})
            set(emulator_broker_dropped TRUE)
        endif()
    endforeach()
    if(emulator_broker_dropped)
        message(STATUS "emulator build: the broker settings of this shell are left out; PANEL_SIM_BROKER=1 builds them in")
    endif()
endif()
