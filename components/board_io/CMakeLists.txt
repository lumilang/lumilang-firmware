# @req HW-64. Display and touch bring-up for panel/ and probe/ alike: each adds this directory to
# EXTRA_COMPONENT_DIRS and links the rows of board_io_panel.c's driver table its Kconfig leaves on (HW-97).
# board_io_line.c is host-only for now; an image takes it by adding its field table (setupfields.py line-fields) to tools/firmware_headers.py.
idf_component_register(
    SRCS "board_io_select.c" "board_io_st7701.c" "board_io_i2c.c" "board_io_revision_i2c.c" "board_io_bus.c" "board_io_panel.c"
         "board_io_rgb.c" "board_io_dsi.c" "board_io_frame_gate.c" "board_io_ppa_recovery.c" "board_io_touch.c" "board_io_touch_spi.c" "board_io_chsc6x.c"
         "board_io_expander.c" "board_io_expander_map.c" "board_io_expander_lines.c" "board_io_init.c" "board_io_orient.c" "board_io_power.c" "board_io_out.c" "board_io_part.c" "board_io_clock.c" "board_io_registers_i2c.c" "board_io_backlight.c" "board_io_backlight_ledc.c" "board_io_wake.c" "board_io_revision.c" "epd_panel.c" "epd_colour.c"
         "board_io_screen.c" "board_io_flush_cost.c" "board_io_verdict.c" "board_io_caps.c" "dcs_panel.c" "board_io_sequences.c" "board_io_letter.c"
         "board_io_init_driver.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_lcd esp_driver_i2c espressif__esp_lcd_touch
    PRIV_REQUIRES pthread esp_driver_gpio esp_driver_uart esp_driver_ledc esp_driver_ppa esp_driver_spi esp_hw_support esp_mm esp_timer log nvs_flash)

# @req HW-288. A table is stored and sent once a start: nothing here is hot, so the -O2 images build it -Os.
if(CONFIG_BOARD_IO_INIT_TABLE AND NOT CMAKE_BUILD_EARLY_EXPANSION)
    set_source_files_properties(board_io_init_driver.c PROPERTIES COMPILE_OPTIONS -Os)
endif()

# @req HW-90. The DSI glass ID read and the tables of the boards that need it.
if(CONFIG_BOARD_IO_DSI_PANEL_ID AND NOT CMAKE_BUILD_EARLY_EXPANSION)
    target_sources(${COMPONENT_LIB} PRIVATE "board_io_panel_id.c" "board_io_dsi_id.c")
endif()

