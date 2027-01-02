idf_component_register(
    SRCS "mqtt_link.c" "mqtt_link_server_line.c" "mqtt_link_address.c" "mqtt_link_join.c" "mqtt_link_guest.c" "mqtt_link_tls.c"
    INCLUDE_DIRS "include"
    REQUIRES plug cap_control cap_tcp cap_keep cap_ident hex_text mbedtls json_stream tcp_transport
)
# The LAN browse (a socket), the MAC and the exchange (PSA): the host harness links fakes/fake_join.c instead. @req PROV-2
target_sources(${COMPONENT_LIB} PRIVATE "mqtt_link_lan.c" "mqtt_link_mac.c" "mqtt_link_pair.c" "mqtt_link_abort.c")
set_source_files_properties("mqtt_link_mac.c" "mqtt_link_pair.c" PROPERTIES COMPILE_OPTIONS "-Os")
# plugc passes these when MDNS_TARGET is set (the emulator); without them the browse asks the mDNS group.
if(DEFINED MQTT_LINK_MDNS_ADDRESS)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE MQTT_LINK_MDNS_ADDRESS=${MQTT_LINK_MDNS_ADDRESS}
                               MQTT_LINK_MDNS_PORT=${MQTT_LINK_MDNS_PORT})
endif()
# The core reaches it by a weak name, which pulls nothing from an archive.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-u cap_mqtt_server_line_keep")
target_compile_definitions(${COMPONENT_LIB} PRIVATE CAP_KEEP_ID="mqtt-link")

# The build's fallback broker, identity, secret and cert name; a device provisioned into
# `keep` (uri, id, secret pass, cn) ignores them unless MQTT_LINK_BUILD_WINS (DEV-16). A secret here is
# in every copy of the image and every build log that echoed it (DEV-13).
foreach(var MQTT_LINK_URI MQTT_LINK_ID MQTT_LINK_PASS MQTT_LINK_CN MQTT_LINK_BUILD_WINS)
    if(DEFINED ENV{${var}})
        target_compile_definitions(${COMPONENT_LIB} PRIVATE
                                   ${var}="$ENV{${var}}")
    endif()
endforeach()

# The task's stack for the set's control verbs, from plugc (DEV-54); a build without it keeps 12,288.
if(MQTT_LINK_VERB_STACK)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE MQTT_LINK_VERB_STACK=${MQTT_LINK_VERB_STACK})
endif()

# The channel's line length used to be plugc's per-target SIM_LINE_MAX - the
# bench console's figure, sized for sim_control.c's whole-LumiLang-document
# verbs (PANEL_SIM-only, never linked into a hardware image). That put a
# 21,912-byte buffer on esp32s3 for a transport that, on real hardware,
# never carries anything past ctrl_channel.c's built-in verbs. mqtt_link.c
# now sizes MQTT_LINK_LINE_MAX itself, from what this transport actually
# has to carry; see the comment there. Nothing here overrides it.

# How often the panel publishes what it has left, in seconds; 0 turns it off.
# A build argument rather than a constant because the right interval is a
# property of what is being investigated - a leak that takes days wants
# minutes, a crash under load might want ten seconds - and neither belongs in
# a source file. The default is in mqtt_link.c with the reasoning beside it.
if(DEFINED ENV{MQTT_LINK_HEALTH_S})
    target_compile_definitions(${COMPONENT_LIB} PRIVATE
                               MQTT_LINK_HEALTH_S=$ENV{MQTT_LINK_HEALTH_S})
endif()

# The keepalive in seconds, for a bench that waits out a dead broker (panel/test/qemu_dead_broker.py); the default
# and its reasoning are in mqtt_link.c.
if(DEFINED ENV{MQTT_LINK_KEEPALIVE_S})
    target_compile_definitions(${COMPONENT_LIB} PRIVATE
                               MQTT_LINK_KEEPALIVE_SECONDS=$ENV{MQTT_LINK_KEEPALIVE_S})
endif()

# The broker's CA, embedded from wherever MQTT_LINK_CA points. Copied to a
# fixed name first so the symbol the C file declares does not depend on what
# the file was called on the machine that built it.
#
# @req DEV-13
# A plaintext broker has nothing to verify, and a build that names no broker
# has nothing to dial; neither has a certificate to embed, and demanding one
# anyway produced placeholder CAs in people's build directories, which is worse
# than an honest stub. So a `mqtt://` or `ws://` URI, or no URI at all, links a one-line
# stub where the certificate would be - the C file's symbol still resolves,
# esp-mqtt never reads it on a TCP transport, and `strings` on the image says
# what it is. An `mqtts://` URI without a CA still refuses, because that is the
# case the refusal was written for.
set(_broker_ca "${CMAKE_CURRENT_BINARY_DIR}/broker_ca.pem")
if(DEFINED ENV{MQTT_LINK_CA})
    configure_file("$ENV{MQTT_LINK_CA}" "${_broker_ca}" COPYONLY)
    target_add_binary_data(${COMPONENT_LIB} "${_broker_ca}" TEXT)
elseif(NOT DEFINED ENV{MQTT_LINK_URI} OR "$ENV{MQTT_LINK_URI}" MATCHES "^(mqtt|ws)://")
    file(WRITE "${_broker_ca}"
         "# mqtt-link: no broker CA embedded - plaintext or no broker (DEV-13)\n")
    target_add_binary_data(${COMPONENT_LIB} "${_broker_ca}" TEXT)
    message(STATUS "mqtt-link: plaintext or no broker URI, no CA embedded (DEV-13)")
else()
    message(FATAL_ERROR
            "mqtt-link: set MQTT_LINK_CA to the broker's CA certificate. "
            "There is no TLS build that skips verification: a panel that "
            "trusts any certificate is a panel anyone on the path can drive.")
endif()
