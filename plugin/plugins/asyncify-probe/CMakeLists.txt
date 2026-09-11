# The module is compiled here by wasi-sdk and then rewritten by wasm-opt, and
# the second step is the one worth reading.
#
# NOTHING HERE NAMES AN ASYNCIFY FLAG. `wasmcheck.py asyncify` reads the
# module's own import section and the fourth field of the entries its
# plugin's table publishes, works out which of the verbs this module actually
# imports were declared blocking, and derives
# --pass-arg=asyncify-imports@env.<each of them>. That is PLG-64: the author
# writes straight-line blocking code and declares nothing, because there is
# nothing here they could get right that the build cannot get right for them.
# wasmcheck.py's own comment carries why it must be `asyncify-imports` and
# never `asyncify-onlylist`, and why `asyncify-ignore-indirect` is not passed.
#
# A plugin with no blocking import runs the same line and is left alone, so
# this step is safe to add to any module's build and only costs bytes where a
# verb waits.
if(NOT DEFINED ENV{WASI_SDK})
    message(FATAL_ERROR
        "asyncify-probe needs wasi-sdk. Set WASI_SDK to an unpacked release "
        "(https://github.com/WebAssembly/wasi-sdk/releases). A lab gets it "
        "mounted read-only at /opt/wasi-sdk/sdk.")
endif()
# By name rather than by a module that quietly never suspends. PLAB-23 put
# wasm-opt in every lab and on the CI runners; without it this plugin's module
# would build, link, pass wasmcheck, boot, and return a wrong answer.
if(NOT DEFINED ENV{WASM_OPT_BIN})
    message(FATAL_ERROR
        "asyncify-probe imports a verb declared blocking, so its module has "
        "to be asyncified, and WASM_OPT_BIN names no wasm-opt. A lab and a "
        "CI runner both carry one (PLAB-23).")
endif()

get_filename_component(HERE "${CMAKE_CURRENT_LIST_DIR}" REALPATH)
set(WASM_SRC ${HERE}/probe.c)
set(WASM_OUT ${CMAKE_CURRENT_BINARY_DIR}/probe.wasm)
set(WASM_CHECK ${HERE}/../../wasmcheck.py)

idf_component_register(
    SRCS "asyncify_probe.c"
    REQUIRES plug cap_wasm esp_system esp_timer
    EMBED_FILES "${WASM_OUT}")

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    # What wasmcheck reads besides the module (PLG-63), and now also what the
    # asyncify step reads: a verb that stops being blocking, or starts, is a
    # change to one of these files and has to rebuild the module.
    file(GLOB WASM_REACH_IN ${HERE}/plugin.json ${HERE}/*.c
         ${HERE}/../../caps/*/capability.json
         ${HERE}/../../caps/*/include/*_wasm.h)
    add_custom_command(
        OUTPUT ${WASM_OUT}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_CURRENT_BINARY_DIR}
        # The same link line every module in the tree carries, and for the same
        # reasons calculator-wasm/CMakeLists.txt sets out. One page, a maximum
        # equal to it, the three aux exports, --strip-all.
        #
        # 1 KiB of module stack rather than the clock's 512: a suspended module
        # holds its C shadow stack for the whole wait, and probe_hello ->
        # step -> the import is three frames with locals live across each one,
        # while probe_live is called on top of them meanwhile.
        COMMAND $ENV{WASI_SDK}/bin/clang --target=wasm32 -Os -nostdlib
                -Wl,--no-entry -Wl,--strip-all
                -Wl,-z,stack-size=1024
                -Wl,--initial-memory=65536 -Wl,--max-memory=65536
                -Wl,--export=__heap_base -Wl,--export=__data_end
                -Wl,--export=__stack_pointer
                -Wl,--export=probe_hello -Wl,--export=probe_live
                -Wl,--export=probe_unwind_data
                -Wl,--export=probe_unwind_used
                -o ${WASM_OUT} ${WASM_SRC}
        COMMAND python3 ${WASM_CHECK} asyncify ${WASM_OUT} --plugin ${HERE}
        COMMAND python3 ${WASM_CHECK} check ${WASM_OUT} --plugin ${HERE}
        DEPENDS ${WASM_SRC} ${WASM_CHECK} ${WASM_REACH_IN}
        COMMENT "wasi-sdk + wasm-opt: probe.c -> probe.wasm"
        VERBATIM)
    add_custom_target(asyncify_probe_module DEPENDS ${WASM_OUT})
    add_dependencies(${COMPONENT_LIB} asyncify_probe_module)
endif()
