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
# @req HW-189: the P4's controller is the C6's, reached through esp_hosted (sdkconfig.ble.esp32p4).
if(IDF_TARGET STREQUAL "esp32p4")
    target_link_libraries(${COMPONENT_LIB} PRIVATE idf::espressif__esp_hosted)
endif()
# Espressif's QEMU models no BLE controller: esp_bt_controller_init() asserts there (btdm_low_power_mode_init), so
# a PANEL_SIM image answers NO_RADIO instead of rebooting.
if(DEFINED ENV{PANEL_SIM})
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CAP_BLE_EMULATOR=1)
endif()
# display-fleet#3255 MITM relay (DEC-238/DEC-239): the allow-list gate (PLG-114) a relay core calls before any
# central-side connect; the relay core (PLG-111, cap_ble_mitm_relay.c) forwards only through it, never a second
# path. --gc-sections still drops the whole group when a composed set never calls into it.
if(DEFINED ENV{CAP_BLE_MITM})
    target_sources(${COMPONENT_LIB} PRIVATE "cap_ble_mitm.c" "cap_ble_mitm_mirror.c" "cap_ble_mitm_mirror_nimble.c"
        "cap_ble_mitm_relay.c" "cap_ble_mitm_capture.c")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CAP_BLE_MITM=1)
    # PLG-111 proof only: a hardcoded stand-in discovery through the real dynamic-service registrar, self-starting
    # (no call site otherwise). Needs the peripheral role and CONFIG_BT_NIMBLE_DYNAMIC_SERVICE beyond sdkconfig.ble's
    # central-only lines; sdkconfig.ble.mitm_mirror documents them (not auto-applied - the lever sdkconfig.ble.mitm_spike
    # already used).
    if(DEFINED ENV{CAP_BLE_MITM_MIRROR_PROOF})
        target_sources(${COMPONENT_LIB} PRIVATE "cap_ble_mitm_mirror_proof.c")
        target_compile_definitions(${COMPONENT_LIB} PRIVATE CAP_BLE_MITM_MIRROR_PROOF=1)
        idf_component_set_property(${COMPONENT_NAME} WHOLE_ARCHIVE TRUE)  # the constructor that starts it has no caller
    endif()
endif()
