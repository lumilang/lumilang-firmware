# @req SEC-60
# ESP-IDF code that prints a stored or sent value at debug level: nvs_set_str the value (the Wi-Fi password among them),
# the HTTP client its Authorization header and the login it hashes, the HTTP server every address and header it is sent, the WebSocket transport the same header, smartconfig
# the password it received; the P4's radio link carries that password to its second chip. Those lines are compiled out whatever the image's log ceiling and the console's DEBUG verb say.
# 3 is ESP_LOG_INFO. Included after project(), when every component's library exists.
idf_build_get_property(secret_components BUILD_COMPONENTS)
foreach(component nvs_flash esp_http_client esp_http_server tcp_transport esp_wifi mqtt espressif__mqtt
        espressif__esp_hosted espressif__esp_wifi_remote)
    if(component IN_LIST secret_components)
        idf_component_get_property(secret_library ${component} COMPONENT_LIB)
        get_target_property(secret_library_type ${secret_library} TYPE)
        if(NOT secret_library_type STREQUAL "INTERFACE_LIBRARY")
            target_compile_definitions(${secret_library} PRIVATE LOG_LOCAL_LEVEL=3)
        endif()
    endif()
endforeach()
if(esp_http_client IN_LIST secret_components)
    idf_component_get_property(secret_library esp_http_client COMPONENT_LIB)
    target_compile_options(${secret_library} PRIVATE -include ${CMAKE_CURRENT_LIST_DIR}/http_client_log.h)
endif()
