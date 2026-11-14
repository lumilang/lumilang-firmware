/* @req PLG-30
 * @req LAB-6
 * @req LAB-7
 * @req UI-3
 *
 * Tier 2b, driven by a scenario instead of by a command line.
 *
 * plugin/host/os/host_os.c boots the OS once and photographs whatever it
 * settled on. That answers "what does this screen look like", which is the
 * question a person designing a screen asks, and it cannot answer the one a
 * person *using* the panel asks: what happens when you touch it, and then
 * touch the next thing. A product is a sequence, and a harness that can only
 * take one picture can only ever test the first frame of one.
 *
 * So this driver is the same boot with a step list on the end of it. The step
 * list arrives as a file (LAB-6) - plugin/host/scenario.py turns the scenario
 * a person wrote into the JSON this reads - and every step leaves a PNG and a
 * widget-tree dump behind, graded afterwards by the same lumilang/uicheck.py that
 * grades a plugin's view.
 *
 * Two things about it are the whole point and both are easy to get wrong.
 *
 * A tap is a coordinate, not a call. The step names a node; this resolves the
 * name to the widget LVGL laid out, takes its centre, and writes that point
 * into g_board_pointer - the same struct a CST816S writes on a real panel and
 * sim_control.c writes on the bench. LVGL hit-tests it, panel_gesture.c sees
 * it first (UI-3), the widget takes the press, lumilang.c turns the click into
 * the verb the document declared, and main.c's on_emit routes it. Nothing here
 * calls a plugin's event(). A scenario that reached past the renderer would
 * prove that a plugin's switch statement works and nothing at all about the
 * screen, which is the part that breaks.
 *
 * One step is deliberately not a coordinate, and it is worth saying why here
 * rather than only where it is implemented. `scroll_to` names a widget and
 * puts it on the glass by moving its scrollable ancestors directly, because
 * getting a row onto the screen so that the next step can touch it is setup
 * and not the thing under test. Expressed as a stroke it would be a pixel
 * count that has to be retuned every time the document above it grows, which
 * is what stroke-precedence.yml did four times in a day. The steps that assert
 * something about scrolling still scroll by dragging, with a real distance.
 *
 * And no wall-clock time is spent or waited for (LAB-7). Every `ms` in a
 * scenario is on the harness's own clock, advanced a frame at a time by this
 * loop: the OTA watch task's minute costs 123 ms of real time and produces
 * the same pixels on a loaded machine as on an idle one.
 *
 * What this file does *not* do is decide whether a run passed. It performs
 * steps and reports facts - what it tapped, what LVGL said was under the
 * finger, whether the runtime is at home, what the store is following, what
 * the OTA doubles counted - and scenario.py grades them against the
 * expectations in the scenario. Keeping the judge out of the driver is what
 * lets a person add an expectation without recompiling anything.
 */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "lvgl.h"

#include "board.h"
#include "cJSON.h"
#include "esp_timer.h"
#include "esp_err.h"
#include "lumilang.h"
#include "lumilang_debug.h"
#include "lumilang_dump.h"
#include "fakes.h"
#include "freertos/task.h"
#include "host_board.h"
#include "host_os_env.h"
#include "panel.h"
#include "panel_gesture.h"
#include "platform.h"
#include "plug.h"
#include "png_write.h"
#include "lumilang_theme.h"
#include "board_io_orient.h"
#include "screen_confirm.h"
#include "../../../panel/test/lvglcmp/cmp_heap.h"

void app_main(void);

/* Milliseconds of harness time per frame. 33 is the number host_os.c settles
 * with and the one every existing OS dump was taken at; a scenario may say
 * otherwise, but it says it once, at the top, rather than per step - two runs
 * of one scenario at two frame rates are two different sets of pixels. */
static int32_t s_tick_ms = 33;
static char    s_out[384] = ".";

/* ------------------------------------------------------------------ frames */

static void pump_ms(int32_t ms)
{
    int64_t t0 = esp_timer_get_time() / 1000;
    while (esp_timer_get_time() / 1000 - t0 < ms) {
        host_task_pump();
        host_clock_advance_us((int64_t) s_tick_ms * 1000);
    }
    host_task_pump();
}

/* ------------------------------------------------------- finding a target
 *
 * lumilang.c hangs the document's node id on the widget as its user data, which
 * is the same string lumilang_dump.c prints as `name` and therefore the same
 * string a scenario, a tree dump and a uicheck finding all call it by. One
 * name for one node, everywhere.
 */
static lv_obj_t *by_id(lv_obj_t *o, const char *id)
{
    const char *name = lumilang_obj_id(o);
    if (name && !strcmp(name, id)) {
        return o;
    }
    uint32_t n = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *hit = by_id(lv_obj_get_child(o, i), id);
        if (hit) {
            return hit;
        }
    }
    return NULL;
}

/* The screen first, then the top layer - because that is the order a person
 * meets them in and the reverse of the order a finger does. The navigation bar
 * and the settings sheet live on the top layer (panel_gesture.h explains why),
 * so `nav_back` is findable here exactly as `open_calculator` is, and a
 * scenario taps the bar the way it taps anything else. */
static lv_obj_t *find_target(const char *id)
{
    lv_obj_t *o = by_id(lv_screen_active(), id);
    return o ? o : by_id(lv_layer_top(), id);
}

#if LUMILANG_RECORDS   /* a record has no widget: the engine answers for it by id (lumilang_tree_dump.inc) */
bool lumilang_tree_find_debug(const char *id, size_t length, lv_area_t *box);
bool lumilang_tree_pressed_debug(char *id, size_t id_room, char *verb, size_t verb_room);
bool lumilang_tree_scrolling_debug(char *id, size_t id_room);
bool lumilang_tree_focused_debug(char *id, size_t id_room);
bool lumilang_tree_reveal_debug(const char *id, size_t length, lv_area_t *box, lv_area_t *seen, char *scrolled, size_t scrolled_room);
#endif

