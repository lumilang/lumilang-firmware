idf_component_register(
    SRCS "mqtt_link.c"
    REQUIRES plug cap_control cap_tcp mqtt
)

# The broker, the identity and the secret are arguments to a build, not
# constants in a source file: the same tree composes a panel that dials a
# customer's broker and a panel that dials nothing. A set built without
# MQTT_LINK_URI refuses to start this plugin and says so, rather than coming up
# quietly pointed at nowhere.
#
# The secret being here at all is the spike showing: a credential compiled into
# an image is a credential in every copy of that image and in every build log
# that echoed the command. It belongs in NVS, written once at provisioning
# beside the Wi-Fi credentials this panel already stores there.
foreach(var MQTT_LINK_URI MQTT_LINK_ID MQTT_LINK_PASS)
    if(DEFINED ENV{${var}})
        target_compile_definitions(${COMPONENT_LIB} PRIVATE
                                   ${var}="$ENV{${var}}")
    endif()
endforeach()

# The channel's line length is the device's, decided by the target and handed
# to the core's UART reader by plugc. This transport reads it from the same
# place rather than keeping a second idea of how long a command may be.
if(SIM_LINE_MAX)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE
                               MQTT_LINK_LINE_MAX=${SIM_LINE_MAX})
endif()

# How often the panel publishes what it has left, in seconds; 0 turns it off.
# A build argument rather than a constant because the right interval is a
# property of what is being investigated - a leak that takes days wants
# minutes, a crash under load might want ten seconds - and neither belongs in
# a source file. The default is in mqtt_link.c with the reasoning beside it.
if(DEFINED ENV{MQTT_LINK_HEALTH_S})
    target_compile_definitions(${COMPONENT_LIB} PRIVATE
                               MQTT_LINK_HEALTH_S=$ENV{MQTT_LINK_HEALTH_S})
endif()

# The broker's CA, embedded from wherever MQTT_LINK_CA points. Copied to a
# fixed name first so the symbol the C file declares does not depend on what
# the file was called on the machine that built it.
if(DEFINED ENV{MQTT_LINK_CA})
    configure_file("$ENV{MQTT_LINK_CA}"
                   "${CMAKE_CURRENT_BINARY_DIR}/broker_ca.pem" COPYONLY)
    target_add_binary_data(${COMPONENT_LIB}
                           "${CMAKE_CURRENT_BINARY_DIR}/broker_ca.pem" TEXT)
else()
    message(FATAL_ERROR
            "mqtt-link: set MQTT_LINK_CA to the broker's CA certificate. "
            "There is no build that skips verification: a panel that trusts "
            "any certificate is a panel anyone on the path can drive.")
endif()
