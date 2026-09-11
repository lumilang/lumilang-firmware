# The module is compiled here, by a different compiler, for a different
# machine - the same arrangement wasm-add uses, for a module that proves
# PLG-38's three new import shapes instead of PLG-12's first one.
if(NOT DEFINED ENV{WASI_SDK})
    message(FATAL_ERROR
        "wasm-caps-probe needs wasi-sdk. Set WASI_SDK to an unpacked release "
        "(https://github.com/WebAssembly/wasi-sdk/releases).")
endif()

# REALPATH because a set is composed of symlinks and the checker lives two
# directories up from the plugin's real home, not from the link.
get_filename_component(HERE "${CMAKE_CURRENT_LIST_DIR}" REALPATH)
set(WASM_SRC ${HERE}/capsprobe.c)
set(WASM_OUT ${CMAKE_CURRENT_BINARY_DIR}/capsprobe.wasm)
set(WASM_CHECK ${HERE}/../../wasmcheck.py)

idf_component_register(
    SRCS "wasm_caps_probe.c"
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
        # --target=wasm32, -nostdlib: no libc, no WASI imports, no entry
        # point. The only imports are the three named in capsprobe.c.
        COMMAND $ENV{WASI_SDK}/bin/clang --target=wasm32 -Os -nostdlib
                -Wl,--no-entry -Wl,--export=probe_sum -Wl,--strip-all
                # The same shrunk-memory line every hosted module carries -
                # see cap_wasm.c and wasmcheck.py for what it buys and why a
                # module that leaves it out is refused.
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
        COMMENT "wasi-sdk: capsprobe.c -> capsprobe.wasm"
        VERBATIM)
    add_custom_target(wasm_caps_probe_module DEPENDS ${WASM_OUT})
    add_dependencies(${COMPONENT_LIB} wasm_caps_probe_module)
endif()