/* What LVGL decided was under the finger.
 *
 * Read out of the widget rather than computed here: LV_STATE_PRESSED is set by
 * lv_indev's own hit test on the object it routed the press to. A second hit
 * test in this file would be a second answer to the question the scenario is
 * asking, and the interesting failures - a control covered by the system bar,
 * a target the gesture recogniser claimed first - are exactly the ones where
 * the two answers would differ and this one would be wrong.
 */
static lv_obj_t *pressed_obj(lv_obj_t *o)
{
    uint32_t n = lv_obj_get_child_count(o);
    for (uint32_t i = n; i > 0; i--) {
        lv_obj_t *hit = pressed_obj(lv_obj_get_child(o, i - 1));
        if (hit) {
            return hit;
        }
    }
    return lv_obj_has_state(o, LV_STATE_PRESSED) ? o : NULL;
}

/* What took the press, its id and tap verb ("" none): the record holding it, else the widget LVGL marked pressed. */
static void pressed_names(char *hit, size_t hit_room, char *verb, size_t verb_room)
{
#if LUMILANG_RECORDS
    if (lumilang_tree_pressed_debug(hit, hit_room, verb, verb_room)) {
        return;
    }
#endif
    lv_obj_t *pressed = pressed_obj(lv_screen_active());
    if (!pressed) {
        pressed = pressed_obj(lv_layer_top());
    }
    const char *name = pressed ? lumilang_obj_id(pressed) : NULL, *tap = NULL, *change = NULL;
    if (pressed) {
        lumilang_node_verbs(pressed, &tap, &change);
    }
    snprintf(hit, hit_room, "%s", name ? name : "");
    snprintf(verb, verb_room, "%s", tap ? tap : "");
}

/* The view a stroke scrolls, by name: a record scroller, else the widget LVGL's input device scrolls; untouched: none. */
static void scrolling_name(char *scrolled, size_t scrolled_room)
{
#if LUMILANG_RECORDS
    if (lumilang_tree_scrolling_debug(scrolled, scrolled_room)) {
        return;
    }
#endif
    lv_indev_t *pointer = lv_indev_get_next(NULL);
    lv_obj_t *scroller = pointer ? lv_indev_get_scroll_obj(pointer) : NULL;
    if (scroller) {
        const char *name = lumilang_obj_id(scroller);
        snprintf(scrolled, scrolled_room, "%s", name ? name : "?");
    }
}

/* One press, delivered the way a finger delivers one.
 *
 * The point is the centre of the widget the document named, written into
 * g_board_pointer - which is the struct panel_display.c's CST816S driver
 * writes on the hardware and board_qemu.c's sim_control writes on the bench.
 * From here down nothing in this file is involved: LVGL reads the pointer,
 * panel_gesture.c sees the sample before any widget does (UI-3), the widget
 * takes the press, lumilang.c turns the click into the document's verb, and
 * main.c routes it. Returns 0, or non-zero if the named node is not on screen.
 */
/* @req HW-33 @req UI-100. The key of role `which` held `hold` ms, then `after` ms of frames; `hit` is the node focused after. */
static int deliver_key(cJSON *run, const char *which, int32_t hold, int32_t after, char *hit, size_t hitn)
{
    int slot = 0, gpio = -1;
    cJSON *role = NULL;
    cJSON_ArrayForEach(role, cJSON_GetObjectItem(run, "key_roles")) {
        if (cJSON_IsString(role) && !strcmp(role->valuestring, which)) {
            cJSON *g = cJSON_GetArrayItem(cJSON_GetObjectItem(run, "keys"), slot);
            gpio = g ? g->valueint : -1;
            break;
        }
        slot++;
    }
    if (gpio < 0) {
        fprintf(stderr, "scenario: a step presses the %s key, and this panel has none - "
                        "give the scenario `panel: keys: {role: gpio, ...}`.\n", which);
        return 3;
    }
    host_board_key(gpio, true);
    pump_ms(hold);
    host_board_key(gpio, false);
    pump_ms(after);
#if LUMILANG_RECORDS
    if (lumilang_tree_focused_debug(hit, hitn)) {
        return 0;   /* a focused record has no widget in the group */
    }
#endif
    lv_obj_t *f = NULL;
    for (lv_indev_t *in = lv_indev_get_next(NULL); in; in = lv_indev_get_next(in)) {
        if (lv_indev_get_type(in) == LV_INDEV_TYPE_KEYPAD && lv_indev_get_group(in)) {
            f = lv_group_get_focused(lv_indev_get_group(in));
        }
    }
    const char *n = f ? lumilang_obj_id(f) : NULL;
    snprintf(hit, hitn, "%s", n ? n : "");
    return 0;
}

/* A key of the on-screen keyboard, which draws its keys and has no widget each: its area by the name the tree
 * dump gives it, `sys_kb.q`. @req UI-106 */
static bool keyboard_key_area(const char *id, lv_area_t *area)
{
    lv_obj_t *sheet = find_target("sys_kb.sheet");
    char name[32];
    for (int key = 0, keys = lumilang_keyboard_keys(sheet); key < keys; key++) {
        if (lumilang_keyboard_key(sheet, key, area, name) && !strcmp(name, id)) {
            return true;
        }
    }
    return false;
}

/* A text its row or col draws itself, with no widget: its box by the name the tree dump gives it (#3183). */
static bool text_run_area(const char *id, lv_area_t *area)
{
    size_t length = strlen(id);
    return lumilang_text_run_find(lv_screen_active(), id, length, area) || lumilang_text_run_find(lv_layer_top(), id, length, area);
}

