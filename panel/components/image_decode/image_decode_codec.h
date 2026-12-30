#pragma once
/* @req HW-185 - the one function that differs by chip; image_decode_codec.c holds both bodies. */
#include "image_decode.h"

#ifdef __cplusplus
extern "C"
#endif
image_decode_status_t image_decode_codec(const uint8_t *jpeg, size_t length, const image_jpeg_info_t *info,
                                         image_decoded_t *out);
