/* Pixel kernels: one interface per operation, a scalar reference every body is tested against, and a body per
 * instruction set chosen at build (PIXEL_KERNELS_PIE on esp32s3). No LVGL, no IDF: a host build tests the reference. */
#pragma once

#include <stddef.h>
#include <stdint.h>

/* RGB565 `source` pixels over `destination`, each at its own coverage under `opacity`, ordered-dithered by
 * `dither[index & 3]` (0..31, added before the final shift): the mix LumiLang's paint blend does one pixel at a time.
 * Coverage 0..2 leaves a pixel, 253 and over writes the source's. The vector body needs source, cover and destination to
 * share an alignment (`pixel_blend_cover_congruent`); otherwise the call is the reference. */
void pixel_blend_cover(uint16_t *destination, const uint16_t *source, const uint8_t *cover, int32_t count, uint8_t opacity,
                       const uint8_t dither[4]);
void pixel_blend_cover_reference(uint16_t *destination, const uint16_t *source, const uint8_t *cover, int32_t count,
                                 uint8_t opacity, const uint8_t dither[4]);

/* Whether the vector body may take this row: the destination's first 16-byte boundary leaves the source 16-byte aligned
 * and the cover 8-byte aligned. A caller that places its row scratch to match gets the vectors. */
int pixel_blend_cover_congruent(const uint16_t *destination, const uint16_t *source, const uint8_t *cover);

/* The pixels of `count` reversed in place (a half turn of a band): `pixel_reverse_reference` one pixel at a time,
 * `pixel_reverse_by_words` a 32-bit word (two pixels) at a time (SWAR), which takes an even count at a word boundary and is the
 * reference for any other. */
void pixel_reverse_reference(uint16_t *pixels, size_t count);
void pixel_reverse_by_words(uint16_t *pixels, size_t count);

/* A band of `width` x `height` pixels turned a quarter (`quarter` 1: clockwise, 3: counter-clockwise) into `target`, `height`
 * pixels wide: board_io_pixels_turned's loop, and a body that moves two pixels a word (an even width and height, 4-byte
 * aligned buffers; any other band takes the reference). */
void pixel_turn_quarter_reference(const uint16_t *source, uint16_t *target, int width, int height, int quarter);
void pixel_turn_quarter_by_words(const uint16_t *source, uint16_t *target, int width, int height, int quarter);

#if defined(PIXEL_KERNELS_PIE)
/* pixel_blend_cover_pie.S: `groups` of 8 pixels; `lanes` is 4 vectors of 8 u16 (red, green, blue dither and opacity). */
void pixel_blend_cover_pie(uint16_t *destination, const uint16_t *source, const uint8_t *cover, uint32_t groups,
                           const uint16_t *lanes);
#endif