/* The box a finger aims at for `id`: its widget's, a record's (which has none), a keyboard key's or a text run's. */
/* @lv-obj-del A5a deliver_tap.arm,deliver_drag.arm: lv_obj_get_coords -> target_area */
static bool target_area(const char *id, lv_area_t *area)
{
    lv_obj_t *target = find_target(id);
    if (target) {
        lv_obj_get_coords(target, area);
        return true;
    }
#if LUMILANG_RECORDS
    if (lumilang_tree_find_debug(id, strlen(id), area)) {
        return true;
    }
#endif
    return keyboard_key_area(id, area) || text_run_area(id, area);
}

/* The widget named `id`, else the parent of the text run so named, which reveal() brings into view for it. */
static lv_obj_t *target_or_run_parent(const char *id)
{
    lv_obj_t *target = find_target(id);
    lv_area_t box;
    return target ? target : lumilang_text_run_find(lv_screen_active(), id, strlen(id), &box);
}

static int deliver_tap(const char *id, int32_t across, int32_t hold, int32_t gap,
                       char *hit, size_t hitn, char *verb, size_t verbn,
                       int32_t *out_x, int32_t *out_y)
{
    lv_area_t a;
    if (!target_area(id, &a)) {
        return 1;
    }
    int32_t x = a.x1 + (a.x2 - a.x1) * across / 100;   /* a segmented field takes the segment under the finger */
    int32_t y = (int32_t) ((a.y1 + a.y2) / 2);
    g_board_pointer.x = x;
    g_board_pointer.y = y;
    g_board_pointer.pressed = true;
    /* Three frames before anything is asked about the press: LVGL routes a
     * press on the read after the one that saw it go down, which is why the
     * bench holds a synthesised tap for 120 ms and why main.c caps the UI
     * loop's wait at 10 ms there. */
    pump_ms(s_tick_ms * 3);
    pressed_names(hit, hitn, verb, verbn);
    if (hold > s_tick_ms * 3) {
        pump_ms(hold - s_tick_ms * 3);
    }
    g_board_pointer.pressed = false;
    pump_ms(gap);
    *out_x = x;
    *out_y = y;
    return 0;
}

/* One stroke, delivered the way a finger delivers one.
 *
 * @req UI-5
 *
 * The same pointer a tap is written into, moved while it is down, because
 * that is the only difference between the two as far as this panel is
 * concerned - and every layer that can claim a stroke claims it on the
 * strength of that movement. panel_gesture.c sees the samples first and may
 * take the stroke away from LVGL entirely; LVGL may convert it into a scroll
 * and then send the widget no click; and if neither happens the press becomes
 * an ordinary tap on release. A test that called an event handler could not
 * tell any of those three apart, which is the whole reason a step is a
 * coordinate here.
 *
 * `scrolled` comes back as the name of the view LVGL moved, read from the
 * input device's own scroll object rather than measured from the tree. The
 * distinction matters: a list that happened to move a pixel and a stroke that
 * LVGL decided *is* a scroll are different facts, and only the second one
 * suppresses the click.
 */
static int deliver_drag(const char *id, int32_t sx, int32_t sy,
                        int32_t dx, int32_t dy, int32_t gap,
                        char *hit, size_t hitn, char *verb, size_t verbn,
                        char *scrolled, size_t scrn,
                        int32_t *out_x, int32_t *out_y)
{
    if (id && id[0]) {
        lv_area_t a;
        if (!target_area(id, &a)) {
            return 1;
        }
        sx = (int32_t) ((a.x1 + a.x2) / 2);
        sy = (int32_t) ((a.y1 + a.y2) / 2);
    }

    g_board_pointer.x = sx;
    g_board_pointer.y = sy;
    g_board_pointer.pressed = true;
    pump_ms(s_tick_ms * 3);
    pressed_names(hit, hitn, verb, verbn);

    /* Ten samples, because a finger is not a teleport: a stroke delivered as
     * one jump would cross every threshold in one read and tell us nothing
     * about which layer claims it first. */
    for (int i = 1; i <= 10; i++) {
        g_board_pointer.x = sx + dx * i / 10;
        g_board_pointer.y = sy + dy * i / 10;
        pump_ms(s_tick_ms * 2);
        if (!scrolled[0]) {
            scrolling_name(scrolled, scrn);
        }
    }

    g_board_pointer.pressed = false;
    pump_ms(gap);
    *out_x = sx + dx;
    *out_y = sy + dy;
    return 0;
}

#if LUMILANG_RECORDS
/* reveal() for a record, which has no widget: the engine's move (tree_into_view()) and the same centre test. */
static int reveal_record(const char *id, int32_t gap, char *scrolled, size_t scrolled_room, char *why, size_t why_room,
                         int32_t *out_x, int32_t *out_y)
{
    lv_area_t box, seen;
    if (!lumilang_tree_reveal_debug(id, strlen(id), &box, &seen, scrolled, scrolled_room)) {
        return 1;
    }
    pump_ms(gap);
    *out_x = (box.x1 + box.x2) / 2;
    *out_y = (box.y1 + box.y2) / 2;
    if (*out_x >= seen.x1 && *out_x <= seen.x2 && *out_y >= seen.y1 && *out_y <= seen.y2) {
        return 0;
    }
    snprintf(why, why_room, "'%s' is at y %d..%d, and the centre a tap would press (%d,%d) is outside the %d..%d of it that "
             "its ancestors leave (y2 < y1: none of it).", id, (int) box.y1, (int) box.y2, (int) *out_x, (int) *out_y,
             (int) seen.y1, (int) seen.y2);
    return 2;
}
#endif

