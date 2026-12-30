// @req HW-282. 16 RGB565 pixels with JPEGDEC's integer formula, bit for bit (test/s3_decoder proves it against the C).
// The loads ignore low address bits: the patched JPEGDEC calls it only with y, cb, cr 8-byte and out 16-byte aligned.
#include "sdkconfig.h"
#if CONFIG_IDF_TARGET_ESP32S3
    .section .rodata.jpeg_s3_constants, "a"
    .align 4
jpeg_s3_constants:
    .short 128, 7258, 5742, -1409, -2925, 255, 0xFC, 64, 0xF8, 2048, 1, 0

    .section .text.jpeg_s3_row16, "ax"
    .literal_position
    .literal .Lconstants, jpeg_s3_constants
    .align 4
    .global jpeg_s3_row16
    .type jpeg_s3_row16, @function
jpeg_s3_row16:
    entry   a1, 32
    l32r    a7, .Lconstants
    ee.vld.l.64.ip  q1, a4, 0           // Cb
    ee.vld.l.64.ip  q2, a5, 0           // Cr
    ee.zero.q       q0
    ee.vzip.8       q1, q0              // eight Cb as 16 bits
    ee.zero.q       q0
    ee.vzip.8       q2, q0              // eight Cr as 16 bits
    ee.vldbc.16.ip  q0, a7, 2           // 128
    ee.vsubs.s16    q1, q1, q0
    ee.vsubs.s16    q2, q2, q0
    movi.n  a8, 12
    wsr.sar a8
    ee.vldbc.16.ip  q0, a7, 2           // 7258
    ee.vmul.s16     q3, q1, q0          // blue term
    ee.vldbc.16.ip  q0, a7, 2           // 5742
    ee.vmul.s16     q4, q2, q0          // red term
    ee.zero.qacc
    ee.vldbc.16.ip  q0, a7, 2           // -1409
    ee.vmulas.s16.qacc q1, q0
    ee.vldbc.16.ip  q0, a7, 2           // -2925
    ee.vmulas.s16.qacc q2, q0
    ee.srcmb.s16.qacc q5, a8, 0         // green term: floor of the sum of both products
    // each chroma colours two pixels: q3/q5/q4 become the left eight, q1/q2/q6 the right eight
    mv.qr   q1, q3
    ee.vzip.16      q3, q1
    mv.qr   q2, q5
    ee.vzip.16      q5, q2
    mv.qr   q6, q4
    ee.vzip.16      q4, q6
    movi.n  a8, 3
    wsr.sar a8                          // every pack product below shifts by 3

    ee.vld.l.64.ip  q0, a2, 0
    ee.zero.q       q7
    ee.vzip.8       q0, q7              // left Y
    ee.vadds.s16    q3, q3, q0
    ee.vadds.s16    q5, q5, q0
    ee.vadds.s16    q4, q4, q0
    ee.zero.q       q7
    ee.vmax.s16     q3, q3, q7
    ee.vmax.s16     q5, q5, q7
    ee.vmax.s16     q4, q4, q7
    ee.vldbc.16.ip  q7, a7, 2           // 255
    ee.vmin.s16     q3, q3, q7
    ee.vmin.s16     q5, q5, q7
    ee.vmin.s16     q4, q4, q7
    ee.vldbc.16.ip  q7, a7, 2           // 0xFC
    ee.andq         q5, q5, q7
    ee.vldbc.16.ip  q7, a7, 2           // 64: (g & 0xFC) * 64 >> 3 = (g >> 2) << 5
    ee.vmul.s16     q5, q5, q7
    ee.vldbc.16.ip  q7, a7, 2           // 0xF8
    ee.andq         q4, q4, q7
    ee.vldbc.16.ip  q7, a7, 2           // 2048: (r & 0xF8) * 2048 >> 3 = (r >> 3) << 11
    ee.vmul.s16     q4, q4, q7
    ee.vldbc.16.ip  q7, a7, 2           // 1: b * 1 >> 3
    ee.vmul.s16     q3, q3, q7
    ee.orq          q3, q3, q5
    ee.orq          q3, q3, q4
    ee.vst.128.ip   q3, a6, 16
    addi    a7, a7, -12                 // back to 255

    ee.vld.l.64.ip  q0, a3, 0
    ee.zero.q       q7
    ee.vzip.8       q0, q7              // right Y
    ee.vadds.s16    q1, q1, q0
    ee.vadds.s16    q2, q2, q0
    ee.vadds.s16    q6, q6, q0
    ee.zero.q       q7
    ee.vmax.s16     q1, q1, q7
    ee.vmax.s16     q2, q2, q7
    ee.vmax.s16     q6, q6, q7
    ee.vldbc.16.ip  q7, a7, 2           // 255
    ee.vmin.s16     q1, q1, q7
    ee.vmin.s16     q2, q2, q7
    ee.vmin.s16     q6, q6, q7
    ee.vldbc.16.ip  q7, a7, 2
    ee.andq         q2, q2, q7
    ee.vldbc.16.ip  q7, a7, 2
    ee.vmul.s16     q2, q2, q7
    ee.vldbc.16.ip  q7, a7, 2
    ee.andq         q6, q6, q7
    ee.vldbc.16.ip  q7, a7, 2
    ee.vmul.s16     q6, q6, q7
    ee.vldbc.16.ip  q7, a7, 2
    ee.vmul.s16     q1, q1, q7
    ee.orq          q1, q1, q2
    ee.orq          q1, q1, q6
    ee.vst.128.ip   q1, a6, 16
    retw.n
    .size jpeg_s3_row16, . - jpeg_s3_row16
#endif
