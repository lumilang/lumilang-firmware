# @req OTA-11 @req OTA-13
set(srcs "loader.c" "network.c" "link.c" "../../panel/main/store_url.c")
idf_component_register(
    SRCS ${srcs}
    INCLUDE_DIRS "." "../../panel/main" "../../plugin/plugins/mqtt-link/include"
    PRIV_REQUIRES chainload app_update esp_http_client esp-tls mbedtls nvs_flash
                  esp_netif esp_event esp_wifi esp_eth esp_partition espressif__mqtt
    EMBED_TXTFILES "${CMAKE_CURRENT_BINARY_DIR}/broker_ca.pem")
# The same origins as the panel (panel/main/CMakeLists.txt): a bench may serve http next to QEMU, a release only https. @req OTA-13
foreach(origin PANEL_STORE_ORIGIN PANEL_FIRMWARE_ORIGIN)
    if(NOT "$ENV{${origin}}" MATCHES "^https?://[^ \"]+/$")
        message(FATAL_ERROR "set ${origin} in the environment (an https URL ending in /, http only for a bench); "
                            "it is '$ENV{${origin}}'")
    endif()
endforeach()
target_compile_definitions(${COMPONENT_LIB}
    PRIVATE PANEL_STORE_ORIGIN="$ENV{PANEL_STORE_ORIGIN}" PANEL_FW_ORIGIN="$ENV{PANEL_FIRMWARE_ORIGIN}")
# The broker CA (fleet-wide, not a device credential): MQTT_LINK_CA, as mqtt-link embeds it.
if(DEFINED ENV{MQTT_LINK_CA})
    configure_file("$ENV{MQTT_LINK_CA}" "${CMAKE_CURRENT_BINARY_DIR}/broker_ca.pem" COPYONLY)
else()
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/broker_ca.pem" "no CA\n")
endif()
if(CONFIG_ETH_USE_OPENETH)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE LOADER_LINK_OPENETH=1)
endif()
