#pragma once
/*
 * The scale screens' numbers, one copy for both arms (UI-124): the arc-scale bench's dial (benchmarks/arc-scale/gen.py,
 * geometry() and scale41_native()/knurl_native()) on a 480x320 display. A dial is the document's `scale` node in the lumilang
 * arm and an lv_scale in the raw arm, the way the firmware drew it before the repeat-built scale replaced it. SCALE41 is
 * 41 ticks, every fifth a major with its number; KNURL121 is 121 one-pixel ticks round the whole circle, no numbers.
 */
#include <stdbool.h>
#include <stdint.h>

#define SCALE_SCREEN_WIDTH 480
#define SCALE_SCREEN_HEIGHT 320
#define KNURL_COLOR 0x716964   /* fg at 40 % over bg, pre-blended */

typedef struct {
    int diameter, centre_x, centre_y;       /* pixels; the centre is at `at` percent of the display */
    int at_x, at_y;                         /* that centre, in percent of the display */
    int ticks, major_every, min, max, from, to;
    int width, length;                      /* a tick's stroke and a major tick's length; a minor one is 3/5 of it */
    bool labels;
} scale_screen_dial_t;

/* Dial `index` of `count` (1 or 4, in a 2 x 2 grid), in the SCALE41 or the KNURL121 form. */
static inline scale_screen_dial_t scale_screen_dial(bool knurl, int count, int index)
{
    scale_screen_dial_t dial = { .diameter = count == 1 ? 300 : 140 };
    dial.at_x = count == 1 ? 50 : 25 + 50 * (index % 2);
    dial.at_y = count == 1 ? 50 : 25 + 50 * (index / 2);
    dial.centre_x = SCALE_SCREEN_WIDTH * dial.at_x / 100;
    dial.centre_y = SCALE_SCREEN_HEIGHT * dial.at_y / 100;
    int tick_width = (dial.diameter + 50) / 100 < 2 ? 2 : (dial.diameter + 50) / 100;
    int major_length = (dial.diameter * 6 + 50) / 100;
    int knurl_length = (dial.diameter * 2 + 50) / 100 < 4 ? 4 : (dial.diameter * 2 + 50) / 100;
    if (knurl) {
        dial.ticks = 121, dial.major_every = 1, dial.min = 0, dial.max = 120, dial.from = 270, dial.to = 270;
        dial.width = 1, dial.length = knurl_length, dial.labels = false;
    } else {
        dial.ticks = 41, dial.major_every = 5, dial.min = 0, dial.max = 80, dial.from = 135, dial.to = 45;
        dial.width = tick_width, dial.length = major_length, dial.labels = true;
    }
    return dial;
}
