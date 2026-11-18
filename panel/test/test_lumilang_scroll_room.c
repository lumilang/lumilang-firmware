/* UI-5: a node written to scroll gets room for the content past its view on every axis it scrolls, on the records
 * build, driven by a finger. Expectations come from SPEC "Scroll" and "Place by position: `at`". @req UI-5 */
#include "lumilang_records_rig.h"
#include "lumilang_input.h"
#include "lumilang_keys.h"

#define SETTLE 1000   /* ms for the sweep after a lift to end */

static char got[200];
static lumilang_report_t report;

#define CENTRED(node) "{\"lumilang\":1,\"id\":\"room\",\"root\":{\"type\":\"col\",\"justify\":\"center\",\"align\":\"center\",\"children\":[" node "]}}"
/* A box 100 px tall, no padding, and one child 500 px tall. */
static const char *const BOX = CENTRED("{\"type\":\"box\",\"id\":\"view\",\"width\":80,\"height\":100,\"padding\":0,\"scroll\":\"y\","
                                       "\"children\":[{\"type\":\"box\",\"id\":\"tall\",\"width\":40,\"height\":500}]}");
/* A square row and square content: 3 children 80 px wide and 240 px tall, so its room is the same both ways. */
#define CARD(k) "{\"type\":\"box\",\"id\":\"c" #k "\",\"width\":80,\"height\":240}"
static const char *const BOTH = CENTRED("{\"type\":\"row\",\"id\":\"view\",\"width\":100,\"height\":100,\"padding\":0,\"gap\":0,"
                                        "\"scroll\":\"both\",\"children\":[" CARD(0) "," CARD(1) "," CARD(2) "]}");
/* BOTH, its look picked by the state: a patch that moves `t` past 5 reads the row again where it stands. */
static const char *const PICKED = "{\"lumilang\":1,\"id\":\"room\",\"classes\":{\"calm\":{\"background-color\":\"cool\",\"padding\":0},"
                                  "\"hot\":{\"background-color\":\"ok\",\"padding\":0}},\"root\":{\"type\":\"col\",\"justify\":\"center\","
                                  "\"align\":\"center\",\"children\":[{\"type\":\"row\",\"id\":\"view\",\"width\":100,\"height\":100,"
                                  "\"gap\":0,\"scroll\":\"both\",\"class\":\"{t > 5 ? 'hot' : 'calm'}\",\"children\":[" CARD(0) "," CARD(1) "," CARD(2) "]}]}}";
/* One page 500 px tall that rests at 0, and a child placed by `at` 85 px down the view. */
static const char *const PLACED = CENTRED("{\"type\":\"box\",\"id\":\"view\",\"width\":80,\"height\":118,\"padding\":9,\"scroll\":\"y\","
                                          "\"scroll-snap\":\"child\",\"children\":[{\"type\":\"box\",\"id\":\"tall\",\"width\":40,\"height\":500},"
                                          "{\"type\":\"box\",\"id\":\"placed\",\"width\":20,\"height\":10,\"at\":[50,90]}]}");

/* A button scrolls and snaps as its object does once apply_scroll() makes it a scroller, the key on the node, in a class
 * or in a `when` size (main e94da5fb0's records): a button 100 px tall over two children 500 px tall. */
#define EVERY_SIZE(keys) "\"when\":{\"round\":" keys ",\"compact\":" keys ",\"regular\":" keys ",\"wide\":" keys ",\"portrait\":" keys ",\"landscape\":" keys "}"
#define SCROLLER(type, how, kids) "{\"lumilang\":1,\"id\":\"room\",\"classes\":{\"s\":{\"scroll\":\"y\"},\"sn\":{\"scroll\":\"y\",\"scroll-snap\":\"child\"}," \
    "\"f\":{\"background-color\":\"accent\"}},\"root\":{\"type\":\"col\",\"justify\":\"center\",\"align\":\"center\",\"children\":[{\"type\":\"" type "\"," \
    "\"id\":\"view\",\"width\":80,\"height\":100,\"padding\":0," how ",\"children\":[" kids "]}]}}"
