# @req HW-34 @req HW-37. The fingerprint record, one module for
# probe/ (its own components/) and panel/ (EXTRA_COMPONENT_DIRS in panel/CMakeLists.txt).
idf_component_register(SRCS "bfp_adc.c" "bfp_core.c" "bfp_esp.c" "bfp_pin.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_adc
                       PRIV_REQUIRES esp_driver_gpio efuse spi_flash esp_app_format esp_hw_support
                                     esp_rom esp_psram hal soc)
