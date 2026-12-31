#pragma once
/*
 * System gestures, wired to a real panel.
 *
 * @req UI-3
 *
 * gesture.c decides; this file is everything that decides nothing. It gets
 * points from the pointer, gives them to the recogniser, draws what is
 * happening, and calls the runtime when a gesture commits.
 *
 * Why this is core and not a plugin
 * ---------------------------------
 * Because "always works" is either structural or it is a promise, and a
 * promise is what this would be if it lived in a plugin. A plugin exists only
 * in the sets that compose it, so a set without it would have no way back and
 * no way home; a plugin can fail its init() and be dropped from the running
 * set, which plug.c will do loudly and correctly and which would take the
 * user's only escape with it. Compiled in, there is nothing to compose, fail,
 * or unregister.
 *
 * Three properties make the guarantee hold, and all three were checked against
 * LVGL 9.4 rather than assumed:
 *
 *  1. Recognition happens **before routing**. The recogniser is a LumiLang
 *     pointer filter (lumilang_input_filter()): LumiLang runs it on every sample the
 *     port's read hands to lumilang_input(), before it dispatches the press, so
 *     no record can capture a stroke out from under this.
 *  2. The overlay lives on **lv_layer_top()**, which belongs to the display
 *     and not to a screen — lv_screen_load() swaps disp->act_scr and does not
 *     touch disp->layer_top — so an app repainting cannot remove it.
 *     net_console.c reached this conclusion first.
 *  3. The handler is **compiled in**, not registered. There is no table to be
 *     absent from.
 *
 * And when a gesture is claimed, the pointer is taken from the app with
 * lumilang_input_cancel(): the pressed records get LV_EVENT_PRESS_LOST rather
 * than a click, every further pressed sample is dropped until the finger
 * lifts, and the app sees what actually happened — the touch was taken away —
 * rather than a phantom tap.
 */
#include "sdkconfig.h"
#include <stdbool.h>

#include "lvgl.h"

#include "gesture.h"

/* Start recognising on this pointer. Geometry and density are the panel's own,
 * the same numbers lumilang_set_dpi() is given, because a gesture threshold in
 * millimetres is worth no more than the density it is converted with. */
void panel_gesture_start(int w, int h, int dpi, bool round);

/* Called once per pass of the UI loop, on the LVGL task. Draws the overlay
 * and performs whatever committed.
 *
 * Acting here rather than in the filter is deliberate: the filter runs inside
 * lumilang_input(), part-way through LumiLang's dispatch of the sample, and loading
 * a screen from there would free records that the call stack above is still
 * holding. The filter decides; this acts. */
void panel_gesture_service(void);

/* The pill over whatever is on the glass, for `ms`; its layer is up since the first gesture, so it needs next to no memory.
 * A press ends PANEL_SAY_OPENING, and with it what waits. LVGL task. @req DEV-72 */
/* 0 in the ESP32-P4's image, whose every board has PSRAM: nothing waits for memory there. @req DEV-72 */
#if CONFIG_IDF_TARGET_ESP32P4
#define PANEL_WAITS_FOR_ROOM 0
#else
#define PANEL_WAITS_FOR_ROOM 1
#endif

typedef enum { PANEL_SAY_NOTHING, PANEL_SAY_HOME, PANEL_SAY_OPENING, PANEL_SAY_NO_ROOM } panel_say_t;
void panel_gesture_say(panel_say_t what, uint32_t ms);
panel_say_t panel_gesture_saying(void);
void panel_gesture_ready(void);   /* loads the pill's document if it was refused: called while there is room for it */

/* Off while a screen the core owns is up — the Wi-Fi provisioning screen and
 * the server join. Those are not a plugin's screen to go back from, and
 * `home` on a board that has not been provisioned yet has nowhere to go. */
void panel_gesture_enable(bool on);

/* A system verb from the navigation bar (navbar.h): sys.back, sys.home or
 * sys.settings. Queued as the matching gesture's action and acted on in the
 * next service pass. Returns false for any other verb. */
bool panel_gesture_verb(const char *verb);

/* The strip width in device pixels: what a document has to stay out of, and
 * what lumilang.c insets every root by. Zero before panel_gesture_start(). */
int panel_gesture_inset(void);

/* ---------------------------------------------------------- the display timeout
 *
 * @req UI-13
 *
 * Three states - active, dim, off - and the rule that the touch which ends
 * `off` is consumed entirely. gesture.h argues both and holds the machine;
 * this is where it meets a panel.
 *
 * It lives behind the same wrapper as the gestures because it is the same
 * chokepoint: the input filter panel_gesture_start() installs is the one
 * place every touch passes through before any widget is offered it, so
 * "waking presses nothing" lands once and cannot be forgotten by a plugin, a
 * screen or the navigation bar. It sits *above* the recogniser rather than
 * inside it - a consumed stroke is never fed to gest_feed() at all, so the
 * edge and back detectors are never left holding half of one.
 */

/* Started from app_main() beside the density, because it decides nothing that
 * needs a screen. `dim_ms` and `off_ms` are 0 for never; `darkens` is what
 * the board says "off" costs it - true when the glass goes dark, false when
 * the image simply stops being updated (panel_darkens()). */
void panel_idle_start(uint32_t dim_ms, uint32_t off_ms, bool darkens);

/* What the panel is doing right now. Read by the harness
 * (plugin/host/os/host_scenario.c), so a scenario can assert a timeout it
 * never has to sit and wait for. */
panel_present_t panel_present(void);

/* One transport asks to be called, on the UI task, when the presence state changes (NULL stops it). @req DEV-18 */
void presence_watcher_set(void (*watcher)(void));
/* Runs that watcher now: the backlight level moved, and the transport publishes it. UI task. @req DEV-47 */
void panel_gesture_notify(void);

/* Whole seconds panel_present() has held, and the remote wake (wake_remote()): the control verb WAKE. @req UI-13 */
uint32_t panel_present_since_seconds(void);
bool panel_wake_remote(void);

/* @req UI-13. The server's DISPLAY verb, UI task: on (held `hold_s` seconds, 0 none; false when the board ignores a
 * remote wake), off now, and the timers in seconds (0 never, at most a day; a dim at or after off is dropped as at
 * boot), stored only when they change; false when the store failed. The state: timers and the hold's seconds left. */
#define PANEL_SCREEN_HOLD_MAX_S 1800u      /* a hold the server forgets to renew ends within half an hour */
#define PANEL_SCREEN_TIMEOUT_MAX_S 86400u  /* a day */
bool panel_screen_on(uint32_t hold_s);
void panel_screen_off(void);
bool panel_screen_timeouts(uint32_t dim_s, uint32_t off_s);
void panel_screen_state(uint32_t *dim_s, uint32_t *off_s, uint32_t *held_s);

/* Whether anything drawn now would reach the glass at all. False while the
 * panel is off, and the one timer in this tree that can take the glass by
 * itself asks before it does (ui_server.c) - otherwise "off means stop
 * updating" would be false on exactly the panel it was written for. */
bool panel_updating(void);

/* ms since a person last touched the panel; 0 while the settings sheet is up
 * or handed the screen on. plug_set_quiet()'s answer. @req PLG-94 */
uint32_t panel_quiet_ms(void);

/* A board key went down: wakes the panel like a touch; false when it was off, so the key does nothing. @req HW-33 */
bool panel_idle_key(void);

/* The motion sensor the UI task asks on every pass (wake_poll_motion()). @req DEV-44 */
void panel_motion_set(wake_motion_poll_t moved);
