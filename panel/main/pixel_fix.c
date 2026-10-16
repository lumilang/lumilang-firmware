/* @req HW-95. The pixel-aspect mode behind the setup line's `pxby`; pixel_fix.h says what it decides. */
#include "pixel_fix.h"

#include <string.h>

#include "row_stretch.h"

bool pixel_fix_word_valid(const char *word)
{
    return !strcmp(word, "") || !strcmp(word, "auto") || !strcmp(word, "off") || !strcmp(word, "stretch");
}

const char *pixel_fix_name(pixel_fix_mode_t mode)
{
    return mode == PIXEL_FIX_STRETCH ? "stretch" : "off";
}

pixel_fix_mode_t pixel_fix_resolve(const char *requested, const pixel_fix_panel_t *panel, const char **why)
{
    *why = NULL;
    if (!strcmp(requested, "off")) {
        return PIXEL_FIX_OFF;
    }
    bool explicit_stretch = !strcmp(requested, "stretch");
    if (panel->pixel_aspect < ROW_STRETCH_MIN_ASPECT) {
        *why = explicit_stretch ? "aspect" : NULL;
        return PIXEL_FIX_OFF;
    }
    /* A command bus sends 5-7 % more bytes over its limit and cannot fuse the copy into a memcpy. */
    if (strcmp(panel->bus, "rgb") && strcmp(panel->bus, "dsi")) {
        *why = "bus";
        return PIXEL_FIX_OFF;
    }
    if (!panel->partial_buffers) {
        *why = "buffers";
        return PIXEL_FIX_OFF;
    }
    return PIXEL_FIX_STRETCH;
}
