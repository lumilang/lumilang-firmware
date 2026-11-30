# @req HW-64. Display and touch bring-up for panel/ and probe/ alike: each adds this directory to
# EXTRA_COMPONENT_DIRS and links the rows of board_io_panel.c's driver table its Kconfig leaves on (HW-97).
# board_io_line.c is host-only for now; an image takes it by adding its field table (setupfields.py line-fields) to tools/firmware_headers.py.
idf_component_register(
    SRCS "board_io_select.c" "board_io_st7701.c" "board_io_i2c.c" "board_io_revision_i2c.c" "board_io_bus.c" "board_io_panel.c"
         "board_io_rgb.c" "board_io_dsi.c" "board_io_frame_gate.c" "board_io_ppa_recovery.c" "board_io_touch.c" "board_io_touch_spi.c" "board_io_chsc6x.c"
         "board_io_expander.c" "board_io_expander_map.c" "board_io_expander_lines.c" "board_io_init.c" "board_io_orient.c" "board_io_power.c" "board_io_out.c" "board_io_part.c" "board_io_backlight.c" "board_io_backlight_ledc.c" "board_io_wake.c" "board_io_revision.c" "epd_panel.c"
         "board_io_screen.c" "board_io_flush_cost.c" "board_io_verdict.c" "board_io_caps.c" "dcs_panel.c" "board_io_sequences.c" "board_io_letter.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_lcd esp_driver_i2c espressif__esp_lcd_touch
    PRIV_REQUIRES pthread esp_driver_gpio esp_driver_ledc esp_driver_ppa esp_driver_spi esp_hw_support esp_mm esp_timer log nvs_flash)

# @req DEV-44. The BMI270 driver, and Bosch's configuration array taken out of the source at deps/bmi270.json's pin (REG-7);
# no Bosch code is compiled, and board_io_motion_i2c.c's static assert holds the array's length.
if(CONFIG_BOARD_IO_MOTION AND NOT CMAKE_BUILD_EARLY_EXPANSION)
    include(${CMAKE_CURRENT_LIST_DIR}/../../tools/fetchdep.cmake)
    fetchdep(${CMAKE_CURRENT_LIST_DIR}/deps/bmi270.json)
    file(READ "${bmi270_SOURCE_DIR}/bmi270_maximum_fifo.c" bosch_source)
    string(REGEX MATCH "bmi270_maximum_fifo_config_file\\[\\] = {([^}]*)}" _ "${bosch_source}")
    file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/bmi270_configuration.inc" CONTENT "${CMAKE_MATCH_1}\n")
    target_sources(${COMPONENT_LIB} PRIVATE "board_io_motion.c" "board_io_motion_i2c.c")
    target_include_directories(${COMPONENT_LIB} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
endif()

# @req HW-93. WORKAROUND(esp-idf#19096): ppa_reset() in board_io_dsi.c ends a hung job in the driver's own structures, which only its private
# header declares (ppa_priv.h of v6.1.1: the engine's busy flag, not v6.1's semaphore). Remove when a Tab5 soak on ESP-IDF >= v6.1.1 shows no lost end; tracking: display-fleet#2662
if(NOT CMAKE_BUILD_EARLY_EXPANSION AND IDF_TARGET STREQUAL "esp32p4")
    target_include_directories(${COMPONENT_LIB} PRIVATE "$ENV{IDF_PATH}/components/esp_driver_ppa/src")
    target_link_libraries(${COMPONENT_LIB} PRIVATE idf::esp_driver_dma idf::esp_hal_dma idf::esp_hal_ppa)
endif()
