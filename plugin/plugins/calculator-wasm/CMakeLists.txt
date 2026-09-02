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
set(LUMILANG_SRC ${HERE}/../calculator/calculator.lumi.json)
set(DOC_H ${CMAKE_CURRENT_BINARY_DIR}/calc_doc.h)
set(WASM_OUT ${CMAKE_CURRENT_BINARY_DIR}/calc.wasm)

idf_component_register(
    SRCS "calculator_wasm.c"
    REQUIRES plug cap_wasm esp_system
    EMBED_FILES "${WASM_OUT}")

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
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
        COMMAND $ENV{WASI_SDK}/bin/clang --target=wasm32 -Os -nostdlib
                -I${CMAKE_CURRENT_BINARY_DIR}
                -Wl,--no-entry -Wl,--strip-all
                # One 64 KiB page, and a 4 KiB stack inside it. clang defaults
                # the module's own stack to 64 KiB, which with a 6.6 KB data
                # segment asks WAMR for two pages - and 128 KiB of contiguous
                # internal RAM is not there on a C3 once LVGL has its buffers,
                # so instantiate failed with "allocate linear memory failed".
                # The module uses a few hundred bytes of stack and no malloc.
                -Wl,-z,stack-size=4096
                # Exactly one 64 KiB page. clang defaults the module's stack
                # to 64 KiB, which with a 6.6 KB data segment asks for two
                # pages, and 128 KiB of contiguous internal RAM is not there on
                # a C3 once LVGL has its buffers. The module asks for no heap,
                # so one page is the whole of its memory.
                -Wl,--initial-memory=65536
                -Wl,--export=plug_init -Wl,--export=plug_view
                -Wl,--export=plug_event -Wl,--export=plug_stop
                -Wl,--export=plug_tick
                -o ${WASM_OUT} ${WASM_SRC}
        DEPENDS ${WASM_SRC} ${DOC_H}
        COMMENT "wasi-sdk: calc.c -> calc.wasm"
        VERBATIM)
    add_custom_target(calc_wasm_module DEPENDS ${WASM_OUT})
    add_dependencies(${COMPONENT_LIB} calc_wasm_module)
endif()
