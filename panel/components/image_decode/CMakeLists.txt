# @req HW-185. The driver is required only where the chip has the codec, so an esp32s3 or esp32c3 image links none of it.
idf_build_get_property(target IDF_TARGET)
set(codec_requires "")
if(target STREQUAL "esp32p4")
    set(codec_requires esp_driver_jpeg)
endif()
idf_component_register(SRCS "image_decode.c" "image_decode_codec.c" INCLUDE_DIRS "include"
                       PRIV_REQUIRES ${codec_requires})
target_compile_options(${COMPONENT_LIB} PRIVATE -Os)   # one decode per picture; the codec does the work
