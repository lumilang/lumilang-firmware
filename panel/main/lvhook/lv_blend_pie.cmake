# esp32s3 only: LVGL's RGB565 fill, mask and copy loops on the PIE vector unit (lvhook/lv_blend_pie.h).
# Included by panel/main/CMakeLists.txt and panel/test/blend_pie, so the test runs what the panel builds.
function(lv_blend_pie lvgl_lib)
    if(CONFIG_IDF_TARGET_ESP32S3)
        target_compile_definitions(${lvgl_lib} PUBLIC LV_USE_DRAW_SW_ASM=255 "LV_DRAW_SW_ASM_CUSTOM_INCLUDE=\"lv_blend_pie.h\"")
        target_include_directories(${lvgl_lib} PUBLIC "${CMAKE_CURRENT_FUNCTION_LIST_DIR}")
        target_sources(${lvgl_lib} PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/lv_blend_pie.c"
                                           "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/lv_blend_pie.S")
        # LumiLang's dithered blend row and the flush's turns (panel/main/pixel_kernels): the PIE body on this chip.
        set(kernels "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../pixel_kernels")
        target_compile_definitions(${lvgl_lib} PUBLIC PIXEL_KERNELS_PIE=1)
        target_include_directories(${lvgl_lib} PUBLIC "${kernels}")
        target_sources(${lvgl_lib} PRIVATE "${kernels}/pixel_kernels.c" "${kernels}/pixel_blend_cover_pie.S")
    endif()
endfunction()
