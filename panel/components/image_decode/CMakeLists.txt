# @req HW-185, HW-209. The codec driver is required only where the chip has the codec; the software decoder is built
# only for the esp32s3, so an esp32c3 or esp32 image links neither.
idf_build_get_property(target IDF_TARGET)
set(codec_requires "")
set(soft_sources "")
if(target STREQUAL "esp32p4")
    set(codec_requires esp_driver_jpeg)
elseif(target STREQUAL "esp32s3")
    set(soft_sources "image_decode_soft.cpp" "jpeg_s3_row16.S")
    # JPEGDEC's own project file asks for Arduino, so only its sources are fetched.
    get_filename_component(HERE "${CMAKE_CURRENT_LIST_DIR}" REALPATH)
    include(${HERE}/../../../tools/fetchdep.cmake)
    fetchdep(${HERE}/deps/jpegdec.json)
    include(${HERE}/decoder_switches.cmake)
endif()
idf_component_register(SRCS "image_decode.c" "image_decode_codec.c" ${soft_sources} INCLUDE_DIRS "include"
                       PRIV_REQUIRES ${codec_requires} heap)
target_compile_options(${COMPONENT_LIB} PRIVATE -Os)   # one probe per picture
if(target STREQUAL "esp32s3")
    target_include_directories(${COMPONENT_LIB} PRIVATE "${jpegdec_SOURCE_DIR}/src")
    # The viewer asks for whole-size baseline 4:4:4, 4:2:2, 4:2:0 or grey as RGB565, low byte first: the rest leaves.
    # A decoder is the hot loop of a stream: -O2 on every optimisation tier.
    set_source_files_properties(image_decode_soft.cpp PROPERTIES
        COMPILE_DEFINITIONS "${IMAGE_DECODE_SOFT_SWITCHES};${IMAGE_DECODE_SOFT_S3_SWITCHES}"
        COMPILE_OPTIONS "-O2;${IMAGE_DECODE_SOFT_OPTIONS}")
endif()
