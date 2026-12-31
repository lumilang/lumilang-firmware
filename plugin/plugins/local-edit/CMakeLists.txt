# The app, its HTTP server and its page (its screen is panel/main/screens/local_edit.lumi.json); the page is gzipped here, so the image carries 2.4 KB, not 5.3.
idf_component_register(
    SRCS "local_edit.c" "local_edit_http.c"
    REQUIRES plug cap_keep cap_plugins cap_tcp esp_http_server esp_netif esp_timer log
)
target_compile_definitions(${COMPONENT_LIB} PRIVATE CAP_KEEP_ID="local-edit")
set(page "${CMAKE_CURRENT_LIST_DIR}/local_edit_page.html")
set(page_gzip "${CMAKE_CURRENT_BINARY_DIR}/local_edit_page.html.gz")
add_custom_command(OUTPUT "${page_gzip}" DEPENDS "${page}" VERBATIM
    COMMAND ${python} -c "import gzip,sys;open(sys.argv[2],'wb').write(gzip.compress(open(sys.argv[1],'rb').read(),9,mtime=0))"
            "${page}" "${page_gzip}")
add_custom_target(local_edit_page DEPENDS "${page_gzip}")
add_dependencies(${COMPONENT_LIB} local_edit_page)
target_add_binary_data(${COMPONENT_LIB} "${page_gzip}" BINARY)
