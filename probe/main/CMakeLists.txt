set(srcs "probe_main.c" "console.c" "display.c" "pins.c" "pinchar.c" "flow.c"
         "logic.c" "handoff.c" "fingerprint.c" "pinrace.c" "rail.c" "i2cscan.c" "expander.c" "lamp.c"
         "xpt2046.c" "touch.c" "listen.c")
# @req HW-34. PROBE_QEMU=1 (probe/test/qemu_fp.py): the ADC waits QEMU never ends return at once.
if(DEFINED ENV{PROBE_QEMU})
    list(APPEND srcs "probe_qemu.c")
endif()
idf_component_register(SRCS ${srcs} INCLUDE_DIRS ".")
include("${CMAKE_CURRENT_LIST_DIR}/../../tools/firmware_headers.cmake")
firmware_headers(firmware_headers.py write probe)   # board_io_backlight_slot.h, from lumilang-tools' setup_fields.json
firmware_headers(i2c_priors.py header)   # i2c_ranked.h, from the board data
if(DEFINED ENV{PROBE_QEMU})
    message(WARNING "probe: PROBE_QEMU is set - ADC calibration and reads are stubbed. QEMU only.")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE PROBE_QEMU=1)
    # -u: only board_fp and esp_hw_support, linked after main, call them, so nothing else pulls probe_qemu.o in.
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=adc_hal_self_calibration"
                          "-Wl,--wrap=adc_oneshot_read" "-u __wrap_adc_hal_self_calibration"
                          "-u __wrap_adc_oneshot_read")
    # @req HW-8. The LCD peripheral QEMU lacks, in RTC memory (probe_qemu.c), so the i80 and RGB buses open.
    if(IDF_TARGET STREQUAL "esp32s3")
        target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--defsym=LCD_CAM=0x50001800")
    elseif(IDF_TARGET STREQUAL "esp32")
        target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--defsym=I2S0=0x50001800")
    endif()
endif()
