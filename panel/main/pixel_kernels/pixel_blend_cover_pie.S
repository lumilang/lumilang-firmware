/* esp32s3 PIE body of pixel_blend_cover (pixel_kernels.h): 8 pixels a step, d and s 16-byte aligned, the cover 8-byte aligned.
 * Per channel the mix is out = (bg * (32 - w) + fg * w + dither) >> 5, w = (alpha + 4) >> 3, exact for every pixel
 * (a w of 0 keeps it, 32 writes the source's). ee.vmul.u16 shifts its product right by SAR (6; 8 for cover * opacity).
 * pixel_blend_cover_pie(a2 d, a3 s, a4 cover, a5 groups, a6 lanes: red, green, blue dither and opacity, 8 u16 each). */

    .section .rodata
    .align 4
pie_cover_constants:
    .short 4, 8, 32, 0x07E0, 0xF800, 0xFC00, 128, 4096, 0x001F, 2

    .text
    .align 4
    .global pixel_blend_cover_pie
    .type pixel_blend_cover_pie, @function
pixel_blend_cover_pie:
    entry   a1, 32
    beqz    a5, 9f
    movi    a8, pie_cover_constants
    addi    a9, a6, 16                  /* green dither */
    addi    a10, a6, 32                 /* blue dither */
    addi    a11, a6, 48                 /* opacity */
1:  ee.vld.l.64.ip q6, a4, 8            /* 8 cover bytes */
    ee.zero.q q7
    ee.vzip.8 q6, q7                    /* q6: the cover as 8 u16 */
    ee.vld.128.ip q4, a11, 0
    ssai    8
    ee.vmul.u16 q6, q6, q4              /* alpha = cover * opacity >> 8 */
    ssai    6
    mov     a12, a8
    ee.vldbc.16.ip q4, a12, 2           /* 4 */
    ee.vadds.s16 q6, q6, q4
    ee.vldbc.16.ip q4, a12, 2           /* 8: x * 8 >> 6 = x >> 3 */
    ee.vmul.u16 q2, q6, q4              /* w */
    ee.vldbc.16.ip q4, a12, 2           /* 32 */
    ee.vsubs.s16 q3, q4, q2             /* a = 32 - w */
    ee.vld.128.ip q0, a2, 0             /* x: the destination */
    ee.vld.128.ip q1, a3, 16            /* f: the source */
    ee.vldbc.16.ip q4, a12, 2           /* green mask 0x07E0 */
    ee.andq q5, q0, q4
    ee.vadds.s16 q6, q3, q3             /* 2a */
    ee.vmul.u16 q5, q5, q6              /* g a */
    ee.andq q6, q1, q4
    ee.vadds.s16 q7, q2, q2             /* 2w */
    ee.vmul.u16 q6, q6, q7              /* fg w */
    ee.vadds.s16 q5, q5, q6
    ee.vld.128.ip q7, a9, 0
    ee.vadds.s16 q5, q5, q7             /* + dither */
    ee.andq q5, q5, q4                  /* the sum's 6 top bits, already at bit 5 */
    ee.vldbc.16.ip q4, a12, 2           /* red mask 0xF800 */
    ee.andq q6, q0, q4
    ee.vmul.u16 q6, q6, q3              /* 32 r a */
    ee.andq q7, q1, q4
    ee.vmul.u16 q7, q7, q2              /* 32 fr w */
    ee.vadds.s16 q6, q6, q7
    ee.vld.128.ip q7, a6, 0
    ee.vadds.s16 q6, q6, q7             /* + 32 dither */
    ee.vldbc.16.ip q4, a12, 2           /* 0xFC00 */
    ee.andq q6, q6, q4
    ee.vldbc.16.ip q4, a12, 2           /* 128: x * 128 >> 6 = x << 1, up to bit 11 */
    ee.vmul.u16 q6, q6, q4
    ee.orq  q5, q5, q6
    ee.vldbc.16.ip q4, a12, 2           /* 4096: x * 4096 >> 6 = x << 6, so the products below keep their low bits */
    ee.vmul.u16 q3, q3, q4              /* 64 a */
    ee.vmul.u16 q2, q2, q4              /* 64 w */
    ee.vldbc.16.ip q4, a12, 2           /* blue mask 0x1F */
    ee.andq q6, q0, q4
    ee.vmul.u16 q6, q6, q3              /* b a */
    ee.andq q7, q1, q4
    ee.vmul.u16 q7, q7, q2              /* fb w */
    ee.vadds.s16 q6, q6, q7
    ee.vld.128.ip q7, a10, 0
    ee.vadds.s16 q6, q6, q7
    ee.vldbc.16.ip q4, a12, 2           /* 2: x * 2 >> 6 = x >> 5 */
    ee.vmul.u16 q6, q6, q4
    ee.orq  q5, q5, q6
    ee.vst.128.ip q5, a2, 16
    addi    a5, a5, -1
    bnez    a5, 1b
9:  retw
    .size pixel_blend_cover_pie, . - pixel_blend_cover_pie
