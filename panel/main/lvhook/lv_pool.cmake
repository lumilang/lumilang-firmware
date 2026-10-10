# @req HW-28 @req HW-55
# The LVGL pool of the PSRAM tier (CONFIG_SPIRAM): from PSRAM at LV_MEM_SIZE, or a small internal block when none boots
# (lv_pool_alloc.c). An image of a silicon without the tier keeps LVGL's static array. Needs lv_patched() applied to the same target.
function(lv_pool lvgl_lib)
    if(CONFIG_SPIRAM)
        target_compile_definitions(${lvgl_lib} PRIVATE LV_MEM_POOL_ALLOC=panel_lv_pool_alloc "LV_MEM_POOL_BYTES=panel_lv_pool_bytes()"
                                   "LV_MEM_POOL_INCLUDE=\"pool_hook.h\"")
        target_include_directories(${lvgl_lib} PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}")
        target_sources(${lvgl_lib} PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/lv_pool_alloc.c")
    endif()
endfunction()
