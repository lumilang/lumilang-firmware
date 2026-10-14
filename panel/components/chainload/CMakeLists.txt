# @req OTA-11 - the chain-load order, shared by panel/ and loader/.
idf_component_register(
    SRCS "chainload.c" "chainload_esp.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_partition nvs_flash
    PRIV_REQUIRES app_update
)
# The broker-topic source exists only where the dev push does. @req OTA-13
if(DEFINED ENV{PANEL_MQTT_OTA})
    target_compile_definitions(${COMPONENT_LIB} PUBLIC PANEL_MQTT_OTA=1)
endif()
