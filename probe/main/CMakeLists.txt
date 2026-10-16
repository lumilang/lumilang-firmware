set(srcs "probe_main.c" "console.c" "display.c" "pins.c" "pinchar.c" "flow.c"
         "logic.c" "handoff.c" "fingerprint.c" "pinrace.c" "rail.c" "i2cscan.c" "expander.c" "lamp.c"
         "xpt2046.c" "touch.c" "listen.c")
# @req HW-34. PROBE_QEMU=1 (probe/test/qemu_fp.py): the ADC waits QEMU never ends return at once.
if(DEFINED ENV{PROBE_QEMU})
    list(APPEND srcs "probe_qemu.c")
endif()
idf_component_register(SRCS ${srcs} INCLUDE_DIRS ".")
if(DEFINED ENV{PROBE_QEMU})
    message(WARNING "probe: PROBE_QEMU is set - ADC calibration and reads are stubbed. QEMU only.")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE PROBE_QEMU=1)
    # -u: only board_fp and esp_hw_support, linked after main, call them, so nothing else pulls probe_qemu.o in.
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=adc_hal_self_calibration"
                          "-Wl,--wrap=adc_oneshot_read" "-u __wrap_adc_hal_self_calibration"
                          "-u __wrap_adc_oneshot_read")
endif()
