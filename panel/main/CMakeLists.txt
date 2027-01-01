# Two boards, one application.
#
# panel/ used to be the hardware application and plugin-host/ the emulator one,
# and they had drifted into two programs with two mains, two renderers and one
# of them carrying the plugin runtime. They are now one project: what differs
# between a Waveshare panel and the QEMU machine is a board backend, which is
# what board.h was always for.
#
# PANEL_SIM picks the backend. It is an environment variable rather than a
# Kconfig option because plugc.py sets it when it composes for the bench
# target, and a composer that has to edit sdkconfig to choose a board is a
# composer that can corrupt the tree it is building from.
# The LumiLang engine is the `lumilang` component (lumilang/ports/esp-idf/lumilang), from
# lumilang/engine/sources.cmake's list. plugin/host/harness.py reads PANEL_SRCS
# and that list to know what the OS tier compiles, so a file added to the
# panel joins the host build by being added here. Nothing but
# quoted names may go inside the set() - the harness parses it. @req UI-11
#
# panel_mqtt_log.c is in here, unconditionally, rather than appended only in
# the hardware branch below the way it used to be. It still guards itself on
# ESP_PLATFORM (mqtt_client.h exists only under the IDF toolchain) and stays
# runtime-inert on every tier unless PANEL_MQTT_URI was set at build - so this
# changes nothing about what a normal build carries. What moved is that the
# file now also owns a subscriber for this device's dn/ota topic (@req
# DEV-12), a debug trigger for panel_ota_start() that the emulator has no
# other route to. The log half was reasonably left out of the emulator build
# before - it already has a structured record stream and a control channel -
# but that reasoning never covered a remote trigger, and the full lab needs
# proving this works exactly as much as a board on a bench does.
#
# panel_ota_mqtt.c sits beside it on the same terms and for the same reasons,
# and is a bigger concession than either: it accepts the firmware itself over
# that broker, unsigned, and boots it. PROD-BLOCKER, @req DEV-14. It is in
# this list unconditionally so harness.py's parse of PANEL_SRCS keeps working
# and so a shipped build still *compiles* it - and it compiles to nothing
# there, because its body is behind PANEL_MQTT_OTA, which is a separate
# switch from PANEL_MQTT_URI on purpose. A trigger over a plaintext link and
# an unsigned image over one are not the same decision and must not share a
# flag.
#
# panel_plug_mqtt.c is the same shape one concession over: a plugin module
# instead of a whole image, written into PluginFS instead of the OTA update
# partition. @req PLG-46. Its own switch, PANEL_MQTT_PLUG, gates the
# receiver's presence in the image the same structural way PANEL_MQTT_OTA
# gates panel_ota_mqtt.c - but a build that defines PANEL_MQTT_PLUG without
# also defining PANEL_MQTT_OTA links a receiver that can never actually
# accept a push, since it reuses panel_ota_mqtt_approval() for its own
# per-board gate rather than a second approval mechanism (panel_plug_mqtt.h).
# The comment is HERE and not beside the name, because only quoted names may
# appear inside the set() - harness.py parses it, panel/CLAUDE.md says so, and
# a comment in there refuses the whole OS tier rather than being ignored.
#
# plug_request.c and panel_plug_req.c are the asking half of the same subject
# (@req PLG-77) and neither carries an ESP_PLATFORM guard either. The first is
# the same shape as plug_requires.c below - portable decision logic, a host
# `cc` calls it directly (panel/test/test_plug_request.py). The second is its
# glue, and it compiles everywhere because everything it reaches already does:
# panel_plug_mqtt.c's read calls answer for a board with no receiver (the
# #else stubs), and cap_plugins_provide() is a weak symbol an image composed
# without the `plugins` capability simply does not have. A board that cannot
# receive a push therefore refuses to ask for one at runtime, by name, rather
# than by this file being absent - which is the right shape here and the wrong
# one for the receiver above, because asking writes no flash.
#
# plug_requires.c carries no ESP_PLATFORM guard at all, unlike its three
# neighbors above - @req PLG-47's own "requires" decision is portable logic
# (pluginfs_find() against a pluginfs_t, an injected predicate for "in this
# image's linked set" instead of a direct plug_find() call) that a host test
# calls directly (panel/test/test_plug_requires.py), the same way
# pluginfs.c's allocator is tested against a mock block device rather than
# only through panel_plug_mqtt.c's own real wire session.
set(PANEL_SRCS
    "main.c" "panel_config.c" "panel_boot.c" "panel_setup.c" "panel_wifi.c" "panel_ota.c"
    "panel_store.c" "store_url.c" "ota_manifest.c" "push_header.c" "ota_probation.c" "ota_rhythm.c" "ota_screen.c" "dma_chunk.c" "panel_time.c" "panel_globals.c"
    "plug_doc.c" "plug_view.c" "theme_choice.c"
    "net_console.c"
    "panel_mqtt_log.c" "panel_ota_mqtt.c" "panel_mqtt_core.c" "panel_plug_mqtt.c" "panel_setup_mqtt.c" "plug_requires.c"
    "plug_request.c" "panel_plug_req.c" "panel_plugfs.c" "plug_bundle.c" "panel_plug_install.c" "plug_verify.c"
    "ctrl_channel.c" "ctrl_stroke.c" "control_hand.c" "crash_report.c" "doc_guard.c" "panel_wdog.c" "control_lapse.c" "pass_gauge.c" "device_info.c" "nvs_usage.c" "panel_rotation.c" "row_stretch.c" "pixel_fix.c" "pixel_strips.c"
    "gesture.c" "keyscheme.c" "panel_gesture.c" "panel_keys.c" "knob.c" "knob_esp.c"
    "boot_screen.c" "ui_boot.c" "ui_wifi.c" "ui_server.c" "ui_settings.c" "panel_theme.c"
    "navbar.c" "display_test.c" "display_options.c" "fps_overlay.c" "panel_fp.c" "screen_confirm.c" "confirm_pattern.c" "panel_confirm.c" "builtin_doc.c"
    "images/icons_compiled.c"
    "pluginfs_esp_selftest.c" "panel_chain.c"
    "wake_line.c" "power_state.c" "power_config.c" "power_store.c" "power_link.c" "power_report.c" "power_battery.c" "power_battery_esp.c" "power_monitor.c" "power_ina226.c" "power_gauge.c" "power_pmic.c" "power_charger.c" "power_monitor_esp.c" "power_charge.c" "power_charge_esp.c" "i2c_part.c" "part_attach.c" "light_sensor.c" "aht20.c" "sht4x.c" "climate.c" "sensor_attach.c" "panel_adc.c" "adc_light.c" "adc_light_esp.c" "clock_chip.c" "motion_sensor_esp.c" "touch_bar_esp.c" "presence.c" "presence_sensor_esp.c" "power_sleep.c" "panel_outputs.c" "panel_outputs_esp.c" "panel_brightness.c" "panel_backlight.c" "wake_source.c" "board_wake.c" "panel_wake.c")

