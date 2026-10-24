# The module this plugin runs, compiled here by a different compiler for a
# different machine. chan.c is samsung_tv.c's chan_open()/chan_hello()/
# send_key(), transcribed; the protocol half it needs - what the channel's
# first message means, what each outcome does to a pairing - is the
# samsung-proto library plugin, which the shim links against and the module
# cannot, because it reads JSON with json-stream and there is no libc under
# --target=wasm32 -nostdlib for json-stream to be built against.
#
# The build line is written out here rather than included from another plugin:
# plugin/test/test_wasm_conformance.py builds every module by reading the
# commands out of the plugin's own CMakeLists.txt, so a plugin that got its
# flags from an include() would have no build line for the suite to read.
# calculator-wasm/CMakeLists.txt carries the argument for the flags themselves.
#
# NOTHING HERE NAMES AN ASYNCIFY FLAG. `wasmcheck.py asyncify` reads the
# module's own import section and the fourth field of the entries its plugin's
# table publishes - which for this plugin means cap_ws_wasm.h's two
# CAP_WASM_BLOCKS - and derives --pass-arg=asyncify-imports@env.<each>. That is
# PLG-64. `wasmcheck.py check` then refuses the module if the rewrite did not
# take (PLG-65).
if(NOT DEFINED ENV{WASI_SDK})
    message(FATAL_ERROR
        "samsung-tv-wasm needs wasi-sdk. Set WASI_SDK to an unpacked release "
        "(https://github.com/WebAssembly/wasi-sdk/releases). A lab gets it "
        "mounted read-only at /opt/wasi-sdk/sdk.")
endif()
if(NOT DEFINED ENV{WASM_OPT_BIN})
    message(FATAL_ERROR
        "samsung-tv-wasm imports two verbs declared blocking, so its module "
        "has to be asyncified, and WASM_OPT_BIN names no wasm-opt. A lab and "
        "a CI runner both carry one (PLAB-23).")
endif()

# REALPATH because a set is composed of symlinks, so a relative path out of a
# component has to be resolved through the link first.
get_filename_component(HERE "${CMAKE_CURRENT_LIST_DIR}" REALPATH)
set(WASM_SRC ${HERE}/chan.c)
set(WASM_OUT ${CMAKE_CURRENT_BINARY_DIR}/chan.wasm)
set(WASM_CHECK ${HERE}/../../wasmcheck.py)

idf_component_register(
    SRCS "samsung_tv_wasm.c"
    REQUIRES plug cap_wasm cap_ws cap_keep cap_https cap_control samsung_proto
             esp_system esp_timer
    EMBED_FILES "${WASM_OUT}")

# The namespace cap_keep will file this plugin's keys under - its own, not
# native samsung-tv's: the two are separate plugin ids and never composed
# into the same image together, so a separate namespace costs nothing and
# test_boundaries.py's check_keep_grants ties this string to plugin.json's id.
target_compile_definitions(${COMPONENT_LIB} PRIVATE
    CAP_KEEP_ID="samsung-tv-wasm")

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    # What wasmcheck reads besides the module (PLG-63), and what the asyncify
    # step reads too: a verb that stops being blocking, or starts, is a change
    # to one of these files and has to rebuild the module.
    file(GLOB WASM_REACH_IN ${HERE}/plugin.json ${HERE}/*.c
         ${HERE}/../../caps/*/capability.json
         ${HERE}/../../caps/*/include/*_wasm.h)
    add_custom_command(
        OUTPUT ${WASM_OUT}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_CURRENT_BINARY_DIR}
        COMMAND $ENV{WASI_SDK}/bin/clang --target=wasm32 -Os -nostdlib
                -Wl,--no-entry -Wl,--strip-all
                # 4 KiB of module stack. A suspended module holds its C shadow
                # stack for the whole wait, and the deepest suspended path is
                # tv_channel -> chan_hello -> the import with the loop's locals
                # live across each one; the 1 KiB buffers are static data
                # rather than automatics precisely so this number stays small.
                -Wl,-z,stack-size=4096
                -Wl,--initial-memory=65536 -Wl,--max-memory=65536
                -Wl,--export=__heap_base -Wl,--export=__data_end
                -Wl,--export=__stack_pointer
                -Wl,--export=tv_begin -Wl,--export=tv_channel
                -Wl,--export=tv_key -Wl,--export=tv_key_name
                -Wl,--export=tv_report -Wl,--export=tv_seen
                -Wl,--export=tv_alive -Wl,--export=tv_chan
                -Wl,--export=tv_unwind_data -Wl,--export=tv_unwind_used
                -Wl,--export=tv_token_set -Wl,--export=tv_keep_restore
                -Wl,--export=tv_keep_persist_ip
                -Wl,--export=tv_keep_persist_token
                -Wl,--export=tv_keep_persist_apps
                -Wl,--export=tv_apps -Wl,--export=tv_apps_count
                -Wl,--export=tv_volume -Wl,--export=tv_launch
                -o ${WASM_OUT} ${WASM_SRC}
        COMMAND python3 ${WASM_CHECK} asyncify ${WASM_OUT} --plugin ${HERE}
        COMMAND python3 ${WASM_CHECK} check ${WASM_OUT} --plugin ${HERE}
        DEPENDS ${WASM_SRC} ${WASM_CHECK} ${WASM_REACH_IN}
        COMMENT "wasi-sdk + wasm-opt: chan.c -> chan.wasm"
        VERBATIM)
    add_custom_target(samsung_tv_wasm_module DEPENDS ${WASM_OUT})
    add_dependencies(${COMPONENT_LIB} samsung_tv_wasm_module)
endif()
