# plug_documents("a.lumi.json" "b.lumi.json"): the calling component's screens, each packed as it is built
# (tools/lumilangpack/packdocument.py) and embedded as _binary_a_lumi_json_start and _end. view() feeds one to
# plug_view_read_begin(), which inflates it as it parses. plugin/host/harness.py and plugc.py read these calls by name.
get_filename_component(PLUG_PACK "${CMAKE_CURRENT_LIST_DIR}/../../../tools/lumilangpack" ABSOLUTE)
function(plug_documents)
    idf_build_get_property(python PYTHON)
    foreach(document IN LISTS ARGN)
        set(packed "${CMAKE_CURRENT_BINARY_DIR}/${document}")
        add_custom_command(OUTPUT "${packed}" VERBATIM
            DEPENDS "${CMAKE_CURRENT_LIST_DIR}/${document}" "${PLUG_PACK}/packdocument.py" "${PLUG_PACK}/lumibundle.py" "${PLUG_PACK}/lumilangpack.py"
            COMMAND ${python} "${PLUG_PACK}/packdocument.py" "${CMAKE_CURRENT_LIST_DIR}/${document}" "${packed}")
        string(MAKE_C_IDENTIFIER "${COMPONENT_NAME}_${document}" target)
        add_custom_target(${target} DEPENDS "${packed}")
        add_dependencies(${COMPONENT_LIB} ${target})
        target_add_binary_data(${COMPONENT_LIB} "${packed}" BINARY)
    endforeach()
endfunction()
