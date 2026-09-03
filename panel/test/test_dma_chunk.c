/* @req HW-15
 *
 * The cut a PSRAM colour transfer is made along, asked of the real
 * arithmetic with cc and no board:
 *
 *     cc -Wall -Wextra -Werror -o test_dma_chunk test_dma_chunk.c \
 *        ../main/dma_chunk.c -I../main
 *
 * The property that matters is the last test: whatever rectangle LVGL
 * invalidates on whatever panel, after rounding, every chunk cut from it
 * starts and ends on a cache line - because a chunk that does not is the
 * whole of HW-15's failure, and the driver does not report it.
 */
#include <stdio.h>

#include "dma_chunk.h"

static int fails, checks;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

static void lines(void)
{
    /* dlc35010r: 480 wide, RGB565, 64-byte lines. 960 bytes a line; four of
     * them are 3840, the most that fits 4095 and is a multiple of 64. This is
     * the figure the board's boot log will print. */
    ok(dma_chunk_lines(480, 2, 64) == 4, "480 wide cuts at four lines");
    ok(dma_chunk_lines(320, 2, 64) == 6, "320 wide cuts at six lines");
    ok(dma_chunk_lines(240, 2, 64) == 8, "240 wide cuts at eight lines");
    /* A width whose line is not itself aligned still finds a count whose
     * total is: 37 px = 74 bytes, 32 of them = 2368 = 37 * 64. */
    ok(dma_chunk_lines(37, 2, 64) == 32, "odd widths cut where the total aligns");
    /* A one-pixel column: 2 bytes a line, 2016 of them fill 4032 exactly. */
    ok(dma_chunk_lines(1, 2, 64) == 2016, "a one-pixel column still cuts aligned");
    /* Coarser alignment, same rule. */
    ok(dma_chunk_lines(480, 2, 32) == 4, "32-byte lines: 4064 max, four lines");
    /* Wider than a descriptor is a refusal, not a wrong answer. */
    ok(dma_chunk_lines(2100, 2, 64) == 0, "a line wider than a descriptor is 0");
    ok(dma_chunk_lines(0, 2, 64) == 0, "nonsense is 0");
    /* 4 lines of 480 is under the descriptor, 5 is over. */
    ok(dma_chunk_lines(480, 2, 64) * 960 <= DMA_CHUNK_DESCRIPTOR_MAX,
       "the cut fits one descriptor");
    ok((dma_chunk_lines(480, 2, 64) + 1) * 960 > DMA_CHUNK_DESCRIPTOR_MAX,
       "and one more line would not");
}

static void ok_fn(void)
{
    ok(dma_chunk_ok(0, 3840, 64), "aligned start and length");
    ok(dma_chunk_ok(3840, 3840, 64), "second chunk of a 480-wide flush");
    ok(!dma_chunk_ok(4095, 3840, 64), "the driver's own cut is what fails");
    ok(!dma_chunk_ok(0, 1480, 64), "a 37x20 area sent whole fails");
    ok(!dma_chunk_ok(0, 64, 0), "no alignment is not an answer");
}

static void possible(void)
{
    ok(dma_chunk_possible(480, 2, 64), "480 wide can be cut");
    ok(dma_chunk_possible(320, 2, 64), "320 wide can be cut");
    ok(dma_chunk_possible(800, 2, 64), "800 wide can be cut");
    ok(dma_chunk_possible(240, 2, 64), "240 wide: two rows of 480 fit");
    /* 170 wide: 340 bytes a line leaves 20 over 64, so sixteen rows would
     * be needed and sixteen rows are 5440 bytes - more than a descriptor.
     * Such a panel keeps its draw buffers in internal RAM. */
    ok(!dma_chunk_possible(170, 2, 64), "170 wide cannot be cut");
    ok(!dma_chunk_possible(2100, 2, 64), "a line wider than a descriptor cannot");
    ok(!dma_chunk_possible(0, 2, 64), "nonsense cannot");
}

