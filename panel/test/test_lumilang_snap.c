/* UI-5: a snapping scroller's lift rests on a page at most one from the page the swipe began on, along the axis it
 * scrolls; on the records build, driven by a finger. Expectations come from UI-5 and SPEC "Scroll". @req UI-5 */
#include <stdlib.h>

#include "lumilang_records_rig.h"

#define SPAN 100   /* a page's extent and the view's, so page k rests at scroll k * SPAN */
#define SETTLE 1000   /* ms for the sweep after a lift to end */

static char got[200];
static lumilang_report_t report;

#define PAGE(k, size) "{\"type\":\"box\",\"id\":\"p" #k "\"," size ",\"hidden\":\"{gone == " #k "}\"}"
#define PAGES(size) PAGE(0, size) "," PAGE(1, size) "," PAGE(2, size) "," PAGE(3, size) "," PAGE(4, size)
/* The pager centred on the screen, its view one page across the axis it scrolls (padding 9 each side). */
#define DOC(kind, axis, box, size) \
    "{\"lumilang\":1,\"id\":\"snap\",\"root\":{\"type\":\"col\",\"justify\":\"center\",\"align\":\"center\",\"children\":[" \
    "{\"type\":\"" kind "\",\"id\":\"pager\"," box ",\"padding\":9,\"gap\":0,\"scroll\":\"" axis "\"," \
    "\"scroll-snap\":\"child\",\"children\":[" PAGES(size) "]}]}}"

static const char *const ROW = DOC("row", "x", "\"width\":118,\"height\":80", "\"width\":100,\"height\":40");
static const char *const COL = DOC("col", "y", "\"width\":80,\"height\":118", "\"width\":40,\"height\":100");
static const char *const BOTH = DOC("row", "both", "\"width\":133,\"height\":80", "\"width\":100,\"height\":40");
/* One page 500 px tall that rests at 0, and a child placed by `at` 85 px down it. */
static const char *const PLACED =
    "{\"lumilang\":1,\"id\":\"snap\",\"root\":{\"type\":\"col\",\"justify\":\"center\",\"align\":\"center\",\"children\":["
    "{\"type\":\"box\",\"id\":\"pager\",\"width\":80,\"height\":118,\"padding\":9,\"scroll\":\"y\",\"scroll-snap\":\"child\","
    "\"children\":[{\"type\":\"box\",\"id\":\"tall\",\"width\":40,\"height\":500},"
    "{\"type\":\"box\",\"id\":\"placed\",\"width\":20,\"height\":10,\"at\":[50,90]}]}]}}";

static lumilang_dump_record_t pager(void)
{
    lumilang_dump_record_t row = { 0 };
    rig_record("pager", &row);
    return row;
}

static void build(const char *doc, const char *state)
{
    world();
    rig_load(doc, state, &report);
    lumilang_dump_record_t row;
    check("setup: the document built", rig_record("pager", &row), "no pager is shown");
}

/* A claim a records gap keeps from arising: WAIT, unless LUMILANG_WAITING=1 runs it. */
static bool waits(const char *claim, const char *gap)
{
    if (getenv("LUMILANG_WAITING")) return false;
    printf("  WAIT  %s (a records gap: %s, display-fleet#4178); LUMILANG_WAITING=1 runs it\n", claim, gap);
    return true;
}

/* The pager put at `offset` by no finger, as the control channel's SCROLLTO puts it, and left to settle. */
static void put(int32_t offset)
{
    lv_area_t box, seen;
    lumilang_node_reveal("pager", offset, &box, &seen);
    rig_run(rig_now() + SETTLE);
}

/* A finger down on the pager's side away from (dx, dy), moved there 10 px each 10 ms and lifted: at once (a throw), or
 * held still first (`still`, no speed left at the lift). */
static void drag(int32_t dx, int32_t dy, bool still)
{
    lumilang_dump_record_t box = pager();
    int32_t x = dx < 0 ? box.area.x2 - 4 : dx > 0 ? box.area.x1 + 4 : (box.area.x1 + box.area.x2) / 2;
    int32_t y = dy < 0 ? box.area.y2 - 4 : dy > 0 ? box.area.y1 + 4 : (box.area.y1 + box.area.y2) / 2;
    int steps = (int) LV_MAX(LV_ABS(dx), LV_ABS(dy)) / 10;
    rig_finger(x, y, true, rig_now() + 20);
    for (int step = 1; step <= steps; step++) rig_finger(x + dx * step / steps, y + dy * step / steps, true, rig_now() + 10);
    if (still) rig_finger(x + dx, y + dy, true, rig_now() + 150);
    rig_finger(x + dx, y + dy, false, rig_now() + 10);
}

