#pragma once
/*
 * A lumilang host test on the records build (LUMILANG_RECORDS=1) over the real host LVGL, the build every board runs once
 * the object path is gone: lumilang_cc.run(records=True) links it. A test asks what the document reports or reads, never
 * a record's layout in memory, which the deletion reshapes. Include it once, from exactly one .c file. @req UI-157
 */
#include <stdint.h>

#include "esp_err.h"
#include "lumilang.h"
#include "lumilang_debug.h"
#include "lumilang_dump.h"
#include "lumilang_test_check.h"

/* A fresh display of `width` x `height`, LVGL started on the first call; a test's every boot. */
void rig_boot(int32_t width, int32_t height);
/* From the next rig_boot() on, a display that draws only what was marked (LVGL's DIRECT mode) over the same whole-frame
 * buffer, so each marked area is seen; the default display draws whole frames and marks the screen for any change. */
void rig_direct(bool on);
/* The areas the display has been told to redraw since rig_inv_reset(), on a DIRECT display: how many, and the
 * `index`th of the first RIG_INV_KEPT as x1, y1, x2, y2 (false past them). */
#define RIG_INV_KEPT 32   /* the length of LVGL's own list */
void rig_inv_reset(void);
int rig_inv_areas(void);
bool rig_inv_area(int index, int32_t corners[4]);
/* The clock at `ms` (never back), LVGL's timers run up to it in 5 ms steps, then a frame drawn. */
void rig_run(uint32_t ms);
/* LVGL's timers run as a pump that sleeps until their next deadline runs them, the clock jumping there, up to `ms`; the
 * passes it took. */
int rig_pump(uint32_t ms);
/* Frames begun on this display since its boot; the period its refresh runs at; hidden as the Android panel hides it
 * (its refresh period out of reach), or shown again with a frame due at once. */
int rig_frames(void);
uint32_t rig_refresh_period(void);
void rig_hide(bool hidden);
/* From now on each frame takes `ms` more to draw on the test clock (0: no longer). */
void rig_slow_draws(uint32_t ms);
/* The clock's present tick. */
uint32_t rig_now(void);
/* The shown record the document calls `id` as its dump row, the screen's then the top layer's; false: none shown. */
bool rig_record(const char *id, lumilang_dump_record_t *row);
/* The screen's `index`th dump row, hidden ones too, in the dump's order (the root first); false: past the last. */
bool rig_row(int index, lumilang_dump_record_t *row);
/* That record's text as drawn; "(none)" when none is shown or it has no text. */
const char *rig_text(const char *id);
/* That record's width in px; -1 when none is shown. */
int32_t rig_width(const char *id);
/* How far that record sits from centred in its parent, as a centre alignment's offset: what `at` places; false: none
 * shown. */
bool rig_offset(const char *id, int32_t *x, int32_t *y);
/* The document and its trees dropped, the way an update clears the glass (lumilang_unload() then lumilang_resume()). */
void rig_screen_replace(void);
/* How often the display has been asked to redraw, an area marked by LVGL or by the records, since the last frame
 * drew. */
int rig_invalidated(void);
/* `doc_json` loaded in the layer RIG_SHEET, named on the first load (refused when the test named its own layers). */
#define RIG_SHEET "rig_sheet"
lumilang_err_t rig_sheet_load(const char *doc_json, const char *state_json, lumilang_report_t *report);
/* How many record rows the top layer's plane (`top`) or the screen's shows (0: none). */
int rig_rows_in(bool top);
/* As rig_record(), among the records `pane` draws; a NULL pane is the screen's then the top layer's. */
bool rig_record_in(void *pane, const char *id, lumilang_dump_record_t *row);
/* The top layer's object, under which the tree dump gives the host's layers (lumilang_layers_name()), as a pane. */
void *rig_overlay(void);
/* The screen's tree up, as an address to compare (NULL: the ground); the ground's words; whether layers are refused. */
const void *rig_screen(void);
const char *rig_shown(void);
bool rig_layers_refused(void);
/* The screen up watched from now on: whether a new one has replaced it and freed it since. */
void rig_watch_screen(void);
bool rig_watched_gone(void);
/* Bytes LVGL's pool and the C heap hold: a records document lives in the heap, its screen in the pool. */
uint32_t rig_memory_used(void);
/* Blocks LVGL's pool holds: exact, where its bytes also carry the slack of a block too small to split. */
uint32_t rig_pool_blocks(void);
/* The finger at (`x`, `y`), down or lifted, at tick `ms`: the clock runs there, then the touch is read once; the panel
 * is read at no other time. */
