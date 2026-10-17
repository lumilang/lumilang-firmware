#pragma once
/*
 * The system navigation bar: the OS's own way home, drawn once, on the top
 * layer, never by an app.
 *
 * Three modes, a device setting like a phone's gesture-or-buttons choice:
 *
 *   gesture   nothing drawn; the edge strips (panel_gesture.c) are the whole
 *             of navigation. The inset is zero.
 *   buttons   a bar across the bottom with back, home and settings - the same
 *             three the strips give. Documents are inset by its height so
 *             they lay out into the glass that is left.
 *   edge      one always-visible pill hugging the bottom edge. A tap goes
 *             home; a hold opens the full bar over the app for one choice or
 *             NAVBAR_EXPAND_MS, whichever comes first. No inset: it overlays,
 *             like the strips, and the tree dump reports its rectangle so a
 *             checker can see what it covers.
 *
 * The strips keep working in every mode. They are the fallback that always
 * exists, which is what lets the bar be a placeholder: if it is wrong, ugly
 * or absent, nobody is stranded.
 *
 * Depends on lumilang.h and LVGL only, so the host harness can draw it and
 * uicheck can grade app documents against it in every mode. What its verbs
 * *do* is the runtime's business (main.c routes `sys.` verbs), not this
 * file's.
 */
#include <stdbool.h>

typedef enum {
    NAV_GESTURE = 0,
    NAV_BUTTONS,
    NAV_EDGE,
} nav_mode_t;

/* The bar's targets are TOUCH.md's 7 mm floor; the bar is that plus a
 * half-millimetre of breathing room above and below, so a thumb on the home
 * key is not also on the last row of the app. The design agent sets the
 * look; this is the space it has. */
#define NAVBAR_TARGET_MM  7.0
#define NAVBAR_PAD_MM     0.5
#define NAVBAR_EDGE_W_MM 12.0
/* How long the full bar stays up in edge mode after a hold with no choice
 * made. Long enough to read three keys and pick one, short enough that a
 * bar left up by a brushed hold is gone before it is mistaken for part of
 * the app. A choice retracts it at once. */
#define NAVBAR_EXPAND_MS 4000

const char *navbar_mode_name(nav_mode_t m);
/* "gesture" | "buttons" | "edge"; anything else is NAV_GESTURE, and says so. */
nav_mode_t  navbar_mode_from(const char *name);

/* Put the panel in a mode: draws or removes the bar, tells lumilang the inset
 * and the mode. `round` refuses buttons - see navbar.c for why - and the
 * mode actually applied is returned. Safe to call again with the same mode;
 * call it after a display change. */
nav_mode_t  navbar_apply(nav_mode_t mode, bool round);
nav_mode_t  navbar_mode(void);

/* The bottom inset in device pixels for the current mode: the bar height in
 * buttons, 0 otherwise. */
int         navbar_inset_px(void);

/* Keep the bar above whatever else was just put on the top layer. */
void        navbar_raise(void);

/* "Keep holding for settings", centred on the top layer while shown (UI-116). */
void        navbar_hold_hint(bool on);

/* The bar's own verbs, from main.c's emit routing. `sys.nav.expand` opens the
 * transient bar in edge mode; any other `sys.` verb retracts it. Returns true
 * only for verbs this file consumed outright. */
bool        navbar_event(const char *verb);

/* The three verbs the bar emits. The runtime acts on them exactly as it acts
 * on the matching gesture. */
#define NAVBAR_V_BACK     "sys.back"
#define NAVBAR_V_HOME     "sys.home"
#define NAVBAR_V_SETTINGS "sys.settings"
#define NAVBAR_V_EXPAND   "sys.nav.expand"
