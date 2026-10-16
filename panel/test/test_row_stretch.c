/* @req HW-95. The row map, its inverse, the emitted frame at all four turns against a per-pixel reference, and the mode the line resolves to. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board_io_orient.h"
#include "pixel_fix.h"
#include "row_stretch.h"
#if PIXEL_FIX_PPA_CHIP
#include "pixel_strips.h"
#endif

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

#if PIXEL_FIX_PPA_CHIP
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
#endif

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


/* ---- all four turns: the flush's frame and the touch against a reference taken pixel by pixel ---- */

typedef struct {
    int width, height, degrees;
    bool copy;                      /* the backend's copy turns each rectangle, as the P4's does */
    int rows_drawn, columns_drawn;
} setup_t;

static pixel_fix_frame_t frame_of(const setup_t *setup)
{
    return (pixel_fix_frame_t) {.degrees = setup->degrees, .glass_width = setup->width, .glass_height = setup->height,
                                .rows_drawn = setup->rows_drawn, .columns_drawn = setup->columns_drawn, .cpu_turn = true,
                                .copy_turn = setup->copy};
}

/* The glass point (glass_x, glass_y) as the touch controller reports it at the turn: in the turned frame's glass pixels.
 * True at a quarter turn. */
static bool sample_of(const setup_t *setup, int glass_x, int glass_y, int *turned_x, int *turned_y)
{
    switch (setup->degrees) {
    case 90:
        *turned_x = glass_y, *turned_y = setup->width - 1 - glass_x;
        break;
    case 180:
        *turned_x = setup->width - 1 - glass_x, *turned_y = setup->height - 1 - glass_y;
        break;
    case 270:
        *turned_x = setup->height - 1 - glass_y, *turned_y = glass_x;
        break;
    default:
        *turned_x = glass_x, *turned_y = glass_y;
    }
    return setup->degrees % 180;
}

static setup_t stretched_setup(int degrees, bool copy)
{
    return (setup_t) {.width = 1024, .height = 600, .degrees = degrees, .copy = copy,
                      .rows_drawn = row_stretch_logical_rows(600, 1048)};
}

#if PIXEL_FIX_PPA_CHIP
static setup_t squeezed_setup(int degrees)
{
    return (setup_t) {.width = 1024, .height = 600, .degrees = degrees, .columns_drawn = pixel_strips_logical_width(1024, 1048)};
}
#endif

/* LVGL's scene at the turn: every pixel its own value, or a disc of 100 pixels' radius lit on a dark one. */
static uint16_t *scene_of(const setup_t *setup, bool disc, int *width, int *height)
{
    pixel_fix_frame_t frame = frame_of(setup);
    pixel_fix_drawn_size(&frame, width, height);
    uint16_t *scene = malloc((size_t) *width * *height * sizeof *scene);
    for (int y = 0; y < *height; y++) {
        for (int x = 0; x < *width; x++) {
            int dx = x - *width / 2, dy = y - *height / 2;
            scene[(size_t) y * *width + x] = disc ? dx * dx + dy * dy <= 100 * 100 : logical_pixel(y, x);
        }
    }
    return scene;
}

/* What the glass shows at (glass_x, glass_y), by rule: the stretched lines lie along the glass's rows, `shift` the off-by-one mutation. */
static void stretched_source(const setup_t *setup, int glass_x, int glass_y, int shift, int *x, int *y)
{
    int turned_x, turned_y;
    bool quarter = sample_of(setup, glass_x, glass_y, &turned_x, &turned_y);
    int along_rows = (quarter ? turned_x : turned_y) + shift;
    along_rows = along_rows >= setup->height ? setup->height - 1 : along_rows;
    int line = along_rows * setup->rows_drawn / setup->height;
    *x = quarter ? line : turned_x;
    *y = quarter ? turned_y : line;
}

typedef struct {
    uint16_t *glass;
    int width, degrees;
    const uint16_t *tile;           /* the tile as LVGL drew it, for a copy that takes its columns */
    int stride;
    bool copy;
} sink_t;

