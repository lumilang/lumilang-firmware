/* @req SEC-63
 *
 * Who made a press: a person's finger or key, or a line that came over the control channel (TAP, DOWN, MOVE, UP, SWIPE).
 * A press counts as the channel's when any part of it was, so a finger laid on a stroke in flight does not make it one by hand.
 * The steps that delete a login, change the server or the network, or grant access are listed here, and the panel
 * completes them only for a press by hand. No LVGL and no ESP-IDF, so a host test drives it. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* How long after a press or key an event still counts as its: an event nothing pressed (a script's emit) finds none. */
#define HAND_PRESS_MS 1500

/* One read of the pointer, once per read on the UI task: `down` the sample LVGL will see, `injected` whether the channel
 * wrote it (ctrl_stroke.c), `now_ms` the tick. */
void hand_press_note(bool down, bool injected, uint32_t now_ms);
/* A board key was pressed. */
void hand_key_note(uint32_t now_ms);
/* Whether the last press or key was a person's and is down or ended not longer than HAND_PRESS_MS ago. */
bool hand_press_by_hand(uint32_t now_ms);

/* The app in front, as plug.h says it: its own list of hand-only verbs and whether the view up is its own. NULL: none. */
typedef struct {
    const char *const *verbs;   /* plug_api_t.hand_verbs: NULL-terminated, or NULL */
    const bool *own_view;       /* plug_api_t.own_view: true while the view is the plugin's own, or NULL */
} hand_app_t;

/* Whether `verb` is a step that needs a person at the panel. */
bool hand_verb_needs_hand(const char *verb, const hand_app_t *app);
/* `from` of an event an app's script emitted (lumilang_python.inc python_emit): a script is never a person's press, whatever
 * touched the screen a moment before. test_hand_verbs.py holds this name to the engine's. */
#define HAND_SCRIPT_FROM "script"

/* The one decision: false when `verb` needs a person and no press by hand stands behind it, and also when the document it came
 * from is not the panel's own: `local` (a document shipped with the host, as a sys. verb needs) or the front app's own view
 * for a verb that app lists. An app's, the server's or a store document that carries such a control is not. Every build asks, the
 * phone app's too; only a test build (PANEL_SIM, HAND_GATE_OFF) counts its taps as a hand until `hand_gate_set(true)` (the bench verb HANDGATE). */
bool hand_verb_admitted(const char *verb, const hand_app_t *app, bool local, const char *from, uint32_t now_ms);
/* `sys.channel` needs a hand while the row would open a question (the developer channel or leaving a pinned image), so a remote
 * party cannot leave one standing for a single press; the row's other effect, Production, stays open (OTA-18). ui_settings.c. */
void hand_channel_asks(bool (*asks)(void));
void hand_gate_set(bool on);
bool hand_gate_on(void);
