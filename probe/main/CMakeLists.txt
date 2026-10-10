set(srcs "probe_main.c" "console.c" "display.c" "pins.c" "pinchar.c" "flow.c" "discover.c" "refine.c"
         "logic.c" "handoff.c" "fingerprint.c"
         "../../panel/main/panel_st7701.c")
# @req HW-34. PROBE_QEMU=1 (probe/test/qemu_fp.py): the ADC waits QEMU never ends return at once.
if(DEFINED ENV{PROBE_QEMU})
    list(APPEND srcs "probe_qemu.c")
endif()
idf_component_register(SRCS ${srcs} INCLUDE_DIRS ".")
if(DEFINED ENV{PROBE_QEMU})
    message(WARNING "probe: PROBE_QEMU is set - ADC calibration and reads are stubbed. QEMU only.")
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=adc_hal_self_calibration"
                          "-Wl,--wrap=adc_oneshot_read")
endif()
