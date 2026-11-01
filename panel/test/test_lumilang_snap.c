/* UI-5: a snapping scroller's release is held to the swipe's page and its neighbours, on each axis it scrolls.
 * The mock runs no layout, so each case places the pages as LVGL would. Expectations come from UI-5 and SPEC section 3. @req UI-5 */
#include "lumilang_test_util.h"

#define PAGES 5
#define SPAN 100                  /* a page's extent, so page k rests at scroll k * SPAN */

static char got[160];

#define DOC(dir, pad, axis_size) \
    "{\"lumilang\":1,\"id\":\"snap\",\"root\":{\"type\":\"" dir "\",\"id\":\"pager\",\"scroll\":\"" axis_size \
    "\",\"scroll_snap\":\"child\",\"padding\":" pad ",\"children\":[" \
    "{\"type\":\"box\",\"id\":\"p0\"},{\"type\":\"box\",\"id\":\"p1\"},{\"type\":\"box\",\"id\":\"p2\"}," \
    "{\"type\":\"box\",\"id\":\"p3\"},{\"type\":\"box\",\"id\":\"p4\"}]}}"

static lv_obj_t *pager(void)
{
    return by_id(lv_screen_active(), "pager");
}

static lv_obj_t *page(int index)
{
    char id[4];
    snprintf(id, sizeof id, "p%d", index);
    return by_id(lv_screen_active(), id);
}

/* Every page where scrolling to (start_x, start_y) leaves it. The pages sit along the diagonal, so either axis is a page index. */
static void lay_out(int32_t start_x, int32_t start_y)
{
    lv_obj_t *scroller = pager();
    lv_area_t box;
    lv_obj_get_coords(scroller, &box);
    int32_t origin_x = box.x1 + lv_obj_get_style_pad_left(scroller, LV_PART_MAIN);
    int32_t origin_y = box.y1 + lv_obj_get_style_pad_top(scroller, LV_PART_MAIN);
    for (int index = 0; index < PAGES; index++) lv_obj_set_pos(page(index), origin_x + index * SPAN - start_x, origin_y + index * SPAN - start_y);
    lv_obj_scroll_to_x(scroller, start_x, LV_ANIM_OFF);
    lv_obj_scroll_to_y(scroller, start_y, LV_ANIM_OFF);
}

static void mark_pages(void)
{
    for (int index = 0; index < PAGES; index++) lv_obj_add_flag(page(index), LV_OBJ_FLAG_SNAPPABLE);
}

static void press(int32_t start_x, int32_t start_y)
{
    lvmock_drag_scroller(pager());
    lay_out(start_x, start_y);
    lvmock_fire_with(pager(), LV_EVENT_SCROLL_BEGIN, NULL);
}

/* The throw's end: the finger's scroll reached (end_x, end_y) and the throw handler's SCROLL_END carries the indev. */
static void release(int32_t end_x, int32_t end_y)
{
    lay_out(end_x, end_y);
    lvmock_fire_with(pager(), LV_EVENT_SCROLL_END, lvmock_indev());
    lvmock_drag_scroller(NULL);
}

static void swipe(int32_t start_x, int32_t start_y, int32_t end_x, int32_t end_y)
{
    press(start_x, start_y);
    release(end_x, end_y);
}

static bool settles(const char *what, int32_t start_x, int32_t start_y, int32_t end_x, int32_t end_y, int32_t want_x, int32_t want_y)
{
    swipe(start_x, start_y, end_x, end_y);
    int32_t x = lv_obj_get_scroll_x(pager()), y = lv_obj_get_scroll_y(pager());
    snprintf(got, sizeof got, "%s: from (%d,%d) to (%d,%d) settled at (%d,%d), expected (%d,%d)", what, (int) start_x,
             (int) start_y, (int) end_x, (int) end_y, (int) x, (int) y, (int) want_x, (int) want_y);
    return x == want_x && y == want_y;
}

static void build(const char *doc)
{
    world();
    lumilang_report_t report;
    render_t built = render(doc, "{}", &report);
    check("setup: the document built", rebuilt(&built), "nothing was built");
    mark_pages();
}

