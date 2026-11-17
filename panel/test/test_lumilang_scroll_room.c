/* UI-5: a node written to scroll gets room for the content past its view on every axis it scrolls, on the records
 * build, driven by a finger. Expectations come from SPEC "Scroll" and "Place by position: `at`". @req UI-5 */
#include "lumilang_records_rig.h"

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

static lumilang_dump_record_t row_of(const char *id)
{
    lumilang_dump_record_t row = { 0 };
    rig_record(id, &row);
    return row;
}

/* A finger down in the view's middle, moved by (dx, dy) 10 px each 10 ms, held still, lifted, and the sweep left to end. */
static void swipe(int32_t dx, int32_t dy)
{
    lumilang_dump_record_t view = row_of("view");
    int32_t x = (view.area.x1 + view.area.x2) / 2, y = (view.area.y1 + view.area.y2) / 2;
    int steps = (int) LV_MAX(LV_ABS(dx), LV_ABS(dy)) / 10;
    rig_finger(x, y, true, rig_now() + 20);
    for (int step = 1; step <= steps; step++) rig_finger(x + dx * step / steps, y + dy * step / steps, true, rig_now() + 10);
    rig_finger(x + dx, y + dy, true, rig_now() + 150);
    rig_finger(x + dx, y + dy, false, rig_now() + 10);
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

RUN_ALL(box_room, both_ways, kept_on_patch, floating)
