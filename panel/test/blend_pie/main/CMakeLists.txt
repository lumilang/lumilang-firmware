idf_component_register(SRCS "test_blend_pie.c" PRIV_REQUIRES lvgl__lvgl)
idf_component_get_property(lvgl_lib lvgl__lvgl COMPONENT_LIB)
# Only the loops compared, LVGL's RGB565 blend, and what it calls: the build stays a minute in CI.
get_target_property(lvgl_srcs ${lvgl_lib} SOURCES)
list(FILTER lvgl_srcs INCLUDE REGEX "/src/(draw/sw/blend/lv_draw_sw_blend_to_rgb565|draw/lv_draw_utils|misc/lv_color|misc/lv_color_op|misc/lv_area|misc/lv_math|stdlib/(clib|builtin)/[a-z_]+)\\.c$")
set_property(TARGET ${lvgl_lib} PROPERTY SOURCES ${lvgl_srcs})
include("${CMAKE_CURRENT_LIST_DIR}/../../../main/lvhook/lv_blend_pie.cmake")
lv_blend_pie(${lvgl_lib})