# The setup door answers a typed line: never hot either, nor are the start's and the pairing's screens.
# @req HW-95 @req DEV-51 @req DEV-44 @req DEV-67 @req DEV-69: a row map per flush and sensor reads ten times a second at most are not hot loops; the PSRAM tier's -O2 would spend flash on them.
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    set_source_files_properties(panel_setup.c boot_screen.c ui_boot.c ui_server.c row_stretch.c pixel_fix.c pixel_strips.c i2c_part.c part_attach.c light_sensor.c aht20.c sht4x.c climate.c clock_chip.c sensor_attach.c panel_adc.c adc_light.c adc_light_esp.c coprocessor_readings.c motion_sensor_esp.c touch_bar_esp.c presence.c presence_sensor_esp.c power_monitor.c power_ina226.c power_gauge.c power_pmic.c power_charger.c power_monitor_esp.c power_charge.c power_charge_esp.c
                                PROPERTIES COMPILE_OPTIONS -Os)
endif()

if(DEFINED ENV{PANEL_SIM})
    # The emulated panel and the console reader. panel_display.c is left out
    # entirely rather than compiled and unused: it pulls in three real
    # controller drivers, and an image that carries a driver for hardware it
    # cannot be running is the kind of dead weight PLG-14 exists to notice.
    #
    # ctrl_channel.c and lumilang_dump.c used to be in this branch and are now in
    # the list above, which is the change LAB-13 turns on. PANEL_SIM is the
    # board-backend selector, so putting the control channel and the tree dump
    # here welded the only instrument this project has to the emulated panel:
    # no build of a real board carried a parser, a TREE or a SCROLLTO, and no
    # flag anywhere flipped them. What stays here is what genuinely belongs to
    # the bench - the console UART reader, and the two verbs that push a whole
    # LumiLang document in, which duplicate the store the product already has.
    # @req LAB-13
    list(APPEND PANEL_SRCS "board_qemu.c" "sim_control.c")
