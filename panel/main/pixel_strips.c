/* @req HW-95. The strip arithmetic behind the PPA's pixel-aspect squeeze; pixel_strips.h says what it is for. */
#include "pixel_strips.h"

#include <stdint.h>

int pixel_strips_logical_width(int physical, int pixel_aspect)
{
    return (int) (((int64_t) physical * pixel_aspect + 500) / 1000);
}

int pixel_strips_start(int strip, int logical, int physical)
{
    int64_t first = (int64_t) strip * PIXEL_STRIP_COLUMNS;
    if (first >= logical) {
        return physical;
    }
    return (int) ((first * physical * 2 + logical) / (2 * (int64_t) logical));   /* rounded to the nearest */
}

int pixel_strips_sixteenths(int in, int out)
{
    if (in <= 0 || out <= 0) {
        return 0;
    }
    int sixteenths = (out * 16 + in - 1) / in;
    return in * sixteenths / 16 == out ? sixteenths : 0;
}

bool pixel_strips_fit(int logical, int physical)
{
    if (logical <= 0 || physical <= 0) {
        return false;
    }
    for (int strip = 0; strip * PIXEL_STRIP_COLUMNS < logical; strip++) {
        int left = logical - strip * PIXEL_STRIP_COLUMNS;
        int in = left < PIXEL_STRIP_COLUMNS ? left : PIXEL_STRIP_COLUMNS;
        int out = pixel_strips_start(strip + 1, logical, physical) - pixel_strips_start(strip, logical, physical);
        if (!pixel_strips_sixteenths(in, out)) {
            return false;
        }
    }
    return true;
}

int pixel_strips_touch_column(int x, int logical, int physical)
{
    int column = (int) (((int64_t) (2 * x + 1) * logical) / (2 * (int64_t) physical));
    return column < 0 ? 0 : column >= logical ? logical - 1 : column;
}
