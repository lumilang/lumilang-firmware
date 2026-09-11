#pragma once
/*
 * What a test may do to the fake LVGL, and what it may ask it afterwards.
 * @req CAP-1
 * @req DEV-9
 *
 * The shape is plugin/host/shim/freertos/task.h's: the faked API is declared
 * in the header the application includes (lvgl.h next to this one), and the
 * harness's own verbs live here under one prefix, so a reader can tell at a
 * glance which calls are the dependency and which are the test rig. As there,
 * some verbs exist only to make a real failure path reachable - `host_task_
 * refuse(n)` is the precedent for `lvmock_mem_refuse(n)` below.
 *
 * ---------------------------------------------------------------------------
 * The one thing to understand before writing an assertion against this file
 *
 * The pool here is an ACCOUNT, not an allocator. Widgets come from malloc and
 * malloc never refuses; what `lv_mem_monitor()` reports is a model - a stated
 * total, minus a stated cost for every widget alive, minus whatever a test has
 * asked to be held. That split is deliberate and it is what makes the mock
 * honest rather than circular:
 *
 *   - lumilang.c's *decisions* (budget_check, lumilang_max_nodes, lumilang_fit_nodes,
 *     the delete-first ordering) are functions of what lv_mem_monitor reports,
 *     and this file lets a test state that exactly. Those are testable here.
 *   - lumilang.c's *estimate* of what a document costs (node_bytes, cost_walk,
 *     cost_doc) is a claim about real LVGL's real bytes. Nothing here can
 *     confirm it, and lvmock_obj_bytes() is a round test number precisely so
 *     that nobody mistakes it for evidence. That claim is checked against the
 *     figures measured on real host-compiled LVGL in
 *     ~/research/lumilang-lvgl-efficiency.md and the tables quoted in the
 *     register (CAP-1), which is what test_lumilang_algo.c asserts against.
 *
 * A test that derived its expected byte counts from lvmock_obj_bytes() would
 * be proving that C is deterministic, which is the trap panel/test/
 * test_gesture.c's header already names.
 */
#include "lvgl.h"

/* ------------------------------------------------------------ the world --- */

/* Tear the world down and bring the display up the way LVGL does at boot: one
 * default screen, active, that lumilang.c did not build. That screen is what
 * makes the FIRST lumilang_render() of a run take the build-first ordering and
 * every one after it the delete-first ordering, which is the distinction
 * ~/research/lumilang-lvgl-efficiency.md section 2 measured and the one DEV-9
 * turns on. `w`/`h` are the display resolution lumilang.c reads back.
 *
 * The teardown DELETES rather than forgets, and that is load-bearing rather
 * than tidy. lumilang.c keeps the screen it built in a file static (`s_scr`) and
 * clears it from an LV_EVENT_DELETE handler; a boot that dropped the objects
 * silently would leave that static pointing at freed memory, and the next
 * render's `old == s_scr` test could come out true by allocator luck - a test
 * rig manufacturing the exact confusion DEV-9's two orderings turn on. So
 * every parentless object is deleted properly, events and all, and lumilang.c
 * gets told. */
void lvmock_boot(int32_t w, int32_t h);

/* The pointer device apply_scroll_threshold() and lumilang_touch_down() walk.
 * Without one, neither has anything to find, which is also a real state - a
 * panel whose touch controller did not come up. lvmock_scroll_limit() reads
 * back what lumilang.c set on device `i`, which is the only visible effect of
 * the millimetre drag threshold in UI-5. Both are cleared by lvmock_boot(). */
void lvmock_add_pointer(bool pressed);
int  lvmock_scroll_limit(int i);

/* ------------------------------------------------------------- the pool --- */

/* Total pool, and what one widget is charged against it. Defaults are 127,168
 * and 256 - the second a round number, see the header above. Resets used and
 * max_used.
 * 127,168 is lv_mem_monitor().total_size on an idle 128 KB-pool build
 * (~/research/lumilang-lvgl-efficiency.md section 1.0), and 128 KB is a size
 * this panel left behind: #150 cut CONFIG_LV_MEM_SIZE_KILOBYTES to 96, where
 * the same call reports 94,832 at boot. To re-take it: python3
 * panel/test/lvglcmp/build.py <dir> os, then <dir>/cmp.lumi.os --screen
 * value --n 1 --size 480x320, and read total on the @@POOL line tagged
 * boot (host tier, x86-64, real LVGL at the target's own CONFIG_LV_*
 * block, 2026-09-11).
 * Deliberately left at the older figure rather than re-based on it: this
 * default is what every POOL_TOTAL under panel/test/ carries, and moving it
 * moves the ceilings those suites assert, lumilang_max_nodes() 331 -> 246 -
 * which is a change to what the tests claim rather than a stale label.
 * CAP-1 states that transition as 332 -> 247, one higher at each end,
 * because it derives from real LVGL's own total_size at the moment it
 * sampled: lv_mem_monitor() sums live blocks, so the total moves with pool
 * state instead of sitting at the configured size. @req CAP-1 */
void   lvmock_pool(size_t total, size_t per_widget);
size_t lvmock_obj_bytes(void);

/* The high-water mark of used since the last lvmock_pool() or lvmock_reset_
 * peak(), which is the figure the double-tree finding is stated in: a redraw
 * that holds two trees peaks at both, one that deletes first peaks at one. */
size_t lvmock_pool_used(void);
size_t lvmock_pool_peak(void);
void   lvmock_reset_peak(void);