#define TALLS "{\"type\":\"box\",\"id\":\"tall\",\"width\":40,\"height\":500,\"class\":\"f\"},{\"type\":\"box\",\"width\":40,\"height\":500,\"class\":\"f\"}"
static const struct { const char *what, *doc; bool snaps; } BUTTONS[] = {
    { "a button with scroll", SCROLLER("button", "\"scroll\":\"y\"", TALLS), false },
    { "a button with scroll and scroll-snap", SCROLLER("button", "\"scroll\":\"y\",\"scroll-snap\":\"child\"", TALLS), true },
    { "a button whose class scrolls", SCROLLER("button", "\"class\":\"s\"", TALLS), false },
    { "a button whose class scrolls and snaps", SCROLLER("button", "\"class\":\"sn\"", TALLS), true },
    { "a button whose size patch scrolls", SCROLLER("button", EVERY_SIZE("{\"scroll\":\"y\"}"), TALLS), false },
    { "a button whose size patch scrolls and snaps", SCROLLER("button", EVERY_SIZE("{\"scroll\":\"y\",\"scroll-snap\":\"child\"}"), TALLS), true },
};
/* A shapes group whose class scrolls (and snaps) and, to measure the lane against, a box scroller: each holds a fill
 * as wide as its content box. The group's shapes are laid out in its content box less the scrollbar lane, as the box's
 * children are (main's apply_scroll() pads the object); a group reads `scroll` from its class only (kind-keys.json): its own
 * node key stays unread: base behaviour, a named difference from main. */
#define WIDE_SHAPE "{\"type\":\"box\",\"class\":\"f\",\"width\":\"100%\",\"height\":\"100%\"}"
static const char *const SHAPES_SCROLL = SCROLLER("shapes", "\"class\":\"s\"", WIDE_SHAPE);
static const char *const SHAPES_SNAP = SCROLLER("shapes", "\"class\":\"sn\"", WIDE_SHAPE);
static const char *const SHAPES_STILL = SCROLLER("shapes", "\"class\":\"f\"", WIDE_SHAPE);
static const char *const SHAPES_OWN = SCROLLER("shapes", "\"scroll\":\"y\"", WIDE_SHAPE);
static const char *const BOX_LANE = SCROLLER("box", "\"scroll\":\"y\"", "{\"type\":\"box\",\"id\":\"wide\",\"width\":\"100%\",\"height\":20}");
/* Base behaviour, a named difference from main (main scrolls it): a captioned button keeps no scroll, its slot holds the caption. */
static const char *const CAPTIONED = SCROLLER("button", "\"scroll\":\"y\",\"text\":\"Go\"", TALLS);

static lumilang_dump_record_t row_of(const char *id)
{
    lumilang_dump_record_t row = { 0 };
    rig_record(id, &row);
    return row;
}

/* A finger down in the middle of record `id`, moved by (dx, dy) 10 px each 10 ms, held still and lifted: a sweep the lift starts is left running. */
static void drag_on(const char *id, int32_t dx, int32_t dy)
{
    lumilang_dump_record_t at = row_of(id);
    int32_t x = (at.area.x1 + at.area.x2) / 2, y = (at.area.y1 + at.area.y2) / 2;
    int steps = (int) LV_MAX(LV_ABS(dx), LV_ABS(dy)) / 10;
    rig_finger(x, y, true, rig_now() + 20);
    for (int step = 1; step <= steps; step++) rig_finger(x + dx * step / steps, y + dy * step / steps, true, rig_now() + 10);
    rig_finger(x + dx, y + dy, true, rig_now() + 150);
    rig_finger(x + dx, y + dy, false, rig_now() + 10);
}

/* A drag on the view, and the sweep after the lift left to end. */
static void swipe(int32_t dx, int32_t dy)
{
    drag_on("view", dx, dy);
    rig_run(rig_now() + SETTLE);
}

static void box_room(void)
{
    world();
    rig_load(BOX, NULL, &report);
    lumilang_dump_record_t view = row_of("view"), tall = row_of("tall");
    int32_t inset = tall.area.y1 - view.area.y1, overflow = 500 - (view.area.y2 - view.area.y1 + 1 - 2 * inset);
    snprintf(got, sizeof got, "view scrolls '%s' to %d, the child runs %d px past it", view.scroll, view.scroll_max, (int) overflow);
    expect("a box written to scroll down has room for the overflow of its taller child", !strcmp(view.scroll, "y") && view.scroll_max == overflow);
    swipe(0, -150);
    view = row_of("view");
    int32_t moved = tall.area.y1 - row_of("tall").area.y1;
    snprintf(got, sizeof got, "after a 150 px drag up the view is at %d and its child moved %d px, expected 140", view.scroll_at, (int) moved);
    /* The drag's first 10 px read is under the 2 mm slop (12 px at 150 dpi), which no scroller takes. */
    expect("a drag up the box scrolls it and moves its child with it", view.scroll_at == 140 && moved == 140);
}

