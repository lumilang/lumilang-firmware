/* @req HW-95. The row map, its inverse, the emitted frame against a per-pixel reference, and the mode the line resolves to. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pixel_fix.h"
#include "row_stretch.h"

static int failures;

#define CHECK(ok, ...) \
    do { \
        if (!(ok)) { \
            failures++; \
            printf("FAIL\t"); \
            printf(__VA_ARGS__); \
            printf("\n"); \
        } \
    } while (0)

/* Every glass row belongs to exactly one logical row, each logical row has one or two, and no two doubles touch. */
static void map(int glass, int logical)
{
    int doubled = 0, previous_doubled = 0, last_double = -1, shortest = 1 << 30, longest = 0;
    CHECK(row_stretch_first_row(0, logical, glass) == 0 && row_stretch_first_row(logical, logical, glass) == glass,
          "%d on %d: the rows start at 0 and end at the glass's last", logical, glass);
    for (int row = 0; row < logical; row++) {
        int first = row_stretch_first_row(row, logical, glass), next = row_stretch_first_row(row + 1, logical, glass);
        int covers = next - first;
        CHECK(covers == 1 || covers == 2, "%d on %d: row %d covers %d", logical, glass, row, covers);
        CHECK(!(covers == 2 && previous_doubled), "%d on %d: rows %d and %d are both doubled", logical, glass, row - 1, row);
        previous_doubled = covers == 2;
        if (covers == 2) {
            doubled++;
            if (last_double >= 0) {
                shortest = row - last_double < shortest ? row - last_double : shortest;
                longest = row - last_double > longest ? row - last_double : longest;
            }
            last_double = row;
        }
        CHECK(row_stretch_logical_row(first, logical, glass) == row, "%d on %d: row %d's first glass row maps back", logical,
              glass, row);
    }
    CHECK(doubled == glass - logical, "%d on %d: %d doubled, want %d", logical, glass, doubled, glass - logical);
    CHECK(doubled < 3 || longest - shortest <= 1, "%d on %d: doubles %d..%d rows apart, not even", logical, glass, shortest,
          longest);
    for (int row = 0; row < glass; row++) {   /* a touch: the row whose pixels are drawn there, within a row */
        int under = row_stretch_logical_row(row, logical, glass);
        int first = row_stretch_first_row(under, logical, glass);
        CHECK(row >= first && row < row_stretch_first_row(under + 1, logical, glass) && row - first <= 1,
              "%d on %d: touch row %d lands on %d", logical, glass, row, under);
    }
}

#define WIDTH 24
typedef struct {
    uint16_t glass[600][WIDTH];
    int calls;
    bool turned;   /* the P4's copy: each rectangle lands turned 180 within itself */
} frame_t;

static void paint(void *context, int x_start, int y_start, int x_end, int y_end, const uint8_t *pixels)
{
    frame_t *frame = context;
    const uint16_t *source = (const uint16_t *) pixels;
    frame->calls++;
    for (int y = y_start; y < y_end; y++) {
        for (int x = x_start; x < x_end; x++) {
            int from_row = frame->turned ? y_end - 1 - y : y - y_start, from_column = frame->turned ? x_end - 1 - x : x - x_start;
            frame->glass[y][x] = source[(size_t) from_row * (x_end - x_start) + from_column];
        }
    }
}

static uint16_t logical_pixel(int row, int column)
{
    return (uint16_t) (row * 31 + column * 7 + 1);
}

/* The area as flush hands it over: rows first_row.. of the logical frame, columns from..to, pixels turned when reversed. */
static void emit(frame_t *frame, int logical, int glass, int first_row, int rows, int from, int to, bool reversed,
                 bool copied)
{
    int width = to - from;
    uint16_t *pixels = malloc((size_t) width * rows * sizeof *pixels);
    for (int row = 0; row < rows; row++) {
        for (int column = 0; column < width; column++) {
            int source_row = reversed ? first_row + rows - 1 - row : first_row + row;
            int source_column = reversed ? to - 1 - column : from + column;
            pixels[(size_t) row * width + column] = logical_pixel(source_row, source_column);
        }
    }
    row_stretch_area_t area = {.logical_rows = logical, .physical_rows = glass,
                               .column_start = reversed || copied ? WIDTH - to : from,
                               .column_end = reversed || copied ? WIDTH - from : to,
                               .first_row = first_row, .row_count = rows, .reversed = reversed, .turned_by_copy = copied,
                               .row_bytes = (size_t) width * sizeof *pixels};
    frame->calls = 0;
    frame->turned = copied;
    int calls = row_stretch_emit(&area, (const uint8_t *) pixels, paint, frame);
    CHECK(calls == frame->calls, "emit said %d calls, made %d", calls, frame->calls);
    CHECK(calls == row_stretch_emit(&area, NULL, NULL, NULL), "counting alone gave another number than drawing");
    free(pixels);
}

