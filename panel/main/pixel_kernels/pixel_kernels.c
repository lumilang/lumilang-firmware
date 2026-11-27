/* Pixel kernels' scalar references, SWAR bodies and the dispatch of the vector bodies. See pixel_kernels.h. */
#include "pixel_kernels.h"

#define OPACITY_MINIMUM 2     /* the lowest opacity LVGL draws */
#define OPACITY_MAXIMUM 253   /* the opacity LVGL draws as opaque */
#define SPREAD 0x7E0F81FU   /* RGB565's channels spread apart in 32 bits, each with room for its product */

/* LumiLang's paint_mix_covered (lumilang_paint.inc): the pixel `front` (spread) mixed into `under` by `weight` / 32. */
static inline uint16_t mix_covered(uint32_t front, uint16_t under, uint32_t weight, uint32_t dither)
{
    const uint32_t back = (under * 0x10001U) & SPREAD, sum = ((((front - back) * weight + dither) >> 5) + back) & SPREAD;
    return (uint16_t) ((sum * 0x10001U) >> 16);
}

void pixel_blend_cover_reference(uint16_t *destination, const uint16_t *source, const uint8_t *cover, int32_t count,
                                 uint8_t opacity, const uint8_t dither[4])
{
    uint32_t rotated[4];
    for (int32_t phase = 0; phase < 4; phase++) rotated[phase] = dither[phase] * 0x200801U;
    for (int32_t index = 0; index < count; index++) {
        const uint8_t alpha = (uint8_t) (((int32_t) cover[index] * opacity) >> 8);
        if (alpha <= OPACITY_MINIMUM) continue;
        const uint32_t pixel = source[index];
        destination[index] = alpha >= OPACITY_MAXIMUM ? (uint16_t) pixel
                                              : mix_covered((pixel * 0x10001U) & SPREAD, destination[index], ((uint32_t) alpha + 4) >> 3, rotated[index & 3]);
    }
}

int pixel_blend_cover_congruent(const uint16_t *destination, const uint16_t *source, const uint8_t *cover)
{
    const uintptr_t head = (-(uintptr_t) destination & 15) >> 1;
    return !(((uintptr_t) source & 1) | (((uintptr_t) (source + head)) & 15) | (((uintptr_t) (cover + head)) & 7));
}

#if defined(PIXEL_KERNELS_PIE)
static void blend_cover_vector(uint16_t *destination, const uint16_t *source, const uint8_t *cover, int32_t count,
                               uint8_t opacity, const uint8_t dither[4])
{
    const int32_t head = (int32_t) ((-(uintptr_t) destination & 15) >> 1), groups = (count - head) >> 3;
    uint16_t lanes[32] __attribute__((aligned(16)));
    uint8_t shifted[4];
    pixel_blend_cover_reference(destination, source, cover, head, opacity, dither);
    for (int32_t lane = 0; lane < 8; lane++) {
        const uint16_t level = dither[(head + lane) & 3];
        lanes[lane] = (uint16_t) (level * 32);   /* red sits at bit 11: its sum is 32 times the others' */
        lanes[8 + lane] = level;
        lanes[16 + lane] = level;
        lanes[24 + lane] = opacity;
    }
    pixel_blend_cover_pie(destination + head, source + head, cover + head, (uint32_t) groups, lanes);
    const int32_t done = head + groups * 8;
    for (int32_t phase = 0; phase < 4; phase++) shifted[phase] = dither[(done + phase) & 3];
    pixel_blend_cover_reference(destination + done, source + done, cover + done, count - done, opacity, shifted);
}
#endif

void pixel_blend_cover(uint16_t *destination, const uint16_t *source, const uint8_t *cover, int32_t count, uint8_t opacity,
                       const uint8_t dither[4])
{
#if defined(PIXEL_KERNELS_PIE)
    if (count >= 24 && pixel_blend_cover_congruent(destination, source, cover)) {
        blend_cover_vector(destination, source, cover, count, opacity, dither);
        return;
    }
#endif
    pixel_blend_cover_reference(destination, source, cover, count, opacity, dither);
}

void pixel_reverse_reference(uint16_t *pixels, size_t count)
{
    for (size_t front = 0, back = count - 1; count && front < back; front++, back--) {
        const uint16_t kept = pixels[front];
        pixels[front] = pixels[back];
        pixels[back] = kept;
    }
}

