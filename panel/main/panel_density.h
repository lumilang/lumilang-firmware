/* @req HW-95. A board's two densities from its diagonal and its pixel aspect; pure, so test_gesture.c holds it. */
#pragma once

#include <math.h>
#include <stdbool.h>

/* `pxa`, a pixel's width over its height times 1000: past 4:3 either way it is a measurement gone wrong. */
#define PANEL_ASPECT_MIN 750
#define PANEL_ASPECT_MAX 1333

static inline bool panel_aspect_plausible(int pixel_aspect)
{
    return pixel_aspect >= PANEL_ASPECT_MIN && pixel_aspect <= PANEL_ASPECT_MAX;
}

/* Pixels per inch across and down for `width` x `height` pixels over `diagonal_millimetres`, each pixel
 * `pixel_aspect` / 1000 as wide as tall; false, both untouched, without a size or a plausible aspect. */
static inline bool panel_density_axes(int width, int height, double diagonal_millimetres, int pixel_aspect,
                                      double *dpi_x, double *dpi_y)
{
    if (width <= 0 || height <= 0 || diagonal_millimetres <= 0 || !panel_aspect_plausible(pixel_aspect)) {
        return false;
    }
    double aspect = pixel_aspect / 1000.0;
    *dpi_y = 25.4 * hypot(width * aspect, height) / diagonal_millimetres;
    *dpi_x = *dpi_y / aspect;
    return true;
}
