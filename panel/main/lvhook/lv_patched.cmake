# @req REG-7
# panel/main/patches/lvgl/ over the managed LVGL: each patched file compiles from its copy (patches/lvglpatch.py).
# Called by the panel and by panel/test/pool_s3, so a test links the patches the board does.
function(lv_patched lvgl_lib lvgl_dir python)
    set(patches_dir "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../patches")
    execute_process(COMMAND ${python} ${patches_dir}/lvglpatch.py ${lvgl_dir}
                    OUTPUT_VARIABLE lvgl_rels OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE lvgl_rc)
    if(lvgl_rc)
        message(FATAL_ERROR "lvglpatch could not patch ${lvgl_dir} (above)")
    endif()
    string(REPLACE "\n" ";" lvgl_rels "${lvgl_rels}")
    list(POP_FRONT lvgl_rels lvgl_patched)
    get_target_property(lvgl_srcs ${lvgl_lib} SOURCES)
    foreach(rel IN LISTS lvgl_rels)
        list(FIND lvgl_srcs "${lvgl_dir}/${rel}" i)
        if(i LESS 0)
            message(FATAL_ERROR "lvglpatch patched ${rel}, which the lvgl component does not compile")
        endif()
        list(REMOVE_AT lvgl_srcs ${i})
        list(INSERT lvgl_srcs ${i} "${lvgl_patched}/${rel}")
        get_filename_component(orig_dir "${lvgl_dir}/${rel}" DIRECTORY)
        set_source_files_properties("${lvgl_patched}/${rel}" TARGET_DIRECTORY ${lvgl_lib}
                                    PROPERTIES COMPILE_OPTIONS "-iquote${orig_dir}")
    endforeach()
    set_property(TARGET ${lvgl_lib} PROPERTY SOURCES ${lvgl_srcs})
    target_include_directories(${lvgl_lib} PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}")   # the hooks the patches include (color_fill_rgb565.h)
    file(GLOB lvgl_patches CONFIGURE_DEPENDS "${patches_dir}/lvgl/*.patch")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${patches_dir}/lvglpatch.py ${lvgl_patches})
endfunction()
