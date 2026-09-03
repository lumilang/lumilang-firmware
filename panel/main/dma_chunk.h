#pragma once
/*
 * Cutting a colour transfer from PSRAM into pieces the i80 bus can mount.
 *
 * On ESP-IDF 5.5 the i80 driver's ISR mounts a colour buffer into its DMA
 * descriptor chain without telling the chain what the buffer's memory needs
 * to be aligned to (`esp_lcd_panel_io_i80.c`, `i80_lcd_default_isr_handler`;
 * IDF master has since added the `.buffer_alignment` field there). The chain
 * therefore cuts the buffer at 4095 bytes, the most one descriptor can carry,
 * and every descriptor after the first starts at an address that is not a
 * cache line. Internal RAM does not care. PSRAM does: the GDMA reaches it
 * through the cache, and a descriptor that does not start on a line does not
 * complete - the ownership bits are never handed back, and every transfer
 * after it is refused with `lli full ... avail=0`. That is HW-15.
 *
 * So the application does the cutting itself, into transfers that each fit
 * one descriptor and start and end on a cache line, and the driver has
 * nothing left to split. This file is the arithmetic and nothing else - no
 * IDF in it - so that panel/test/test_dma_chunk.c can ask it the awkward
 * questions with cc, in a millisecond, without a board.
 */
/* @req HW-15 */
#include <stdbool.h>
#include <stddef.h>

/* The most one GDMA descriptor can describe: its length field is twelve
 * bits wide. */
#define DMA_CHUNK_DESCRIPTOR_MAX 4095

/* How many lines of `width` pixels at `bpp` bytes each fit in one descriptor
 * when the transfer must both start and end on an `align`-byte boundary.
 * Returns 0 when not even one line fits, which no panel this project drives
 * comes near; the caller then has to send the area whole and say so. */
int dma_chunk_lines(int width, int bpp, int align);

/* True when a transfer of `bytes` beginning `offset` bytes into an aligned
 * buffer keeps both ends on the alignment. */
bool dma_chunk_ok(size_t offset, size_t bytes, int align);

/* Whether every area of a panel `hor_res` pixels wide can be cut at all. A
 * panel whose width is not a whole number of aligned spans needs several
 * rows to make an aligned transfer, and those rows times a full line have to
 * fit one descriptor; 170 pixels at two bytes cannot (sixteen rows of 340
 * bytes), 240 can (two rows of 480). False means the draw buffers must not
 * be placed in PSRAM behind this IDF's i80 driver at all. Check it for both
 * of the panel's dimensions, since a rotation (UI-18) swaps them. */
bool dma_chunk_possible(int hor_res, int bpp, int align);

/* Widen an invalidated area (inclusive coordinates, as LVGL keeps them) so
 * that every chunk dma_chunk_lines() cuts from it satisfies dma_chunk_ok():
 * the horizontal edges move out to whole aligned spans of pixels, and on a
 * panel whose right edge leaves a span ragged, the vertical edges move out to
 * the row count that makes up the difference - for every area, because LVGL
 * sizes its slices of a tall area by probing this with a one-pixel-wide
 * rectangle and would otherwise never see the rounding. A pure function of
 * its arguments, which is what lets a host test stand in for the panel. */
void dma_chunk_round(int *x1, int *y1, int *x2, int *y2,
                     int hor_res, int ver_res, int bpp, int align);
