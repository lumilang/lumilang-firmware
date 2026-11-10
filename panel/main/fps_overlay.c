/* @req UI-33
 * Patched out on this branch: the FPS chart was LVGL's lv_chart, which leaves with the object system; the trace the
 * overlay strokes itself replaces it on main. The setting is kept so the settings row flips; nothing is drawn. */
#include "fps_overlay.h"

static bool s_on;

bool fps_overlay_enabled(void) { return s_on; }

void fps_overlay_set_enabled(bool on) { s_on = on; }
