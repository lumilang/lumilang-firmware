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
 * hp_tick() advances the harness clock by one LVGL refresh period and runs
 * the plugin's tick(), which is the UI task and nothing else.
 *
 * It deliberately does *not* let the plugin's worker tasks run. The first
 * version did, and it made every fetch instantaneous relative to the UI: the
 * panel went from "idle" to "here is the answer" in one frame and the whole
 * in-flight state - the second and a half a real TLS handshake takes, and
 * every note the plugin shows during it - was unreachable from a test. A
 * separate hp_pump() is what moves the workers, so a test decides how long
 * the world takes to answer. */
void hp_emit(const char *verb);
void hp_tick(void);

/* --------------------------------------------------------------- time, tasks

   The two things a plugin cannot be tested without and the host does not have.

   Time does not pass unless a test says so. A plugin that waits four seconds
   for a store is not a plugin that makes a test take four seconds; it is a
   plugin whose test writes hp_advance_ms(4000) and asserts what happened. And
   a timestamp a test cannot predict is a timestamp no test ever asserts on,
   which is how a whole class of output stops being checked. */
void hp_advance_ms(int ms);
int64_t hp_now_ms(void);

/* Give every task the plugin started a turn, until each blocks in vTaskDelay()
 * or ends. Returns how many ran. A test uses this to stand exactly where the
 * panel does: after start_fetch() and before the answer. */
int  hp_pump(void);

/* Pump, advancing time, until nothing is left to run - or until `max_ms` of
 * harness time has passed, which is a failure a test should assert on rather
 * than a hang. Returns the milliseconds it took, or -1 if it gave up. */
int  hp_settle(int max_ms);

/* How many tasks exist and have not finished. Zero after a settle is a plugin
 * that cleans up after itself. */
int  hp_tasks_pending(void);

/* What this run has spent on task stacks: how many tasks were created and the
 * total stack they asked for. @req PLG-31
 *
 * The same numbers host_tasks.c prints as @@STACKS at exit, reachable from a
 * test so that "a composed set of four apps creates one task, not four" is an
 * assertion with a number in it rather than a line somebody reads. Requested,
 * not high-water: a high-water mark needs a painted stack and the target's
 * frame sizes, and neither exists here. Requested is what a device allocates
 * and what PLG-15's budget is spent in. */
int      hp_tasks_created(void);
uint64_t hp_task_stack_bytes(void);

/* Refuse the next `n` attempts to start a task. A device that has no room for
 * another one is a real event - plugin-manager has a branch for it - and this
 * is the only way to reach that branch without exhausting the host's memory. */
void hp_refuse_next_task(int n);

/* ---------------------------------------------------- what the plugin drew */

/* The document the active plugin last put on screen (its view()), and the
 * state JSON it last supplied through plug_refresh(). state may be NULL: the
 * first render of an app carries no state, which is the case the calculator's
 * tick() exists to fix and therefore a case worth being able to see. */
const char *hp_doc(void);
const char *hp_state(void);
/* Whether the panel's parser takes that state: refused there, a screen keeps what it showed before. @req SEC-30 */
bool hp_state_parses(void);   // namecheck: ok hp_ prefixes every name of this harness
const char *hp_active_id(void);

/* How many times the plugin asked for the screen. A plugin that redraws on
 * every keystroke and a plugin that redraws once are different plugins, and
 * on a panel that difference is visible. */
int  hp_render_count(void);
void hp_render_reset(void);
/* The next render reports the renderer refused the view. @req PLG-94 */
void hp_refuse_next_render(void);
/* Something else took the glass: the renderer no longer holds the active
 * app's document, as when another screen replaced it. @req CAP-5 */
void hp_glass_lost(void);

/* ms since a person last touched the panel, as plug_front() reads it (default:
 * long ago). 0 is a sheet or modal up. */
void hp_set_quiet_ms(uint32_t ms);
/* How many documents were begun as a view (plug_view_read_begin()), whose braces are expressions, since boot. @req UI-183 */
unsigned hp_view_reads(void);   // namecheck: ok hp_ prefixes every name of this harness
/* PRO-7: what the core's stamp rule would answer, scripted. `admit` is asked the text of each received state or
 * patch (NULL admits all); `emit_stamp` is the counter an emit reporting a key carries (0: none, origin 'p'). */
void hp_stamp_script(bool (*admit)(const char *json), unsigned emit_stamp);

/* A value out of the last state document, for tests that want the number
 * rather than the JSON around it. Returns NULL if the key is absent.
 * Deliberately a string: LumiLang state is strings on the wire and a test that
 * asserts on "42" is asserting on what the renderer will actually bind. */
const char *hp_state_str(const char *key);
/* The parsed-tree bytes the core's parser makes of `json`; 0 when it does not parse. Host builds only. */
size_t hp_tree_bytes(const char *json);   // namecheck: ok hp_ prefixes every name of this harness

/* ------------------------------------------------------------- assertions */

void hp_check(bool cond, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void hp_eq_str(const char *got, const char *want, const char *what);
void hp_eq_int(long got, long want, const char *what);

/* A test that cannot run here: counted as skipped, never a pass (#490). Return after. */
void hp_skip(const char *why);

/* Forget the running tally. A host test is one process and one suite, so
 * nothing there needs this; the on-device conformance run puts two suites
 * through the same image and wants each one's own numbers. */
void hp_tally_reset(void);

/* Print the tally and return the process exit code. */
int  hp_done(const char *suite);

/* Everything printed (stdout and stderr) between the two, as one malloc'd
 * string the caller frees: how a test proves a secret is never printed. */
void  hp_capture(void);
char *hp_uncapture(void);

/* sha256 of `length` bytes, as the panel's bundle reader computes it: how a test writes a bundle without core headers. */
void hp_sha256(const void *bytes, size_t length, uint8_t digest[32]);