else()
    list(APPEND PANEL_SRCS "panel_display.c" "panel_input.c" "panel_xpt2046.c" "panel_ports.c")   # @req HW-40: panel_xpt2046.c is empty unless the class sets CONFIG_BOARD_IO_TOUCH_SPI
endif()
if(CONFIG_BOARD_IO_COPROCESSOR_LINK AND NOT DEFINED ENV{PANEL_SIM})   # @req DEV-70: only where a board class keeps the link (HW-215)
    list(APPEND PANEL_SRCS "coprocessor_readings.c")
endif()
# @req SEC-65: every chain the image verifies judges a certificate's dates by the panel's clock once it is known
# (tls_dates.c). Not in the set() above, which the host tiers compile whole: they have no bundle.
list(APPEND PANEL_SRCS "tls_dates.c" "tls_receive.c")
if(NOT CONFIG_PANEL_PLUG_BUNDLE)   # @req PLG-126: its refusal strings would stay linked though nothing calls it
    list(REMOVE_ITEM PANEL_SRCS "plug_bundle.c")
endif()

# @req HW-185: PANEL_JPEG_SELFTEST=1 (test builds) decodes an embedded picture at boot and logs the verdict.
if(DEFINED ENV{PANEL_JPEG_SELFTEST})
    list(APPEND PANEL_SRCS "image_decode_selftest.c")
endif()

# tools/lumilangdump (UI-65) only where plugc passes -DPANEL_DEBUG_DUMP=ON: never a production image.
if(PANEL_DEBUG_DUMP)
    list(APPEND PANEL_SRCS "${CMAKE_CURRENT_LIST_DIR}/../../tools/lumilangdump/lumilangdump.c" ${PANEL_DEBUG_MODULES})
endif()

# @req MEA-12. PANEL_FRAMEBENCH, empty in every CI and release image (plugc passes it explicitly): the path of a private repository's
# frame-timing module and render check (a :-separated list in the environment), linked with the engine's stamp seams live (the lumilang component defines LUMILANG_FRAMEBENCH from the same variable).
if(PANEL_FRAMEBENCH)
    list(APPEND PANEL_SRCS "${PANEL_FRAMEBENCH}")
endif()