/* One widget, put where a finger can reach it - and no arithmetic anywhere.
 *
 * @req LAB-1
 * @req LAB-6
 * @req LAB-13
 *
 * A step that wanted to touch something below the fold used to say how far to
 * drag, and that number was a fact about the document's current height rather
 * than about the step. stroke-precedence.yml's was retuned four times in one
 * day - 60, 78, 128, 188 - once per row the settings sheet grew, and each
 * retune cost a dump, a subtraction and a run. None of that is what the step
 * meant. It meant "put set_light on the glass", which is what this says.
 *
 * It is deliberately not a synthesised gesture. A helper that computed a drag
 * distance would have moved the arithmetic rather than removed it, and would
 * go on answering a question about the layout by way of the input stack.
 * lv_obj_scroll_to_view_recursive() is the renderer's own answer and moves
 * every scrollable ancestor exactly as far as it must - the same primitive
 * plugin/host/render/host_render.c reaches for behind `--scroll ID=PX` and
 * sim_control.c behind `SCROLL`, so this is a third caller of one mechanism
 * and not a third mechanism.
 *
 * Then it checks, because a scroll that reveals nothing is exactly the failure
 * being replaced. The test is that the point a tap would press - the widget's
 * centre, the same point deliver_tap() computes, not some other point - lands
 * inside the part of the widget LVGL says is visible once every ancestor has
 * clipped it. lv_obj_area_is_visible() is that answer and it is the
 * renderer's, for the reason pressed_obj() gives at length: a second opinion
 * computed in this file would disagree with the product precisely in the cases
 * worth catching.
 *
 * What it does not assert is that the widget can be *hit*, and that is not an
 * omission. Whether something covers it is what the next step's `hit:` says,
 * read out of LV_STATE_PRESSED after a real press - so a scenario that scrolls
 * to a row in order to tap it makes that claim one line later, by naming it.
 *
 * Returns 0; 1 if no widget carries that id; 2 if it cannot be brought into
 * view, filling `why` with the geometry - a row that genuinely does not fit is
 * a finding about the document, and silently scrolling to nothing is the thing
 * this exists to stop.
 */
static int reveal(const char *id, int32_t gap,
                  char *scrolled, size_t scrn, char *why, size_t whyn,
                  int32_t *out_x, int32_t *out_y)
{
    lv_obj_t *target = target_or_run_parent(id);
    if (!target) {
        return 1;
    }

    /* Which view moved, remembered rather than deduced afterwards: the scroll
     * is recursive and any ancestor may have been the one with room. Innermost
     * first, so the name reported is the view a person would say scrolled. */
    lv_obj_t *chain[16];
    int32_t   was_y[16], was_x[16];
    int       n = 0;
    for (lv_obj_t *ancestor = lv_obj_get_parent(target); ancestor && n < 16;
         ancestor = lv_obj_get_parent(ancestor)) {
        chain[n] = ancestor;
        was_y[n] = lv_obj_get_scroll_y(ancestor);
        was_x[n] = lv_obj_get_scroll_x(ancestor);
        n++;
    }

    lv_obj_scroll_to_view_recursive(target, LV_ANIM_OFF);
    pump_ms(gap);

    for (int i = 0; i < n; i++) {
        if (lv_obj_get_scroll_y(chain[i]) != was_y[i] ||
            lv_obj_get_scroll_x(chain[i]) != was_x[i]) {
            const char *nm = lumilang_obj_id(chain[i]);
            snprintf(scrolled, scrn, "%s", nm ? nm : "?");
            break;
        }
    }

    lv_area_t a;
    lv_obj_get_coords(target, &a);
    int32_t cx = (int32_t) ((a.x1 + a.x2) / 2);
    int32_t cy = (int32_t) ((a.y1 + a.y2) / 2);
    *out_x = cx;
    *out_y = cy;

    lv_area_t vis = a;
    bool any = lv_obj_area_is_visible(target, &vis);
    if (any && cx >= vis.x1 && cx <= vis.x2 && cy >= vis.y1 && cy <= vis.y2) {
        return 0;
    }

    lv_obj_t *sc = n ? chain[0] : NULL;
    const char *nm = sc ? lumilang_obj_id(sc) : NULL;
    if (any) {
        snprintf(why, whyn,
                 "'%s' is at y %d..%d, and the centre a tap would press "
                 "(%d,%d) is outside the %d..%d of it that is not clipped "
                 "away. Its scroller %s is at scroll_y %d with %d px still "
                 "below it.",
                 id, (int) a.y1, (int) a.y2, (int) cx, (int) cy,
                 (int) vis.y1, (int) vis.y2, nm ? nm : "(unnamed)",
                 sc ? (int) lv_obj_get_scroll_y(sc) : 0,
                 sc ? (int) lv_obj_get_scroll_bottom(sc) : 0);
    } else {
        snprintf(why, whyn,
                 "'%s' is at y %d..%d and no part of it is on the glass after "
                 "scrolling as far as its ancestors go - it is hidden, or "
                 "behind something that clips it away entirely. Its scroller "
                 "%s is at scroll_y %d with %d px still below it.",
                 id, (int) a.y1, (int) a.y2, nm ? nm : "(unnamed)",
                 sc ? (int) lv_obj_get_scroll_y(sc) : 0,
                 sc ? (int) lv_obj_get_scroll_bottom(sc) : 0);
    }
    return 2;
}

/* ------------------------------------------------------------- the record */

static void json_escape(const char *in, char *out, size_t cap)
{
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *) (in ? in : ""); *p; p++) {
        char esc[8];
        size_t n;
        switch (*p) {
        case '"':  memcpy(esc, "\\\"", 2); n = 2; break;
        case '\\': memcpy(esc, "\\\\", 2); n = 2; break;
        case '\n': memcpy(esc, "\\n", 2);  n = 2; break;
        default:
            if (*p < 0x20) {
                n = (size_t) snprintf(esc, sizeof(esc), "\\u%04x", *p);
            } else {
                esc[0] = (char) *p;
                n = 1;
            }
        }
        if (o + n >= cap) {
            break;
        }
        memcpy(out + o, esc, n);
        o += n;
    }
    out[o] = '\0';
}