/* One rectangle of the glass: as the P4's copy lands it (the block taken from the tile, turned) or as written. */
static void land(void *context, int x_start, int y_start, int x_end, int y_end, const uint8_t *pixels)
{
    sink_t *sink = context;
    int landed_width = x_end - x_start, landed_height = y_end - y_start;
    uint16_t *block = malloc((size_t) landed_width * landed_height * sizeof *block);
    int turn = sink->copy ? sink->degrees : 0, quarter = turn % 180;
    int block_width = quarter ? landed_height : landed_width, block_height = quarter ? landed_width : landed_height;
    for (int row = 0; row < block_height; row++) {
        for (int column = 0; column < block_width; column++) {
            block[(size_t) row * block_width + column] =
                sink->stride ? sink->tile[(size_t) row * sink->stride + (const uint16_t *) pixels - sink->tile + column]
                             : ((const uint16_t *) pixels)[(size_t) row * block_width + column];
        }
    }
    uint16_t *turned = malloc((size_t) landed_width * landed_height * sizeof *turned);
    if (turn) {
        board_io_pixels_turned(block, turned, block_width, block_height, turn);
    }
    uint16_t *result = turn ? turned : block;
    for (int y = y_start; y < y_end; y++) {
        for (int x = x_start; x < x_end; x++) {
            sink->glass[(size_t) y * sink->width + x] = result[(size_t) (y - y_start) * landed_width + (x - x_start)];
        }
    }
    free(block);
    free(turned);
}

/* LVGL's scene (width x height) flushed in tiles through the real frame, area and emit; the glass it leaves. */
static uint16_t *flushed(const setup_t *setup, const uint16_t *scene, int scene_width, int scene_height, int tile_width,
                         int tile_height)
{
    pixel_fix_frame_t frame = frame_of(setup);
    uint16_t *glass = malloc((size_t) setup->width * setup->height * sizeof *glass);
    memset(glass, 0xff, (size_t) setup->width * setup->height * sizeof *glass);
    for (int y = 0; y < scene_height; y += tile_height) {
        for (int x = 0; x < scene_width; x += tile_width) {
            int x2 = x + tile_width < scene_width ? x + tile_width - 1 : scene_width - 1;
            int y2 = y + tile_height < scene_height ? y + tile_height - 1 : scene_height - 1;
            int width = x2 - x + 1, height = y2 - y + 1;
            uint16_t *tile = malloc((size_t) width * height * sizeof *tile);
            uint16_t *turned = malloc((size_t) width * height * sizeof *tile);
            for (int row = 0; row < height; row++) {
                memcpy(tile + (size_t) row * width, scene + (size_t) (y + row) * scene_width + x, (size_t) width * sizeof *tile);
            }
            uint16_t *sent = tile;
            if (!setup->copy && setup->degrees) {
                board_io_pixels_turned(tile, turned, width, height, setup->degrees);
                sent = turned;
            }
            row_stretch_area_t area = pixel_fix_stretch_area(&frame, x, y, x2, y2);
            sink_t sink = {.glass = glass, .width = setup->width, .degrees = setup->degrees, .tile = tile,
                           .stride = pixel_fix_lines_are_columns(&frame) ? width : 0, .copy = setup->copy};
            int calls = row_stretch_emit(&area, (const uint8_t *) sent, land, &sink);
            CHECK(calls == row_stretch_emit(&area, NULL, NULL, NULL), "four turns: counting gave another number");
            free(tile);
            free(turned);
        }
    }
    return glass;
}

/* The glass against the reference, and the touch against the reference; the mismatches of each. `shift` mutates the rule. */
static int turns_differ(const setup_t *setup, int shift, int *touch_wrong)
{
    int scene_width, scene_height, wrong = 0;
    pixel_fix_frame_t frame = frame_of(setup);
    uint16_t *scene = scene_of(setup, false, &scene_width, &scene_height);
    uint16_t *glass = flushed(setup, scene, scene_width, scene_height, 37, 29);
    *touch_wrong = 0;
    for (int glass_y = 0; glass_y < setup->height; glass_y++) {
        for (int glass_x = 0; glass_x < setup->width; glass_x++) {
            int x, y, turned_x, turned_y;
            stretched_source(setup, glass_x, glass_y, shift, &x, &y);
            wrong += glass[(size_t) glass_y * setup->width + glass_x] != logical_pixel(y, x);
            sample_of(setup, glass_x, glass_y, &turned_x, &turned_y);
            pixel_fix_touch(&frame, &turned_x, &turned_y);
            *touch_wrong += turned_x != x || turned_y != y;
        }
    }
    free(scene);
    free(glass);
    return wrong;
}

static void four_turns_stretched(void)
{
    for (int degrees = 0; degrees < 360; degrees += 90) {
        for (int copy = 0; copy < 2; copy++) {
            setup_t setup = {.width = 60, .height = 100, .degrees = degrees, .copy = copy,
                             .rows_drawn = row_stretch_logical_rows(100, 1048)};
            int touch_wrong, mutated_touch_wrong, wrong = turns_differ(&setup, 0, &touch_wrong);
            int mutated = turns_differ(&setup, 1, &mutated_touch_wrong);
            CHECK(!wrong && !touch_wrong, "stretch at %d%s: %d glass pixels and %d touches differ from the reference", degrees,
                  copy ? " by the copy" : "", wrong, touch_wrong);
            CHECK(mutated && mutated_touch_wrong, "stretch at %d%s: a reference one line off is told apart (%d, %d)", degrees,
                  copy ? " by the copy" : "", mutated, mutated_touch_wrong);
        }
    }
}