typedef uint32_t __attribute__((may_alias)) pixel_pair_t;

void pixel_reverse_by_words(uint16_t *pixels, size_t count)
{
    if ((count & 1) || ((uintptr_t) pixels & 3)) {
        pixel_reverse_reference(pixels, count);
        return;
    }
    pixel_pair_t *front = (pixel_pair_t *) pixels, *back = front + (count >> 1) - 1;
    for (; front < back; front++, back--) {   /* each word's halves swap as the words trade places */
        const uint32_t first = *front, last = *back;
        *front = last << 16 | last >> 16;
        *back = first << 16 | first >> 16;
    }
    if (front == back) *front = *front << 16 | *front >> 16;
}

/* Where source pixel (column, row) lands: a quarter turn puts a source row along a target column. */
static size_t turned_place(int quarter, int column, int row, int width, int height)
{
    if (quarter == 1) return (size_t) column * (size_t) height + (size_t) (height - 1 - row);
    return (size_t) (width - 1 - column) * (size_t) height + (size_t) row;
}

void pixel_turn_quarter_reference(const uint16_t *source, uint16_t *target, int width, int height, int quarter)
{
    for (int row = 0; row < height; row++)
        for (int column = 0; column < width; column++)
            target[turned_place(quarter, column, row, width, height)] = source[(size_t) row * (size_t) width + (size_t) column];
}

/* A pair of target pixels, `low` first: a word store where the address is a word's, else two halfwords. */
static inline __attribute__((always_inline)) void put_pair(uint16_t *at, uint32_t pair, int word_aligned)
{
    if (word_aligned || !((uintptr_t) at & 2)) {
        *(pixel_pair_t *) at = pair;
    } else {
        at[0] = (uint16_t) pair;
        at[1] = (uint16_t) (pair >> 16);
    }
}

/* Two source rows at a time turned into pairs of the target's rows; `quarter` and `word_aligned` (an even height keeps every pair on a word) are constants at each use. */
static inline __attribute__((always_inline)) void turn_pairs(const uint16_t *source, uint16_t *target, int width, int height, int quarter, int word_aligned)
{
    const size_t words = (size_t) width >> 1;
    const ptrdiff_t step = quarter == 1 ? height : -height;   /* the next source column's place in the target */
    for (int row = 0; row + 1 < height; row += 2) {
        const pixel_pair_t *upper = (const pixel_pair_t *) (source + (size_t) row * (size_t) width), *lower = upper + words;
        uint16_t *at = quarter == 1 ? target + (height - 2 - row) : target + (size_t) (width - 1) * (size_t) height + (size_t) row;
        for (size_t pair = 0; pair < words; pair++, at += 2 * step) {
            const uint32_t first = upper[pair], second = lower[pair];
            if (quarter == 1) {   /* the lower row sits first in each target row */
                put_pair(at, (second & 0xFFFFu) | first << 16, word_aligned);
                put_pair(at + step, second >> 16 | (first & 0xFFFF0000u), word_aligned);
            } else {
                put_pair(at, (first & 0xFFFFu) | second << 16, word_aligned);
                put_pair(at + step, first >> 16 | (second & 0xFFFF0000u), word_aligned);
            }
        }
    }
}

void pixel_turn_quarter_by_words(const uint16_t *source, uint16_t *target, int width, int height, int quarter)
{
    if ((width & 1) || ((uintptr_t) source | (uintptr_t) target) & 3) {   /* a source row must start on a word */
        pixel_turn_quarter_reference(source, target, width, height, quarter);
        return;
    }
    if (height & 1) {
        if (quarter == 1) turn_pairs(source, target, width, height, 1, 0);
        else turn_pairs(source, target, width, height, 3, 0);
        const int row = height - 1;   /* an odd height leaves the last row */
        for (int column = 0; column < width; column++) target[turned_place(quarter, column, row, width, height)] = source[(size_t) row * (size_t) width + (size_t) column];
        return;
    }
    if (quarter == 1) turn_pairs(source, target, width, height, 1, 1);
    else turn_pairs(source, target, width, height, 3, 1);
}
