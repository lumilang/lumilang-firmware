# The module, built by wasi-sdk from sensor.c with the document from sensor.lumi.json (mkdoc.py). The build line is
# written out here because plugin/test/test_wasm_conformance.py reads it from this file.
if(NOT DEFINED ENV{WASI_SDK})
    message(FATAL_ERROR
        "sensor-echo-wasm needs wasi-sdk. Set WASI_SDK to an unpacked release "
        "(https://github.com/WebAssembly/wasi-sdk/releases). A lab gets it "
        "mounted read-only at /opt/wasi-sdk/sdk.")
endif()

get_filename_component(HERE "${CMAKE_CURRENT_LIST_DIR}" REALPATH)
set(WASM_SRC ${HERE}/sensor.c)
set(MKDOC ${HERE}/../calculator-wasm/mkdoc.py)
set(LUMILANG_SRC ${HERE}/sensor.lumi.json)
set(DOC_H ${CMAKE_CURRENT_BINARY_DIR}/sensor_doc.h)
set(WASM_OUT ${CMAKE_CURRENT_BINARY_DIR}/sensor.wasm)
set(WASM_CHECK ${HERE}/../../wasmcheck.py)

idf_component_register(
    SRCS "sensor_echo_wasm.c"
    REQUIRES plug cap_wasm cap_i2c cap_uart cap_reading
    EMBED_FILES "${WASM_OUT}")

# The plugin whose manifest grant the module's i2c and uart calls run under (PLG-104, PLG-105).
target_compile_definitions(${COMPONENT_LIB} PRIVATE CAP_GRANT_ID="sensor-echo-wasm")

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    file(GLOB WASM_REACH_IN ${HERE}/plugin.json ${HERE}/*.c
         ${HERE}/../../caps/*/capability.json
         ${HERE}/../../caps/*/include/*_wasm.h)
    add_custom_command(
        OUTPUT ${DOC_H}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_CURRENT_BINARY_DIR}
        COMMAND python3 ${MKDOC} ${LUMILANG_SRC} ${DOC_H} SENSOR_DOC
        DEPENDS ${LUMILANG_SRC} ${MKDOC}
        COMMENT "sensor.lumi.json -> sensor_doc.h"
        VERBATIM)
    add_custom_command(
        OUTPUT ${WASM_OUT}
        COMMAND $ENV{WASI_SDK}/bin/clang --target=wasm32 -Os -nostdlib
                -I${CMAKE_CURRENT_BINARY_DIR}
                -Wl,--no-entry -Wl,--strip-all
                # Half a kilobyte of module stack: measure()'s 38 bytes of locals and listen()'s 76, no recursion.
                -Wl,-z,stack-size=512
                -Wl,--initial-memory=65536 -Wl,--max-memory=65536
                -Wl,--export=__heap_base -Wl,--export=__data_end
                -Wl,--export=__stack_pointer
                -Wl,--export=plug_init -Wl,--export=plug_view
                -Wl,--export=plug_event -Wl,--export=plug_stop
                -Wl,--export=plug_tick
                -o ${WASM_OUT} ${WASM_SRC}
        COMMAND python3 ${WASM_CHECK} asyncify ${WASM_OUT} --plugin ${HERE}
        COMMAND python3 ${WASM_CHECK} check ${WASM_OUT} --plugin ${HERE}
        DEPENDS ${WASM_SRC} ${DOC_H} ${WASM_CHECK} ${WASM_REACH_IN}
        COMMENT "wasi-sdk: sensor.c -> sensor.wasm"
        VERBATIM)
    add_custom_target(sensor_echo_wasm_module DEPENDS ${WASM_OUT})
    add_dependencies(${COMPONENT_LIB} sensor_echo_wasm_module)
endif()
