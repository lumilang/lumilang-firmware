# The module is compiled here, by a different compiler, for a different
# machine - and its document is generated from the native plugin's own
# calculator.lumi.json, so the two cannot show different screens.
if(NOT DEFINED ENV{WASI_SDK})
    message(FATAL_ERROR
        "calculator-wasm needs wasi-sdk. Set WASI_SDK to an unpacked release "
        "(https://github.com/WebAssembly/wasi-sdk/releases). A lab gets it "
        "mounted read-only at /opt/wasi-sdk/sdk.")
endif()

# REALPATH for the reason calc-conformance/CMakeLists.txt spells out: a set is
# composed of symlinks, so a relative path out of a component must be resolved
# through the link first. Without it this would find the native calculator only
# when the native calculator happened to be in the same set.
get_filename_component(HERE "${CMAKE_CURRENT_LIST_DIR}" REALPATH)
set(WASM_SRC ${HERE}/calc.c)
# mpaland/printf (issue #565): a real, freestanding snprintf, fetched at the
# commit deps/printf.json pins, patched (REG-7). calc.c's own header comment has the
# zero-import argument and the float/exponential/long-long-disabled rationale
# below.
include(${HERE}/../../../tools/fetchdep.cmake)
fetchdep(${HERE}/deps/printf.json)
set(PRINTF_SRC ${printf_SOURCE_DIR}/printf.c)
set(LUMILANG_SRC ${HERE}/../calculator/calculator.lumi.json)
set(DOC_H ${CMAKE_CURRENT_BINARY_DIR}/calc_doc.h)
set(WASM_OUT ${CMAKE_CURRENT_BINARY_DIR}/calc.wasm)
set(WASM_CHECK ${HERE}/../../wasmcheck.py)

idf_component_register(
    SRCS "calculator_wasm.c"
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
        COMMAND python3 ${HERE}/mkdoc.py ${LUMILANG_SRC} ${DOC_H}
        DEPENDS ${LUMILANG_SRC} ${HERE}/mkdoc.py
        COMMENT "calculator.lumi.json -> calc_doc.h"
        VERBATIM)
    add_custom_command(
        OUTPUT ${WASM_OUT}
        # -nostdlib and --target=wasm32: no libc, no WASI imports, no entry
        # point. The only imports are the two host functions, which is what
        # makes the import list countable.
        COMMAND $ENV{WASI_SDK}/bin/clang --target=wasm32 -Os -nostdlib -flto
                -I${CMAKE_CURRENT_BINARY_DIR} -I${printf_SOURCE_DIR}
                -Wl,--no-entry -Wl,--strip-all
                # A 4 KiB stack inside the page. clang defaults the module's
                # own stack to 64 KiB, which with a 6.6 KB data segment asks
                # WAMR for two pages - and 128 KiB of contiguous internal RAM
                # is not there on a C3 once LVGL has its buffers, so
                # instantiate failed with "allocate linear memory failed".
                # The module uses a few hundred bytes of stack and no malloc.
                -Wl,-z,stack-size=4096
                # Exactly one 64 KiB page, and a maximum of one, so that the
                # page is a declaration rather than an allocation. WAMR only
                # instantiates the bytes below __heap_base when the module
                # exports it alongside __data_end and cannot grow: 6.6 KB of
                # data and the 4 KiB stack come to 12,288 bytes of linear
                # memory instead of 65,536, and an open calculator costs
                # 25,120 bytes rather than 90,244 (plugin/plugins/wasm-bench,
                # written up in cap_wasm.c). __stack_pointer is exported so
                # that the runtime's shared execution environment can be told
                # where this module's stack is without allocating one to ask.
                # wasmcheck.py refuses a module that leaves any of this out.
                -Wl,--initial-memory=65536 -Wl,--max-memory=65536
                -Wl,--export=__heap_base -Wl,--export=__data_end
                -Wl,--export=__stack_pointer
                -Wl,--export=plug_init -Wl,--export=plug_view
                -Wl,--export=plug_event -Wl,--export=plug_stop
                -Wl,--export=plug_tick
                -DPRINTF_DISABLE_SUPPORT_FLOAT
                -DPRINTF_DISABLE_SUPPORT_EXPONENTIAL
                -DPRINTF_DISABLE_SUPPORT_LONG_LONG
                # -flto is load-bearing, not a size tweak: printf.c's engine
                # always contains `out = _out_null;` (its own NULL-buffer
                # probe path) next to the real `out(...)` calls, so without
                # cross-TU inlining wasm-ld always emits a populated
                # table+element section for the two function addresses -
                # and this project's WAMR is built with WASM_BUILD_REF_TYPES=0
                # (k8s/esp32-lab/tiny-template.yml, PLG-12), which refuses to
                # load any module with one. -flto lets the compiler see calc.c
                # only ever calls with a real, non-null static buffer, so it
                # proves the branch dead, inlines through, and never takes
                # either function's address - checked directly by diffing the
                # section list with and without the flag.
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
        COMMENT "wasi-sdk: calc.c -> calc.wasm"
        VERBATIM)
    add_custom_target(calc_wasm_module DEPENDS ${WASM_OUT})
    add_dependencies(${COMPONENT_LIB} calc_wasm_module)
endif()
