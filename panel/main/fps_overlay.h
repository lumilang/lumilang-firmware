#pragma once
/* A debug overlay: a small chart of the panel's own FPS (fps_overlay.c), off by default. ui_settings.c's row flips it
 * and stores the choice in the "prefs" NVS namespace (panel_pref_fps_load()/_store(), panel.h); this file knows no NVS.
 * @req UI-33 */
#include <stdbool.h>

/* Builds the chart and starts counting refreshes, or deletes both; the default display must exist. Idempotent. */
void fps_overlay_set_enabled(bool on);

bool fps_overlay_enabled(void);
