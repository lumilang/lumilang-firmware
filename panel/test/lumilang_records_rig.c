/* lumilang_records_rig.h over the real host LVGL. @req UI-157 */
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lvgl.h"
#include "core/lv_global.h"
#include "misc/lv_anim_private.h"
#include "misc/lv_timer_private.h"   /* the refresh timer's period */   /* the running list: a sweep's frames taken by hand */
#include "lumilang.h"
#include "lumilang_colors.h"
#include "lumilang_icons.h"
#include "lumilang_input.h"
#include "images/icons_compiled.h"
#include "lumilang_records_rig.h"

static uint32_t s_now = 1000;
static lv_display_t *s_display;
static uint8_t *s_pixels;
static bool s_by_hand, s_direct;
static int s_asked, s_marked;
static unsigned s_asked_from;   /* LumiLang's wakes counted when s_asked was last zeroed (lumilang_frames_asked_debug()) */
unsigned lumilang_frames_asked_debug(void);
static lv_area_t s_marks[RIG_INV_KEPT];

static uint32_t s_slow;

static uint32_t clock_read(void) { return s_now; }

static void redraw_asked(lv_event_t *event)
{
    (void) event;
    s_asked++;
}

static void area_marked(lv_event_t *event)
{
    if (s_marked < RIG_INV_KEPT) s_marks[s_marked] = *(const lv_area_t *) lv_event_get_param(event);
    s_marked++;
}

static int s_frames;
static uint32_t s_shown_period;

static void slow_draw(lv_event_t *event)
{
    (void) event;
    s_frames++;
    s_now += s_slow;
}

int rig_frames(void) { return s_frames; }

uint32_t rig_refresh_period(void) { return lv_display_get_refr_timer(s_display)->period; }

void rig_hide(bool hidden)
{
    lv_timer_t *refresh = lv_display_get_refr_timer(s_display);
    if (hidden) s_shown_period = refresh->period;
    lv_timer_set_period(refresh, hidden ? UINT32_MAX / 2 : s_shown_period);
    if (!hidden) lv_timer_ready(refresh);
}

void rig_slow_draws(uint32_t ms) { s_slow = ms; }

void rig_direct(bool on) { s_direct = on; }

void rig_inv_reset(void) { s_marked = 0; }

int rig_inv_areas(void) { return s_marked; }

bool rig_inv_area(int index, int32_t corners[4])
{
    if (index < 0 || index >= s_marked || index >= RIG_INV_KEPT) return false;
    const lv_area_t *area = &s_marks[index];
    corners[0] = area->x1, corners[1] = area->y1, corners[2] = area->x2, corners[3] = area->y2;
    return true;
}

static void flush(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    (void) area;
    (void) pixels;
    lv_display_flush_ready(display);
}

