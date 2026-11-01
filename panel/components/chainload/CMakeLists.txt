# @req OTA-11 @req OTA-15 - the chain-load order and the one slot writer, shared by panel/ and loader/.
# hex_text.c is in the library for the loader, whose main does not carry it; the panel's main defines it first, so the linker takes it from there.
idf_component_register(
    SRCS "chainload.c" "chainload_esp.c" "chain_fetch.c" "../../main/hex_text.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_partition nvs_flash
    PRIV_REQUIRES app_update bootloader_support esp_http_client mbedtls
)
# The broker-topic source exists only where the dev push does. @req OTA-13
if(DEFINED ENV{PANEL_MQTT_OTA})
    target_compile_definitions(${COMPONENT_LIB} PUBLIC PANEL_MQTT_OTA=1)
endif()
