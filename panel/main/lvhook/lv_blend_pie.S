/* esp32s3 PIE kernels for lv_blend_pie.c: d is 16-byte aligned, every count is whole groups of 8 (16) pixels.
 * Mixing is LVGL's RGB565 mix per channel, out = (bg * (32 - m) + fg * m) >> 5 with m = (opa + 4) >> 3, which is
 * exact: the packed scalar form never carries between channels. ee.vmul.u16 shifts its product right by SAR (6). */

    .text

/* pie565_fill8(uint16_t *d, uint32_t n8, uint32_t c32): c32 is the colour twice. */
    .align 4
    .global pie565_fill8
    .type pie565_fill8, @function
pie565_fill8:
    entry   a1, 32
    ee.movi.32.q q0, a4, 0
    ee.movi.32.q q0, a4, 1
    ee.movi.32.q q0, a4, 2
    ee.movi.32.q q0, a4, 3
    loopnez a3, 1f
    ee.vst.128.ip q0, a2, 16
1:  retw
    .size pie565_fill8, . - pie565_fill8

/* pie565_copy8(uint16_t *d, const uint16_t *s, uint32_t n8): s at any even address; every block read holds a
 * pixel copied, so nothing past the row is touched. */
    .align 4
    .global pie565_copy8
    .type pie565_copy8, @function
pie565_copy8:
    entry   a1, 32
    extui   a5, a3, 0, 4
    beqz    a5, 2f
    ee.ld.128.usar.ip q0, a3, 16
    loopnez a4, 1f
    ee.ld.128.usar.ip q1, a3, 16
    ee.src.q q2, q0, q1
    ee.orq  q0, q1, q1
    ee.vst.128.ip q2, a2, 16
1:  retw
2:  loopnez a4, 3f
    ee.vld.128.ip q0, a3, 16
    ee.vst.128.ip q0, a2, 16
3:  retw
    .size pie565_copy8, . - pie565_copy8

/* pie565_mix8(uint16_t *d, uint32_t n8, const uint16_t *k): one colour at one opacity over d. k holds 12
 * scalars, broadcast as they are read: MR A KR MFC00 C128 A64 KB C2, then the kept MG A2 KG M1F (lv_blend_pie.c k_mix()). */
    .align 4
    .global pie565_mix8
    .type pie565_mix8, @function
pie565_mix8:
    entry   a1, 32
    ssai    6
    addi    a5, a4, 16
    ee.vldbc.16.ip q3, a5, 2            /* MG */
    ee.vldbc.16.ip q4, a5, 2            /* A2 = 2a */
    ee.vldbc.16.ip q5, a5, 2            /* KG = m * fg */
    ee.vldbc.16.ip q6, a5, 2            /* M1F */
    loopnez a3, 1f
    ee.vld.128.ip q0, a2, 0             /* x */
    mov     a5, a4
    ee.vldbc.16.ip q7, a5, 2            /* R: 32 (r a + m fr), its 5 top bits, at 11 */
    ee.andq q1, q0, q7
    ee.vldbc.16.ip q7, a5, 2
    ee.vmul.u16 q1, q1, q7
    ee.vldbc.16.ip q7, a5, 2
    ee.vadds.s16 q1, q1, q7
    ee.vldbc.16.ip q7, a5, 2
    ee.andq q1, q1, q7
    ee.vldbc.16.ip q7, a5, 2
    ee.vmul.u16 q1, q1, q7
    ee.andq q2, q0, q3                  /* G: g a + m fg, its 6 top bits, at 5 */
    ee.vmul.u16 q2, q2, q4
    ee.vadds.s16 q2, q2, q5
    ee.andq q2, q2, q3
    ee.orq  q1, q1, q2
    ee.andq q2, q0, q6                  /* B: (b a + m fb) >> 5 */
    ee.vldbc.16.ip q7, a5, 2
    ee.vmul.u16 q2, q2, q7
    ee.vldbc.16.ip q7, a5, 2
    ee.vadds.s16 q2, q2, q7
    ee.vldbc.16.ip q7, a5, 2
    ee.vmul.u16 q2, q2, q7
    ee.orq  q1, q1, q2
    ee.vst.128.ip q1, a2, 16
