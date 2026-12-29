/* @req SEC-63
 *
 * Who made a press: a person's finger or key, or a line that came over the control channel (TAP, DOWN, MOVE, UP, SWIPE).
 * A press counts as the channel's when any part of it was, so a finger laid on a stroke in flight does not make it one by hand.
 * The steps that delete a login, change the server or the network, or grant access are listed here, and the panel
 * completes them only for a press by hand. No LVGL and no ESP-IDF, so a host test drives it. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* One read of the pointer, once per read on the UI task: `down` the sample LVGL will see, `injected` whether the channel
 * wrote it (ctrl_stroke.c). */
void hand_press_note(bool down, bool injected);
/* A key of the board was pressed. */
void hand_key_note(void);
/* Whether the press or key behind the event now being dispatched was a person's. */
bool hand_press_by_hand(void);

/* Whether `verb` is a step that needs a person at the panel. */
bool hand_verb_needs_hand(const char *verb);
/* The one decision: false when `verb` needs a person and the press behind it came over the channel. A published image
 * always asks; the emulator's own taps count as a hand until `hand_gate_set(true)` (the bench verb HANDGATE). */
bool hand_verb_admitted(const char *verb);
void hand_gate_set(bool on);
bool hand_gate_on(void);