/* Report exactly `bytes` free from here on, whatever is really accounted;
 * lvmock_free_measured() hands the figure back to the account.
 *
 * This is the one verb the byte-level tests are built on, and it is why they
 * are black-box rather than a #include of lumilang.c. cost_doc() and node_bytes()
 * are file-static, so the estimate they arrive at is not callable - but
 * budget_check() admits a document exactly when `need + LUMILANG_POOL_RESERVE <=
 * free`, so bisecting `free` for the smallest value that admits a document
 * reads the estimate straight out of the decision, which is the number that
 * actually matters. test_lumilang_algo.c's need_of() is that bisection.
 *
 * It is also the only way to reach a refusal in the middle of one
 * lumilang_render() - the second one, on the restore, which is what puts
 * reason_screen() on the glass. */
void lvmock_free_report(size_t bytes);
void lvmock_free_measured(void);
/* How many times lv_mem_monitor() has been called since the last boot. */
int  lvmock_mem_calls(void);

/* ------------------------------------------------------------ the trace --- */

/* Every call worth ordering, in order, one line each:
 *
 *   "create obj#3"    a widget was made, with its class and its serial
 *   "delete #1"       lv_obj_delete on a live object (its subtree goes too)
 *   "clean #2"        lv_obj_clean
 *   "load #2"         lv_screen_load
 *   "layout #2"       lv_obj_update_layout
 *   "monitor"         lv_mem_monitor
 *
 * A test asserts on positions, not on the whole string: lvmock_find(s, from)
 * is the index of the first line equal to `s` at or after `from`, or -1, so
 * an ordering assertion reads as
 * `ok(lvmock_find("load #2", 0) < lvmock_find("delete #1", 0), ...)`.
 */
int         lvmock_find(const char *line, int from);
/* The first line STARTING with `prefix` at or after `from`, or -1. This is
 * what an ordering assertion should use for "the first widget of the new
 * tree": a serial written into the test would be a number that moves whenever
 * anything above it in the file creates one more object. */
int         lvmock_find_prefix(const char *prefix, int from);
void        lvmock_trace_reset(void);
/* Print the trace to stderr. For a failing ordering check, where "which came
 * first" is the whole question and a bare FAIL line does not answer it. */
void        lvmock_trace_dump(void);

/* ----------------------------------------------------------- the widgets -- */

/* How many objects are alive under `root`, `root` included. */
int lvmock_subtree(lv_obj_t *root);
/* Objects created since the last lvmock_trace_reset(), ever - alive or not. */
int lvmock_created(void);

/* ------------------------------------------------------ the style switch -- */

/* Is LVGL's global style-refresh switch on? lumilang.c turns it off for the
 * duration of a build and pays one refresh per object at the end
 * (~/research/lumilang-style-batch.md). Two things a test wants to know, and
 * neither is visible in a widget tree:
 *
 *   - it must be back ON when a render returns. Left off, every subsequent
 *     lv_obj_set_style_*() anywhere in the process - a plugin's, the nav
 *     bar's, LVGL's own - silently stops notifying, and nothing renders
 *     wrong until something needs a relayout.
 *   - the refreshes must actually have happened. A build that suppressed
 *     them and never refreshed would look identical in a tree dump.
 *
 * The count is refreshes DELIVERED: an lv_obj_refresh_style() made while the
 * switch was off is not one, exactly as in LVGL. Object creation contributes
 * one, as lv_obj_class_init_obj() does. */
bool lvmock_style_refresh_enabled(void);
int  lvmock_style_refreshes(void);
void lvmock_style_refreshes_reset(void);

/* An arc's background sweep, its rotation and its mode, as the renderer left
 * them. Not derivable from the tree: `arc_from`/`arc_to` are a widget's own
 * state and the equal-angle spelling of a full circle is a rotation plus a
 * 0..360 sweep, which is exactly the translation a test has to see. */
int32_t lvmock_arc_from(const lv_obj_t *o);
int32_t lvmock_arc_to(const lv_obj_t *o);
int32_t lvmock_arc_rot(const lv_obj_t *o);
int32_t lvmock_arc_mode(const lv_obj_t *o);

/* The class name of an object ("obj", "label", "button", "bar", "arc",
 * "slider", "switch"), or NULL. */
const char *lvmock_class(const lv_obj_t *o);

/* @req UI-29 - a `line` node draws itself directly (lumilang_build.inc's
 * line_draw_cb, LV_EVENT_DRAW_MAIN), so there is no widget-level getter the
 * way lvmock_arc_from() above is one: nothing fires a redraw here on its
 * own, and a test that wants to see what a line drew asks for it, the way
 * lvmock_add_pointer() asks for an input event. lvmock_fire_draw() invokes
 * every LV_EVENT_DRAW_MAIN handler on `o` and resets the record below;
 * lvmock_line_draws()/lvmock_line_draw(i) are what it drew, in call order. */
void lvmock_fire_draw(lv_obj_t *o);
int  lvmock_line_draws(void);
const lv_draw_line_dsc_t *lvmock_line_draw(int i);

/* The serial an object was created with, which is what the trace names. */
int lvmock_serial(const lv_obj_t *o);

/* Concatenated text of every label in `root`'s subtree, in tree order,
 * separated by '\n'. The whole point of reason_screen() is that a technician
 * can read it, so that is what the test reads. Valid until the next call. */
const char *lvmock_all_text(lv_obj_t *root);