static void both_ways(void)
{
    world();
    rig_load(BOTH, NULL, &report);
    lumilang_dump_record_t view = row_of("view"), card = row_of("c0");
    snprintf(got, sizeof got, "view scrolls '%s', %d px across", view.scroll, view.scroll_max);
    check("setup: a row written to scroll both ways has room across", !strcmp(view.scroll, "xy") && view.scroll_max > 0, got);
    swipe(0, -400);
    lumilang_dump_record_t down = row_of("c0");
    snprintf(got, sizeof got, "a drag up past the end moved the cards (%d,%d), expected (0,%d)", (int) (down.area.x1 - card.area.x1),
             (int) (down.area.y1 - card.area.y1), -view.scroll_max);
    expect("a drag down a row written to scroll both ways scrolls it down to the end of its content",
           down.area.x1 == card.area.x1 && down.area.y1 - card.area.y1 == -view.scroll_max);
    swipe(-400, 0);
    lumilang_dump_record_t both = row_of("c0");
    snprintf(got, sizeof got, "a drag left past the end then moved the cards (%d,%d), expected (%d,0)", (int) (both.area.x1 - down.area.x1),
             (int) (both.area.y1 - down.area.y1), -view.scroll_max);
    expect("a drag across it then scrolls it across and leaves it where it was down",
           both.area.y1 == down.area.y1 && both.area.x1 - down.area.x1 == -view.scroll_max);
}

static void kept_on_patch(void)
{
    world();
    rig_load(PICKED, "{\"t\":1}", &report);
    lumilang_dump_record_t card = row_of("c0");
    swipe(-400, 0);
    swipe(0, -60);   /* short of the end, so the two offsets differ and a swap of the axes shows */
    lumilang_dump_record_t dragged = row_of("c0");
    snprintf(got, sizeof got, "dragged left then up, the cards moved (%d,%d)", (int) (dragged.area.x1 - card.area.x1), (int) (dragged.area.y1 - card.area.y1));
    check("setup: a drag across then down moves a two-way row on both axes", dragged.area.x1 < card.area.x1 && dragged.area.y1 < card.area.y1, got);
    int builds = lumilang_builds_debug();
    lumilang_patch("{\"t\":9}", &report);
    rig_run(rig_now() + 5);
    lumilang_dump_record_t after = row_of("c0");
    snprintf(got, sizeof got, "the patch moved the cards (%d,%d), builds %d -> %d", (int) (after.area.x1 - dragged.area.x1),
             (int) (after.area.y1 - dragged.area.y1), builds, lumilang_builds_debug());
    expect("a patch that reads a two-way row again after a drag down leaves it where it was on both axes",
           after.area.x1 == dragged.area.x1 && after.area.y1 == dragged.area.y1 && builds == lumilang_builds_debug());
}

static void floating(void)
{
    world();
    rig_load(PLACED, NULL, &report);
    lv_area_t box, seen;
    lumilang_node_reveal("view", 80, &box, &seen);
    rig_run(rig_now() + SETTLE);
    int32_t was = row_of("view").scroll_at;
    swipe(0, -20);
    int32_t at = row_of("view").scroll_at;
    snprintf(got, sizeof got, "put at 80 (read %d), dragged 20 px up and held, rests at %d, expected 0", (int) was, (int) at);
    /* An `at` child is out of the flow: no page, so the only page, the tall one at 0, is the nearest. */
    expect("a child placed by `at` in a snapping box is no page", was == 80 && at == 0);
}

/* How far a row of the screen runs in the colour at its left end, from x. */
static int32_t run_from(int32_t x, int32_t y)
{
    uint16_t first = rig_pixel(x, y);
    int32_t end = x;
    while (end + 1 < 480 && rig_pixel(end + 1, y) == first) end++;
    return end;
}

static void buttons_scroll(void)
{
    for (size_t at = 0; at < sizeof BUTTONS / sizeof BUTTONS[0]; at++) {
        world();
        rig_load(BUTTONS[at].doc, NULL, &report);
        lumilang_dump_record_t view = row_of("view");
        snprintf(got, sizeof got, "%s: scrolls '%s', snaps '%s', %d px of room, takes a press %d", BUTTONS[at].what,
                 view.scroll ? view.scroll : "", view.snap ? view.snap : "", view.scroll_max, view.clickable);
        expect("a button written to scroll down does, with room for its content, snapping where written to",
               view.scroll && !strcmp(view.scroll, "y") && view.snap && !strcmp(view.snap, BUTTONS[at].snaps ? "y" : "")
               && view.clickable && view.scroll_max == 400);
        swipe(0, -150);
        int32_t now = row_of("view").scroll_at;
        snprintf(got, sizeof got, "%s: after a 150 px drag up it is at %d", BUTTONS[at].what, (int) now);
        expect("a drag up a scrolling button scrolls it 140 px, a snapping one rests on a page (0 or 400)",
               BUTTONS[at].snaps ? now == 0 || now == 400 : now == 140);
    }
}

/* main's button object: its press look darkens what it holds while the finger is down, and its scrollbar runs in its
 * last columns (a button takes none of the theme's scrollbar padding). */
