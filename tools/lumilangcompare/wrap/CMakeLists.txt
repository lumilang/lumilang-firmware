# tools/lumilangcompare.py's bench only (plugc's PLUG_DEBUG_COMPONENTS): compare_bench.c, linked into main through
# PANEL_DEBUG_MODULES, replaces main.c's app_main, and esp_adc's boot-time self-calibration, which QEMU's SAR never
# finishes, is skipped. No release build names this directory.
idf_component_register()
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=app_main" "-Wl,-u,__wrap_app_main"
    "-Wl,--wrap=adc_calc_hw_calibration_code")
