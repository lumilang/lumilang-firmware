# wasm-caps-probe's role for PLG-38's resource registry instead of its import
# shapes - see capsresource.c.
if(NOT DEFINED ENV{WASI_SDK})
    message(FATAL_ERROR
        "wasm-caps-resource needs wasi-sdk. Set WASI_SDK to an unpacked "
        "release (https://github.com/WebAssembly/wasi-sdk/releases).")
endif()

get_filename_component(HERE "${CMAKE_CURRENT_LIST_DIR}" REALPATH)
set(WASM_SRC ${HERE}/capsresource.c)
set(WASM_OUT ${CMAKE_CURRENT_BINARY_DIR}/capsresource.wasm)
set(WASM_CHECK ${HERE}/../../wasmcheck.py)

idf_component_register(
    SRCS "wasm_caps_resource.c"
    REQUIRES plug cap_wasm esp_system
    EMBED_FILES "${WASM_OUT}")

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    add_custom_command(
        OUTPUT ${WASM_OUT}
        COMMAND $ENV{WASI_SDK}/bin/clang --target=wasm32 -Os -nostdlib
                -Wl,--no-entry
                -Wl,--export=do_open -Wl,--export=do_poll
                -Wl,--export=do_result -Wl,--export=do_close
                -Wl,--export=boom
                -Wl,--strip-all
                -Wl,-z,stack-size=2048
                -Wl,--initial-memory=65536 -Wl,--max-memory=65536
                -Wl,--export=__heap_base -Wl,--export=__data_end
                -Wl,--export=__stack_pointer
                -o ${WASM_OUT} ${WASM_SRC}
        COMMAND python3 ${WASM_CHECK} ${WASM_OUT}
        DEPENDS ${WASM_SRC} ${WASM_CHECK}
        COMMENT "wasi-sdk: capsresource.c -> capsresource.wasm"
        VERBATIM)
    add_custom_target(wasm_caps_resource_module DEPENDS ${WASM_OUT})
    add_dependencies(${COMPONENT_LIB} wasm_caps_resource_module)
endif()