static void button_press_and_bar(void)
{
    world();
    rig_load(BUTTONS[0].doc, NULL, &report);
    lumilang_dump_record_t view = row_of("view"), tall = row_of("tall");
    int32_t x = (tall.area.x1 + tall.area.x2) / 2, y = (view.area.y1 + view.area.y2) / 2;
    rig_run(rig_now() + 50);
    uint16_t rest = rig_pixel(x, y);
    rig_finger(x, y, true, rig_now() + 20);
    rig_run(rig_now() + 300);
    uint16_t pressed = rig_pixel(x, y);
    rig_finger(x, y, false, rig_now() + 10);
    rig_run(rig_now() + SETTLE);
    snprintf(got, sizeof got, "a child of a scrolling button: %04x at rest, %04x pressed, %04x lifted", rest, pressed, rig_pixel(x, y));
    expect("a pressed scrolling button darkens what it holds, and the lift takes it off", pressed != rest && rig_pixel(x, y) == rest);
    rig_finger(x, y, true, rig_now() + 20);   /* the bar shows while a drag holds it */
    for (int step = 1; step <= 10; step++) rig_finger(x, y - 10 * step, true, rig_now() + 10);
    uint16_t ground = rig_pixel(view.area.x2 + 40, view.area.y1 + 2);   /* the screen beside the button */
    int bar_rows = 0, beside_rows = 0;   /* main draws 16 bar rows at view y 20..35 after this drag (dump, 480x320) */
    for (int32_t row = view.area.y1; row <= view.area.y2; row++) {
        bar_rows += rig_pixel(view.area.x2, row) != ground;
        beside_rows += rig_pixel(view.area.x2 - 20, row) != ground;
    }
    snprintf(got, sizeof got, "the last column of a scrolled button: %d rows off the ground, 20 px in: %d rows", bar_rows, beside_rows);
    rig_finger(x, y - 100, false, rig_now() + 10);
    rig_run(rig_now() + SETTLE);
    expect("a scrolling button's bar runs down its last column, and none of it sits 20 px in", bar_rows > 0 && beside_rows == 0);
}

static void captioned_button(void)
{
    world();
    rig_load(CAPTIONED, NULL, &report);
    lumilang_dump_record_t view = row_of("view");
    snprintf(got, sizeof got, "a captioned button with scroll: scrolls '%s'", view.scroll ? view.scroll : "");
    expect("a button that states a caption keeps no scroll", view.scroll && !view.scroll[0]);
}

static const char *text_of(const char *text) { return text ? text : ""; }

static void shapes_scroll(void)
{
    world();
    rig_load(BOX_LANE, NULL, &report);
    int32_t lane = row_of("view").area.x2 - row_of("wide").area.x2;   /* the box scroller's lane: its padding is 0 */
    const char *const docs[] = { SHAPES_SCROLL, SHAPES_SNAP };
    const char *const snaps[] = { "", "y" };
    for (int at = 0; at < 2; at++) {
        world();
        rig_load(docs[at], NULL, &report);
        rig_run(rig_now() + 50);
        lumilang_dump_record_t view = row_of("view");
        int32_t y = (view.area.y1 + view.area.y2) / 2, end = run_from(view.area.x1, y);
        snprintf(got, sizeof got, "a shapes group whose class scrolls: scrolls '%s', snaps '%s', takes a press %d; its fill ends %d px "
                 "before its right edge, a box scroller's lane is %d", text_of(view.scroll), text_of(view.snap), view.clickable,
                 (int) (view.area.x2 - end), (int) lane);
        expect("a shapes group whose class scrolls takes the press and lays its shapes out short of the scrollbar lane",
               view.scroll && !strcmp(view.scroll, "y") && view.snap && !strcmp(view.snap, snaps[at]) && view.clickable
               && lane > 0 && view.area.x2 - end == lane);
    }
    world();
    rig_load(SHAPES_STILL, NULL, &report);
    rig_run(rig_now() + 50);
    lumilang_dump_record_t still = row_of("view");
    int32_t full = run_from(still.area.x1, (still.area.y1 + still.area.y2) / 2);
    world();
    rig_load(SHAPES_OWN, NULL, &report);
    rig_run(rig_now() + 50);
    lumilang_dump_record_t own = row_of("view");
    int32_t kept = run_from(own.area.x1, (own.area.y1 + own.area.y2) / 2);
    snprintf(got, sizeof got, "a still group's fill ends at %d of %d; one with its own scroll: scrolls '%s', ends at %d", (int) full,
             (int) still.area.x2, text_of(own.scroll), (int) kept);
    expect("a group that does not scroll, or states scroll on its own node, keeps its shapes the full width", full == still.area.x2
           && own.scroll && !own.scroll[0] && kept == own.area.x2);
}

