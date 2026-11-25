idf_component_register(SRCS "blend_cost.c" INCLUDE_DIRS "." PRIV_REQUIRES lvgl__lvgl)
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    # the engine's functions as they stand, cut again whenever the engine's files change
    set(engine "${CMAKE_CURRENT_LIST_DIR}/../../../../lumilang/engine")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${engine}/lumilang_paint.inc" "${engine}/lumilang_poly_raster.inc" "${CMAKE_CURRENT_LIST_DIR}/../slice.py")
    execute_process(COMMAND python3 "${CMAKE_CURRENT_LIST_DIR}/../slice.py" "${engine}" "${CMAKE_CURRENT_BINARY_DIR}/blend_cost_lumilang.inc" RESULT_VARIABLE sliced)
    if(sliced)
        message(FATAL_ERROR "blend_cost: slice.py failed")
    endif()
    target_include_directories(${COMPONENT_LIB} PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
    idf_component_get_property(lvgl_lib lvgl__lvgl COMPONENT_LIB)
    include("${CMAKE_CURRENT_LIST_DIR}/../../../main/lvhook/lv_blend_pie.cmake")
    lv_blend_pie(${lvgl_lib})   # the S3 hooks lumilang's spans call; a no-op on other targets
endif()
