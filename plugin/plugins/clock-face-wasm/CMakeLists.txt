# The module this plugin runs, compiled here by a different compiler for a
# different machine, from the clock-face plugin's own sources: clockmod.c is
# clock_face.c's logic, and the document is clock-face's own clock.lumi.json
# read at build time rather than copied, so the two cannot drift into
# different plugins.
#
# The build line is written out here rather than included from another plugin,
# and that is the hazard worth recording: plugin/test/test_wasm_conformance.py
# builds every module by reading the commands out of the plugin's own
# CMakeLists.txt, so a plugin that got its flags from an include() would have
# no build line for the suite to read. calculator-wasm/CMakeLists.txt carries
# the argument for the flags themselves, with the measurements behind it.
if(NOT DEFINED ENV{WASI_SDK})
    message(FATAL_ERROR
        "clock-face-wasm needs wasi-sdk. Set WASI_SDK to an unpacked release "
        "(https://github.com/WebAssembly/wasi-sdk/releases). A lab gets it "
        "mounted read-only at /opt/wasi-sdk/sdk.")
endif()

# REALPATH because a set is composed of symlinks, so a relative path out of a
# component has to be resolved through the link first.
get_filename_component(HERE "${CMAKE_CURRENT_LIST_DIR}" REALPATH)
set(WASM_SRC ${HERE}/clockmod.c)
set(MKDOC ${HERE}/../calculator-wasm/mkdoc.py)
set(LUMILANG_SRC ${HERE}/../clock-face/clock.lumi.json)
set(DOC_H ${CMAKE_CURRENT_BINARY_DIR}/clock_doc.h)
set(WASM_OUT ${CMAKE_CURRENT_BINARY_DIR}/clockmod.wasm)
set(WASM_CHECK ${HERE}/../../wasmcheck.py)

idf_component_register(
    SRCS "clock_face_wasm.c"
    REQUIRES plug cap_wasm cap_time esp_system
    EMBED_FILES "${WASM_OUT}")

# IDF runs every component's CMakeLists once in script mode to collect
# requirements, and add_custom_command does not exist there.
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
        OUTPUT ${DOC_H}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_CURRENT_BINARY_DIR}
        COMMAND python3 ${MKDOC} ${LUMILANG_SRC} ${DOC_H} CLOCK_DOC
        DEPENDS ${LUMILANG_SRC} ${MKDOC}
        COMMENT "clock.lumi.json -> clock_doc.h"
        VERBATIM)
    add_custom_command(
        OUTPUT ${WASM_OUT}
        COMMAND $ENV{WASI_SDK}/bin/clang --target=wasm32 -Os -nostdlib
                -I${CMAKE_CURRENT_BINARY_DIR}
                -Wl,--no-entry -Wl,--strip-all
                # Half a kilobyte of module stack. WAMR keeps call frames in
                # the native exec-env stack (MODULE_STACK in the shim), so what
                # is on this one is build()'s two address-taken buffers, 48
                # bytes between them, in a call tree with no recursion.
                # calculator-wasm's 4096 was swept against a 6.6 KB data
                # segment and a deeper tree, so inheriting it here would be a
                # number nothing measured.
                #
                # It bought headroom rather than bytes, which is worth knowing
                # before anyone repeats the exercise: @@WASMOPEN reports
                # lin=4096 at 2048 and at 512 alike, so the runtime's linear
                # allocation is granular at this size and the whole data +
                # stack layout has to cross a step before the figure moves.
                -Wl,-z,stack-size=512
                -Wl,--initial-memory=65536 -Wl,--max-memory=65536
                -Wl,--export=__heap_base -Wl,--export=__data_end
                -Wl,--export=__stack_pointer
                -Wl,--export=plug_init -Wl,--export=plug_view
                -Wl,--export=plug_event -Wl,--export=plug_stop
                -Wl,--export=plug_tick
                -o ${WASM_OUT} ${WASM_SRC}
        # Derive and apply this module's asyncify argument before the gate
        # runs, because the module that ships is the rewritten one. A no-op
        # for a module importing no verb declared blocking, which is every
        # module in the tree today - the line is here so that the day one of
        # its imports becomes blocking, this module is instrumented for it
        # rather than silently not. @req PLG-64
        COMMAND python3 ${WASM_CHECK} asyncify ${WASM_OUT} --plugin ${HERE}
        COMMAND python3 ${WASM_CHECK} check ${WASM_OUT} --plugin ${HERE}
        DEPENDS ${WASM_SRC} ${DOC_H} ${WASM_CHECK} ${WASM_REACH_IN}
        COMMENT "wasi-sdk: clockmod.c -> clockmod.wasm"
        VERBATIM)
    add_custom_target(clock_face_wasm_module DEPENDS ${WASM_OUT})
    add_dependencies(${COMPONENT_LIB} clock_face_wasm_module)
endif()
