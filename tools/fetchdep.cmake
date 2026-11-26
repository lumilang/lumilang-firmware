# fetchdep(<pin.json>) - FetchContent a third-party tree at the commit a pin
# names, apply its patches, and set <pin stem>_SOURCE_DIR. The pin format and
# the non-CMake half are tools/fetchdep.py. A no-op in ESP-IDF's early
# expansion, which runs component CMakeLists in script mode. @req REG-7
function(fetchdep pin)
    if(CMAKE_BUILD_EARLY_EXPANSION)
        return()
    endif()
    include(FetchContent)
    file(REAL_PATH "${pin}" pin)
    get_filename_component(name "${pin}" NAME_WLE)
    get_filename_component(dir "${pin}" DIRECTORY)
    # FetchContent keys on the name: a second pin with it would get this tree.
    get_property(first GLOBAL PROPERTY fetchdep_pin_${name})
    if(first AND NOT first STREQUAL pin)
        message(FATAL_ERROR "fetchdep: ${pin} and ${first} are both named "
                            "'${name}'; rename one")
    endif()
    if(NOT first)
        set_property(GLOBAL APPEND PROPERTY fetchdep_pins "${pin}")   # ccache_namespace.cmake's input
    endif()
    set_property(GLOBAL PROPERTY fetchdep_pin_${name} "${pin}")
    # Several components may read one pin; declare and watch it once.
    FetchContent_GetProperties(${name})
    if(NOT ${name}_POPULATED)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${pin}")
        file(READ "${pin}" json)
        string(JSON url GET "${json}" url)
        string(JSON commit GET "${json}" commit)
        string(JSON n LENGTH "${json}" patches)
        # Reset and clean first so a re-run never applies over its own output;
        # each patch's hash is in the command so editing one re-runs the step.
        set(patch PATCH_COMMAND git reset -q --hard ${commit}
                  COMMAND git clean -q -fdx)
        if(n GREATER 0)
            math(EXPR last "${n} - 1")
            foreach(i RANGE ${last})
                string(JSON p GET "${json}" patches ${i})
                set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${dir}/${p}")
                file(SHA256 "${dir}/${p}" h)
                list(APPEND patch COMMAND git apply "${dir}/${p}"
                                  COMMAND ${CMAKE_COMMAND} -E echo "${p} ${h}")
            endforeach()
        endif()
        # SOURCE_SUBDIR names no CMakeLists.txt: populate, never add_subdirectory.
        FetchContent_Declare(${name} GIT_REPOSITORY ${url} GIT_TAG ${commit}
            SOURCE_SUBDIR fetchdep-no-cmake ${patch})
        FetchContent_MakeAvailable(${name})
        FetchContent_GetProperties(${name})
    endif()
    set(${name}_SOURCE_DIR "${${name}_SOURCE_DIR}" PARENT_SCOPE)
endfunction()
