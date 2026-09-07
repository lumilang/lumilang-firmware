idf_component_register(SRCS "cap_wasm.c" "cap_wasm_async.c" INCLUDE_DIRS "include"
                       REQUIRES espressif__wasm-micro-runtime pthread esp_timer)

# Make WAMR say what an allocation is for. Without this the linear memory
# bypasses the allocator handed to wasm_runtime_full_init() and goes through
# os_mmap(), which on this port is heap_caps_malloc() of the *unrounded* size
# while the interpreter bounds-checks against the size rounded up to 4 KiB;
# cap_wasm.c's header comment has the details. With it, the linear memory
# arrives through the same hook tagged Alloc_For_LinearMemory, sized as the
# runtime believes it is - which is also what lets the hook put it in PSRAM
# on a board that has some. It is a build-wide define because the component's
# own config.h reads it and a managed component is not ours to edit.
idf_build_set_property(COMPILE_DEFINITIONS "-DWASM_MEM_ALLOC_WITH_USAGE=1" APPEND)

# WAMR's ESP-IDF port does not build against our pinned ESP-IDF v6.1 as
# fetched (issue #264 / ~/research/wamr-idf6-fix.md): two independent
# breakages in the managed component, fixed here as two patches rather than
# edited in place - "a managed component is not ours to edit" (see above),
# so this is a post-fetch patch step.
#
#   0001 - <sys/stat.h> and a renameat() declaration picolibc (ESP-IDF
#          v6.1's default libc) doesn't supply, matching unmerged upstream
#          WAMR PR #5069 (wasm-micro-runtime/wasm-micro-runtime).
#   0002 - MALLOC_CAP_EXEC is undeclared when memory protection is on (our
#          esp32c3 default); falls back to the same plain internal
#          allocation the non-exec path already uses. Not reported upstream.
#
# Runs at configure time via execute_process, guarded the same way
# wasm-add's add_custom_command is below in this tree (a managed
# component's own CMakeLists.txt globs its sources during IDF's
# early-expansion pass too, but source *content* only has to be correct by
# the time ninja actually compiles it, strictly after the whole
# configure/generate pass - verified empirically with a clean-fetch build
# and an incremental one on an already-patched tree, see the report).
#
# Idempotent: a --check dry-run first tells "needs applying" from "already
# applied" from "context doesn't match" (a reverse --check succeeding means
# the patch's own effect is already present). Only the last case is a hard
# configure failure - a silent no-op here would link a build that is
# silently missing the exec-mapping fix rather than failing loudly.
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    idf_component_get_property(wamr_dir espressif__wasm-micro-runtime COMPONENT_DIR)
    get_filename_component(HERE "${CMAKE_CURRENT_LIST_DIR}" REALPATH)
    foreach(patch_name
            0001-esp-idf-include-required-posix-declarations.patch
            0002-esp-idf-malloc-cap-exec-fallback.patch)
        set(patch_file "${HERE}/patches/${patch_name}")
        execute_process(
            COMMAND git apply --check -p1 "${patch_file}"
            WORKING_DIRECTORY "${wamr_dir}"
            RESULT_VARIABLE needs_apply
            OUTPUT_QUIET ERROR_QUIET)
        if(needs_apply EQUAL 0)
            execute_process(
                COMMAND git apply -p1 "${patch_file}"
                WORKING_DIRECTORY "${wamr_dir}"
                RESULT_VARIABLE apply_rc)
            if(NOT apply_rc EQUAL 0)
                message(FATAL_ERROR
                    "cap_wasm: ${patch_name} applied cleanly on --check but "
                    "failed for real against ${wamr_dir} - should not "
                    "happen; investigate before building.")
            endif()
            message(STATUS "cap_wasm: applied ${patch_name} to the fetched wasm-micro-runtime component")
        else()
            execute_process(
                COMMAND git apply --check -R -p1 "${patch_file}"
                WORKING_DIRECTORY "${wamr_dir}"
                RESULT_VARIABLE already_applied
                OUTPUT_QUIET ERROR_QUIET)
            if(already_applied EQUAL 0)
                message(STATUS "cap_wasm: ${patch_name} already applied, skipping")
            else()
                message(FATAL_ERROR
                    "cap_wasm: ${patch_name} does not apply to the fetched "
                    "espressif__wasm-micro-runtime component at ${wamr_dir}, "
                    "and is not already applied either - the component "
                    "version has likely moved underneath this patch (check "
                    "its idf_component.yml against the commit named in the "
                    "patch). Re-derive the patch against the new source "
                    "before building; see ${patch_file} and "
                    "~/research/wamr-idf6-fix.md.")
            endif()
        endif()
    endforeach()
endif()
