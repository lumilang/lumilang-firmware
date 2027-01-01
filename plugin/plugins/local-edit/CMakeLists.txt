# The app, its HTTP server and its two pages (its screen is panel/main/screens/local_edit.lumi.json), gzipped here by pages.py.
idf_component_register(
    SRCS "local_edit.c" "local_edit_session.c" "local_edit_log.c" "local_edit_http.c"
    REQUIRES plug cap_control cap_keep cap_plugins cap_tcp esp_app_format esp_http_server esp_netif esp_timer heap log
)
target_compile_definitions(${COMPONENT_LIB} PRIVATE CAP_KEEP_ID="local-edit")
# A few requests a second at most: -Os in every image, as json_stream.
target_compile_options(${COMPONENT_LIB} PRIVATE -Os)
if(PANEL_TREE_DUMP OR PANEL_DEBUG_DUMP)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE LOCAL_EDIT_TREE=1)   # /api/tree, in a build that has the tree
endif()
foreach(page local_edit_page.html agents.md)
    set(packed "${CMAKE_CURRENT_BINARY_DIR}/${page}.gz")
    add_custom_command(OUTPUT "${packed}" DEPENDS "${CMAKE_CURRENT_LIST_DIR}/${page}" "${CMAKE_CURRENT_LIST_DIR}/pages.py" VERBATIM
        COMMAND ${python} "${CMAKE_CURRENT_LIST_DIR}/pages.py" ${page} "${packed}")
    add_custom_target(local_edit_${page} DEPENDS "${packed}")
    add_dependencies(${COMPONENT_LIB} local_edit_${page})
    target_add_binary_data(${COMPONENT_LIB} "${packed}" BINARY)
endforeach()
