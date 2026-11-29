# MicroPython's embed package (genembed.py, at micropython.json's pin) compiled in. Composed by target
# (plugin/targets.json `psram_plugins`), called by the renderer under PANEL_PYTHON. @req PLG-102
# PANEL_DEV_PYTHON=1 in the environment (a dev image, never a published one: plugc refuses it with a signing key)
# adds the dev Python session (DEV-49). Unset, this file configures exactly what it did before.
set(dev_sources)
set(dev_requires)
if("$ENV{PANEL_DEV_PYTHON}" STREQUAL "1")
    # cap_i2c's, cap_network's and cap_ssdp's MicroPython adapters (capability.json `python_source`) are compiled
    # here, beside MicroPython's headers.
    set(dev_sources "python_dev_session.c" "python_dev_vm.c" "python_dev_http.c" "python_dev_json.c" "python_dev_codec.c" "python_dev_stream.c"
                    "../cap_i2c/cap_i2c_python.c" "../cap_network/cap_network_python.c"
                    "../cap_ssdp/cap_ssdp_python.c")
    set(dev_requires cap_https cap_i2c cap_network cap_ssdp json_stream xml_stream)
endif()
idf_component_register(SRCS "cap_python.c" "python_vm.c" ${dev_sources}
                       INCLUDE_DIRS "include"
                       PRIV_INCLUDE_DIRS "port" "."
                       PRIV_REQUIRES esp_timer heap freertos spi_flash ${dev_requires})

# cap_ble's adapter only where the set composes cap_ble (capability.json `chips`, `sdkconfig`): a dev image for a chip
# with no radio, or a set without the BLE stack, carries no `lumilang.ble`. @req PLG-109
if("$ENV{PANEL_DEV_PYTHON}" STREQUAL "1" AND NOT CMAKE_BUILD_EARLY_EXPANSION)
    idf_build_get_property(build_components BUILD_COMPONENTS)
    if("cap_ble" IN_LIST build_components)
        target_sources(${COMPONENT_LIB} PRIVATE "../cap_ble/cap_ble_python.c")
        target_link_libraries(${COMPONENT_LIB} PRIVATE idf::cap_ble)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE CAP_PYTHON_BLE=1)
    endif()
endif()

# Build-wide: the core's hooks (lumilang/engine/lumilang_python.inc) and cap_control.h's room read them;
# main cannot name an optional component in its requirements.
idf_build_set_property(COMPILE_DEFINITIONS "-DPANEL_PYTHON=1" APPEND)
idf_build_set_property(INCLUDE_DIRECTORIES "${CMAKE_CURRENT_LIST_DIR}/include" APPEND)
if("$ENV{PANEL_DEV_PYTHON}" STREQUAL "1")
    # The renderer's lumilang.render() hook, mqtt-link's longer line and the setup line's devpy= read it. @req DEV-49
    idf_build_set_property(COMPILE_DEFINITIONS "-DPANEL_DEV_PYTHON=1" APPEND)
endif()

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    idf_build_get_property(python PYTHON)
    execute_process(COMMAND ${python} ${CMAKE_CURRENT_LIST_DIR}/genembed.py
                    OUTPUT_VARIABLE package OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE made)
    if(made)
        message(FATAL_ERROR "cap_python: genembed.py made no MicroPython embed package (above)")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
                 genembed.py micropython.json port/mpconfigport.h python_vm.c python_vm.h include/cap_python.h)
    if("$ENV{PANEL_DEV_PYTHON}" STREQUAL "1")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
                     python_dev_vm.c python_dev_http.c python_dev_json.c python_dev.h include/cap_python_dev.h)
    endif()
    file(GLOB core_sources ${package}/py/*.c)
    set(third_party ${core_sources} ${package}/shared/runtime/gchelper_generic.c ${package}/port/mphalport.c)
    target_sources(${COMPONENT_LIB} PRIVATE ${third_party})
    target_include_directories(${COMPONENT_LIB} PRIVATE ${package})
    set_source_files_properties(${third_party} PROPERTIES COMPILE_OPTIONS "-w")
    # python_vm.c's __wrap_mp_compile() bounds the nesting before MicroPython's compiler sees it. @req PLG-102
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=mp_compile")
    # IDF's assert passes only a base name: the mark tells cap_python.c's wrap a MicroPython file from ours. @req PLG-136
    target_compile_options(${COMPONENT_LIB} PRIVATE "-fmacro-prefix-map=${package}/py/=micropython-py-")
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=__assert_func")
endif()