/* The glass after a frame in pieces equals the reference taken pixel by pixel: glass row p shows logical row l(p). */
static void golden(int logical, int glass, bool reversed, bool copied, int piece_rows)
{
    static frame_t frame;
    memset(&frame, 0xff, sizeof frame);
    for (int row = 0; row < logical; row += piece_rows) {
        int rows = logical - row < piece_rows ? logical - row : piece_rows;
        emit(&frame, logical, glass, row, rows, 0, WIDTH, reversed, copied);
    }
    int wrong = 0;
    for (int row = 0; row < glass; row++) {
        for (int column = 0; column < WIDTH; column++) {
            int turned = reversed || copied;
            int logical_row = row_stretch_logical_row(turned ? glass - 1 - row : row, logical, glass);
            int logical_column = turned ? WIDTH - 1 - column : column;
            wrong += frame.glass[row][column] != logical_pixel(logical_row, logical_column);
        }
    }
    CHECK(!wrong, "%d on %d%s in pieces of %d: %d glass pixels differ from the reference", logical, glass,
          reversed ? " reversed" : copied ? " turned by the copy" : "", piece_rows, wrong);
}

static void copy_into_disc_glass(void *glass, int x_start, int y_start, int x_end, int y_end, const uint8_t *pixels)
{
    uint16_t (*rows)[1024] = glass;
    for (int y = y_start; y < y_end; y++) {
        memcpy(&rows[y][x_start], pixels + (size_t) (y - y_start) * (x_end - x_start) * 2, (size_t) (x_end - x_start) * 2);
    }
}

/* A scene on the stretched frame: a disc of 100 square pixels' radius measures round in millimetres. */
static void disc(void)
{
    enum { LOGICAL = 573, GLASS = 600, SIDE = 1024 };
    static uint16_t scene[LOGICAL][SIDE];
    for (int row = 0; row < LOGICAL; row++) {
        for (int column = 0; column < SIDE; column++) {
            int dx = column - 512, dy = row - 286;
            scene[row][column] = dx * dx + dy * dy <= 100 * 100;
        }
    }
    static uint16_t glass[GLASS][SIDE];
    int rows_on = 0, columns_on = 0;
    row_stretch_area_t area = {.logical_rows = LOGICAL, .physical_rows = GLASS, .column_start = 0, .column_end = SIDE,
                               .first_row = 0, .row_count = LOGICAL, .row_bytes = SIDE * 2};
    row_stretch_emit(&area, (const uint8_t *) scene, copy_into_disc_glass, glass);
    for (int row = 0; row < GLASS; row++) {
        rows_on += glass[row][512];
    }
    for (int column = 0; column < SIDE; column++) {
        columns_on += glass[300][column];
    }
    /* A pixel is 0.1510 mm wide and 0.1440 mm tall: the disc is 30 mm across both ways within 2 %. */
    double width_millimetres = columns_on * 0.1510, height_millimetres = rows_on * 0.1440;
    CHECK(width_millimetres / height_millimetres > 0.98 && width_millimetres / height_millimetres < 1.02, "disc %.2f x %.2f mm is not round", width_millimetres,
          height_millimetres);
    printf("scene\tdisc %.2f x %.2f mm on %d columns by %d rows\n", width_millimetres, height_millimetres, columns_on, rows_on);
}

