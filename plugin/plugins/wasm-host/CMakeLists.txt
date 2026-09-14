# The module this host carries, compiled here by a different compiler for a
# different machine. It is the calculator's source, not a copy of it: the whole
# claim this plugin makes on its first day is that the generic host runs the
# module calculator-wasm already runs, identically, so the two must not be able
# to drift into different modules.
#
# The build line is duplicated from calculator-wasm rather than shared, and
# that is on purpose. plugin/test/test_wasm_conformance.py builds every module
# by reading the commands out of the plugin's own CMakeLists.txt - "a second
# copy of the build line here would be a second answer to what the module is" -
# so a plugin that got its flags from an include() would have no build line for
# the suite to read, and the numbers below are exactly the ones that suite
# exists to keep honest.
if(NOT DEFINED ENV{WASI_SDK})
    message(FATAL_ERROR
        "wasm-host needs wasi-sdk. Set WASI_SDK to an unpacked release "
        "(https://github.com/WebAssembly/wasi-sdk/releases). A lab gets it "
        "mounted read-only at /opt/wasi-sdk/sdk.")
endif()

# REALPATH for the reason calc-conformance/CMakeLists.txt spells out: a set is
# composed of symlinks, so a relative path out of a component must be resolved
# through the link first.
get_filename_component(HERE "${CMAKE_CURRENT_LIST_DIR}" REALPATH)
set(WASM_SRC ${HERE}/../calculator-wasm/calc.c)
# Duplicated from calculator-wasm/CMakeLists.txt for the same reason the rest
# of this build line is duplicated rather than shared (see header comment):
# calc.c needs mpaland/printf (issue #565), at calculator-wasm's one pin.
include(${HERE}/../../../tools/fetchdep.cmake)
fetchdep(${HERE}/../calculator-wasm/deps/printf.json)
set(PRINTF_SRC ${printf_SOURCE_DIR}/printf.c)
set(MKDOC ${HERE}/../calculator-wasm/mkdoc.py)
set(LUMILANG_SRC ${HERE}/../calculator/calculator.lumi.json)
set(DOC_H ${CMAKE_CURRENT_BINARY_DIR}/calc_doc.h)
set(WASM_OUT ${CMAKE_CURRENT_BINARY_DIR}/module.wasm)
set(WASM_CHECK ${HERE}/../../wasmcheck.py)

idf_component_register(
    SRCS "wasm_host.c"
    INCLUDE_DIRS "include"
    REQUIRES plug cap_wasm esp_system
    EMBED_FILES "${WASM_OUT}")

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
        COMMAND python3 ${MKDOC} ${LUMILANG_SRC} ${DOC_H}
        DEPENDS ${LUMILANG_SRC} ${MKDOC}
        COMMENT "calculator.lumi.json -> calc_doc.h"
        VERBATIM)
    add_custom_command(
        OUTPUT ${WASM_OUT}
        # -nostdlib and --target=wasm32: no libc, no WASI imports, no entry
        # point. The only imports are the two host functions wasm_host.c
        # publishes, which is what makes the import list countable.
        COMMAND $ENV{WASI_SDK}/bin/clang --target=wasm32 -Os -nostdlib -flto
                -I${CMAKE_CURRENT_BINARY_DIR} -I${printf_SOURCE_DIR}
                -Wl,--no-entry -Wl,--strip-all
                # A 4 KiB stack inside the page. clang defaults the module's
                # own stack to 64 KiB, which with a 6.6 KB data segment asks
                # WAMR for two pages - and 128 KiB of contiguous internal RAM
                # is not there on a C3 once LVGL has its buffers.
                -Wl,-z,stack-size=4096
                # Exactly one 64 KiB page, and a maximum of one, so that the
                # page is a declaration rather than an allocation. WAMR only
                # instantiates the bytes below __heap_base when the module
                # exports it alongside __data_end and cannot grow: 12,288
                # bytes of linear memory instead of 65,536. wasmcheck.py
                # refuses a module that leaves any of this out, and cap_wasm
                # says so at every open of a module that took its whole page.
                -Wl,--initial-memory=65536 -Wl,--max-memory=65536
                -Wl,--export=__heap_base -Wl,--export=__data_end
                -Wl,--export=__stack_pointer
                -Wl,--export=plug_init -Wl,--export=plug_view
                -Wl,--export=plug_event -Wl,--export=plug_stop
                -Wl,--export=plug_tick
                -DPRINTF_DISABLE_SUPPORT_FLOAT
                -DPRINTF_DISABLE_SUPPORT_EXPONENTIAL
                -DPRINTF_DISABLE_SUPPORT_LONG_LONG
                -o ${WASM_OUT} ${WASM_SRC} ${PRINTF_SRC}
        # Derive and apply this module's asyncify argument before the gate
        # runs, because the module that ships is the rewritten one. A no-op
        # for a module importing no verb declared blocking, which is every
        # module in the tree today - the line is here so that the day one of
        # its imports becomes blocking, this module is instrumented for it
        # rather than silently not. @req PLG-64
        COMMAND python3 ${WASM_CHECK} asyncify ${WASM_OUT} --plugin ${HERE}
        COMMAND python3 ${WASM_CHECK} check ${WASM_OUT} --plugin ${HERE}
        DEPENDS ${WASM_SRC} ${PRINTF_SRC} ${printf_SOURCE_DIR}/printf.h
                ${DOC_H} ${WASM_CHECK} ${WASM_REACH_IN}
        COMMENT "wasi-sdk: calc.c -> module.wasm"
        VERBATIM)
    add_custom_target(wasm_host_module DEPENDS ${WASM_OUT})
    add_dependencies(${COMPONENT_LIB} wasm_host_module)
endif()
