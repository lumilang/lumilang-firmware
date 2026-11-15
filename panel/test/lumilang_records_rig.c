/* lumilang_records_rig.h over the real host LVGL. @req UI-157 */
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lvgl.h"
#include "core/lv_global.h"
#include "misc/lv_anim_private.h"   /* the running list: a sweep's frames taken by hand */
#include "lumilang_colors.h"
#include "lumilang_icons.h"
#include "lumilang_input.h"
#include "images/icons_compiled.h"
#include "lumilang_records_rig.h"

static uint32_t s_now = 1000;
static lv_display_t *s_display;
static uint8_t *s_pixels;
static lv_indev_t *s_pointer, *s_keypad;
static lv_point_t s_at;
static bool s_down, s_by_hand, s_direct;
static int s_asked, s_marked;
static lv_area_t s_marks[RIG_INV_KEPT];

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

static void pointer_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void) indev;
    lumilang_touch_sample(s_at.x, s_at.y, s_down, lv_tick_get());
    data->point = s_at;
    data->state = s_down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

void rig_boot(int32_t width, int32_t height)
{
    if (!lv_is_initialized()) {
        lv_init();
        lv_tick_set_cb(clock_read);
        setvbuf(stdout, NULL, _IONBF, 0);   /* else its buffer is malloc'd at the first print, inside a memory read */
    }
    if (s_display) lv_display_delete(s_display);
    lv_theme_default_deinit();   /* else lv_display_create() keeps the last display's theme paddings */
    free(s_pixels);
    uint32_t bytes = (uint32_t) width * (uint32_t) height * 2u;
    s_pixels = malloc(bytes);
    s_display = lv_display_create(width, height);
    lv_display_set_color_format(s_display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_flush_cb(s_display, flush);
    lv_display_set_buffers(s_display, s_pixels, NULL, bytes, s_direct ? LV_DISPLAY_RENDER_MODE_DIRECT : LV_DISPLAY_RENDER_MODE_FULL);
    lv_display_set_default(s_display);
    lv_display_add_event_cb(s_display, redraw_asked, LV_EVENT_REFR_REQUEST, NULL);
    lv_display_add_event_cb(s_display, area_marked, LV_EVENT_INVALIDATE_AREA, NULL);
    lumilang_icons_set(&icons_compiled);
    if (!s_pointer) {
        s_pointer = lv_indev_create();
        lv_indev_set_type(s_pointer, LV_INDEV_TYPE_POINTER);
        lv_indev_set_read_cb(s_pointer, pointer_read);
        lv_indev_set_mode(s_pointer, LV_INDEV_MODE_EVENT);
    }
    lv_indev_set_display(s_pointer, s_display);
    if (s_keypad) lv_indev_set_display(s_keypad, s_display);
    s_down = false;
    rig_run(s_now + 5);   /* the old screen's delayed work (the keyboard's close) lands before the next document */
}

uint32_t rig_now(void) { return s_now; }

/* By hand each sweep last ran now: lv_refr_now() runs animations too, and must find no time passed. */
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
    lv_refr_now(s_display);
    s_asked = 0;
}

static bool row_of(lv_obj_t *object, const char *id, lumilang_dump_record_t *row)
{
    for (int index = 0; lumilang_dump_record_fn && lumilang_dump_record_fn(object, index, row); index++)
        if (row->id && !strcmp(row->id, id) && !row->hidden) return true;
    return false;
}

bool rig_record(const char *id, lumilang_dump_record_t *row)
{
    return row_of(lv_screen_active(), id, row) || row_of(lv_layer_top(), id, row);
}

bool rig_row(int index, lumilang_dump_record_t *row)
{
    return lumilang_dump_record_fn && lumilang_dump_record_fn(lv_screen_active(), index, row);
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
    s_at = (lv_point_t) { x, y };
    s_down = down;
    lv_indev_read(s_pointer);
    lv_timer_pause(lv_indev_get_read_timer(s_pointer));   /* a press resumes it: no sample but the test's */
}

void rig_finger_on(const char *id, bool down, int32_t x, int32_t y, uint32_t ms)
{
    lumilang_dump_record_t row;
    if (!rig_record(id, &row)) return;
    rig_finger(row.area.x1 + x, row.area.y1 + y, down, ms);
    rig_run(rig_now());
}

void rig_press_taken(void) { lv_indev_wait_release(s_pointer); }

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

static void keypad_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void) indev;
    data->state = LV_INDEV_STATE_RELEASED;
}

void rig_keypad(void)
{
    if (s_keypad) return;
    s_keypad = lv_indev_create();
    lv_indev_set_type(s_keypad, LV_INDEV_TYPE_KEYPAD);
    lv_indev_set_read_cb(s_keypad, keypad_read);
    lv_indev_set_mode(s_keypad, LV_INDEV_MODE_EVENT);
    lv_indev_set_display(s_keypad, s_display);
    lumilang_focus_start(s_keypad, false, false);
}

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

void rig_screen_other(void) { lv_screen_load(lv_obj_create(NULL)); }

int rig_invalidated(void) { return s_asked; }

void rig_screen_replace(void)
{
    lv_obj_t *old = lv_screen_active();
    lv_screen_load(lv_obj_create(NULL));
    lv_obj_delete(old);
}

const void *rig_screen(void) { return lv_screen_active(); }

int rig_children(void) { return (int) lv_obj_get_child_count(lv_screen_active()); }

const char *rig_shown(void)
{
    static char shown[256];
    shown[0] = 0;
    lv_obj_t *screen = lv_screen_active();
    for (uint32_t index = 0; index < lv_obj_get_child_count(screen); index++) {
        lv_obj_t *child = lv_obj_get_child(screen, (int32_t) index);
        if (lumilang_text_is(child))
            snprintf(shown + strlen(shown), sizeof shown - strlen(shown), "%s%s", shown[0] ? "\n" : "", lumilang_text_shown(child));
    }
    return shown;
}

bool rig_top_hidden(void) { return lv_obj_is_hidden(lv_layer_top()); }

static bool s_watched_gone;

static void watched_deleted(lv_event_t *event)
{
    (void) event;
    s_watched_gone = true;
}

void rig_watch_screen(void)
{
    s_watched_gone = false;
    lv_obj_add_event_cb(lv_screen_active(), watched_deleted, LV_EVENT_DELETE, NULL);
}

bool rig_watched_gone(void) { return s_watched_gone; }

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

void *rig_pane(bool on_top)
{
    lv_obj_t *pane = lv_obj_create(on_top ? lv_layer_top() : lv_screen_active());
    int32_t half = lv_display_get_horizontal_resolution(s_display) / 2;
    lv_obj_set_pos(pane, on_top ? 0 : half, 0);
    lv_obj_set_size(pane, half, lv_display_get_vertical_resolution(s_display));
    return pane;
}

int rig_rows_in(void *pane)
{
    lumilang_dump_record_t row;
    int rows = 0;
    while (lumilang_dump_record_fn && lumilang_dump_record_fn(pane, rows, &row)) rows++;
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

void rig_pane_delete(void *pane) { lv_obj_delete(pane); }

uint16_t rig_pixel(int32_t x, int32_t y)
{
    int32_t columns = lv_display_get_horizontal_resolution(s_display), lines = lv_display_get_vertical_resolution(s_display);
    if (x < 0 || y < 0 || x >= columns || y >= lines) return 0;
    return ((const uint16_t *) s_pixels)[(size_t) y * (size_t) columns + (size_t) x];
}
