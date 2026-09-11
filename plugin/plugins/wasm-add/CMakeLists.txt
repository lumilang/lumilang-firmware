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

# REALPATH because a set is composed of symlinks and the checker lives two
# directories up from the plugin's real home, not from the link.
get_filename_component(HERE "${CMAKE_CURRENT_LIST_DIR}" REALPATH)
set(WASM_SRC ${HERE}/add.c)
set(WASM_OUT ${CMAKE_CURRENT_BINARY_DIR}/add.wasm)
set(WASM_CHECK ${HERE}/../../wasmcheck.py)

idf_component_register(
    SRCS "wasm_add.c"
    REQUIRES plug cap_wasm esp_system
    EMBED_FILES "${WASM_OUT}")

# IDF runs every component's CMakeLists once in script mode to collect
# requirements, and add_custom_command does not exist there. Everything that
# builds something has to sit behind this guard.
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    # What wasmcheck reads besides the module (PLG-63). Without these,
    # dropping an entry from the shim's import table leaves ${WASM_OUT} up to
    # date, the command never re-runs, and the stale pass stands until the
    # next clean build. A capability added after this glob ran is not in the
    # list and does not need to be: it reaches a module only once a shim
    # names its macro, and the shim is.
    file(GLOB WASM_REACH_IN ${HERE}/plugin.json ${HERE}/*.c
         ${HERE}/../../caps/*/capability.json
         ${HERE}/../../caps/*/include/*_wasm.h)
    add_custom_command(
        OUTPUT ${WASM_OUT}
        # --target=wasm32 rather than the wasip1 default: no libc, no WASI
        # imports, no entry point. A module with no imports at all is the
        # honest first measurement, because nothing it costs can be blamed on
        # a host API.
        COMMAND $ENV{WASI_SDK}/bin/clang --target=wasm32 -Os -nostdlib
                -Wl,--no-entry -Wl,--export=add -Wl,--strip-all
                # The memory line every hosted module carries, and the reason
                # this one costs 5,556 bytes open rather than 72,852. One
                # page, fixed, and the three globals exported that let WAMR
                # allocate only what is below __heap_base: with a 2 KiB stack
                # and no data that is 4 KiB, the runtime's own page size,
                # instead of the 64 KiB the page declares. wasmcheck.py
                # refuses a module that leaves any of this out.
                -Wl,-z,stack-size=2048
                -Wl,--initial-memory=65536 -Wl,--max-memory=65536
                -Wl,--export=__heap_base -Wl,--export=__data_end
                -Wl,--export=__stack_pointer
                -o ${WASM_OUT} ${WASM_SRC}
        # Derive and apply this module's asyncify argument before the gate
        # runs, because the module that ships is the rewritten one. A no-op
        # for a module importing no verb declared blocking, which is every
        # module in the tree today - the line is here so that the day one of
        # its imports becomes blocking, this module is instrumented for it
        # rather than silently not. @req PLG-64
        COMMAND python3 ${WASM_CHECK} asyncify ${WASM_OUT} --plugin ${HERE}
        COMMAND python3 ${WASM_CHECK} check ${WASM_OUT} --plugin ${HERE}
        DEPENDS ${WASM_SRC} ${WASM_CHECK} ${WASM_REACH_IN}
        COMMENT "wasi-sdk: add.c -> add.wasm"
        VERBATIM)
    add_custom_target(wasm_add_module DEPENDS ${WASM_OUT})
    add_dependencies(${COMPONENT_LIB} wasm_add_module)
endif()