static void round_cases(void)
{
    int x1, y1, x2, y2;

    /* A clock digit in the middle of a 480x320 landscape panel. */
    x1 = 100; y1 = 50; x2 = 137; y2 = 90;
    dma_chunk_round(&x1, &y1, &x2, &y2, 480, 320, 2, 64);
    ok(x1 == 96 && x2 == 159, "x moves out to 32-pixel spans");
    ok(y1 == 50 && y2 == 90, "y is left alone when the line is aligned");

    /* Against the right edge of a 480 panel: 480 is fifteen spans. */
    x1 = 470; y1 = 0; x2 = 479; y2 = 3;
    dma_chunk_round(&x1, &y1, &x2, &y2, 480, 320, 2, 64);
    ok(x1 == 448 && x2 == 479, "right edge clamps to the panel");
    ok(y1 == 0 && y2 == 3, "and needs no rows when the edge is whole");

    /* Already aligned: untouched. */
    x1 = 0; y1 = 0; x2 = 479; y2 = 319;
    dma_chunk_round(&x1, &y1, &x2, &y2, 480, 320, 2, 64);
    ok(x1 == 0 && x2 == 479 && y1 == 0 && y2 == 319, "a full frame is untouched");

    /* A 240-wide panel is seven and a half spans; its right edge is ragged
     * (16 px = 32 bytes), so rows have to pair up. */
    x1 = 230; y1 = 5; x2 = 239; y2 = 5;
    dma_chunk_round(&x1, &y1, &x2, &y2, 240, 320, 2, 64);
    ok(x1 == 224 && x2 == 239, "ragged right edge clamps");
    ok(y1 == 4 && y2 == 5, "and rows pair up to make the line whole");
    /* ...for every area on that panel, including one nowhere near the edge,
     * because LVGL's slice-height probe is a one-pixel column at x = 0 and
     * has to be told the same thing. */
    x1 = 0; y1 = 0; x2 = 0; y2 = 160;
    dma_chunk_round(&x1, &y1, &x2, &y2, 240, 320, 2, 64);
    ok(y1 == 0 && y2 == 161, "the probe LVGL sends sees the row rounding too");
    /* A 170-wide panel (five spans and ten pixels): 340 bytes a line leaves
     * 20 over 64, so sixteen rows make the difference. */
    x1 = 0; y1 = 0; x2 = 0; y2 = 160;
    dma_chunk_round(&x1, &y1, &x2, &y2, 170, 320, 2, 64);
    ok(y1 == 0 && y2 == 175, "170 wide rounds rows to sixteen");

    /* The portrait orientation of the same glass (UI-18 turns it). */
    x1 = 300; y1 = 470; x2 = 319; y2 = 479;
    dma_chunk_round(&x1, &y1, &x2, &y2, 320, 480, 2, 64);
    ok(x1 == 288 && x2 == 319 && y1 == 470 && y2 == 479,
       "portrait: ten spans, edge whole, y untouched");
}

/* Every chunk of every rounded area, on every panel shape in the fleet and
 * a few that are not, is aligned. */
static void property(void)
{
    static const int shapes[][2] = {
        {480, 320}, {320, 480}, {240, 320}, {320, 240}, {800, 480}, {170, 320},
    };
    unsigned bad = 0, areas = 0, skipped = 0;
    unsigned seed = 12345;
    for (size_t s = 0; s < sizeof shapes / sizeof shapes[0]; s++) {
        int hor = shapes[s][0], ver = shapes[s][1];
        /* A panel the cut cannot serve keeps internal buffers and never
         * reaches this arithmetic; the check above is what says so. */
        if (!dma_chunk_possible(hor, 2, 64)) {
            skipped++;
            continue;
        }
        for (int i = 0; i < 4000; i++) {
            seed = seed * 1103515245u + 12345u;
            int x1 = (int) ((seed >> 8) % (unsigned) hor);
            seed = seed * 1103515245u + 12345u;
            int x2 = x1 + (int) ((seed >> 8) % (unsigned) (hor - x1));
            seed = seed * 1103515245u + 12345u;
            int y1 = (int) ((seed >> 8) % (unsigned) ver);
            seed = seed * 1103515245u + 12345u;
            int y2 = y1 + (int) ((seed >> 8) % (unsigned) (ver - y1));
            dma_chunk_round(&x1, &y1, &x2, &y2, hor, ver, 2, 64);
            int w = x2 - x1 + 1, h = y2 - y1 + 1;
            int n = dma_chunk_lines(w, 2, 64);
            areas++;
            if (n <= 0) {
                bad++;
                continue;
            }
            size_t line = (size_t) w * 2;
            /* What LVGL actually hands flush(): the area in slices as tall
             * as the draw buffer allows at this width, the slice height
             * itself rounded by probing the rounder with a one-pixel
             * column, and whatever is left at the bottom as a last, shorter
             * slice. This is lv_refr.c's get_max_row() and the loop under
             * it, transcribed; the buffer is forty full lines of the panel,
             * as panel_display.c sizes it. */
            int max_row = (int) ((size_t) hor * 40 * 2 / line);
            if (max_row > h) {
                max_row = h;
            }
            int slice = 0;
            for (int h_tmp = max_row; h_tmp > 0; h_tmp--) {
                int px1 = 0, py1 = 0, px2 = 0, py2 = h_tmp - 1;
                dma_chunk_round(&px1, &py1, &px2, &py2, hor, ver, 2, 64);
                if (py2 - py1 + 1 <= max_row) {
                    slice = py2 + 1;
                    break;
                }
            }
            if (slice <= 0) {
                bad++;
                continue;
            }
            int remainder = h % slice;
            int heights[2] = {slice, remainder};
            for (int k = 0; k < 2; k++) {
                for (int y = 0; y < heights[k]; y += n) {
                    int rows = heights[k] - y < n ? heights[k] - y : n;
                    if (!dma_chunk_ok((size_t) y * line, (size_t) rows * line, 64)
                        || (size_t) rows * line > DMA_CHUNK_DESCRIPTOR_MAX) {
                        bad++;
                    }
                }
            }
            if (x1 < 0 || y1 < 0 || x2 > hor - 1 || y2 > ver - 1 || x1 > x2 || y1 > y2) {
                bad++;
            }
        }
    }
    printf("  %u areas across %zu panel shapes (%u shape(s) cannot be cut "
           "and keep internal buffers), %u bad chunks\n",
           areas, sizeof shapes / sizeof shapes[0], skipped, bad);
    ok(bad == 0, "every chunk of every rounded area is aligned and fits a descriptor");
    ok(skipped == 1, "exactly the 170-wide shape is the one that cannot be cut");
}

int main(void)
{
    lines();
    ok_fn();
    possible();
    round_cases();
    property();
    printf("%d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