/* A disc of 100 square pixels' radius, flushed at each turn: it measures round on the glass in millimetres. */
static void disc_at_every_turn(void)
{
    for (int degrees = 0; degrees < 360; degrees += 90) {
      for (int copy = 0; copy < 2; copy++) {
        setup_t setup = stretched_setup(degrees, copy);
        int scene_width, scene_height;
        uint16_t *scene = scene_of(&setup, true, &scene_width, &scene_height);
        uint16_t *glass = flushed(&setup, scene, scene_width, scene_height, 200, 150);
        int columns_on = 0, rows_on = 0;
        for (int column = 0; column < setup.width; column++) {
            columns_on += glass[(size_t) (setup.height / 2) * setup.width + column] == 1;
        }
        for (int row = 0; row < setup.height; row++) {
            rows_on += glass[(size_t) row * setup.width + setup.width / 2] == 1;
        }
        double ratio = columns_on * 0.1510 / (rows_on * 0.1440);
        CHECK(ratio > 0.98 && ratio < 1.02, "disc at %d: %d x %d glass pixels is not round (%.3f)", degrees, columns_on, rows_on, ratio);
        printf("scene\tdisc at %d%s: %d columns by %d rows, %.3f\n", degrees, copy ? " by the copy" : "", columns_on, rows_on, ratio);
        free(scene);
        free(glass);
      }
    }
}

#if PIXEL_FIX_PPA_CHIP
/* ---- the PPA's strips at all four turns: the squeezed axis is the glass's columns, whichever of LVGL's it is ---- */

/* The logical point the model puts on glass (glass_x, glass_y): the strip under its column, the line the nearest sample takes. */
static void squeezed_source(const setup_t *setup, int glass_x, int glass_y, int shift, int *x, int *y)
{
    int turned_x, turned_y;
    bool quarter = sample_of(setup, glass_x, glass_y, &turned_x, &turned_y);
    int along_columns = (quarter ? turned_y : turned_x) + shift, strip = 0;
    along_columns = along_columns >= setup->width ? setup->width - 1 : along_columns;
    while (pixel_strips_start(strip + 1, setup->columns_drawn, setup->width) <= along_columns) {
        strip++;
    }
    int start = pixel_strips_start(strip, setup->columns_drawn, setup->width);
    int out = pixel_strips_start(strip + 1, setup->columns_drawn, setup->width) - start;
    int in_width = setup->columns_drawn - strip * PIXEL_STRIP_COLUMNS;
    in_width = in_width > PIXEL_STRIP_COLUMNS ? PIXEL_STRIP_COLUMNS : in_width;
    int line = strip * PIXEL_STRIP_COLUMNS + (2 * (along_columns - start) + 1) * in_width / (2 * out);
    *x = quarter ? turned_x : line;
    *y = quarter ? line : turned_y;
}

static void four_turns_squeezed(void)
{
    for (int degrees = 0; degrees < 360; degrees += 90) {
        setup_t setup = squeezed_setup(degrees);
        pixel_fix_frame_t frame = frame_of(&setup);
        int scene_width, scene_height, wrong = 0, mutated = 0, off_axis = 0;
        pixel_fix_drawn_size(&frame, &scene_width, &scene_height);
        CHECK(scene_width == (degrees % 180 ? 600 : 1073) && scene_height == (degrees % 180 ? 1073 : 600),
              "squeeze at %d draws %d x %d", degrees, scene_width, scene_height);
        int tall = degrees % 180;
        for (int glass_y = 0; glass_y < setup.height; glass_y++) {
            for (int glass_x = 0; glass_x < setup.width; glass_x++) {
                int x, y, turned_x, turned_y, shifted_x, shifted_y;
                squeezed_source(&setup, glass_x, glass_y, 0, &x, &y);
                squeezed_source(&setup, glass_x, glass_y, 2, &shifted_x, &shifted_y);
                sample_of(&setup, glass_x, glass_y, &turned_x, &turned_y);
                pixel_fix_touch(&frame, &turned_x, &turned_y);
                int along = tall ? turned_y - y : turned_x - x;
                wrong += abs(along) > 1;                   /* the centre of a glass column, within a line of the nearest sample */
                off_axis += tall ? turned_x != x : turned_y != y;
                mutated += abs(tall ? turned_y - shifted_y : turned_x - shifted_x) > 1;
            }
        }
        CHECK(!wrong && !off_axis, "squeeze at %d: %d touches off the sampled line, %d off the other axis", degrees, wrong, off_axis);
        CHECK(mutated, "squeeze at %d: a reference two glass columns off is told apart", degrees);
    }
}

