/* @req HW-95. Which pixel-aspect correction a panel runs, from what the line asked for and what the panel is.
 * Pure and IDF-free; the hardware `ppa` mode plugs in at pixel_fix_resolve() and the flush. */
#pragma once

#include <stdbool.h>

typedef enum { PIXEL_FIX_OFF, PIXEL_FIX_STRETCH } pixel_fix_mode_t;

/* The `pxby` words the setup line takes: "" and "auto" are the same. */
bool pixel_fix_word_valid(const char *word);

/* Steady facts of the panel: its bus ("rgb", "dsi", ...), `pxa`, and whether LVGL renders into partial buffers. */
typedef struct {
    const char *bus;
    int pixel_aspect;
    bool partial_buffers;
} pixel_fix_panel_t;

/* The mode `requested` comes to on `panel`. *why is NULL when it is what was asked for (or a square panel left
 * alone), else the reason it is not: "bus", "buffers" or "aspect". A quarter turn is the flush's to refuse. */
pixel_fix_mode_t pixel_fix_resolve(const char *requested, const pixel_fix_panel_t *panel, const char **why);

const char *pixel_fix_name(pixel_fix_mode_t mode);
