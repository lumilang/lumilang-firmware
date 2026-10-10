# @req HW-34 @req HW-37 @req HW-39. The fingerprint record and the screen proof, one module for
# probe/ (its own components/) and panel/ (EXTRA_COMPONENT_DIRS in panel/CMakeLists.txt).
include(${CMAKE_CURRENT_LIST_DIR}/../../../tools/fetchdep.cmake)
fetchdep(${CMAKE_CURRENT_LIST_DIR}/deps/qrcodegen.json)
set(srcs "bfp_adc.c" "bfp_core.c" "bfp_esp.c" "bfp_pin.c" "bfp_proof.c" "bfp_qr.c")
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    list(APPEND srcs "${qrcodegen_SOURCE_DIR}/c/qrcodegen.c")
endif()
idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS "include"
                       PRIV_INCLUDE_DIRS "${qrcodegen_SOURCE_DIR}/c"
                       REQUIRES esp_adc
                       PRIV_REQUIRES esp_driver_gpio efuse spi_flash esp_app_format esp_hw_support
                                     esp_rom esp_psram hal soc)
