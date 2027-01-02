# MicroPython's embed package (genembed.py, at micropython.json's pin) compiled in. Composed by target
# (plugin/targets.json `psram_plugins`), called by the renderer under PANEL_PYTHON. @req PLG-102
# The session's worker, where a network-granted app's script runs with lumilang.http, lumilang.ssdp, lumilang.network and the
# streams (PLG-124), only where the image class names CAP_PYTHON_SESSION 1 (plugin/targets.json `defines`, PLG-134).
# PANEL_DEV_PYTHON=1 in the environment (a dev image, never a published one: plugc refuses it with a signing key) adds
# it and the dev session's PY* protocol (DEV-49). cap_network's and cap_ssdp's MicroPython adapters (capability.json
# `python_source`) are compiled here, beside MicroPython's headers; cap_i2c's only for a dev session, the one that
# takes an I2C grant. @req PLG-124 @req PLG-134
set(session 0)
set(session_sources)
set(session_requires cap_https cap_keep cap_network cap_secret cap_ssdp cap_time json_stream mbedtls xml_stream)
if(CAP_PYTHON_SESSION OR "$ENV{PANEL_DEV_PYTHON}" STREQUAL "1")
    set(session 1)
    set(session_sources "python_dev_session.c" "python_dev_vm.c" "python_dev_http.c" "python_dev_codec.c"
                        "python_dev_stream.c" "python_dev_filter.c" "python_dev_async.c" "python_dev_time.c" "python_dev_store.c" "python_dev_text.c" "../cap_network/cap_network_python.c" "../cap_ssdp/cap_ssdp_python.c")
endif()
if("$ENV{PANEL_DEV_PYTHON}" STREQUAL "1")
    list(APPEND session_sources "../cap_i2c/cap_i2c_python.c")
    list(APPEND session_requires cap_i2c)   # composed by dev-python's requires, not cap_python's
endif()
idf_component_register(SRCS "cap_python.c" "python_vm.c" "python_json.c" "python_math.c" ${session_sources}
                       INCLUDE_DIRS "include"
                       PRIV_INCLUDE_DIRS "port" "."
                       PRIV_REQUIRES esp_timer heap freertos spi_flash ${session_requires})
target_compile_definitions(${COMPONENT_LIB} PRIVATE CAP_PYTHON_SESSION=${session})
if(NOT CMAKE_BUILD_EARLY_EXPANSION)   # a few calls a request or a handler: -Os in every image, as json_stream
    set_source_files_properties("cap_python.c" "python_vm.c" "python_math.c" "python_json.c" ${session_sources} PROPERTIES COMPILE_OPTIONS "-Os")
endif()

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
if(session)   # panel_plugfs.c keeps a network app's yes only in an image with a worker to lend the network to (PLG-150)
    idf_build_set_property(COMPILE_DEFINITIONS "-DPANEL_NETWORK_CONSENT=1" APPEND)
endif()
if("$ENV{PANEL_DEV_PYTHON}" STREQUAL "1")
    # The renderer's lumilang.render() hook, mqtt-link's longer line and the setup line's devpy= read it. @req DEV-49
    idf_build_set_property(COMPILE_DEFINITIONS "-DPANEL_DEV_PYTHON=1" APPEND)
endif()

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    idf_build_get_property(python PYTHON)
    execute_process(COMMAND ${CMAKE_COMMAND} -E env CAP_PYTHON_SESSION=${session} ${python} ${CMAKE_CURRENT_LIST_DIR}/genembed.py
                    OUTPUT_VARIABLE package OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE made)
    if(made)
        message(FATAL_ERROR "cap_python: genembed.py made no MicroPython embed package (above)")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
                 genembed.py freeze_asyncio.py panel_asyncio.py micropython.json port/mpconfigport.h python_vm.c python_vm.h python_json.c python_math.c include/cap_python.h
                 python_dev_vm.c python_dev_http.c python_dev_stream.c python_dev_filter.c python_dev_filter.h python_dev_async.c python_dev_time.c python_dev_store.c python_dev_text.c python_dev.h include/cap_python_dev.h)
    file(GLOB core_sources ${package}/py/*.c)
    set(third_party ${core_sources} ${package}/shared/runtime/gchelper_generic.c ${package}/port/mphalport.c)
    target_sources(${COMPONENT_LIB} PRIVATE ${third_party})
    target_include_directories(${COMPONENT_LIB} PRIVATE ${package})
    set_source_files_properties(${third_party} PROPERTIES COMPILE_OPTIONS "-w")
    # What mostly runs while a script is read, raises or makes text: -Os. The interpreter's loop, the collector, and what every name
    # or attribute passes stay at the image's level: qstr.c alone, which hashes each name, made an attribute read 14 % slower.
    set(seldom compile parse lexer reader scope emitbc emitcommon emitglue objstr objstrunicode objtype objexcept mpprint formatfloat
               parsenum parsenumbase modbuiltins builtinimport objint_longlong objenumerate objreversed objzip objmap objslice
               objint objmodule objobject moderrno modasyncio pairheap frozen_asyncio repl showbc unicode vstr binary)
    list(TRANSFORM seldom PREPEND "${package}/py/")
    list(TRANSFORM seldom APPEND ".c")
    set_source_files_properties(${seldom} PROPERTIES COMPILE_OPTIONS "-w;-Os")
    # python_vm.c's __wrap_mp_compile() bounds the nesting before MicroPython's compiler sees it. @req PLG-102
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=mp_compile")
    # python_vm.c's __wrap_mp_seq_multiply() refuses a repetition larger than any object. @req PLG-139
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=mp_seq_multiply")
    if(session)   # python_dev_text.c's table of a text's methods has casefold() too. @req PLG-207
        target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=mp_obj_str_locals_dict")
    endif()
    # python_vm.c asks a script's bounds inside built-in calls. @req PLG-197
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=mp_cstack_check")
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=mp_obj_equal")
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=mp_unary_op")
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=mp_call_function_n_kw")
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=mp_call_method_n_kw")
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=m_malloc_maybe")
    # IDF's assert passes only a base name: the mark tells cap_python.c's wrap a MicroPython file from ours. @req PLG-136
    target_compile_options(${COMPONENT_LIB} PRIVATE "-fmacro-prefix-map=${package}/py/=micropython-py-")
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=__assert_func")
    # An image with silent asserts keeps file and line in this component's checks: the wrap reads them. @req PLG-136
    target_compile_options(${COMPONENT_LIB} PRIVATE "SHELL:-include ${CMAKE_CURRENT_LIST_DIR}/port/python_check.h")
endif()
