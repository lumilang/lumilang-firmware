# MicroPython's embed package (genembed.py, at micropython.json's pin) compiled in. Composed by target
# (plugin/targets.json `psram_plugins`), called by the renderer under PANEL_PYTHON. @req PLG-102
idf_component_register(SRCS "cap_python.c" "python_vm.c"
                       INCLUDE_DIRS "include"
                       PRIV_INCLUDE_DIRS "port" "."
                       PRIV_REQUIRES esp_timer heap freertos)

# Build-wide: the core's hooks (lumilang/engine/lumilang_python.inc) and cap_control.h's room read them;
# main cannot name an optional component in its requirements.
idf_build_set_property(COMPILE_DEFINITIONS "-DPANEL_PYTHON=1" APPEND)
idf_build_set_property(INCLUDE_DIRECTORIES "${CMAKE_CURRENT_LIST_DIR}/include" APPEND)

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    idf_build_get_property(python PYTHON)
    execute_process(COMMAND ${python} ${CMAKE_CURRENT_LIST_DIR}/genembed.py
                    OUTPUT_VARIABLE package OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE made)
    if(made)
        message(FATAL_ERROR "cap_python: genembed.py made no MicroPython embed package (above)")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
                 genembed.py micropython.json port/mpconfigport.h python_vm.c python_vm.h include/cap_python.h)
    file(GLOB core_sources ${package}/py/*.c)
    set(third_party ${core_sources} ${package}/shared/runtime/gchelper_generic.c ${package}/port/mphalport.c)
    target_sources(${COMPONENT_LIB} PRIVATE ${third_party})
    target_include_directories(${COMPONENT_LIB} PRIVATE ${package})
    set_source_files_properties(${third_party} PROPERTIES COMPILE_OPTIONS "-w")
endif()