/* A patch that takes a record's scroll away while its sweep or bar fade runs: the animation goes with the scroll. A
 * button's slot holds its scroller until the scroll is off, then its caption, which a late sweep frame would overwrite;
 * a rebuilt screen frees the record an animation still holds. The class picks the scroll from the state, as a patch moves it. */
#define KID(index, tall) "{\"type\":\"button\",\"id\":\"kid" #index "\",\"text\":\"k" #index "\",\"width\":60,\"height\":" #tall \
    ",\"on\":{\"tap\":{\"set\":{\"t\":\"{t}\"}}}}"
#define PICKED_BUTTON(tall, pick) "{\"lumilang\":1,\"id\":\"swept\",\"classes\":{\"sc\":{\"scroll\":\"y\"},\"sn\":{\"scroll\":\"y\",\"scroll-snap\":\"child\"}," \
    "\"off\":{\"padding\":0}},\"root\":{\"type\":\"col\",\"justify\":\"center\",\"align\":\"center\",\"children\":[{\"type\":\"button\",\"id\":\"sub\"," \
    "\"width\":120,\"height\":" #tall ",\"padding\":0,\"class\":\"" pick "\",\"children\":[" KID(0, 130) "," KID(1, 170) "," KID(2, 210) "]}]}}"

/* Whether the checks that follow a patch may run: a sweep left running writes the record's slot at its next frame. */
static bool swept_clear(const char *what, int ran, int left)
{
    snprintf(got, sizeof got, "%d sweep(s) ran before the patch, %d after it", ran, left);
    expect(what, ran > 0 && left == 0);
    return left == 0;
}

static void caption_after_scroll_off(void)
{
    rig_run(rig_now() + SETTLE);
    lumilang_dump_record_t view = row_of("sub");
    snprintf(got, sizeof got, "after the sweep's time: scrolls '%s', text '%s'", text_of(view.scroll), text_of(view.text));
    expect("a button that stopped scrolling holds no scroller where its caption is", !text_of(view.scroll)[0] && !text_of(view.text)[0]);
}

static void button_scroll_off_in_focus_sweep(void)
{
    world();
    lumilang_focus_start(true, false);   /* animated: a focus move sweeps the scrollers above it */
    rig_load(PICKED_BUTTON(100, "{t > 5 ? 'sc' : 'off'}"), "{\"t\":9}", &report);
    int ran = rig_sweeps();
    lumilang_patch("{\"t\":2}", &report);
    if (swept_clear("a patch that takes a button's scroll away ends the sweep the keypad's focus began", ran, rig_sweeps())) caption_after_scroll_off();
}

static void button_scroll_off_in_snap_sweep(void)
{
    world();
    lumilang_focus_start(false, true);   /* a key comes first, as the touch drag below scrolls the button only once the keypad's focus is up */
    rig_load(PICKED_BUTTON(140, "{t > 5 ? 'sn' : 'off'}"), "{\"t\":7,\"label\":\"b\"}", &report);
    (void) lumilang_focus_key(LUMILANG_KEY_PREV);
    rig_run(rig_now() + 5);
    drag_on("kid1", 0, -300);
    int ran = rig_sweeps();
    lumilang_patch("{\"t\":2}", &report);
    if (swept_clear("a patch that takes a snapping button's scroll away ends the sweep after its lift", ran, rig_sweeps())) caption_after_scroll_off();
}

/* A list of rows that scroll where their item says so; a patch moves the items under them and reads each row again (a rebuild
 * frees the records the same way a dropped screen does). */
static const char *const ROWS = "{\"lumilang\":1,\"id\":\"rows\",\"classes\":{\"sc\":{\"scroll\":\"y\"},\"off\":{\"padding\":0},\"f\":{\"background-color\":\"accent\"}},"
    "\"root\":{\"type\":\"col\",\"children\":[{\"type\":\"col\",\"id\":\"lst\",\"height\":400,\"scroll\":\"y\",\"each\":{\"$\":\"items\",\"limit\":40,\"overscan\":1},"
    "\"children\":[{\"type\":\"button\",\"id\":\"row\",\"width\":40,\"height\":300,\"on\":{\"tap\":{\"set\":{\"t\":\"{t + 4}\"}}},\"children\":["
    "{\"type\":\"box\",\"width\":40,\"height\":2000,\"class\":\"f\"},{\"type\":\"box\",\"width\":40000,\"height\":20,\"class\":\"f\"},"
    "{\"type\":\"box\",\"width\":40,\"height\":500,\"class\":\"f\"}],\"class\":\"{.sel ? 'sc' : 'off'}\"}]}]}}";
#define ITEM(index, picked) "{\"name\":\"n" #index "\",\"sel\":" #picked ",\"n\":" #index "}"
static const char *const ROWS_STATE = "{\"t\":6,\"label\":\"a\",\"items\":[" ITEM(0, 1) "," ITEM(1, 1) "," ITEM(2, 0) "," ITEM(3, 0) "," ITEM(4, 0) "," ITEM(5, 0)
    "," ITEM(6, 0) "," ITEM(7, 1) "]}";

