/* esp32p4 PIE body of pixel_blend_cover (pixel_kernels.h): the esp32s3 body's instructions under esp.* names, the PIE
 * encodings taking only a0..a7. pixel_blend_cover_pie(a0 d, a1 s, a2 cover, a3 groups, a4 lanes: red, green, blue dither and opacity). */
    .section .rodata
    .align 4
pie_cover_constants:
    .short 4, 8, 32, 0x07E0, 0xF800, 0xFC00, 128, 4096, 0x001F, 2

    .text
    .align 2
    .global pixel_blend_cover_pie
    .type pixel_blend_cover_pie, @function
pixel_blend_cover_pie:
    beqz    a3, 9f
    mv      t0, a3                      /* groups left */
    la      t1, pie_cover_constants
    addi    t3, a4, 48                  /* the lanes are read opacity, green, red, blue from one pointer */
1:  mv      a5, t3
    esp.vld.l.64.ip q6, a2, 8           /* 8 cover bytes */
    esp.zero.q q7
    esp.vzip.8 q6, q7                   /* q6: the cover as 8 u16 */
    esp.vld.128.ip q4, a5, -32          /* opacity, then green is next */
    li      a3, 8
    esp.movx.w.sar a3
    esp.vmul.u16 q6, q6, q4             /* alpha = cover * opacity >> 8 */
    li      a3, 6
    esp.movx.w.sar a3
    mv      a3, t1
    esp.vldbc.16.ip q4, a3, 2           /* 4 */
    esp.vadd.u16 q6, q6, q4
    esp.vldbc.16.ip q4, a3, 2           /* 8 */
    esp.vmul.u16 q2, q6, q4             /* w */
    esp.vldbc.16.ip q4, a3, 2           /* 32 */
    esp.vsub.u16 q3, q4, q2             /* a = 32 - w */
    esp.vld.128.ip q0, a0, 0
    esp.vld.128.ip q1, a1, 16
    esp.vldbc.16.ip q4, a3, 2           /* 0x07E0 */
    esp.andq q5, q0, q4
    esp.vadd.u16 q6, q3, q3
    esp.vmul.u16 q5, q5, q6
    esp.andq q6, q1, q4
    esp.vadd.u16 q7, q2, q2
    esp.vmul.u16 q6, q6, q7
    esp.vadd.u16 q5, q5, q6
    esp.vld.128.ip q7, a5, -16
    esp.vadd.u16 q5, q5, q7
    esp.andq q5, q5, q4
    esp.vldbc.16.ip q4, a3, 2           /* 0xF800 */
    esp.andq q6, q0, q4
    esp.vmul.u16 q6, q6, q3
    esp.andq q7, q1, q4
    esp.vmul.u16 q7, q7, q2
    esp.vadd.u16 q6, q6, q7
    esp.vld.128.ip q7, a5, 32
    esp.vadd.u16 q6, q6, q7
    esp.vldbc.16.ip q4, a3, 2           /* 0xFC00 */
    esp.andq q6, q6, q4
    esp.vldbc.16.ip q4, a3, 2           /* 128 */
    esp.vmul.u16 q6, q6, q4
    esp.orq q5, q5, q6
    esp.vldbc.16.ip q4, a3, 2           /* 4096 */
    esp.vmul.u16 q3, q3, q4
    esp.vmul.u16 q2, q2, q4
    esp.vldbc.16.ip q4, a3, 2           /* 0x1F */
    esp.andq q6, q0, q4
    esp.vmul.u16 q6, q6, q3
    esp.andq q7, q1, q4
    esp.vmul.u16 q7, q7, q2
    esp.vadd.u16 q6, q6, q7
    esp.vld.128.ip q7, a5, 0
    esp.vadd.u16 q6, q6, q7
    esp.vldbc.16.ip q4, a3, 2           /* 2 */
    esp.vmul.u16 q6, q6, q4
    esp.orq q5, q5, q6
    esp.vst.128.ip q5, a0, 16
    addi    t0, t0, -1
    bnez    t0, 1b
9:  ret
    .size pixel_blend_cover_pie, . - pixel_blend_cover_pie
