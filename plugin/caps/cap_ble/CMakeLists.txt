# cap_ble.c is the logic a host test runs unchanged; ble_backend_nimble.c is the radio. cap_ble_python.c is compiled by
# cap_python, which carries MicroPython's headers (capability.json `python_source`). @req PLG-109
if(NOT CMAKE_BUILD_EARLY_EXPANSION AND NOT CONFIG_BT_NIMBLE_ENABLED)
    message(FATAL_ERROR "cap_ble: this sdkconfig has no NimBLE. plugc appends plugin/caps/cap_ble/sdkconfig.ble "
                        "to a set that composes cap_ble (capability.json `sdkconfig`); build the set with plugc.")
endif()
idf_component_register(
    SRCS "cap_ble.c" "ble_backend_nimble.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES bt esp_timer heap log
)
# Espressif's QEMU models no BLE controller: esp_bt_controller_init() asserts there (btdm_low_power_mode_init), so
# a PANEL_SIM image answers NO_RADIO instead of rebooting.
if(DEFINED ENV{PANEL_SIM})
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CAP_BLE_EMULATOR=1)
endif()