static void row_scroll_off_before_screen_drop(void)
{
    world();
    rig_load(ROWS, ROWS_STATE, &report);
    drag_on("lst", -60, 150);
    int ran = rig_sweeps();
    lumilang_patch("{\"t\":8}", &report);
    int left = rig_sweeps();
    snprintf(got, sizeof got, "%d sweep(s) ran before the patch, %d after it", ran, left);
    expect("a patch that takes a row's scroll away ends its sweep and bar fade, so none is left to fire on the freed record", ran > 0 && left == 0);
    if (left) return;
    rig_screen_replace();
    rig_run(rig_now() + SETTLE);
}

/* A column whose class picks a snapping scroll over three pages, each as tall as its view. */
#define PAGE(index) "{\"type\":\"box\",\"id\":\"page" #index "\",\"width\":40,\"height\":100}"
static const char *const PAGED = "{\"lumilang\":1,\"id\":\"paged\",\"classes\":{\"sn\":{\"scroll\":\"y\",\"scroll-snap\":\"child\"},\"off\":{\"padding\":0}},"
    "\"root\":{\"type\":\"col\",\"justify\":\"center\",\"align\":\"center\",\"children\":[{\"type\":\"col\",\"id\":\"sub\",\"width\":80,\"height\":100,"
    "\"padding\":0,\"class\":\"{t > 5 ? 'sn' : 'off'}\",\"children\":[" PAGE(0) "," PAGE(1) "," PAGE(2) "]}]}}";

static void column_scroll_off_under_a_finger(void)
{
    world();
    rig_load(PAGED, "{\"t\":7}", &report);
    lumilang_dump_record_t view = row_of("sub");
    int32_t x = (view.area.x1 + view.area.x2) / 2, y = (view.area.y1 + view.area.y2) / 2;
    rig_finger(x, y, true, rig_now() + 20);
    for (int step = 1; step <= 4; step++) rig_finger(x, y - 10 * step, true, rig_now() + 10);
    int32_t held = row_of("sub").scroll_at;
    lumilang_patch("{\"t\":2}", &report);
    rig_finger(x, y - 40, true, rig_now() + 10);
    rig_finger(x, y - 40, false, rig_now() + 10);
    snprintf(got, sizeof got, "the finger had scrolled it to %d; after the patch took the scroll away and the lift %d sweep(s) run", (int) held, rig_sweeps());
    expect("a column whose scroll a patch takes away under the finger sweeps nowhere at the lift", held > 0 && rig_sweeps() == 0);
}

/* A page that hides under a finger dragging a record in it: the records past the page's mark are cut, and the finger's next
 * moves and its lift must not read the scroller the cut took. A reader of the one before the records is a heap overflow only a
 * sanitizer sees (test_lumilang_scroll_room.py builds with one). The subject scrolls by its class or by its own key. */
#define PAGED(subject) "{\"lumilang\":1,\"id\":\"paged\",\"classes\":{\"sc\":{\"scroll\":\"y\"},\"scb\":{\"scroll\":\"both\"},\"off\":{\"padding\":0}," \
    "\"f\":{\"background-color\":\"accent\"}},\"root\":{\"type\":\"col\",\"children\":[{\"type\":\"col\",\"id\":\"pg1\",\"hidden\":\"{pg != 1}\",\"children\":[" \
    subject ",{\"type\":\"label\",\"text\":\"page one\"}]},{\"type\":\"col\",\"id\":\"pg2\",\"hidden\":\"{pg != 2}\",\"children\":[{\"type\":\"button\"," \
    "\"id\":\"sub2\",\"width\":100,\"height\":140,\"padding\":0,\"class\":\"{t > 5 ? 'scb' : 'sc'}\",\"children\":[{\"type\":\"box\",\"width\":600," \
    "\"height\":700,\"class\":\"f\"}]}]}]}}"
#define PICKED(kind) "{\"type\":\"" kind "\",\"id\":\"sub\",\"width\":200,\"height\":80,\"padding\":4,\"class\":\"{t > 5 ? 'scb' : 'sc'}\"," \
    "\"on\":{\"tap\":{\"set\":{\"t\":\"{t > 5 ? 2 : 9}\"}}},\"children\":[{\"type\":\"box\",\"width\":300,\"height\":700,\"class\":\"f\"}]}"
