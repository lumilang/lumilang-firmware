#pragma once
/* @req PLG-21
 *
 * What a host test may call.
 *
 * The runtime under a host test is the real one: panel/components/plug/plug.c
 * is compiled and linked here unchanged, and the set table comes out of the
 * same plugc generator the firmware build uses. So a test does not simulate
 * "the plugin was opened" - it opens it, through plug_open(), and the plugin's
 * init/view/event/stop/tick run in the order the device runs them.
 *
 * What is replaced is everything below the plugin: the capabilities (fakes,
 * in plugin/host/fakes/), the clock, the random source, and the renderer.
 * This header is the seam. Everything in it either drives the runtime or
 * reads back what the plugin produced.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "plug.h"

/* The harness clock, which hp_tick() moves on by one refresh period.
 * plugin/host/shim/esp_timer.h declares this too, for the host build that
 * defines it in host_shim.c. It is declared here as well so that
 * host_plug.c compiles unchanged against a real esp_timer.h - on a device
 * time advances by itself and the definition is empty.
 */
void host_clock_advance_us(int64_t us);

/* ------------------------------------------------------------- the runtime */

/* Register the recording renderer and start every plugin in the set, exactly
 * as main.c does at boot. Returns the number that failed init(). */
int  hp_boot(void);

/* Open an app by id, or the set's home app. NULL if this set has no such app,
 * which is a legitimate thing for a test to assert. */
const plug_entry_t *hp_open(const char *id);
const plug_entry_t *hp_home(void);

/* A LumiLang emit from the document on screen, and one pass of the UI loop.
 * hp_tick() advances the harness clock by one LVGL refresh period first, so a
 * plugin that polls a deadline sees time move. */
void hp_emit(const char *verb);
void hp_tick(void);

/* ---------------------------------------------------- what the plugin drew */

/* The document the active plugin last put on screen (its view()), and the
 * state JSON it last supplied through plug_refresh(). state may be NULL: the
 * first render of an app carries no state, which is the case the calculator's
 * tick() exists to fix and therefore a case worth being able to see. */
const char *hp_doc(void);
const char *hp_state(void);
const char *hp_active_id(void);

/* How many times the plugin asked for the screen. A plugin that redraws on
 * every keystroke and a plugin that redraws once are different plugins, and
 * on a panel that difference is visible. */
int  hp_render_count(void);
void hp_render_reset(void);

/* A value out of the last state document, for tests that want the number
 * rather than the JSON around it. Returns NULL if the key is absent.
 * Deliberately a string: LumiLang state is strings on the wire and a test that
 * asserts on "42" is asserting on what the renderer will actually bind. */
const char *hp_state_str(const char *key);

/* ------------------------------------------------------------- assertions */

void hp_check(bool cond, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void hp_eq_str(const char *got, const char *want, const char *what);
void hp_eq_int(long got, long want, const char *what);

/* Forget the running tally. A host test is one process and one suite, so
 * nothing there needs this; the on-device conformance run puts two suites
 * through the same image and wants each one's own numbers. */
void hp_tally_reset(void);

/* Print the tally and return the process exit code. */
int  hp_done(const char *suite);
