/* A plugin's screen over whatever app is up, and the rows of what is on the glass, for plug.h's plug_over() and
 * plug_screen_rows(). LVGL task. @req PLG-198 */
#pragma once

#include <stdbool.h>

#include "plug.h"

/* The panel's own screen `name` in the layer of that name: loaded, patched once it is up, closed for a NULL state. */
bool screen_over(const char *name, const char *state_json);
/* One JSON object a line, hidden rows left out; false in an image without the tree dump. */
bool screen_rows(plug_sink_fn sink, void *context);