static const char *const PAGED_BUTTON = PAGED(PICKED("button"));
static const char *const PAGED_BOX = PAGED(PICKED("box"));
static const char *const PAGED_STATIC = PAGED("{\"type\":\"box\",\"id\":\"sub\",\"width\":200,\"height\":80,\"padding\":4,\"scroll\":\"y\"," \
    "\"on\":{\"tap\":{\"set\":{\"t\":\"{t > 5 ? 2 : 9}\"}}},\"children\":[{\"type\":\"box\",\"width\":300,\"height\":700,\"class\":\"f\"}]}");

static void page_hidden_under_drag(const char *what, const char *doc)
{
    world();
    rig_load(doc, "{\"t\":7,\"label\":\"\",\"pg\":1}", &report);
    lumilang_dump_record_t sub = row_of("sub");
    int32_t x = (sub.area.x1 + sub.area.x2) / 2, y = (sub.area.y1 + sub.area.y2) / 2;
    rig_finger(x, y, true, rig_now() + 20);
    rig_finger(x, y - 40, true, rig_now() + 10);
    lumilang_patch("{\"pg\":2}", &report);
    rig_run(rig_now() + 5);
    rig_finger(x, y - 80, true, rig_now() + 10);
    rig_finger(x, y - 80, false, rig_now() + 10);
    rig_run(rig_now() + SETTLE);
    lumilang_dump_record_t shown;
    bool second = rig_record("sub2", &shown), first = rig_record("sub", &shown);
    snprintf(got, sizeof got, "%s: page two's record shows %d, page one's %d", what, second, first);
    expect("a page hidden under a finger that scrolls a record in it lets the finger move on and lift", second && !first);
}

static void page_hidden_under_button_drag(void) { page_hidden_under_drag("a button that scrolls by its class", PAGED_BUTTON); }
static void page_hidden_under_box_drag(void) { page_hidden_under_drag("a box that scrolls by its class", PAGED_BOX); }
static void page_hidden_under_static_drag(void) { page_hidden_under_drag("a box written to scroll", PAGED_STATIC); }

/* The press that scrolled is no tap and no hold: an ancestor of the page that takes the press (a col with `on`) hears nothing
 * from a drag whose scroller the page's hiding cut, at the lift or under a finger held still. A plain build sees it. */
#define ANCESTOR(gesture, value) "{\"lumilang\":1,\"id\":\"ancestor\",\"classes\":{\"f\":{\"background-color\":\"accent\"}},\"root\":{\"type\":\"col\"," \
    "\"id\":\"root\",\"on\":{\"" gesture "\":{\"set\":{\"msg\":\"" value "\"}}},\"children\":[{\"type\":\"col\",\"id\":\"pg1\",\"hidden\":\"{pg != 1}\"," \
    "\"children\":[{\"type\":\"box\",\"id\":\"sub\",\"width\":200,\"height\":80,\"scroll\":\"y\",\"children\":[{\"type\":\"box\",\"width\":300," \
    "\"height\":700,\"class\":\"f\"}]},{\"type\":\"label\",\"text\":\"page one\"}]},{\"type\":\"col\",\"id\":\"pg2\",\"hidden\":\"{pg != 2}\"," \
    "\"children\":[{\"type\":\"label\",\"text\":\"page two\"}]},{\"type\":\"label\",\"id\":\"lbl\",\"text\":\"{msg}\"}]}}"

/* The finger down in the middle of `sub` and moved 40 px up, the drag begun; its position in x, y. */
static void drag_sub_begun(int32_t *x, int32_t *y)
{
    lumilang_dump_record_t sub = row_of("sub");
    *x = (sub.area.x1 + sub.area.x2) / 2;
    *y = (sub.area.y1 + sub.area.y2) / 2;
    rig_finger(*x, *y, true, rig_now() + 20);
    rig_finger(*x, *y - 40, true, rig_now() + 10);
}

static void ancestor_after_cut(const char *what, const char *doc, uint32_t held_ms)
{
    world();
    rig_load(doc, "{\"msg\":\"-\",\"pg\":1}", &report);
    snprintf(got, sizeof got, "the label reads '%s'", rig_text("lbl"));
    check("setup: the label shows its state before the press", !strcmp(rig_text("lbl"), "-"), got);
    int32_t x, y;
    drag_sub_begun(&x, &y);
    lumilang_patch("{\"pg\":2,\"msg\":\"-\"}", &report);   /* a patch without msg blanks the label, which reads as no tap */
    rig_run(rig_now() + held_ms + 5);
    if (held_ms) rig_finger(x, y - 50, true, rig_now() + 10);
    rig_finger(x, y - 50, false, rig_now() + 10);
    rig_run(rig_now() + SETTLE);
    snprintf(got, sizeof got, "%s: the label reads '%s'", what, rig_text("lbl"));
    expect("a drag whose scroller a hidden page took fires no tap or hold of the node above the page", !strcmp(rig_text("lbl"), "-"));
}

