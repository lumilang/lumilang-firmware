# tools/psramtrace.py only: the bench's app_main (bench_main.c, linked into main through PANEL_DEBUG_MODULES) replaces
# main.c's, and the allocator calls the arms switch are wrapped there; so is esp_adc's boot-time self-calibration,
# which QEMU's SAR never finishes (panel_fp.c links esp_adc).
idf_component_register()
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=app_main" "-Wl,-u,__wrap_app_main"
    "-Wl,--wrap=heap_caps_realloc" "-Wl,--wrap=free" "-Wl,--wrap=panel_lv_pool_alloc"
    "-Wl,--wrap=adc_calc_hw_calibration_code")