static bool rests(const char *what, int32_t from, int32_t dx, int32_t dy, bool still, int32_t want)
{
    put(from);
    int32_t was = pager().scroll_at;
    drag(dx, dy, still);
    rig_run(rig_now() + SETTLE);
    int32_t at = pager().scroll_at;
    snprintf(got, sizeof got, "%s: put at %d (read %d), dragged (%d,%d)%s, rests at %d, expected %d", what, (int) from,
             (int) was, (int) dx, (int) dy, still ? " and held" : "", (int) at, (int) want);
    return was == from && at == want;
}

/* Where page `id` sits on the screen across the pager's axis: its top for a row, its left for a col. */
static int32_t across(const char *id, bool row)
{
    lumilang_dump_record_t page;
    return rig_record(id, &page) ? (row ? page.area.y1 : page.area.x1) : -1;
}

static void setup_axis(const char *what, const char *axis, bool row)
{
    lumilang_dump_record_t box = pager(), first;
    rig_record("p0", &first);
    int32_t inset = row ? first.area.x1 - box.area.x1 : first.area.y1 - box.area.y1;
    snprintf(got, sizeof got, "pager scrolls '%s', snaps '%s', goes to %d; p0 is %d px in", box.scroll, box.snap,
             box.scroll_max, (int) inset);
    check(what, !strcmp(box.scroll, axis) && !strcmp(box.snap, axis) && box.scroll_max == 4 * SPAN && inset == 9, got);
}

static void horizontal(void)
{
    build(ROW, "{\"gone\":-1}");
    setup_axis("setup: the pager has a left padding, scrolls and snaps across, its pages a view apart", "x", true);
    /* UI-5: a fast swipe settles on the next card, not past it. */
    expect("a throw past the next page from page 1 stops at page 2", rests("forward", 100, -280, 0, false, 200));
    /* UI-5: one page per swipe, backwards too. */
    expect("a throw back past the previous page from page 3 stops at page 2", rests("back", 300, 280, 0, false, 200));
    /* SPEC: the child nearest the start is aligned to it when the finger lifts. */
    expect("a release between the neighbours rests on the nearest page", rests("short", 100, -35, 0, true, 100));
    /* UI-5 and SPEC: the page "nearest the container's start" is the swipe's page: 130 is nearer 100 than 200. */
    expect("a swipe begun nearer page 1 than page 2 counts from page 1", rests("nearest", 130, -280, 0, false, 200));
    expect("a swipe begun nearer page 2 than page 1 counts from page 2", rests("nearest", 170, 280, 0, false, 100));
    /* The ends have no neighbour on one side: the first page cannot be thrown back, the last cannot go on. */
    expect("a throw forward from the first page stops at the second", rests("first", 0, -280, 0, false, 100));
    expect("a throw back from the last page stops at the one before", rests("last", 400, 280, 0, false, 300));
    expect("a release on the last page stays", rests("rest", 400, -60, 0, false, 400));
    /* UI-5: a row scrolls across, so a finger's travel down it moves no page. */
    int32_t top = across("p2", true);
    bool paged = rests("diagonal", 100, -280, 60, false, 200);
    expect("travel down a row is not judged: its pages stay where they were", paged && across("p2", true) == top);
}

static void vertical(void)
{
    build(COL, "{\"gone\":-1}");
    setup_axis("setup: the pager has a top padding, scrolls and snaps down, its pages a view apart", "y", false);
    expect("a throw down past the next page stops at it", rests("down", 100, 0, -150, false, 200));
    expect("a throw up past the previous page stops at it", rests("up", 300, 0, 150, false, 200));
    int32_t left = across("p2", false);
    bool paged = rests("diagonal", 100, 150, -150, false, 200);
    expect("travel across a col is not judged: its pages stay where they were", paged && across("p2", false) == left);
}