/* @req UI-115. The turn the glass is in, the turn storage holds, and the `rot=` word of the setup line made from storage. */
static void rotation_facts(int *glass, int *stored, char *word, size_t size)
{
    board_io_orientation_t now;
    panel_config_t config;
    char line[512];
    *glass = panel_orient_state(&now) ? now.degrees : -1;
    *stored = -1;
    word[0] = '\0';
    if (panel_config_load(&config) != ESP_OK) {
        return;
    }
    *stored = config.rotation;
    const char *found = panel_setup_line(&config, line, sizeof line) > 0 ? strstr(line, " rot=") : NULL;
    if (found) {
        snprintf(word, size, "%.*s", (int) strcspn(found + 1, " "), found + 1);
    }
}

/* One line per step, in the same @@-prefixed protocol every other producer in
 * this tree uses, and for the reason main.c gives about @@READY: a log level is
 * a knob an operator turns, and a marker that disappears when they turn it
 * down is a marker the harness cannot rely on. */
static void step_record(int32_t index, const char *file, const char *name,
                        const char *action, const char *target,
                        const char *hit, const char *verb, const char *scrolled,
                        int32_t x, int32_t y)
{
    const char *follow = fake_nvs_get_str("ota", "url");
    panel_perf_t perf;   /* how often it redrew, and on what paper: @req UI-97 */
    panel_perf_read(&perf);
    char e_name[96], e_file[128], e_target[96], e_hit[96], e_verb[96], e_follow[384];
    char e_scrolled[96];
    json_escape(name, e_name, sizeof(e_name));
    json_escape(file, e_file, sizeof(e_file));
    json_escape(target, e_target, sizeof(e_target));
    json_escape(hit, e_hit, sizeof(e_hit));
    json_escape(verb, e_verb, sizeof(e_verb));
    json_escape(scrolled, e_scrolled, sizeof(e_scrolled));
    json_escape(follow ? follow : "", e_follow, sizeof(e_follow));
    int glass_turn, stored_turn;
    char setup_rotation[16];
    rotation_facts(&glass_turn, &stored_turn, setup_rotation, sizeof setup_rotation);
    cmp_heap_t heap;   /* LumiLang's own blocks, as the RAM census counts them; the peak is this step's alone. @req CAP-6 */
    cmp_heap_read_lumilang(&heap);
    cmp_heap_mark();

    printf("@@STEP {\"i\":%d,\"file\":\"%s\",\"name\":\"%s\",\"do\":\"%s\","
           "\"target\":\"%s\",\"hit\":\"%s\",\"verb\":\"%s\","
           "\"scrolled\":\"%s\",\"x\":%d,\"y\":%d,"
           "\"at_home\":%s,\"set\":\"%s\",\"apps\":%d,\"ms\":%lld,"
           "\"follow\":\"%s\",\"restarts\":%d,\"installs\":%d,\"aborts\":%d,"
           "\"ota_state\":%d,\"ota_confirmed\":%s,\"ota_fetches\":%d,"
           "\"store_calls\":%d,\"backlight\":%s,\"light_level\":%d,\"display\":\"%s\","
           "\"lv_used_pct\":%d,\"heap_live\":%zu,\"heap_peak\":%zu,\"heap_refused\":%u,\"flushes\":%u,\"bg\":\"#%06x\","
           "\"rotation\":%d,\"stored_rotation\":%d,\"setup_rot\":\"%s\"}\n",
           (int) index, e_file, e_name, action, e_target, e_hit, e_verb,
           e_scrolled, (int) x, (int) y,
           plug_at_home() ? "true" : "false", g_plug_set_id, (int) g_plug_count,
           (long long) (esp_timer_get_time() / 1000), e_follow,
           fake_restart_count(), fake_ota_install_count(), fake_ota_abort_count(),
           fake_ota_state(), fake_ota_confirmed() ? "true" : "false",
           fake_ota_fetch_count(), fake_https_call_count(),
           host_board_backlight() ? "true" : "false", host_board_light_level(),
           /* What the panel is doing, which is not what its backlight is
            * doing: a reflective panel's "off" is the updates stopping and
            * its light never moves. @req UI-13 */
           wake_present_name(panel_present()),
           (int) host_os_lv_used_pct(), heap.live, heap.peak, lumilang_mem_debug_refused(), (unsigned) perf.flushes,
           (unsigned) lumilang_theme_rgb("bg"), glass_turn, stored_turn, setup_rotation);
    fflush(stdout);
}

static int shoot(const char *file)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/%s.png", s_out, file);
    if (!png_write_rgb(path, host_board_rgb(), host_board_width(),
                       host_board_height())) {
        fprintf(stderr, "scenario: could not write %s\n", path);
        return 4;
    }
    printf("@@PNG {\"path\":\"%s\",\"w\":%d,\"h\":%d}\n", path,
           host_board_width(), host_board_height());
    return 0;
}

/* ------------------------------------------------------------- the scripting
 *
 * Everything below is the state of the doubles at the moment app_main() is
 * called, which is host_os.c's definition of a scenario and stays this file's.
 * What is added is that it arrives as a document rather than as flags, so the
 * same shape can be written down by somebody who is not holding a shell.
 */
static const char *str(cJSON *o, const char *k, const char *dflt)
{
    cJSON *v = cJSON_GetObjectItem(o, k);
    return cJSON_IsString(v) ? v->valuestring : dflt;
}

static int32_t num(cJSON *o, const char *k, int32_t dflt)
{
    cJSON *v = cJSON_GetObjectItem(o, k);
    return cJSON_IsNumber(v) ? (int32_t) v->valuedouble : dflt;
}

static bool flag(cJSON *o, const char *k, bool dflt)
{
    cJSON *v = cJSON_GetObjectItem(o, k);
    return cJSON_IsBool(v) ? cJSON_IsTrue(v) : dflt;
}

/* The board the run starts as: every fact refusing, then its shape and whether its backlight dims. @req UI-120 */
static void board_from(cJSON *run)
{
    host_board_reset();
    host_board_set_shape(str(run, "shape", "rect"));
    host_board_set_dims(flag(run, "dimmable", false));
}