/* The disc through the model: forward from LVGL's scene, so a glass pixel is lit when the rule takes a lit logical one. */
static void squeezed_disc(void)
{
    for (int degrees = 0; degrees < 360; degrees += 90) {
        setup_t setup = squeezed_setup(degrees);
        pixel_fix_frame_t frame = frame_of(&setup);
        int scene_width, scene_height, columns_on = 0, rows_on = 0;
        pixel_fix_drawn_size(&frame, &scene_width, &scene_height);
        for (int pass = 0; pass < 2; pass++) {
            int count = pass ? setup.height : setup.width;
            for (int at = 0; at < count; at++) {
                int glass_x = pass ? setup.width / 2 : at, glass_y = pass ? at : setup.height / 2, x, y;
                squeezed_source(&setup, glass_x, glass_y, 0, &x, &y);
                int dx = x - scene_width / 2, dy = y - scene_height / 2;
                int lit = dx * dx + dy * dy <= 100 * 100;
                rows_on += pass ? lit : 0;
                columns_on += pass ? 0 : lit;
            }
        }
        double ratio = columns_on * 0.1510 / (rows_on * 0.1440);
        CHECK(ratio > 0.98 && ratio < 1.02, "squeezed disc at %d: %d x %d glass pixels is not round (%.3f)", degrees, columns_on,
              rows_on, ratio);
        printf("scene\tsqueezed disc at %d: %d columns by %d rows, %.3f\n", degrees, columns_on, rows_on, ratio);
    }
}
#endif

#if !PIXEL_FIX_PPA_CHIP
static void chip_without_ppa(void)
{
    const char *why;
    pixel_fix_panel_t dsi = {.bus = "dsi", .pixel_aspect = 1048, .width = 1024, .partial_buffers = true, .ppa_copy = true};
    CHECK(pixel_fix_resolve("ppa", &dsi, &why) == PIXEL_FIX_STRETCH && why && !strcmp(why, "chip"),
          "ppa asked on a chip without a PPA stretches and says chip");
    dsi.bus = "rgb";
    CHECK(pixel_fix_resolve("ppa", &dsi, &why) == PIXEL_FIX_STRETCH && why && !strcmp(why, "chip"), "... on an rgb panel too");
    dsi.bus = "spi";
    CHECK(pixel_fix_resolve("ppa", &dsi, &why) == PIXEL_FIX_OFF && why && !strcmp(why, "bus"), "... but a command bus is bus");
    dsi.bus = "dsi";
    dsi.pixel_aspect = 1000;
    CHECK(pixel_fix_resolve("ppa", &dsi, &why) == PIXEL_FIX_OFF && why && !strcmp(why, "aspect"), "... and a square panel aspect");
}
#endif

/* @req HW-70. What each rotation path keeps of the lines LVGL was asked to draw, at 0, 90, 180 and 270. */
static void corrections_follow_the_path(void)
{
    static const struct {
        const char *name;
        bool cpu, ppa;
        bool rows[4], columns[4];
    } PATHS[] = {
        {"controller", false, false, {true, false, true, false}, {true, false, true, false}},
        {"cpu", true, false, {true, true, true, true}, {true, false, false, false}},
        {"ppa", true, true, {true, true, true, true}, {true, true, true, true}},
    };
    for (size_t path = 0; path < sizeof PATHS / sizeof PATHS[0]; path++) {
        for (int turn = 0; turn < 4; turn++) {
            pixel_fix_frame_t frame = {.degrees = turn * 90, .glass_width = 1024, .glass_height = 600, .rows_drawn = 573,
                                       .columns_drawn = 1073, .cpu_turn = PATHS[path].cpu, .copy_turn = PATHS[path].ppa};
            pixel_fix_keep_corrections(&frame);
            CHECK((frame.rows_drawn != 0) == PATHS[path].rows[turn] && (frame.columns_drawn != 0) == PATHS[path].columns[turn],
                  "%s at %d keeps rows %d columns %d", PATHS[path].name, turn * 90, frame.rows_drawn, frame.columns_drawn);
            CHECK(!PATHS[path].ppa || pixel_fix_lines_are_columns(&frame) == (turn % 2 == 1),
                  "ppa at %d: a stretched line is a column exactly at quarter turns", turn * 90);
        }
    }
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
    four_turns_stretched();
    disc_at_every_turn();
    corrections_follow_the_path();
#if PIXEL_FIX_PPA_CHIP
    ppa_resolved();
    four_turns_squeezed();
    squeezed_disc();
#else
    chip_without_ppa();
#endif
    printf("%s\n", failures ? "FAILED" : "PASS test_row_stretch");
    return failures != 0;
}