static void both(void)
{
    build(BOTH, "{\"gone\":-1}");
    lumilang_dump_record_t box = pager();
    snprintf(got, sizeof got, "pager scrolls '%s', snaps '%s', goes to %d", box.scroll, box.snap, box.scroll_max);
    check("setup: a row written to scroll both ways scrolls and snaps both",
          !strcmp(box.scroll, "xy") && !strcmp(box.snap, "xy") && box.scroll_max == 4 * SPAN, got);
    /* UI-5: every axis a scroller scrolls snaps; a row's content has no room down it, so its flow is the one judged. */
    int32_t top = across("p2", true);
    bool thrown = rests("diagonal", 100, -280, -60, false, 200);
    expect("both axes are held, each to its own page", thrown && across("p2", true) == top);
    bool held = rests("mixed", 200, 35, -30, true, 200);
    expect("one axis inside its neighbours, the other thrown", held && across("p2", true) == top);
}

static void not_pages(void)
{
    /* A hidden page takes no place in the row and is no rest position: page 2 hidden, page 3 rests at 200. */
    build(ROW, "{\"gone\":2}");
    expect("a hidden child is no page", rests("hidden", 100, -280, 0, false, 200) && across("p2", true) < 0);
    /* Began at 190, the nearest shown page is page 3 at 200, so a throw back rests one page before it. */
    expect("a swipe is counted from a visible page", rests("from visible", 190, 280, 0, false, 100));
    /* A child placed by `at` sits outside the flow, so it is no page either: the only page rests at 0. */
    build(PLACED, "{}");
    if (!waits("a floating child is no page", "a scrolling box's content gives it no room to scroll"))
        expect("a floating child is no page", rests("floating", 0, 0, -60, true, 0));
}

static void one_press(void)
{
    build(ROW, "{\"gone\":-1}");
    /* UI-5: one page per swipe, counted from the press; a patch mid-drag does not begin it again from page 1. */
    put(0);
    lumilang_dump_record_t box = pager();
    int32_t x = box.area.x2 - 4, y = (box.area.y1 + box.area.y2) / 2;
    rig_finger(x, y, true, rig_now() + 20);
    for (int step = 1; step <= 12; step++) rig_finger(x - step * 10, y, true, rig_now() + 10);
    lumilang_patch("{\"gone\":-2}", &report);
    for (int step = 13; step <= 28; step++) rig_finger(x - step * 10, y, true, rig_now() + 10);
    rig_finger(x - 280, y, false, rig_now() + 10);
    rig_run(rig_now() + SETTLE);
    snprintf(got, sizeof got, "rests at %d, expected 100", (int) pager().scroll_at);
    expect("a patch in one press does not move where the swipe began", pager().scroll_at == 100);

    /* A scroll that is not a finger's (the control channel's, an into-view) is not a swipe. */
    put(250);
    snprintf(got, sizeof got, "rests at %d, expected 250", (int) pager().scroll_at);
    expect("a scroll nobody's finger is on is left alone", pager().scroll_at == 250);

    /* A press a hold took never reaches its throw: the next swipe counts from its own start, not the taken one's. */
    put(100);
    rig_finger(x, y, true, rig_now() + 20);
    for (int step = 1; step <= 6; step++) rig_finger(x - step * 10, y, true, rig_now() + 10);
    rig_press_taken();
    rig_finger(x - 60, y, false, rig_now() + 10);
    rig_run(rig_now() + SETTLE);
    expect("a drag LVGL reset is not judged by the next throw", rests("after taken", 300, -280, 0, false, 400));

    /* UI-5: a swipe begun while the last one still sweeps is judged at its lift: it rests on a page, at most one on. */
    put(0);
    drag(-40, 0, false);
    bool sweeping = pager().scrolling;
    drag(-280, 0, false);
    rig_run(rig_now() + SETTLE);
    int32_t at = pager().scroll_at;
    snprintf(got, sizeof got, "the first swipe %s sweeping at the second press; it rests at %d, expected 100 or 200",
             sweeping ? "was" : "was not", (int) at);
    expect("an animation's end mid-drag does not cancel the swipe", sweeping && (at == 100 || at == 200));
}

RUN_ALL(horizontal, vertical, both, not_pages, one_press)