void rig_finger(int32_t x, int32_t y, bool down, uint32_t ms);
/* The finger at (`x`, `y`) of the shown record `id`, down or lifted, at tick `ms`, as rig_finger(); then a frame. */
void rig_finger_on(const char *id, bool down, int32_t x, int32_t y, uint32_t ms);
/* The press taken from the document, as a hold takes it (lv_indev_wait_release()): no move reaches it, and the lift is
 * its PRESS_LOST. */
void rig_press_taken(void);
/* The centre of the keyboard's key called `name` (its dump id without "sys_kb."); false: no keyboard up or no such key. */
bool rig_key(const char *name, int32_t *x, int32_t *y);

/* The width in px of the keyboard's key `index` on its sheet; 0 none. */
int32_t rig_key_width(int index);
/* A tap at (`x`, `y`): down, lifted 50 ms later, then a frame. */
void rig_tap(int32_t x, int32_t y);
/* Every shown label's text, one after another: what the glass reads (a box's row repeats its first text, and a
 * button's caption is a label row of its own). */
const char *rig_all_text(void);

/* Keypad focus started once (lumilang_focus_start()), after the first boot and before the load it should focus; keys then
 * go through lumilang_focus_key(). */
void rig_keypad(void);

/* From now on a sweep moves only by rig_sweep_to(): through rig_run() no time passes for a running sweep. */
void rig_sweeps_by_hand(void);
/* How many sweeps (finite animations) run; the `index`th one's end value in start order (a fling's length in ms); its
 * frame at `value` handed to it as LVGL's timer hands one, then a frame drawn. */
int rig_sweeps(void);
int32_t rig_sweep_end(int index);
void rig_sweep_to(int index, int32_t value);
/* The value a bar on `min`..`max` shows, read off its drawn fill (the theme's accent along its middle row, a whole
 * number of pixels, SPEC "Range and reading") to the nearest whole number; -1 when it is not shown. */
int32_t rig_bar(const char *id, int32_t min, int32_t max);
/* The colour (RGB565) the last frame drew at (`x`, `y`) of the display; 0 off the display. */
uint16_t rig_pixel(int32_t x, int32_t y);
/* lumilang.c's own count of screens built (LUMILANG_TEST_COUNTERS): a patch leaves it where it was. */
int lumilang_builds_debug(void);
const void *lumilang_screen_debug(void);
int lumilang_trees_debug(void);

/* The world every test boots: 480 x 320 at 150 dpi, a rectangle with no insets, scale 1. */
static inline void world(void)
{
    rig_boot(480, 320);
    lumilang_set_dpi(150);
    lumilang_set_shape("rect");
    lumilang_set_scale(1.0f);
    lumilang_set_safe_inset(0);
    lumilang_set_bar_inset(0);
}

/* `doc` loaded with `state`, not drawn yet; a refusal breaks the fixture, as lumilang_test_util.h's render() does. */
static inline void rig_put(const char *doc, const char *state, lumilang_report_t *report)
{
    if (lumilang_load(doc, state, report) != ESP_OK)
        broke("lumilang_load() refused a document this check depends on - doc \"%.60s%s\", state \"%s\". Nothing below this "
              "line means anything.", doc, strlen(doc) > 60 ? "..." : "", state ? state : "(none)");
}

/* ...and drawn once. */
static inline void rig_load(const char *doc, const char *state, lumilang_report_t *report)
{
    rig_put(doc, state, report);
    rig_run(rig_now() + 5);
}

#if PANEL_PYTHON
/* A Python app opened as main.c opens one: `script` started beside its document, before the first frame. Answers as
 * lumilang_python_script(). @req PLG-130 */
static inline bool rig_open_app(const char *doc, const char *state, const char *script, lumilang_report_t *report)
{
    rig_put(doc, state, report);
    bool started = lumilang_python_script(script, strlen(script));
    rig_run(rig_now() + 5);
    return started;
}
#endif
