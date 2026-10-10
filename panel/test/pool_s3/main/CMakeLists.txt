idf_component_register(SRCS "test_pool_s3.c" PRIV_REQUIRES lvgl__lvgl esp_psram)
idf_component_get_property(lvgl_lib lvgl__lvgl COMPONENT_LIB)
idf_component_get_property(lvgl_dir lvgl__lvgl COMPONENT_DIR)
# The panel's own pool wiring and LVGL patches, not a copy of them.
include("${CMAKE_CURRENT_LIST_DIR}/../../../main/lvhook/lv_patched.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/../../../main/lvhook/lv_pool.cmake")
lv_patched(${lvgl_lib} ${lvgl_dir} ${python})
lv_pool(${lvgl_lib})
