#pragma once
/*
 * A debug overlay: a small chart of LVGL's own measured FPS, scrolling a
 * recent window. Off by default; see fps_overlay.c for how the tap into
 * LVGL's own lv_sysmon measurement works and what "off" still costs.
 * @req UI-33
 *
 * A settings-sheet row (ui_settings.c) flips it and stores the choice in
 * the same "prefs" NVS namespace panel_pref_nav_store() et al. use
 * (panel_pref_fps_load()/_store(), panel.h); this file knows nothing about
 * NVS, the same separation navbar.c keeps from panel_pref_nav_load().
 */
#include <stdbool.h>

/* First call, on either value: hides+pauses whatever lv_sysmon already
 * started on its own (fps_overlay.c's header comment says why that is
 * needed even to turn it off). The chart itself is built lazily, on the
 * first genuine `on`. After that, shows or hides the chart and resumes or
 * pauses lv_sysmon's periodic measurement to match `on`. Safe to call
 * again with the same value. Requires a default LVGL display to already
 * exist. */
void fps_overlay_set_enabled(bool on);

bool fps_overlay_enabled(void);
