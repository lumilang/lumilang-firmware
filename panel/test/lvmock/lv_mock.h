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
 * makes the FIRST lumilang_load() of a run take the build-first ordering and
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

/* 94,832 is lv_mem_monitor().total_size on the 96 KB pool shipped since
 * #150 (panel/test/lvglcmp, @@POOL's boot-tagged total, real LVGL,
 * 2026-09-11). Centralized here (issue #498) instead of five hand-copied
 * literals. Derives lumilang_max_nodes() 246; CAP-1's own 247 is one higher,
 * sampled live on the real device rather than this host-tier snapshot -
 * both real, taken moments apart. @req CAP-1 */
#define LVMOCK_POOL_TOTAL 94832

/* Total pool, and what one widget is charged against it. Defaults are
 * LVMOCK_POOL_TOTAL and 256 - the second a round number, see the header
 * above. Resets used and max_used. */
void   lvmock_pool(size_t total, size_t per_widget);
/* lv_tick_get()'s answer from now on; 0 until set. @req UI-66 */
void   lvmock_tick(uint32_t ms);
/* One frame of every endless animation started and not deleted: what lv_anim's timer calls each refresh. @req UI-59 */
void   lvmock_anim_frame(void);
/* The finite animations running, in start order, and a frame of one: its exec callback called with `value`. */
int    lvmock_sweeps(void);
void   lvmock_sweeps_clear(void);
void   lvmock_sweep_to(int index, int32_t value);
int32_t lvmock_sweep_end(int index);   /* the value a sweep runs to: a fling's length in ms */
/* A pointer at (x, y) display px: what lv_indev_active() and lv_indev_get_point() answer, until lvmock_point_off(). */
void   lvmock_point(int32_t x, int32_t y);
void   lvmock_point_off(void);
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
 * lumilang_load() - the second one, on the restore, which is what puts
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
 *   "cell #4 1,0"     lv_obj_set_grid_cell, column then row
 *   "grid #2 rows 1"  lv_obj_set_grid_dsc_array, its row track count
 *
 * lvmock_find(s, from): the index of the first line equal to `s` at or after
 * `from`, or -1; an ordering assertion compares two of them.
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
/* Times lv_draw_sw_mask_cleanup() ran, ever. */
int lvmock_mask_cleanups(void);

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
int  lvmock_refr_nows(void);   /* lv_refr_now() calls so far: a forced redraw */

/* An arc's background sweep, its rotation and its mode, as the renderer left
 * them. Not derivable from the tree: `arc_from`/`arc_to` are a widget's own
 * state and the equal-angle spelling of a full circle is a rotation plus a
 * 0..360 sweep, which is exactly the translation a test has to see. */
int32_t lvmock_arc_from(const lv_obj_t *o);
int32_t lvmock_arc_to(const lv_obj_t *o);
int32_t lvmock_arc_rot(const lv_obj_t *o);
int32_t lvmock_arc_mode(const lv_obj_t *o);

/* @req UI-60 - an image's recolour, as the renderer left it. */
uint32_t lvmock_image_recolor(const lv_obj_t *o);

/* The class name of an object ("obj", "label", "button", "bar", "arc",
 * "slider", "switch", "image"), or NULL. */
const char *lvmock_class(const lv_obj_t *o);
/* @req UI-54 - bit 0 a DEFAULT-state transition was set on `o`, bit 1 a PRESSED one. */
unsigned lvmock_transitions(const lv_obj_t *o);

/* @req UI-29 - a `line` node draws itself directly (lumilang_build.inc's
 * line_draw_cb, LV_EVENT_DRAW_MAIN), so there is no widget-level getter the
 * way lvmock_arc_from() above is one: nothing fires a redraw here on its
 * own, and a test that wants to see what a line drew asks for it, the way
 * lvmock_add_pointer() asks for an input event. lvmock_fire_draw() invokes
 * every LV_EVENT_DRAW_MAIN handler on `o` and resets the record below;
 * lvmock_line_draws()/lvmock_line_draw(i) are what it drew, in call order. */
void lvmock_fire_draw(lv_obj_t *o);
int  lvmock_line_draws(void);
/* Reset by lvmock_fire_draw(). */
int  lvmock_rect_draws(void);
int  lvmock_triangle_draws(void);

/* Fires every LV_EVENT_SIZE_CHANGED handler registered on `o`, the "LVGL
 * noticed this object was resized" signal; lv_obj_update_layout() sends it
 * too, once per object whose size changed since it last did. */
void lvmock_fire_size_changed(lv_obj_t *o);
/* The handlers `o` registered for `code` itself (not LV_EVENT_ALL): a tap is lvmock_fire(o, LV_EVENT_CLICKED). */
void lvmock_fire(lv_obj_t *o, lv_event_code_t code);
/* The same with the event's parameter, as LVGL's scroll end carries the indev that threw it (lvmock_indev()). */
void lvmock_fire_with(lv_obj_t *object, lv_event_code_t code, void *parameter);
/* A pointer scrolling `o` is what lv_indev_active() and lv_indev_get_scroll_obj() answer; NULL: none (the default). */
void lvmock_drag_scroller(lv_obj_t *object);
lv_indev_t *lvmock_indev(void);
/* lv_async_call() queued rather than run, until lvmock_run_async(): as LVGL runs it on its next timer pass. */
void lvmock_defer_async(bool on);
void lvmock_run_async(void);
const lv_draw_line_dsc_t *lvmock_line_draw(int i);

/* @req UI-59 - lvmock_fire_draw() with the pass clipped to `clip`, as LVGL
 * draws one invalid area; lvmock_rect_draw(i) is the i-th rectangle it drew. */
void lvmock_fire_draw_clipped(lv_obj_t *o, const lv_area_t *clip);
const lv_area_t *lvmock_rect_draw(int i);
uint32_t lvmock_rect_bg(int i);   /* its background colour, 0xRRGGBB */
/* Every lv_obj_invalidate_area() since the last reset, and how many
 * lv_obj_invalidate() calls asked for a whole object. */
void lvmock_inv_reset(void);
int lvmock_inv_areas(void);
const lv_area_t *lvmock_inv_area(int i);
int lvmock_inv_wholes(void);

/* The serial an object was created with, which is what the trace names. */
int lvmock_serial(const lv_obj_t *o);
/* The offset lv_obj_align() last gave `o`; false if it never did. @req UI-51 */
bool lvmock_align_of(const lv_obj_t *o, int32_t *x, int32_t *y);

/* Concatenated text of every label in `root`'s subtree, in tree order,
 * separated by '\n'. The whole point of reason_screen() is that a technician
 * can read it, so that is what the test reads. Valid until the next call. */
const char *lvmock_all_text(lv_obj_t *root);
