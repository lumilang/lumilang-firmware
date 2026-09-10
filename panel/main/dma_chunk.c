/* @req HW-15 - see dma_chunk.h for what this is and why it exists. */
#include "dma_chunk.h"

static int gcd(int a, int b)
{
    while (b) {
        int t = a % b;
        a = b;
        b = t;
    }
    return a;
}

/* @glass-hazard HW-15 prior:#97,#99,#102: this cut - one DMA descriptor per transfer, aligned at both ends - is what #102 introduced after #97 and #99 each resized the descriptor pool without reading gdma_link_mount_buffers() to learn what `avail` counts; #102's own cut still lost one chunk in ten on glass (`lli full ... avail=0`, once per chunk), which is what the bounce copy in panel_display.c (#106) exists to answer, and that answer is itself not yet glass-confirmed. See REG-6; retag or remove once glass-confirmed. */
int dma_chunk_lines(int width, int bpp, int align)
{
    if (width <= 0 || bpp <= 0 || align <= 0) {
        return 0;
    }
    size_t line = (size_t) width * (size_t) bpp;
    /* The largest aligned length one descriptor can carry: 4032 at 64. */
    size_t cap = DMA_CHUNK_DESCRIPTOR_MAX
               - DMA_CHUNK_DESCRIPTOR_MAX % (size_t) align;
    if (line > cap) {
        return 0;
    }
    int n = (int) (cap / line);
    while (n > 1 && (line * (size_t) n) % (size_t) align) {
        n--;
    }
    if ((line * (size_t) n) % (size_t) align) {
        return 0;               /* one line, and it is not aligned either */
    }
    return n;
}

bool dma_chunk_ok(size_t offset, size_t bytes, int align)
{
    if (align <= 0) {
        return false;
    }
    return offset % (size_t) align == 0 && bytes % (size_t) align == 0;
}

/* Rows that make an aligned transfer out of a line of `line` bytes: 1 when
 * the line is aligned itself. Every area clamped against the right edge of
 * one panel shares this number, because their lines differ by whole spans. */
static int rows_to_align(int line, int align)
{
    int r = line % align;
    return r ? align / gcd(align, r) : 1;
}

bool dma_chunk_possible(int hor_res, int bpp, int align)
{
    if (hor_res <= 0 || bpp <= 0 || align <= 0) {
        return false;
    }
    int line = hor_res * bpp;
    size_t cap = DMA_CHUNK_DESCRIPTOR_MAX
               - DMA_CHUNK_DESCRIPTOR_MAX % (size_t) align;
    /* The widest clamped area is the full width, and it needs the most
     * bytes per aligned transfer; every narrower one needs fewer. */
    return (size_t) rows_to_align(line, align) * (size_t) line <= cap;
}

void dma_chunk_round(int *x1, int *y1, int *x2, int *y2,
                     int hor_res, int ver_res, int bpp, int align)
{
    if (bpp <= 0 || align <= 0) {
        return;
    }
    /* Pixels per aligned span: 32 at two bytes a pixel and 64-byte lines. */
    int span = align / gcd(align, bpp);
    *x1 -= *x1 % span;
    *x2 += span - 1 - *x2 % span;
    if (*x2 > hor_res - 1) {
        *x2 = hor_res - 1;
    }
    /* A panel whose width is not a whole number of spans has a ragged right
     * edge, and an area clamped against it has a line that is not aligned.
     * Rows then have to make up the difference: `rows` of them span a whole
     * number of alignment units, so any multiple of `rows` does too.
     *
     * `rows` is computed from the panel's width, not the area's, on purpose.
     * Every clamped area's line is the panel's line less a whole number of
     * spans, so they all share one remainder and one `rows` - and LVGL
     * decides how tall a slice of a tall area it renders by asking this
     * function about a one-pixel-wide probe (lv_refr.c, get_max_row). A
     * rounding that only applied to the areas that need it would never be
     * seen by that probe, and the slices would come out unrounded. */
    int rows = rows_to_align(hor_res * bpp, align);
    if (rows <= 1) {
        return;
    }
    *y1 -= *y1 % rows;
    *y2 += rows - 1 - *y2 % rows;
    if (*y2 > ver_res - 1) {
        *y2 = ver_res - 1;
    }
}
