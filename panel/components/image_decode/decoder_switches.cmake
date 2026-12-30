# @req HW-209. What the shipped decoder is built with: the component and both its tests read this one list.
set(IMAGE_DECODE_SOFT_SWITCHES JPEGDEC_RGB565LE_ONLY JPEGDEC_NO_SCALING JPEGDEC_NO_PROGRESSIVE JPEGDEC_NO_EXIF
    JPEGDEC_NO_440 JPEGDEC_RANGE_COMPUTED)
set(IMAGE_DECODE_SOFT_S3_SWITCHES JPEGDEC_S3_ROWS ALLOWS_UNALIGNED)
# -fwrapv: a damaged stream overflows JPEGDEC's int IDCT. -fno-strict-aliasing: JPEGDEC reads byte buffers as words.
set(IMAGE_DECODE_SOFT_OPTIONS -fwrapv -fno-strict-aliasing)