static const char *const ROW = DOC("row", "9", "x");
static const char *const COL = DOC("col", "9", "y");
static const char *const BOTH = DOC("box", "9", "both");

static void horizontal(void)
{
    build(ROW);
    check("setup: the scroller has a left padding, so a page's coordinates are not its offset",
          lv_obj_get_style_pad_left(pager(), LV_PART_MAIN) > 0 && lv_obj_get_scroll_dir(pager()) == LV_DIR_HOR, "no pad");
    /* UI-5: a fast swipe settles on the next card, not past it. */
    expect("a throw past the next page from page 1 stops at page 2", settles("forward", 100, 0, 380, 0, 200, 0));
    /* UI-5: one page per swipe, backwards too. */
    expect("a throw back past the previous page from page 3 stops at page 2", settles("back", 300, 0, 20, 0, 200, 0));
    /* The target inside the neighbours is not a page to be moved to here: LVGL's own snap (SCROLL_SNAP_START) aligns it. */
    expect("a release between the neighbours is left where it is", settles("short", 100, 0, 135, 0, 135, 0));
    /* UI-5 and SPEC: the page "nearest the container's start" is the swipe's page: 130 is nearer 100 than 200. */
    expect("a swipe begun nearer page 1 than page 2 counts from page 1", settles("nearest", 130, 0, 480, 0, 200, 0));
    expect("a swipe begun nearer page 2 than page 1 counts from page 2", settles("nearest", 170, 0, 0, 0, 100, 0));
    /* The ends have no neighbour on one side: the first page cannot be thrown back, the last cannot go on. */
    expect("a throw forward from the first page stops at the second", settles("first", 0, 0, 400, 0, 100, 0));
    expect("a throw back from the last page stops at the one before", settles("last", 400, 0, 0, 0, 300, 0));
    expect("a release on the last page stays", settles("rest", 400, 0, 400, 0, 400, 0));
    /* UI-5: every axis a scroller scrolls snaps, and no other: a row scrolls across, so a y it never scrolls is left. */
    expect("an axis the scroller does not scroll is not judged", settles("y", 100, 0, 380, 350, 200, 350));
}

static void vertical(void)
{
    build(COL);
    check("setup: the scroller has a top padding and scrolls vertically",
          lv_obj_get_style_pad_top(pager(), LV_PART_MAIN) > 0 && lv_obj_get_scroll_dir(pager()) == LV_DIR_VER, "no pad");
    expect("a throw down past the next page stops at it", settles("down", 0, 100, 0, 390, 0, 200));
    expect("a throw up past the previous page stops at it", settles("up", 0, 300, 0, 10, 0, 200));
    expect("an axis the scroller does not scroll is not judged", settles("x", 0, 100, 380, 390, 380, 200));
}

static void both(void)
{
    build(BOTH);
    check("setup: the scroller scrolls both ways", lv_obj_get_scroll_dir(pager()) == (LV_DIR_HOR | LV_DIR_VER),
          "not both");
    /* UI-5: every axis a scroller scrolls snaps; each is held to its own neighbours. */
    expect("both axes are held, each to its own page", settles("diagonal", 100, 300, 450, 0, 200, 200));
    expect("one axis inside its neighbours, the other thrown", settles("mixed", 200, 100, 215, 450, 215, 200));
}

static void not_pages(void)
{
    build(ROW);
    /* A hidden page takes no place in the row, so it is not a rest position: page 2 hidden, the next page is 3. */
    lv_obj_add_flag(page(2), LV_OBJ_FLAG_HIDDEN);
    expect("a hidden child is no page", settles("hidden", 100, 0, 480, 0, 300, 0));
    lv_obj_remove_flag(page(2), LV_OBJ_FLAG_HIDDEN);
    /* A floating child sits outside the flow, so it is not a page either. */
    lv_obj_add_flag(page(2), LV_OBJ_FLAG_FLOATING);
    expect("a floating child is no page", settles("floating", 100, 0, 480, 0, 300, 0));
    lv_obj_remove_flag(page(2), LV_OBJ_FLAG_FLOATING);
    /* LVGL snaps only to children that say they are mark_pages, and so does the clamp. */
    lv_obj_remove_flag(page(2), LV_OBJ_FLAG_SNAPPABLE);
    expect("a child that does not snap is no page", settles("unsnappable", 100, 0, 480, 0, 300, 0));
    lv_obj_add_flag(page(2), LV_OBJ_FLAG_SNAPPABLE);
    /* A hidden page is also not the page the swipe began nearest to: began at 200 it is page 1 (100) that is nearest. */
    lv_obj_add_flag(page(2), LV_OBJ_FLAG_HIDDEN);
    expect("a swipe is counted from a visible page", settles("from visible", 190, 0, 0, 0, 0, 0));
    lv_obj_remove_flag(page(2), LV_OBJ_FLAG_HIDDEN);
}