1:  retw
    .size pie565_mix8, . - pie565_mix8

/* One group of 8 pixels at a2 under the mask bytes widened in qm, k at a6: C4 C8 C32 MR FR MFC00 C128 MG FG MG
 * M1F C4096 FB C2 (lv_blend_pie.c k_mask()). Uses q0..q4 and a7, advances a2. */
    .macro mask8 qm
    mov     a7, a6
    ee.vldbc.16.ip q4, a7, 2
    ee.vadds.s16 \qm, \qm, q4           /* mask + 4 */
    ee.vldbc.16.ip q4, a7, 2
    ee.vmul.u16 \qm, \qm, q4            /* m = (mask + 4) >> 3 */
    ee.vldbc.16.ip q4, a7, 2
    ee.vsubs.s16 q1, q4, \qm            /* a = 32 - m */
    ee.vld.128.ip q0, a2, 0             /* x */
    ee.vldbc.16.ip q4, a7, 2            /* R: 32 (r a + m fr), its 5 top bits, at 11 */
    ee.andq q2, q0, q4
    ee.vmul.u16 q2, q2, q1
    ee.vldbc.16.ip q4, a7, 2
    ee.vmul.u16 q3, \qm, q4
    ee.vadds.s16 q2, q2, q3
    ee.vldbc.16.ip q4, a7, 2
    ee.andq q2, q2, q4
    ee.vldbc.16.ip q4, a7, 2
    ee.vmul.u16 q2, q2, q4
    ee.vldbc.16.ip q4, a7, 2            /* G: g a + m fg, its 6 top bits, at 5 */
    ee.andq q3, q0, q4
    ee.vadds.s16 q3, q3, q3
    ee.vmul.u16 q3, q3, q1
    ee.vldbc.16.ip q4, a7, 2
    ee.vmul.u16 q4, \qm, q4
    ee.vadds.s16 q3, q3, q4
    ee.vldbc.16.ip q4, a7, 2
    ee.andq q3, q3, q4
    ee.orq  q2, q2, q3
    ee.vldbc.16.ip q4, a7, 2            /* B: (b a + m fb) >> 5 */
    ee.andq q3, q0, q4
    ee.vldbc.16.ip q4, a7, 2
    ee.vmul.u16 q4, q1, q4
    ee.vmul.u16 q3, q3, q4
    ee.vldbc.16.ip q4, a7, 2
    ee.vmul.u16 q4, \qm, q4
    ee.vadds.s16 q3, q3, q4
    ee.vldbc.16.ip q4, a7, 2
    ee.vmul.u16 q3, q3, q4
    ee.orq  q2, q2, q3
    ee.vst.128.ip q2, a2, 16
    .endm

/* pie565_mask16(uint16_t *d, uint32_t n16, const uint8_t *m, const uint16_t *k): one colour through a mask,
 * 16 pixels a step (n16 > 0); m at any address, and every block read holds a mask byte used. A branch, not a
 * zero-overhead loop: the body is past `loop`'s reach. */
    .align 4
    .global pie565_mask16
    .type pie565_mask16, @function
pie565_mask16:
    entry   a1, 32
    ssai    6
    mov     a6, a5
    extui   a8, a4, 0, 4
    beqz    a8, 1f
    ee.ld.128.usar.ip q5, a4, 16
1:  bnez    a8, 2f
    ee.vld.128.ip q6, a4, 16
    j       3f
2:  ee.ld.128.usar.ip q7, a4, 16
    ee.src.q q6, q5, q7
    ee.orq  q5, q7, q7
3:  ee.zero.q q7
    ee.vzip.8 q6, q7
    mask8   q6
    mask8   q7
    addi    a3, a3, -1
    bnez    a3, 1b
    retw
    .size pie565_mask16, . - pie565_mask16

