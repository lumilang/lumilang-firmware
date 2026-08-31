# The module is compiled here, by a different compiler, for a different
# machine. That is the whole idea being tested: what ships to the device is
# bytecode, and nothing in the ESP toolchain knows how to produce it.
#
# WASI_SDK is required rather than searched for, because a silent fallback to
# "no module" would turn a missing toolchain into a mysterious runtime failure
# two layers away.
if(NOT DEFINED ENV{WASI_SDK})
    message(FATAL_ERROR
        "wasm-add needs wasi-sdk. Set WASI_SDK to an unpacked release "
        "(https://github.com/WebAssembly/wasi-sdk/releases).")
endif()

set(WASM_SRC ${CMAKE_CURRENT_LIST_DIR}/add.c)
set(WASM_OUT ${CMAKE_CURRENT_BINARY_DIR}/add.wasm)

idf_component_register(
    SRCS "wasm_add.c"
    REQUIRES plug cap_wasm esp_system
    EMBED_FILES "${WASM_OUT}")

# IDF runs every component's CMakeLists once in script mode to collect
# requirements, and add_custom_command does not exist there. Everything that
# builds something has to sit behind this guard.
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    add_custom_command(
        OUTPUT ${WASM_OUT}
        # --target=wasm32 rather than the wasip1 default: no libc, no WASI
        # imports, no entry point. A module with no imports at all is the
        # honest first measurement, because nothing it costs can be blamed on
        # a host API.
        COMMAND $ENV{WASI_SDK}/bin/clang --target=wasm32 -Os -nostdlib
                -Wl,--no-entry -Wl,--export=add -Wl,--strip-all
                -o ${WASM_OUT} ${WASM_SRC}
        DEPENDS ${WASM_SRC}
        COMMENT "wasi-sdk: add.c -> add.wasm"
        VERBATIM)
    add_custom_target(wasm_add_module DEPENDS ${WASM_OUT})
    add_dependencies(${COMPONENT_LIB} wasm_add_module)
endif()
