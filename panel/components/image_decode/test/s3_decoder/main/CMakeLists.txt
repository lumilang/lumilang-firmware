# run_qemu.py names the pictures and the reference library in the environment, which both of ESP-IDF's passes see.
get_filename_component(HERE "${CMAKE_CURRENT_LIST_DIR}/../../.." REALPATH)
include(${HERE}/../../../tools/fetchdep.cmake)
fetchdep(${HERE}/deps/jpegdec.json)
include(${HERE}/decoder_switches.cmake)
idf_component_register(SRCS "main.cpp" "plain.cpp" "${HERE}/image_decode_soft.cpp" "${HERE}/image_decode.c"
                            "${HERE}/jpeg_s3_row16.S"
                       INCLUDE_DIRS "." PRIV_INCLUDE_DIRS "${HERE}" "${HERE}/include" "${jpegdec_SOURCE_DIR}/src"
                       PRIV_REQUIRES log heap EMBED_FILES "$ENV{S3_DECODER_PICTURES}")
target_compile_options(${COMPONENT_LIB} PRIVATE -O2 -w)
# Our side is built as the component builds it; the reference is the library's plain C with only the value-bit fix.
set_source_files_properties(main.cpp "${HERE}/image_decode_soft.cpp" PROPERTIES
    COMPILE_DEFINITIONS "${IMAGE_DECODE_SOFT_SWITCHES};${IMAGE_DECODE_SOFT_S3_SWITCHES}"
    COMPILE_OPTIONS "${IMAGE_DECODE_SOFT_OPTIONS}")
set_source_files_properties(plain.cpp PROPERTIES
    COMPILE_DEFINITIONS "NO_SIMD;PLAIN_JPEGDEC=\"$ENV{S3_DECODER_PLAIN_SOURCE}/JPEGDEC.cpp\""
    COMPILE_OPTIONS "${IMAGE_DECODE_SOFT_OPTIONS}")
# Counts the calls of the vector row: the decoder falls back to C silently.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=jpeg_s3_row16")
