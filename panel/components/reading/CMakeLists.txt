# @req DEV-67 @req PLG-184. The readings of up/env; panel/main's sensors and the `reading` capability claim them.
idf_component_register(SRCS "reading.c" INCLUDE_DIRS "include")

# A few values once a second at most are no hot loop; the PSRAM tier's -O2 would spend flash on them.
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    target_compile_options(${COMPONENT_LIB} PRIVATE -Os)
endif()