static void page_hidden_under_drag_fires_no_ancestor(void)
{
    ancestor_after_cut("the lift of a drag", ANCESTOR("tap", "tapped"), 0);
    ancestor_after_cut("a finger held still", ANCESTOR("hold", "held"), 700);
}

/* An outer scroller that takes the press (it has an `on.tap`) and survives the cut: a page hidden before the finger's first move leaves the press to it, so the drag scrolls it;
 * one hidden once a drag has begun leaves the finger no scroller (LVGL's object path acts the same in both orders). */
#define OUTERED "{\"lumilang\":1,\"id\":\"outered\",\"classes\":{\"f\":{\"background-color\":\"accent\"}},\"root\":{\"type\":\"col\",\"children\":[" \
    "{\"type\":\"col\",\"id\":\"outer\",\"height\":200,\"scroll\":\"y\",\"on\":{\"tap\":{\"set\":{\"msg\":\"tapped\"}}},\"children\":[{\"type\":\"box\",\"width\":10,\"height\":100},{\"type\":\"col\",\"id\":\"pg1\",\"hidden\":\"{pg != 1}\"," \
    "\"children\":[{\"type\":\"box\",\"id\":\"sub\",\"width\":200,\"height\":80,\"scroll\":\"y\",\"children\":[{\"type\":\"box\",\"width\":300," \
    "\"height\":700,\"class\":\"f\"}]}]},{\"type\":\"col\",\"id\":\"pg2\",\"hidden\":\"{pg != 2}\",\"children\":[{\"type\":\"label\",\"text\":\"page two\"}]}," \
    "{\"type\":\"box\",\"width\":300,\"height\":700,\"class\":\"f\"}]}]}}"

/* The outer scroller's offset after a finger moved 40 px three times up from `sub` (below a 100 px spacer, so the finger has room to go up), a patch hiding page one before the first move or after it. */
static int outer_offset_after_hide(bool hidden_before_first_move)
{
    world();
    rig_load(OUTERED, "{\"pg\":1}", &report);
    lumilang_dump_record_t sub = row_of("sub");
    int32_t x = (sub.area.x1 + sub.area.x2) / 2, y = (sub.area.y1 + sub.area.y2) / 2;
    rig_finger(x, y, true, rig_now() + 20);
    if (hidden_before_first_move) lumilang_patch("{\"pg\":2}", &report);
    for (int step = 1; step <= 3; step++) {
        rig_finger(x, y - 40 * step, true, rig_now() + 10);
        if (!hidden_before_first_move && step == 1) lumilang_patch("{\"pg\":2}", &report);
    }
    rig_finger(x, y - 120, false, rig_now() + 10);
    rig_run(rig_now() + SETTLE);
    return row_of("outer").scroll_at;
}

static void page_hidden_before_the_drag_hands_it_on(void)
{
    int before = outer_offset_after_hide(true), during = outer_offset_after_hide(false);
    snprintf(got, sizeof got, "the outer scroller reads %d px when the page hides before the first move, %d px when it hides after it", before, during);
    expect("a page hidden before a drag begins lets the outer scroller take it, one hidden under the drag leaves it none", before > 0 && during == 0);
}

/* A page shown again under the finger puts a new record in the slot the cut one held: the finger must not scroll it. */
static void page_shown_again_under_drag_scrolls_nothing(void)
{
    world();
    rig_load(ANCESTOR("tap", "tapped"), "{\"msg\":\"-\",\"pg\":1}", &report);
    int32_t x, y;
    drag_sub_begun(&x, &y);
    lumilang_patch("{\"pg\":2,\"msg\":\"-\"}", &report);
    rig_finger(x, y - 60, true, rig_now() + 10);
    lumilang_patch("{\"pg\":1,\"msg\":\"-\"}", &report);
    rig_finger(x, y - 100, true, rig_now() + 10);
    rig_finger(x, y - 140, true, rig_now() + 10);
    lumilang_dump_record_t again = row_of("sub");
    rig_finger(x, y - 140, false, rig_now() + 10);
    snprintf(got, sizeof got, "the record a shown-again page puts in the cut one's slot scrolled to %d px", again.scroll_at);
    expect("a page shown again under a finger that dragged its old record is not scrolled by that finger", again.scroll_at == 0);
}

RUN_ALL(box_room, both_ways, kept_on_patch, floating, buttons_scroll, button_press_and_bar, captioned_button, shapes_scroll,
        button_scroll_off_in_focus_sweep, button_scroll_off_in_snap_sweep, row_scroll_off_before_screen_drop,
        column_scroll_off_under_a_finger, page_hidden_under_button_drag, page_hidden_under_box_drag, page_hidden_under_static_drag,
        page_hidden_under_drag_fires_no_ancestor, page_hidden_before_the_drag_hands_it_on, page_shown_again_under_drag_scrolls_nothing)