/* The run's keys, touch bus and glass size on the stored configuration; false when it states none of them. */
static bool board_overrides(cJSON *run, int32_t width, int32_t height, panel_config_t *config)
{
    cJSON *keys = cJSON_GetObjectItem(run, "keys");
    int key_count = cJSON_GetArraySize(keys);
    bool touchless = !flag(run, "touch", true);   /* host_os_store_board gives every panel a touch bus */
    int32_t dpi = num(run, "dpi", 0);             /* the glass's size in whole mm, as boards/*.yml states it */
    if (key_count == 0 && !touchless && dpi <= 0) {
        return false;
    }
    if (key_count > 0) {
        memset(config->keys, -1, sizeof config->keys);
    }
    for (int slot = 0; slot < key_count && slot < 6; slot++) {
        config->keys[slot] = cJSON_GetArrayItem(keys, slot)->valueint;
    }
    if (touchless) {
        config->touch_sda = config->touch_scl = -1;
    }
    if (dpi > 0) {
        config->width_mm = (width * 254 + dpi * 5) / (dpi * 10);
        config->height_mm = (height * 254 + dpi * 5) / (dpi * 10);
    }
    return true;
}

/* What the run says survived a restart: NVS rows, the OTA slot state, and the board's keys and touch bus
 * as the setup line would store them (HW-33, HW-42). Exits when the run's board cannot be stored. */
static void restore_run(cJSON *run, int32_t width, int32_t height)
{
    cJSON *ota = cJSON_GetObjectItem(run, "ota");
    if (ota && flag(ota, "probation", false)) {
        fake_ota_set_state(1 /* ESP_OTA_IMG_PENDING_VERIFY */);
    }
    cJSON *row = NULL;
    cJSON_ArrayForEach(row, cJSON_GetObjectItem(run, "nvs")) {
        if (cJSON_GetArraySize(row) == 3) {
            fake_nvs_put_str(cJSON_GetArrayItem(row, 0)->valuestring,
                             cJSON_GetArrayItem(row, 1)->valuestring,
                             cJSON_GetArrayItem(row, 2)->valuestring);
        }
    }
    /* host_os_store_board's load already sealed panelcfg into its blob (DEV-46): a loose key put now is never read. */
    panel_config_t config;
    esp_err_t loaded = panel_config_load(&config);
    if (board_overrides(run, width, height, &config) && (loaded != ESP_OK || panel_config_store(&config) != ESP_OK)) {
        fprintf(stderr, "scenario: the run's keys, touch and size could not be stored\n");
        exit(2);
    }
    screen_confirm_bench_kept();   /* @req HW-73: as rewritten here, still the bench's own board */
}

static char *slurp(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    char *buf = (char *) malloc((size_t) n + 1);
    if (!buf || fread(buf, 1, (size_t) n, f) != (size_t) n) {
        free(buf);
        fclose(f);
        return NULL;
    }
    buf[n] = '\0';
    fclose(f);
    return buf;
}

/* ------------------------------------------------------------- the watchdog
 *
 * host_os.c's, for its reason: LV_ASSERT_MALLOC halts in `while(1)` rather
 * than returning NULL, so an OS that runs out of LVGL's pool is a process that
 * never gives the driver control back. A scenario has more chances to meet
 * that than a single boot does - it opens four screens rather than one - so
 * the alarm is armed for the whole run and the message says which step was in
 * flight when it stopped.
 */
static volatile int s_step_now;
static char s_step_name[64];

static void on_alarm(int sig)
{
    (void) sig;
    char msg[512];
    int n = snprintf(msg, sizeof(msg),
        "\nscenario: the OS stopped during step %d (%s) and did not give the\n"
        "  harness control back. The usual cause is LVGL running out of its own\n"
        "  pool: LV_ASSERT_MALLOC halts in `while(1)` rather than returning\n"
        "  NULL, so a screen that does not fit stops the panel where it stands.\n",
        s_step_now, s_step_name);
    ssize_t ignored = write(2, msg, (size_t) (n > 0 ? n : 0));
    (void) ignored;
    _exit(6);
}

/* A `tap` step's `taps:` list, in order: 0, or 3 when one is not on this screen. hit_name,
 * verb_name and seen are each n bytes. */
static int step_taps(cJSON *taps, int32_t index, const char *name, int32_t hold, int32_t gap,
                     char *hit_name, char *verb_name, char *seen, size_t n, int32_t *x, int32_t *y)
{
    cJSON *one = NULL;
    cJSON_ArrayForEach(one, taps) {
        if (!cJSON_IsString(one)) {
            continue;
        }
        if (deliver_tap(one->valuestring, 50, hold, gap, hit_name, n, verb_name, n, x, y) != 0) {
            fprintf(stderr, "scenario: step %d (%s) taps '%s', which is not on this screen.\n",
                    (int) index, name, one->valuestring);
            return 3;
        }
        snprintf(seen, n, "%s", one->valuestring);
    }
    return 0;
}

/* `scroll_to`: 0, or 3 with the reason said, when the target is not in the tree or will not
 * come into view. */
static int step_scroll_to(int32_t index, const char *name, const char *target, int32_t after,
                          char *scrolled, size_t n, int32_t *x, int32_t *y)
{
    char why[512] = "";
    int rv = reveal(target, after, scrolled, n, why, sizeof(why), x, y);
#if LUMILANG_RECORDS
    if (rv == 1) {
        rv = reveal_record(target, after, scrolled, n, why, sizeof(why), x, y);
    }
#endif
    if (rv == 1) {
        fprintf(stderr, "scenario: step %d (%s) scrolls to '%s', which is not in this tree at "
                        "all. The dump of the step before it says what is - and a row a "
                        "virtualised `each` has not realised is not in it either (UI-15).\n",
                (int) index, name, target);
    } else if (rv == 2) {
        fprintf(stderr, "scenario: step %d (%s) cannot bring '%s' into view. %s\n",
                (int) index, name, target, why);
    }
    return rv ? 3 : 0;
}