# The MDI subset images/icons_compiled.c includes, from deps/mdi.json's pin (UI-63, REG-7).
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    idf_build_get_property(python PYTHON)
    idf_component_get_property(lvgl_dir lvgl__lvgl COMPONENT_DIR)
    set(mdi_dir "${CMAKE_CURRENT_BINARY_DIR}/mdi")
    execute_process(COMMAND ${python} ${CMAKE_CURRENT_LIST_DIR}/images/mdigen.py ${mdi_dir}
                            ${lvgl_dir}/src/libs/tiny_ttf
                    RESULT_VARIABLE mdi_rc)
    if(mdi_rc)
        message(FATAL_ERROR "mdigen could not make the MDI subset (above)")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
                 images/mdigen.py images/mdiraster.c images/mdi.txt deps/mdi.json)
    # The panel's own screen documents as one deflated bundle, and the nav bar's as plain text, for builtin_doc.c (FMT-31).
    set(screens_dir "${CMAKE_CURRENT_BINARY_DIR}/screens")
    # The network question shows only where a store app's script can get the network: cap_python's session worker (PLG-150).
    set(screens_without)
    if(NOT CAP_PYTHON_SESSION AND NOT "$ENV{PANEL_DEV_PYTHON}" STREQUAL "1")
        set(screens_without --without consent_ask)
    endif()
    execute_process(COMMAND ${python} ${CMAKE_CURRENT_LIST_DIR}/screens/screenpack.py ${screens_dir} ${screens_without}
                    RESULT_VARIABLE screens_rc)
    if(screens_rc)
        message(FATAL_ERROR "screenpack could not pack panel/main/screens (above)")
    endif()
    file(GLOB screen_docs CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/screens/*.lumi.json")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS screens/screenpack.py navbar.h ui_wifi.c ui_server.c
                 ../../tools/lumilangpack/lumibundle.py ../../tools/lumilangpack/lumilangpack.py ${screen_docs})
endif()

# esp_app_format is here for a second-order reason worth stating: this
# component declared no requirements at all, and naming any makes the rest
# explicit - main.c's esp_app_desc.h had been resolving without being asked
# for. The build fails loudly, which is the good case; the same omission in
# the launcher passed on the host tier and only failed on the board.
#
# PRIV_REQUIRES, not REQUIRES: nothing in this list appears in a header this
# component publishes. Declared at all because this component previously
# declared nothing and took IDF's common components by default - and most
# of these are not among them, so an include resolves on the host tier and
# fails to link on the board. That is the same trap the launcher hit with
# esp_app_format.
#
# esp-mqtt (panel_mqtt_log.c) is not in the list because since ESP-IDF 6.0
# it is not in ESP-IDF: it is the managed component espressif/mqtt, declared
# in idf_component.yml beside this file, and the component manager adds a
# manifest's dependencies to the component that declares them. JSON is read
# with json_stream, never cJSON (PLG-133).
#
# mbedtls is in the list because panel_ota_mqtt.c takes a SHA-256 over a
# pushed image (@req DEV-14). Named rather than ridden in on esp-tls's
# coat-tails, for the reason the paragraph above gives.
idf_component_register(SRCS ${PANEL_SRCS} INCLUDE_DIRS "."
                       PRIV_INCLUDE_DIRS "${mdi_dir}" "${screens_dir}"
                       PRIV_REQUIRES
                           esp_app_format app_update plug lvgl lumilang
                           esp_http_client esp_http_server esp_https_ota
                           esp-tls esp_wifi esp_netif nvs_flash esp_timer
                           esp_lcd driver esp_driver_gpio esp_driver_ledc esp_driver_uart esp_driver_usb_serial_jtag esp_hw_support
                           esp_psram esp_mm mbedtls spi_flash esp_adc esp_driver_tsens
                           pluginfs pluginfs_esp board_fp board_io chainload hex_text image_decode json_stream reading)

if(NOT CONFIG_PANEL_PLUG_BUNDLE)   # @req PLG-126: the installer refuses a bundle and the announce names none
    target_compile_definitions(${COMPONENT_LIB} PRIVATE PLUG_BUNDLE_OPENS=0)
endif()
if("$ENV{PANEL_SYS_TEMP}" STREQUAL "1")   # @req UI-164: g.sys.temp's sensor driver, linked only when asked for
    target_compile_definitions(${COMPONENT_LIB} PRIVATE PANEL_SYS_TEMP=1)
endif()
if(DEFINED ENV{PANEL_JPEG_SELFTEST})
    target_compile_definitions(${COMPONENT_LIB} PRIVATE PANEL_JPEG_SELFTEST=1)
    target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_LIST_DIR}/../test/fixtures/jpeg/baseline_420_40x24.jpg" BINARY)
endif()

include("${CMAKE_CURRENT_LIST_DIR}/../../tools/firmware_headers.cmake")
firmware_headers(firmware_headers.py write panel)   # board_*.h and setup_fields.inc, from boards/*.yml and lumilang-tools' setup_fields.json

if(DEFINED ENV{PANEL_SIM})
    # Managed via idf_component.yml (espressif/esp_lcd_qemu_rgb) rather than
    # vendored under panel/components/ as it used to be - only visible in the
    # PANEL_SIM build, which is the only configuration board_qemu.c compiles
    # into, so it stays out of PRIV_REQUIRES above and is linked explicitly
    # here instead. The component manager fetches it into
    # managed_components/espressif__esp_lcd_qemu_rgb/, and IDF's build
    # system derives the component name (and therefore the idf:: alias)
    # from that directory's basename - the namespace prefix and double
    # underscore included - not from the short name idf_component.yml uses
    # to declare the dependency.
    target_link_libraries(${COMPONENT_LIB} PRIVATE idf::espressif__esp_lcd_qemu_rgb)
endif()

# @req PLG-108 - plugc passes the public half of PANEL_OTA_KEY and nothing else; no key file, no key in the image.
if(PLUG_VERIFY_KEY_FILE)
    target_add_binary_data(${COMPONENT_LIB} "${PLUG_VERIFY_KEY_FILE}" BINARY)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE PLUG_VERIFY_KEY_EMBEDDED=1)
endif()

if(DEFINED ENV{PANEL_SIM})
    target_compile_definitions(${COMPONENT_LIB} PUBLIC PANEL_SIM=1)
endif()

# @req OTA-23 @req OTA-11: on a chain-load table the loader downloads an update, so the receive-only boot is left out.
if(CONFIG_PARTITION_TABLE_CUSTOM_FILENAME MATCHES "chain")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE PANEL_OTA_RECEIVE=0)
else()
    target_compile_definitions(${COMPONENT_LIB} PRIVATE PANEL_OTA_RECEIVE=1)
endif()

# PANEL_EPD_COLOUR=0 leaves the tri-colour e-paper path (HW-46) out of an image no colour board will run; epd_panel.c is board_io's.
# PANEL_EPAPER=0, an image for colour glass alone (lumilang/ports/esp-idf, UI-96), leaves it out too.
set(panel_epaper "${PANEL_EPAPER}")
if(DEFINED ENV{PANEL_EPAPER})
    set(panel_epaper "$ENV{PANEL_EPAPER}")
endif()
if("$ENV{PANEL_EPD_COLOUR}" STREQUAL "0" OR panel_epaper STREQUAL "0")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE PANEL_EPD_COLOUR=0)
    idf_component_get_property(board_io_library board_io COMPONENT_LIB)
    target_compile_definitions(${board_io_library} PRIVATE PANEL_EPD_COLOUR=0)
endif()

# @req HW-42 @req UI-208: an image that reads no encoder carries none of the engine's knob.
if(NOT CONFIG_PANEL_KNOB)
    idf_component_get_property(lumilang_library lumilang COMPONENT_LIB)
    target_compile_definitions(${lumilang_library} PRIVATE LUMILANG_KNOB=0)
endif()

# PANEL_WAKE_PAD_SELFTEST=1 (test builds only, @req PWR-9): board_wake_selftest logs every pad where target_wake.h and ESP-IDF's esp_sleep_is_valid_wakeup_gpio differ.
if("$ENV{PANEL_WAKE_PAD_SELFTEST}" STREQUAL "1")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE BOARD_WAKE_PAD_SELFTEST=1)
endif()

if(PANEL_DEBUG_DUMP)
    # Nothing references lumilangdump.o, so an archive link would drop it and its constructor.
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,-u,lumilangdump_register")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE LUMILANG_DEBUG_HOOKS=1)
    # plugc's PANEL_DEBUG_MODULES: internal-only sources, each kept by its own <stem>_register. @req WEB-22
    foreach(mod ${PANEL_DEBUG_MODULES})
        get_filename_component(stem "${mod}" NAME_WE)
        target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,-u,${stem}_register")
    endforeach()
endif()

# Nothing references a lab module, so an archive link would drop its constructor: each file <stem>.c is pulled in by <stem>_register.
foreach(mod ${PANEL_FRAMEBENCH})
    get_filename_component(stem "${mod}" NAME_WE)
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,-u,${stem}_register")
endforeach()

# LVGL's failed asserts restart the panel instead of spinning forever (lvhook/lv_assert_hook.h); host builds pass the same (harness.py lv_flags).
idf_component_get_property(lvgl_lib lvgl__lvgl COMPONENT_LIB)
target_compile_definitions(${lvgl_lib} PUBLIC LV_ASSERT_USE_CUSTOM_INCLUDE=1 "LV_ASSERT_CUSTOM_INCLUDE=\"lv_assert_hook.h\"")
target_include_directories(${lvgl_lib} PUBLIC "${CMAKE_CURRENT_LIST_DIR}/lvhook")
# @req REG-7 @req UI-171 - LVGL code LumiLang never reaches, off by the LUMILANG_LV_NO_ patches in patches/lvgl (one flag each; unset keeps it).
set(LUMILANG_LV_GUARDS SHADOW BLUR TRIANGLE TILED_IMAGE FS CACHE_STORE LINE OBJECTS GRADIENT ARC UNREAD)
if(CONFIG_LV_USE_ARCLABEL AND "UNREAD" IN_LIST LUMILANG_LV_GUARDS)   # patch 0037 drops the letters an arc label draws
    message(FATAL_ERROR "LUMILANG_LV_NO_UNREAD leaves out lv_draw_letter's task, which LVGL's arc label needs: set CONFIG_LV_USE_ARCLABEL=n")
endif()
# Each PANEL_LVGL_<FLAG> capability (Kconfig.projbuild) is kept unless its flag is off: FLAG:GUARD pairs, read by harness.py and tools/lvgl_flags_check.py.
set(PANEL_LVGL_CAPABILITIES BLEND_MODES:BLEND_MODES PREMULTIPLIED:PREMUL_DEST A8_TARGET:A8_DEST RECOLOUR:RECOLOR IMAGE_CACHE:IMAGE_CACHE SWAP_RGB565:SWAP_RGB565)
foreach(capability IN LISTS PANEL_LVGL_CAPABILITIES)
    string(REPLACE ":" ";" capability "${capability}")
    list(GET capability 0 flag)
    list(GET capability 1 guard)
    if(NOT CONFIG_PANEL_LVGL_${flag})
        list(APPEND LUMILANG_LV_GUARDS ${guard})
    endif()
endforeach()
foreach(guard IN LISTS LUMILANG_LV_GUARDS)
    target_compile_definitions(${lvgl_lib} PRIVATE LUMILANG_LV_NO_${guard}=1)
endforeach()
target_sources(${lvgl_lib} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/lvhook/lv_assert_hook.c")   # the report the handler calls
include("${CMAKE_CURRENT_LIST_DIR}/lvhook/lv_blend_pie.cmake")   # esp32s3: RGB565 blend loops on the PIE vector unit
if(CONFIG_PANEL_VECTOR_BODIES)
    lv_blend_pie(${lvgl_lib})
endif()

# @req HW-28 @req HW-55. The LVGL pool: from PSRAM on the PSRAM tier, a small internal block when none boots (lv_pool.cmake).
include("${CMAKE_CURRENT_LIST_DIR}/lvhook/lv_patched.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/lvhook/lv_pool.cmake")
lv_patched(${lvgl_lib} ${lvgl_dir} ${python})
lv_pool(${lvgl_lib})
# @req CAP-8. With OBJECTS LVGL's object system is not compiled, so a call into it fails the link; harness.py reads this pattern.
set(LV_OBJECT_SOURCES "/src/(core/lv_(obj|group)[a-z_]*|misc/lv_style[a-z_]*)[.]c$|/src/(indev|layouts|themes|widgets)/")
if("OBJECTS" IN_LIST LUMILANG_LV_GUARDS)
    get_target_property(lvgl_srcs ${lvgl_lib} SOURCES)
    list(FILTER lvgl_srcs EXCLUDE REGEX "${LV_OBJECT_SOURCES}")
    set_property(TARGET ${lvgl_lib} PROPERTY SOURCES ${lvgl_srcs})
endif()

# The bundle reader runs per screen or plugin load, never per frame, so the -O2 images build it -Os (~800 instructions a load).
function(cold_size lib)
    get_target_property(lib_sources ${lib} SOURCES)
    foreach(name IN LISTS ARGN)
        string(REPLACE "." "[.]" pattern "/${name}$")
        set(found ${lib_sources})
        list(FILTER found INCLUDE REGEX "${pattern}")
        list(LENGTH found found_count)
        if(NOT found_count EQUAL 1)
            message(FATAL_ERROR "cold_size: ${name} matches ${found_count} sources of ${lib}, not one")
        endif()
        set_property(SOURCE ${found} TARGET_DIRECTORY ${lib} APPEND PROPERTY COMPILE_OPTIONS -Os)
    endforeach()
endfunction()
if(CONFIG_COMPILER_OPTIMIZATION_PERF)
    idf_component_get_property(lumilang_lib lumilang COMPONENT_LIB)
    cold_size(${lumilang_lib} lumibundle.c lumibundle_esp.c)
endif()

# The longest line the control channel can carry. A device property, not a
# plugin s: the reader is core, and a reader too small for a frame would
# discard the tail of every large command - at exactly the size where a test
# stops looking. plugc derives it from the target.
# The store's and the firmware site's origins are build settings, never addresses in code (store_url.h). CI fills
# them from the repository's Actions variables, a lab from its environment, a bench with the store it serves next to
# QEMU. An image without them is refused: it would follow no store and no update.
foreach(origin PANEL_STORE_ORIGIN PANEL_FIRMWARE_ORIGIN)
    if(NOT "$ENV{${origin}}" MATCHES "^https?://[^ \"]+/$")
        message(FATAL_ERROR "set ${origin} in the environment (an https URL ending in /, http only for a bench); "
                            "it is '$ENV{${origin}}'")
    endif()
endforeach()
target_compile_definitions(${COMPONENT_LIB}
    PUBLIC PANEL_STORE_ORIGIN="$ENV{PANEL_STORE_ORIGIN}" PANEL_FW_ORIGIN="$ENV{PANEL_FIRMWARE_ORIGIN}")
message(STATUS "panel: store $ENV{PANEL_STORE_ORIGIN}, firmware site $ENV{PANEL_FIRMWARE_ORIGIN}")

# @req OTA-18. The Settings row that switches the update channel, and the code behind it, are in every build;
# PANEL_UPDATE_CHANNEL=0 in the environment builds an image without any of it (a flavour that ships no dev option).
# Build-wide, as mqtt-link's announce reads it too. Like PANEL_STORE_ORIGIN, CMake reads it once per configured set.
if(NOT "$ENV{PANEL_UPDATE_CHANNEL}" STREQUAL "0")
    idf_build_set_property(COMPILE_DEFINITIONS "-DPANEL_UPDATE_CHANNEL=1" APPEND)
endif()

# The real esp_partition_* backend for PluginFS (@req PLG-44) - pluginfs
# and pluginfs_esp are added to PRIV_REQUIRES above so a real target build
# actually compiles and links them; nothing else in this image references
# either yet (same as pluginfs itself today, PLG-43). PLUGINFS_ESP_SELFTEST
# gates a boot-time debug self-test (pluginfs_esp_selftest.c) that mounts
# PluginFS against the real backend and the real `storage` partition and
# reports PASS/FAIL over the serial log; compiles to an empty stub without
# it, which is every build except the one this repo's tools use to run it.
if(DEFINED ENV{PLUGINFS_ESP_SELFTEST})
    target_compile_definitions(${COMPONENT_LIB} PUBLIC PLUGINFS_ESP_SELFTEST=1)
endif()

# @req DEV-21. crash_report.c records a fault from inside IDF's panic handler; PANEL_CRASH_TEST adds the CRASH verb, never for a shipped image.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_panic_handler" "-Wl,-u,__wrap_esp_panic_handler")
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=mbedtls_x509_crt_verify_restartable" "-Wl,--wrap=mbedtls_x509_crt_verify_with_ca_cb")   # @req SEC-65: tls_dates.c
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=mbedtls_ssl_set_bio" "-Wl,-u,__wrap_mbedtls_ssl_set_bio")   # tls_receive.c
idf_component_get_property(mbedtls_folder mbedtls COMPONENT_DIR)
set_source_files_properties(tls_receive.c PROPERTIES INCLUDE_DIRECTORIES "${mbedtls_folder}/port/dynamic;${mbedtls_folder}/mbedtls/library" COMPILE_OPTIONS "-Os")
if(DEFINED ENV{PANEL_CRASH_TEST})
    target_compile_definitions(${COMPONENT_LIB} PRIVATE PANEL_CRASH_TEST=1)
    message(WARNING "panel: PANEL_CRASH_TEST is set - the CRASH verb resets this image on request. Test builds only.")
    if(DEFINED ENV{PANEL_WDOG_TIMEOUT_MS})   # @req DEV-27: a short watchdog for the QEMU proof
        target_compile_definitions(${COMPONENT_LIB} PRIVATE PANEL_WDOG_TIMEOUT_MS=$ENV{PANEL_WDOG_TIMEOUT_MS})
    endif()
endif()

if(SIM_LINE_MAX)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE SIM_LINE_MAX=${SIM_LINE_MAX})
endif()
# @req HW-32 @req HW-184 - a board target's `defines` (draw-buffer bytes and count) and bench geometry (plugin/targets.json `sim`), passed by plugc.
foreach(k PANEL_DRAW_BUFFER_BYTES PANEL_DRAW_BUFFERS BOARD_LCD_H_RES BOARD_LCD_V_RES BOARD_DIAGONAL_MM BOARD_WIDTH_MM
          BOARD_SHAPE_ROUND BOARD_FB_MODE BOARD_FLUSH_LINES BOARD_PIXEL_ASPECT BOARD_BACKLIGHT_DIMS)
    if(DEFINED ${k})
        target_compile_definitions(${COMPONENT_LIB} PRIVATE ${k}=${${k}})
    elseif(DEFINED ENV{${k}})   # @req HW-95: a bench build tried from the shell
        target_compile_definitions(${COMPONENT_LIB} PRIVATE ${k}=$ENV{${k}})
    endif()
endforeach()

# The debug log sink's broker, supplied at build time or not at all.
#
# PANEL_MQTT_PASS is a credential and must never acquire a default here or
# anywhere else in the tree: this repository is public - GitHub Pages serves
# the store out of it - so a password committed is a password published, and
# the broker's authentication becomes decoration. With no URI set the sink
# compiles in and stays inert, which is the state every shipped image is in.
foreach(v PANEL_MQTT_URI PANEL_MQTT_USER PANEL_MQTT_PASS PANEL_MQTT_CN)
    if(DEFINED ENV{${v}})
        target_compile_definitions(${COMPONENT_LIB} PUBLIC ${v}="$ENV{${v}}")
    endif()
endforeach()
# an mqtts:// sink verifies against PANEL_MQTT_CA and never skips it.
if("$ENV{PANEL_MQTT_URI}" MATCHES "^mqtts://")
    if(NOT DEFINED ENV{PANEL_MQTT_CA})
        message(FATAL_ERROR "panel: PANEL_MQTT_URI is mqtts:// - set PANEL_MQTT_CA to the broker's CA.")
    endif()
    configure_file("$ENV{PANEL_MQTT_CA}" "${CMAKE_CURRENT_BINARY_DIR}/panel_mqtt_ca.pem" COPYONLY)
    target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_BINARY_DIR}/panel_mqtt_ca.pem" TEXT)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE PANEL_MQTT_TLS=1)
endif()

# PROD-BLOCKER - @req DEV-14. The switch that lets this image be flashed by
# publishing firmware at it.
#
# Its own variable, deliberately not folded into the loop above. Setting a
# broker URI turns on a log sink and a "check for an update now" trigger, and
# every safety property of the update itself survives that: the image still
# comes from the store over TLS and is still the one the manifest named.
# Setting this turns on something else entirely - the bytes arrive on the
# broker, unsigned, and the only thing between a publish and a running image
# is the broker password and a digest the publisher wrote about its own
# payload. Two decisions, two switches, so that turning the instrument on
# cannot turn the hole on by accident.
#
# This is the gate that is structural. It is read by the preprocessor, so an
# image built without it does not contain the receiver at all - `nm` on the
# ELF finds no panel_ota_mqtt_bind body, no do_begin, no NVS key. Everything
# DEV-14 adds inside it, the per-board approval included, is therefore inside
# a thing that is absent rather than off. Do not turn this into a runtime
# check to make some workflow smoother; the workflow is what the approval is
# for.
#
# The approval is the second gate and it is not this one's kind. It is
# per-board state in NVS ("ota"/"push_ok"), granted and revoked over
# disp/<id>/dn/ota/, and published on disp/<id>/up/health - so within a
# development fleet it says which boards are deployment targets, and a board
# that has never been approved refuses. It narrows who this flag points at;
# it does not make the flag safe to ship.
#
# It says so at build time as well as at boot, because a warning nobody reads
# until they are already debugging on a bench is a warning that ships.
if(DEFINED ENV{PANEL_MQTT_OTA})
    target_compile_definitions(${COMPONENT_LIB} PUBLIC PANEL_MQTT_OTA=1)
    message(WARNING
        "panel: PANEL_MQTT_OTA is set - this image will install firmware "
        "published to its own dn/ota/ topics (DEV-14), on any board approved "
        "over dn/ota/approve; signed by its own key only when built with "
        "PANEL_OTA_KEY. Development boards only.")
    if(NOT DEFINED ENV{PANEL_MQTT_URI})
        message(WARNING
            "panel: PANEL_MQTT_OTA is set but PANEL_MQTT_URI is not, so there "
            "is no broker session to carry a push and the path stays inert.")
    endif()
endif()

# @req PLG-46. The switch that lets one plugin module be pushed onto this
# board's PluginFS partition by publishing it at the broker.
#
# Its own variable, structurally, the same reason PANEL_MQTT_OTA is not
# folded into PANEL_MQTT_URI: an image built without it carries no
# panel_plug_mqtt_bind() body at all. At runtime, though, it reuses
# PANEL_MQTT_OTA's own per-board approval rather than a second enrollment
# step (panel_plug_mqtt.h) - so a build defining this without also defining
# PANEL_MQTT_OTA compiles a receiver that will never accept a push, which is
# the safe direction for that mistake and is said out loud below rather than
# left for someone to discover on a bench.
if(DEFINED ENV{PANEL_MQTT_PLUG})
    target_compile_definitions(${COMPONENT_LIB} PUBLIC PANEL_MQTT_PLUG=1)
    message(WARNING
        "panel: PANEL_MQTT_PLUG is set - this image will accept a plugin "
        "module published to its own dn/plug/ topics (PLG-46), streamed "
        "into PluginFS, on any board approved over dn/ota/approve. "
        "Development boards only.")
    if(NOT DEFINED ENV{PANEL_MQTT_OTA})
        message(WARNING
            "panel: PANEL_MQTT_PLUG is set but PANEL_MQTT_OTA is not, so "
            "there is no board that can ever be approved and the path stays "
            "inert regardless of PANEL_MQTT_URI.")
    endif()
endif()