static void one_press(void)
{
    build(ROW);
    /* UI-5: one page per swipe, counted from the press. A rebuild mid-drag begins the scroll again; the press's own
     * start stands, so the throw is still held to page 1, not to page 2 (nearest the later begin). */
    press(0, 0);
    lay_out(120, 0);
    lvmock_fire_with(pager(), LV_EVENT_SCROLL_BEGIN, NULL);
    release(450, 0);
    snprintf(got, sizeof got, "settled at %d, expected 100", (int) lv_obj_get_scroll_x(pager()));
    expect("a second begin in one press does not move where the swipe began", lv_obj_get_scroll_x(pager()) == 100);

    /* A scroll that is not a finger's (an animation, a programmatic scroll) is not a swipe. */
    lvmock_drag_scroller(NULL);
    lay_out(0, 0);
    lvmock_fire_with(pager(), LV_EVENT_SCROLL_BEGIN, NULL);
    lay_out(450, 0);
    lvmock_fire_with(pager(), LV_EVENT_SCROLL_END, lvmock_indev());
    snprintf(got, sizeof got, "settled at %d, expected 450", (int) lv_obj_get_scroll_x(pager()));
    expect("a scroll nobody's finger is on is left alone", lv_obj_get_scroll_x(pager()) == 450);

    /* A throw ends once with the indev. An end without a press before it, or a second end, is not a swipe. */
    lay_out(0, 0);
    lvmock_drag_scroller(pager());
    lay_out(450, 0);
    lvmock_fire_with(pager(), LV_EVENT_SCROLL_END, lvmock_indev());
    snprintf(got, sizeof got, "settled at %d, expected 450", (int) lv_obj_get_scroll_x(pager()));
    expect("an end that no begin armed is left alone", lv_obj_get_scroll_x(pager()) == 450);
    lvmock_drag_scroller(NULL);

    swipe(0, 0, 450, 0);
    lay_out(450, 0);
    lvmock_drag_scroller(pager());
    lvmock_fire_with(pager(), LV_EVENT_SCROLL_END, lvmock_indev());
    lvmock_drag_scroller(NULL);
    snprintf(got, sizeof got, "settled at %d, expected 450", (int) lv_obj_get_scroll_x(pager()));
    expect("a swipe is judged once", lv_obj_get_scroll_x(pager()) == 450);

    /* The animation's own end carries no indev; LVGL gave up the drag, so it never reaches its throw and is no swipe. */
    press(0, 0);
    lvmock_drag_scroller(NULL);
    lvmock_fire_with(pager(), LV_EVENT_SCROLL_END, NULL);
    lvmock_drag_scroller(pager());
    lay_out(450, 0);
    lvmock_fire_with(pager(), LV_EVENT_SCROLL_END, lvmock_indev());
    lvmock_drag_scroller(NULL);
    snprintf(got, sizeof got, "settled at %d, expected 450", (int) lv_obj_get_scroll_x(pager()));
    expect("a drag LVGL reset is not judged by the next throw", lv_obj_get_scroll_x(pager()) == 450);

    /* While the finger is still down an animation's end changes nothing: the throw is still to come. */
    press(0, 0);
    lvmock_fire_with(pager(), LV_EVENT_SCROLL_END, NULL);
    release(450, 0);
    snprintf(got, sizeof got, "settled at %d, expected 100", (int) lv_obj_get_scroll_x(pager()));
    expect("an animation's end mid-drag does not cancel the swipe", lv_obj_get_scroll_x(pager()) == 100);
}

RUN_ALL(horizontal, vertical, both, not_pages, one_press)