/* `console`: a line on the serial door, as the flashing page types it (`proof ...`, HW-39). */
static int step_console(int32_t index, const char *name, const char *line, int32_t after)
{
    if (!panel_setup_feed(line)) {
        fprintf(stderr, "scenario: step %d (%s) sends '%s', which is not a door command.\n",
                (int) index, name, line);
        return 3;
    }
    pump_ms(after);
    return 0;
}

int main(int argc, char **argv)
{
    const char *runfile = NULL, *outdir = ".";
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--run") && i + 1 < argc) {
            runfile = argv[++i];
        } else if (!strcmp(argv[i], "--out") && i + 1 < argc) {
            /* On the command line and not in the run document, so that two
             * runs of one scenario into two directories produce two byte-
             * identical directories - the run document included. Where the
             * output goes is a property of the invocation; everything the run
             * document holds is a property of the scenario. */
            outdir = argv[++i];
        } else {
            fprintf(stderr, "usage: scenario --run RUN.json --out DIR\n");
            return 2;
        }
    }
    if (!runfile) {
        fprintf(stderr, "usage: scenario --run RUN.json --out DIR\n");
        return 2;
    }
    char *text = slurp(runfile);
    if (!text) {
        fprintf(stderr, "scenario: cannot read %s\n", runfile);
        return 2;
    }
    cJSON *run = cJSON_Parse(text);
    free(text);
    if (!run) {
        fprintf(stderr, "scenario: %s is not JSON\n", runfile);
        return 2;
    }

    snprintf(s_out, sizeof(s_out), "%s", outdir);
    s_tick_ms = num(run, "tick_ms", 33);
    if (s_tick_ms < 1) {
        s_tick_ms = 1;
    }
    int32_t settle_ms = num(run, "settle_ms", 3000);
    int32_t watchdog_s = num(run, "watchdog_s", 30);
    int32_t w = 320, h = 240;
    const char *size = str(run, "size", "320x240");
    if (sscanf(size, "%dx%d", &w, &h) != 2) {
        fprintf(stderr, "scenario: not a geometry: %s\n", size);
        return 2;
    }

    /* Everything refusing, then exactly what this run asked for - host_os.c's
     * order, for host_os.c's reason: a fact the scenario did not state is a
     * refusal rather than whatever the previous run left behind. */
    fake_platform_reset_all();
    board_from(run);
    host_clock_set_us(0);
    lumilang_set_max_nodes(num(run, "max_nodes", 0));
    fake_app_desc(str(run, "version", "0.1.0+hosted"), str(run, "project", "panel"));

    host_os_store_board(w, h, str(run, "board", "dlc35010r"));

    /* The navigation the person chose. It is a preference in NVS rather than a
     * flag here because that is where panel_config.c reads it from, and a
     * scenario that set it any other way would be describing a panel nobody
     * can be holding. `buttons` is what gives a scenario a back key with a
     * coordinate; in gesture mode back is a stroke, which is gesture.c's own
     * suite (panel/test/test_gesture.c) and not this tier's question. */
    const char *nav = str(run, "nav", "gesture");
    fake_nvs_put_str("prefs", "nav", nav);   /* panel_config.c's PREFS_NS */

    cJSON *wifi = cJSON_GetObjectItem(run, "wifi");
    if (wifi) {
        if (flag(wifi, "creds", true)) {
            fake_nvs_put_str("wifi", "ssid", str(wifi, "ssid", "workshop"));
            fake_nvs_put_str("wifi", "pass", str(wifi, "pass", "hunter2"));
        }
        if (flag(wifi, "join", false)) {
            fake_wifi_join_succeeds(0x0A00A8C0u);      /* 192.168.0.10 */
        }
    }

    /* What survived the restart. NVS is the only thing that does, which is the
     * whole of what NVS is for - so an image that boots following a channel is
     * an image whose previous image wrote that channel, carried here as the
     * string it wrote and not as a fact this scenario asserts twice. */
    restore_run(run, w, h);

    /* The catalogue, as the panel's own store capability would fetch it. The
     * rows carry ids and titles and no URLs: plugin_manager.c builds a
     * channel out of cap_store_origin(), so a scenario that also wrote the
     * URL would be a second answer to where the store is. */
    cJSON *cat = cJSON_GetObjectItem(run, "catalogue");
    if (cJSON_IsString(cat)) {
        char url[384];
        snprintf(url, sizeof(url), "%sdevice.json", panel_store_origin());
        fake_https_reply("device.json", cat->valuestring);
        printf("@@STORE {\"origin\":\"%s\",\"catalogue\":\"%s\"}\n",
               panel_store_origin(), url);
    }

    /* The image published on one channel, for the OTA watch task to find. The
     * channel is composed here out of the panel's own origin and the set name
     * the scenario named, for the same reason: one statement of where the
     * store is, made by the image that ships it. */
    const char *published = str(run, "publish_set", NULL);
    if (published) {
        char url[384];
        snprintf(url, sizeof(url), "%ssets/%s/firmware.json",
                 panel_store_origin(), published);
        fake_ota_manifest(url, str(run, "publish_manifest", "{}"));
        /* Small enough that the download is a handful of frames rather than
         * eight of them; the size is not what this scenario is about, and
         * fake_ota's own suite owns the truncation cases. */
        fake_ota_image(64 * 1024, 32 * 1024);
        printf("@@PUBLISHED {\"channel\":\"%s\",\"manifest\":%s}\n",
               url, str(run, "publish_manifest", "{}"));
    }
    fflush(stdout);

    signal(SIGALRM, on_alarm);
    if (watchdog_s > 0) {
        alarm((unsigned) watchdog_s);
    }

    /* The product's own entry point, called the way the ESP-IDF startup code
     * calls it and with nothing between. */
    snprintf(s_step_name, sizeof(s_step_name), "%s", "boot");
    app_main();
    pump_ms(settle_ms);

    if (!host_board_rgb()) {
        fprintf(stderr, "scenario: the OS never brought a panel up - nothing "
                        "to draw.\n");
        return 4;
    }

    int rc = 0;
    cJSON *steps = cJSON_GetObjectItem(run, "steps"), *st = NULL;
    cJSON_ArrayForEach(st, steps) {
        const char *name = str(st, "name", "step");
        const char *file = str(st, "file", name);
        const char *action = str(st, "do", "shot");
        const char *target = str(st, "target", "");
        int32_t after = num(st, "after_ms", 500);
        int32_t hold = num(st, "hold_ms", 120);
        int32_t index = num(st, "i", s_step_now);
        char hit_name[96] = "", verb_name[96] = "", target_seen[96] = "";
        char scrolled[96] = "";
        int32_t x = -1, y = -1;

        s_step_now = index;
        snprintf(s_step_name, sizeof(s_step_name), "%s", name);

        cJSON *taps = cJSON_GetObjectItem(st, "taps");
        int32_t n_taps = cJSON_GetArraySize(taps);

        if (!strcmp(action, "tap") && n_taps > 0) {
            /* Several taps, one picture: "use the calculator" is one step to a person and four
             * presses to a panel. Every one of them is a coordinate; nothing here shortcuts. */
            if ((rc = step_taps(taps, index, name, hold, num(st, "gap_ms", 200), hit_name,
                                verb_name, target_seen, sizeof(hit_name), &x, &y))) {
                break;
            }
            pump_ms(after);
        } else if (!strcmp(action, "tap")) {
            if (target[0] && deliver_tap(target, num(st, "across", 50), hold, after, hit_name, sizeof(hit_name),
                                         verb_name, sizeof(verb_name), &x, &y)) {
                fprintf(stderr, "scenario: step %d (%s) taps '%s', which is not "
                                "on this screen. The tree dump of the step "
                                "before it says what is.\n",
                        (int) index, name, target);
                rc = 3;
                break;
            }
            snprintf(target_seen, sizeof(target_seen), "%s", target);
        } else if (!strcmp(action, "drag")) {
            /* A stroke, from a node's centre or from a bare coordinate. The
             * coordinate form is not a convenience: a system edge gesture
             * starts in the strip at the very edge of the glass, which is not
             * the centre of anything, and the interesting question about it
             * is what happens when the strip is on top of a key. */
            if (deliver_drag(target, num(st, "x", -1), num(st, "y", -1),
                             num(st, "dx", 0), num(st, "dy", 0), after,
                             hit_name, sizeof(hit_name),
                             verb_name, sizeof(verb_name),
                             scrolled, sizeof(scrolled), &x, &y) != 0) {
                fprintf(stderr, "scenario: step %d (%s) drags from '%s', "
                                "which is not on this screen.\n",
                        (int) index, name, target);
                rc = 3;
                break;
            }
            snprintf(target_seen, sizeof(target_seen), "%s", target);
        } else if (!strcmp(action, "scroll_to")) {
            /* Setup, stated as what it is for: the step that got a target onto the glass used
             * to be able to name only a pixel count. */
            if ((rc = step_scroll_to(index, name, target, after, scrolled, sizeof(scrolled), &x, &y))) {
                break;
            }
            snprintf(target_seen, sizeof(target_seen), "%s", target);
        } else if (!strcmp(action, "console")) {
            if ((rc = step_console(index, name, str(st, "line", ""), after))) {
                break;
            }
        } else if (!strcmp(action, "key")) {
            if ((rc = deliver_key(run, target, hold, after, hit_name, sizeof(hit_name)))) break;
        } else if (!strcmp(action, "doc")) {
            /* A document on the screen as the OS would show an app's, for what no shipped set carries (a slider, a layer). */
            lumilang_report_t rep;
            if (lumilang_load(str(st, "doc", ""), str(st, "state", "{}"), &rep) != ESP_OK) {
                fprintf(stderr, "scenario: step %d: the document was refused\n", (int) index);
                rc = 2;
                break;
            }
            pump_ms(after);
        } else if (!strcmp(action, "wait")) {
            pump_ms(num(st, "ms", 1000));
        } else if (!strcmp(action, "shot")) {
            pump_ms(after);
        } else {
            fprintf(stderr, "scenario: step %d has no such action: %s\n",
                    (int) index, action);
            rc = 2;
            break;
        }

        lv_refr_now(NULL);
        step_record(index, file, name, action,
                    target_seen[0] ? target_seen : target,
                    hit_name, verb_name, scrolled, x, y);
        lumilang_dump_tree(lv_screen_active());
        rc = shoot(file);
        if (rc) {
            break;
        }

        /* The panel restarted, so this image is over.
         *
         * fake esp_restart() ends the calling task and does not re-enter
         * app_main() - a harness that did would be modelling a bootloader -
         * so what a restart means here is that the *process* has said all it
         * can. The steps that are left belong to whatever image the channel in
         * NVS names, and scenario.py boots it. Nothing in this file decides
         * that a restart happened: panel_ota.c's watch task installed an image
         * and called esp_restart() because the person tapped a set. */
        if (fake_restart_count() > 0) {
            break;
        }
    }
    alarm(0);

    /* What the next image inherits, printed for scenario.py to carry into the
     * next process: the channel this panel is now following, and the slot
     * state the bootloader would have left behind. */
    printf("@@HANDOVER {\"follow\":\"%s\",\"ota_state\":%d,\"restarts\":%d,"
           "\"installs\":%d,\"set\":\"%s\"}\n",
           fake_nvs_get_str("ota", "url") ? fake_nvs_get_str("ota", "url") : "",
           fake_ota_state(), fake_restart_count(), fake_ota_install_count(),
           g_plug_set_id);
    fflush(stdout);
    cJSON_Delete(run);
    return rc;
}
