# @req HW-28 @req HW-55
# The LVGL pool: on ESP-IDF's multi_heap when CONFIG_LV_USE_CUSTOM_MALLOC (lv_mem_core_multi_heap.c, CONFIG_PANEL_LVGL_POOL_SIZE
# bytes), else LVGL's built-in core; on the PSRAM tier (CONFIG_SPIRAM) from PSRAM, or a small internal block when none boots
# (lv_pool_alloc.c). An image of a silicon without the tier keeps a static array. Needs lv_patched() applied to the same target (its include path).
function(lv_pool lvgl_lib)
    if(CONFIG_LV_USE_CUSTOM_MALLOC)
        if(NOT CONFIG_PANEL_LVGL_POOL_SIZE)
            message(FATAL_ERROR "no CONFIG_PANEL_LVGL_POOL_SIZE: source lvhook/Kconfig.pool in this project's Kconfig.projbuild")
        endif()
        target_sources(${lvgl_lib} PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/lv_mem_core_multi_heap.c")
    endif()
    if(CONFIG_SPIRAM)
        target_compile_definitions(${lvgl_lib} PRIVATE LV_MEM_POOL_ALLOC=panel_lv_pool_alloc "LV_MEM_POOL_BYTES=panel_lv_pool_bytes()"
                                   "LV_MEM_POOL_INCLUDE=\"pool_hook.h\"")
        target_sources(${lvgl_lib} PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/lv_pool_alloc.c")
    endif()
endfunction()