# @req DEV-44. The motion sensor drivers; for the BMI270, Bosch's configuration array taken out of the source at deps/bmi270.json's
# pin (REG-7): no Bosch code is compiled, and board_io_motion_i2c.c's static assert holds the array's length.
if(CONFIG_BOARD_IO_MOTION AND NOT CMAKE_BUILD_EARLY_EXPANSION)
    if(CONFIG_BOARD_IO_MOTION_BMI270)
        include(${CMAKE_CURRENT_LIST_DIR}/../../tools/fetchdep.cmake)
        fetchdep(${CMAKE_CURRENT_LIST_DIR}/deps/bmi270.json)
        file(READ "${bmi270_SOURCE_DIR}/bmi270_maximum_fifo.c" bosch_source)
        string(REGEX MATCH "bmi270_maximum_fifo_config_file\\[\\] = {([^}]*)}" _ "${bosch_source}")
        file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/bmi270_configuration.inc" CONTENT "${CMAKE_MATCH_1}\n")
        target_include_directories(${COMPONENT_LIB} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    endif()
    target_sources(${COMPONENT_LIB} PRIVATE "board_io_motion.c" "board_io_motion_i2c.c")
endif()

# @req HW-260. The IQS323 touch bar, only in an image that turns CONFIG_BOARD_IO_TOUCH_BAR on.
if(CONFIG_BOARD_IO_TOUCH_BAR AND NOT CMAKE_BUILD_EARLY_EXPANSION)
    target_sources(${COMPONENT_LIB} PRIVATE "board_io_touch_bar.c" "board_io_touch_bar_i2c.c")
endif()

# @req HW-248. The raw parallel e-paper driver, only in an image whose board class names such a panel.
if(CONFIG_BOARD_IO_DRIVER_EPD_PARALLEL AND NOT CMAKE_BUILD_EARLY_EXPANSION)
    target_sources(${COMPONENT_LIB} PRIVATE "epd_parallel.c")
endif()

# @req HW-215. The co-processor link (COBS codec and UART), only where a board class carries a board that declares one.
if(CONFIG_BOARD_IO_COPROCESSOR_LINK)
    target_sources(${COMPONENT_LIB} PRIVATE "board_io_coprocessor.c" "board_io_coprocessor_uart.c")
endif()
if(CONFIG_BOARD_IO_COPROCESSOR_LINK OR CONFIG_BOARD_IO_AT_MODEM)
    target_sources(${COMPONENT_LIB} PRIVATE "board_io_uart_port.c")
endif()

# @req HW-273. The esp-at Wi-Fi modem client, only where a board class carries a board that declares one.
if(CONFIG_BOARD_IO_AT_MODEM)
    target_sources(${COMPONENT_LIB} PRIVATE "board_io_at_modem.c" "board_io_at_modem_uart.c")
endif()

# @req HW-231. Panel control lines latched by a 74HC4094-class shift register, only in an image that keeps CONFIG_BOARD_IO_SHIFT_REGISTER on.
if(CONFIG_BOARD_IO_SHIFT_REGISTER AND NOT CMAKE_BUILD_EARLY_EXPANSION)
    target_sources(${COMPONENT_LIB} PRIVATE "board_io_shift_register.c" "board_io_shift_register_gpio.c")
endif()

# @req HW-237. The e-paper PMIC's I2C half, only in an image that turns CONFIG_BOARD_IO_EPD_POWER on.
if(CONFIG_BOARD_IO_EPD_POWER AND NOT CMAKE_BUILD_EARLY_EXPANSION)
    target_sources(${COMPONENT_LIB} PRIVATE "board_io_epd_power.c" "board_io_epd_power_i2c.c")
endif()

# @req HW-285. The AXP2101 rail of a named board's display, only in an image that turns CONFIG_BOARD_IO_PMIC_PANEL on.
if(CONFIG_BOARD_IO_PMIC_PANEL AND NOT CMAKE_BUILD_EARLY_EXPANSION)
    target_sources(${COMPONENT_LIB} PRIVATE "board_io_pmic.c" "board_io_pmic_i2c.c")
endif()

# @req HW-226. The buzzer of `out=buzzer:G:L` on LEDC; an image whose boards state none leaves it out.
if(CONFIG_BOARD_IO_BUZZER AND NOT CMAKE_BUILD_EARLY_EXPANSION)
    target_sources(${COMPONENT_LIB} PRIVATE "board_io_buzzer.c")
endif()

# @req HW-220. The SD card over ESP-IDF's sdmmc and sdspi hosts and FAT, only in an image that turns CONFIG_BOARD_IO_STORAGE on.
if(CONFIG_BOARD_IO_STORAGE AND NOT CMAKE_BUILD_EARLY_EXPANSION)
    target_sources(${COMPONENT_LIB} PRIVATE "board_io_keys.c" "board_io_storage_line.c" "board_io_storage.c")
    idf_component_optional_requires(PRIVATE fatfs sdmmc esp_driver_sdmmc esp_driver_sdspi esp_hal_sd)
endif()

# @req HW-172. The WS2812 LED of `out=ws2812:G` on RMT through led_strip; an image whose boards state none leaves it out.
if(CONFIG_BOARD_IO_LED_STRIP AND NOT CMAKE_BUILD_EARLY_EXPANSION)
    target_sources(${COMPONENT_LIB} PRIVATE "board_io_pixel.c")
endif()

# @req HW-93. WORKAROUND(esp-idf#19096): ppa_reset() in board_io_dsi.c ends a hung job in the driver's own structures, which only its private
# header declares (ppa_priv.h of v6.1.1: the engine's busy flag, not v6.1's semaphore). Remove when a Tab5 soak on ESP-IDF >= v6.1.1 shows no lost end; tracking: display-fleet#2662
if(NOT CMAKE_BUILD_EARLY_EXPANSION AND IDF_TARGET STREQUAL "esp32p4")
    target_include_directories(${COMPONENT_LIB} PRIVATE "$ENV{IDF_PATH}/components/esp_driver_ppa/src")
    target_link_libraries(${COMPONENT_LIB} PRIVATE idf::esp_driver_dma idf::esp_hal_dma idf::esp_hal_ppa)
    # WORKAROUND(esp-idf#19096): rearranged output loses the end of a job with a 6 or 7 px last column, so a copy of ppa_srm.c switches it off there -- remove when ESP-IDF ships a fix; tracking: display-fleet#2662
    idf_build_get_property(python PYTHON)
    idf_component_get_property(ppa_directory esp_driver_ppa COMPONENT_DIR)
    idf_component_get_property(ppa_library esp_driver_ppa COMPONENT_LIB)
    set(ppa_source "${ppa_directory}/src/ppa_srm.c")
    set(ppa_copy "${CMAKE_CURRENT_BINARY_DIR}/ppa_srm.c")
    execute_process(COMMAND ${python} "${CMAKE_CURRENT_LIST_DIR}/../../tools/ppaworkaround.py" patch "${ppa_source}" "${ppa_copy}"
                    RESULT_VARIABLE ppa_patch_result OUTPUT_VARIABLE ppa_patch_said ERROR_VARIABLE ppa_patch_said)
    if(NOT ppa_patch_result EQUAL 0)
        message(FATAL_ERROR "${ppa_patch_said}")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${ppa_source}" "${CMAKE_CURRENT_LIST_DIR}/../../tools/ppaworkaround.py")
    get_target_property(ppa_sources ${ppa_library} SOURCES)
    list(FILTER ppa_sources EXCLUDE REGEX "ppa_srm\\.c$")
    set_property(TARGET ${ppa_library} PROPERTY SOURCES ${ppa_sources} "${ppa_copy}")
endif()