void rig_boot(int32_t width, int32_t height)
{
    if (!lv_is_initialized()) {
        lv_init();
        lv_tick_set_cb(clock_read);
        setvbuf(stdout, NULL, _IONBF, 0);   /* else its buffer is malloc'd at the first print, inside a memory read */
    }
    if (s_display) lv_display_delete(s_display);
    s_frames = 0;
    free(s_pixels);
    uint32_t bytes = (uint32_t) width * (uint32_t) height * 2u;
    s_pixels = malloc(bytes);
    s_display = lv_display_create(width, height);
    lv_display_set_color_format(s_display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_flush_cb(s_display, flush);
    lv_display_set_buffers(s_display, s_pixels, NULL, bytes, s_direct ? LV_DISPLAY_RENDER_MODE_DIRECT : LV_DISPLAY_RENDER_MODE_FULL);
    lv_display_set_default(s_display);
    lv_display_add_event_cb(s_display, slow_draw, LV_EVENT_REFR_START, NULL);
    lv_display_add_event_cb(s_display, redraw_asked, LV_EVENT_REFR_REQUEST, NULL);
    lv_display_add_event_cb(s_display, area_marked, LV_EVENT_INVALIDATE_AREA, NULL);
    lumilang_icons_set(&icons_compiled);
    rig_run(s_now + 5);   /* the old screen's delayed work (the keyboard's close) lands before the next document */
}

uint32_t rig_now(void) { return s_now; }

/* By hand each sweep last ran now: lumilang_refresh_now() runs animations too, and must find no time passed. */
static void sweeps_held(void)
{
    lv_ll_t *list = &LV_GLOBAL_DEFAULT()->anim_state.anim_ll;
    for (lv_anim_t *sweep = s_by_hand ? lv_ll_get_head(list) : NULL; sweep; sweep = lv_ll_get_next(list, sweep))
        sweep->last_timer_run = s_now;
}

void rig_run(uint32_t ms)
{
    while (s_now < ms) {
        s_now = ms - s_now > 5 ? s_now + 5 : ms;
        sweeps_held();
        lv_timer_handler();
    }
    sweeps_held();
    lumilang_refresh_now();
    s_asked = 0;
    s_asked_from = lumilang_frames_asked_debug();
}

int rig_pump(uint32_t ms)
{
    int passes = 0;
    for (;;) {
        uint32_t next = lv_timer_handler();   /* LV_NO_TIMER_READY: nothing is due, ever */
        passes++;
        if (next >= ms - s_now) break;
        s_now += next ? next : 1;   /* a pump never spins: a timer due at once waits a tick */
    }
    s_now = ms > s_now ? ms : s_now;
    return passes;
}

static bool row_of(bool top, const char *id, lumilang_dump_record_t *row)
{
    for (int index = 0; lumilang_dump_row(top, index, row); index++)
        if (row->id && !strcmp(row->id, id) && !row->hidden) return true;
    return false;
}

bool rig_record(const char *id, lumilang_dump_record_t *row)
{
    return row_of(false, id, row) || row_of(true, id, row);
}

bool rig_row(int index, lumilang_dump_record_t *row)
{
    return lumilang_dump_row(false, index, row);
}

const char *rig_text(const char *id)
{
    lumilang_dump_record_t row;
    return rig_record(id, &row) && row.text ? row.text : "(none)";
}

int32_t rig_width(const char *id)
{
    lumilang_dump_record_t row;
    return rig_record(id, &row) ? row.area.x2 - row.area.x1 + 1 : -1;
}

bool rig_offset(const char *id, int32_t *x, int32_t *y)
{
    lumilang_dump_record_t row;
    if (!rig_record(id, &row)) return false;
    *x = row.area.x1 - row.parent_box.x1 - ((row.parent_box.x2 - row.parent_box.x1) - (row.area.x2 - row.area.x1)) / 2;
    *y = row.area.y1 - row.parent_box.y1 - ((row.parent_box.y2 - row.parent_box.y1) - (row.area.y2 - row.area.y1)) / 2;
    return true;
}

void rig_finger(int32_t x, int32_t y, bool down, uint32_t ms)
{
    rig_run(ms);
    lumilang_input(x, y, down, lv_tick_get());   /* no sample but the test's */
}

void rig_finger_on(const char *id, bool down, int32_t x, int32_t y, uint32_t ms)
{
    lumilang_dump_record_t row;
    if (!rig_record(id, &row)) return;
    rig_finger(row.area.x1 + x, row.area.y1 + y, down, ms);
    rig_run(rig_now());
}

void rig_press_taken(void) { lumilang_input_cancel(); }

bool rig_key(const char *name, int32_t *x, int32_t *y)
{
    char want[32], found[32];
    snprintf(want, sizeof want, "sys_kb.%s", name);
    for (int index = 0, count = lumilang_keyboard_keys(NULL); index < count; index++) {
        lv_area_t area;
        if (!lumilang_keyboard_key(NULL, index, &area, found) || strcmp(found, want)) continue;
        *x = (area.x1 + area.x2) / 2;
        *y = (area.y1 + area.y2) / 2;
        return true;
    }
    return false;
}

int32_t rig_key_width(int index)
{
    lv_area_t area = { 0 };
    char name[32];
    return lumilang_keyboard_key(NULL, index, &area, name) ? area.x2 - area.x1 + 1 : 0;
}

void rig_tap(int32_t x, int32_t y)
{
    rig_finger(x, y, true, rig_now() + 20);
    rig_finger(x, y, false, rig_now() + 50);
    rig_run(rig_now() + 5);
}

const char *rig_all_text(void)
{
    static char all[512];
    lumilang_dump_record_t row;
    all[0] = 0;
    for (int index = 0; rig_row(index, &row); index++)
        if (!row.hidden && row.text && row.type && !strcmp(row.type, "label")) strlcat(all, row.text, sizeof all);
    return all;
}

void rig_keypad(void) { lumilang_focus_start(false, false); }

void rig_sweeps_by_hand(void) { s_by_hand = true; }

/* The `index`th sweep still running, in start order: LVGL puts the newest first. Endless animations are no sweep. */
static lv_anim_t *sweep_at(int index)
{
    lv_ll_t *list = &LV_GLOBAL_DEFAULT()->anim_state.anim_ll;
    for (lv_anim_t *sweep = lv_ll_get_tail(list); sweep; sweep = lv_ll_get_prev(list, sweep))
        if (sweep->repeat_cnt != LV_ANIM_REPEAT_INFINITE && index-- == 0) return sweep;
    return NULL;
}

int rig_sweeps(void)
{
    int count = 0;
    while (sweep_at(count)) count++;
    return count;
}

int32_t rig_sweep_end(int index)
{
    lv_anim_t *sweep = sweep_at(index);
    return sweep ? sweep->end_value : 0;
}

void rig_sweep_to(int index, int32_t value)
{
    lv_anim_t *sweep = sweep_at(index);
    if (sweep && sweep->exec_cb) sweep->exec_cb(sweep->var, value);
    rig_run(s_now);
}

int rig_invalidated(void) { return s_asked + (int) (lumilang_frames_asked_debug() - s_asked_from); }

void rig_screen_replace(void)
{
    lumilang_unload();
    lumilang_resume();
}

const void *rig_screen(void) { return lumilang_screen_debug(); }

const char *rig_shown(void) { return lumilang_ground_said(); }

bool rig_layers_refused(void) { return lumilang_unloaded(); }   /* the unload freed every layer and builds none */

static struct { const void *tree; int builds, trees; } s_watched;

void rig_watch_screen(void)
{
    s_watched.tree = rig_screen();
    s_watched.builds = lumilang_builds_debug();
    s_watched.trees = lumilang_trees_debug();
}

/* A watched tree is gone when a build replaced it and the trees allocated are no more than then: freed, not kept beside
 * the new one. The ground watched is gone when a tree is up and the ground says nothing. */
bool rig_watched_gone(void)
{
    if (!s_watched.tree) return rig_screen() && !*lumilang_ground_said();
    return lumilang_builds_debug() != s_watched.builds && lumilang_trees_debug() <= s_watched.trees;
}

uint32_t rig_memory_used(void)
{
    lv_mem_monitor_t monitor;
    lv_mem_monitor(&monitor);
    return (uint32_t) (monitor.total_size - monitor.free_size + mallinfo2().uordblks);
}

uint32_t rig_pool_blocks(void)
{
    lv_mem_monitor_t monitor;
    lv_mem_monitor(&monitor);
    return monitor.used_cnt;
}

lumilang_err_t rig_sheet_load(const char *doc_json, const char *state_json, lumilang_report_t *report)
{
    static const char *const layers[] = { RIG_SHEET };
    static bool named;
    if (!named) named = lumilang_layers_name(layers, 1) == LUMILANG_OK;
    return lumilang_layer_load(RIG_SHEET, doc_json, state_json, report);
}

int rig_rows_in(bool top)
{
    lumilang_dump_record_t row;
    int rows = 0;
    while (lumilang_dump_row(top, rows, &row)) rows++;
    return rows;
}

bool rig_record_in(void *pane, const char *id, lumilang_dump_record_t *row)
{
    return pane ? row_of(pane, id, row) : rig_record(id, row);
}

void *rig_overlay(void) { return lv_layer_top(); }

int32_t rig_bar(const char *id, int32_t min, int32_t max)
{
    lumilang_dump_record_t row;
    if (!rig_record(id, &row) || row.area.x2 < row.area.x1) return -1;
    int32_t width = row.area.x2 - row.area.x1 + 1, middle = (row.area.y1 + row.area.y2) / 2;
    uint16_t accent = lv_color_to_u16(lumilang_token("accent"));
    int32_t fill = 0;
    while (fill < width && rig_pixel(row.area.x1 + fill, middle) == accent) fill++;
    return min + (2 * fill * (max - min) + width) / (2 * width);
}

uint16_t rig_pixel(int32_t x, int32_t y)
{
    int32_t columns = lv_display_get_horizontal_resolution(s_display), lines = lv_display_get_vertical_resolution(s_display);
    if (x < 0 || y < 0 || x >= columns || y >= lines) return 0;
    return ((const uint16_t *) s_pixels)[(size_t) y * (size_t) columns + (size_t) x];
}
