/* @req HW-95. The stored pixel aspect `pxa`: a bound only, the density stays the one panel_dpi() derives. */
#pragma once

#include <stdbool.h>

/* `pxa`, a pixel's width over its height times 1000: past 4:3 either way it is a measurement gone wrong. */
#define PANEL_ASPECT_MIN 750
#define PANEL_ASPECT_MAX 1333

static inline bool panel_aspect_plausible(int pixel_aspect)
{
    return pixel_aspect >= PANEL_ASPECT_MIN && pixel_aspect <= PANEL_ASPECT_MAX;
}