static void modes_resolved(void)
{
    const char *why;
    pixel_fix_panel_t dsi = {.bus = "dsi", .pixel_aspect = 1048, .partial_buffers = true};
    CHECK(pixel_fix_resolve("", &dsi, &why) == PIXEL_FIX_STRETCH && !why, "auto stretches a 1048 dsi panel");
    CHECK(pixel_fix_resolve("auto", &dsi, &why) == PIXEL_FIX_STRETCH && !why, "auto said aloud is auto");
    CHECK(pixel_fix_resolve("stretch", &dsi, &why) == PIXEL_FIX_STRETCH && !why, "stretch stretches");
    CHECK(pixel_fix_resolve("off", &dsi, &why) == PIXEL_FIX_OFF && !why, "off is off, and no reason is needed");
    pixel_fix_panel_t rgb = {.bus = "rgb", .pixel_aspect = ROW_STRETCH_MIN_ASPECT, .partial_buffers = true};
    CHECK(pixel_fix_resolve("", &rgb, &why) == PIXEL_FIX_STRETCH, "the threshold itself stretches");
    rgb.pixel_aspect = ROW_STRETCH_MIN_ASPECT - 1;
    CHECK(pixel_fix_resolve("", &rgb, &why) == PIXEL_FIX_OFF && !why, "a nearly square panel is left alone, silently");
    CHECK(pixel_fix_resolve("stretch", &rgb, &why) == PIXEL_FIX_OFF && why && !strcmp(why, "aspect"),
          "stretch asked of a square panel is refused: aspect");
    CHECK(pixel_fix_resolve("ppa", &rgb, &why) == PIXEL_FIX_OFF && why && !strcmp(why, "aspect"),
          "ppa asked of a square panel is refused: aspect");
}

static void ppa_resolved(void)
{
    const char *why;
    pixel_fix_panel_t dsi = {.bus = "dsi", .pixel_aspect = 1048, .width = 1024, .partial_buffers = true, .ppa_copy = true};
    CHECK(pixel_fix_resolve("ppa", &dsi, &why) == PIXEL_FIX_PPA && !why, "ppa squeezes a 1048 dsi panel with a PPA");
    CHECK(pixel_fix_resolve("", &dsi, &why) == PIXEL_FIX_STRETCH && !why, "auto does not pick ppa");
    dsi.ppa_copy = false;
    CHECK(pixel_fix_resolve("ppa", &dsi, &why) == PIXEL_FIX_OFF && why && !strcmp(why, "ppa"), "ppa without a PPA copy: ppa");
    dsi.ppa_copy = true;
    dsi.bus = "rgb";
    CHECK(pixel_fix_resolve("ppa", &dsi, &why) == PIXEL_FIX_OFF && why && !strcmp(why, "ppa"), "ppa on an rgb panel: ppa");
}

static void modes_refused(void)
{
    const char *why;
    pixel_fix_panel_t spi = {.bus = "spi", .pixel_aspect = 1100, .partial_buffers = true};
    CHECK(pixel_fix_resolve("", &spi, &why) == PIXEL_FIX_OFF && why && !strcmp(why, "bus"), "a command bus is left alone: bus");
    pixel_fix_panel_t direct = {.bus = "rgb", .pixel_aspect = 1100, .partial_buffers = false};
    CHECK(pixel_fix_resolve("stretch", &direct, &why) == PIXEL_FIX_OFF && why && !strcmp(why, "buffers"),
          "whole-frame buffers are left alone: buffers");
    CHECK(pixel_fix_word_valid("") && pixel_fix_word_valid("auto") && pixel_fix_word_valid("off") &&
              pixel_fix_word_valid("stretch") && pixel_fix_word_valid("ppa") && !pixel_fix_word_valid("Stretch") &&
              !pixel_fix_word_valid("draw"),
          "the words the line takes");
    CHECK(row_stretch_logical_rows(600, 1048) == 573 && row_stretch_logical_rows(600, 1000) == 600 &&
              row_stretch_logical_rows(600, ROW_STRETCH_MIN_ASPECT - 1) == 600 && row_stretch_logical_rows(480, 1077) == 446,
          "1048 draws 573 of 600 rows, 1077 draws 446 of 480, a square panel all of them");
}

int main(void)
{
    static const int SIZES[][2] = {{573, 600}, {446, 480}, {240, 250}, {100, 133}, {300, 400}, {1, 1}, {600, 600}, {5, 7}};
    for (size_t size = 0; size < sizeof SIZES / sizeof SIZES[0]; size++) {
        map(SIZES[size][1], SIZES[size][0]);
    }
    golden(573, 600, false, false, 573);
    golden(573, 600, false, false, 48);
    golden(573, 600, false, false, 1);
    golden(573, 600, true, false, 48);
    golden(573, 600, true, false, 573);
    golden(446, 480, false, false, 40);
    golden(573, 600, false, true, 48);
    golden(573, 600, false, true, 1);
    golden(446, 480, false, true, 573 / 2);
    disc();
    modes_resolved();
    modes_refused();
    ppa_resolved();
    printf("%s\n", failures ? "FAILED" : "PASS test_row_stretch");
    return failures != 0;
}
