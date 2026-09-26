/*
 * The swipe strip. @req UI-23
 *
 * A horizontal recycler whose items are whole screens: `s_pages` apps laid out
 * side by side across one scrollable track, of which exactly TWO are ever
 * realised. LVGL's own drag-to-scroll is the gesture - the same `scroll`
 * property the home screen's own plugin turned on for its wrapped tile flow
 * (#59) - so there is
 * no recogniser here, no animation and no per-frame work. What this file owns
 * is which two pages hold widgets.
 *
 * ------------------------------------------------------------------ the shape
 *
 *   screen
 *   └── track            scrollable on x, the full glass
 *       ├── pane[0]      a realised page, positioned at page * page_w
 *       ├── pane[1]      the other one
 *       └── sizer        1x1 at the far end, so LVGL's scroll range is the
 *                        whole strip and not just the two panes
 *
 * The sizer is lumilang_virt.inc's trick and it is here for its reason: "LVGL
 * derives its scroll bound from the children actually PRESENT, so an invisible
 * child at the true end is what makes it the whole list's extent."
 *
 * TWO PANES AND NOT THREE, and the number is arithmetic rather than taste.
 * Host tier, `panel/test/lvglcmp` on current main: `shipped-remote` - the
 * Samsung remote's key document, the densest this fleet ships - is 34,664
 * bytes of pool used at a 35,448-byte high-water, and `shipped-keypad` (the
 * shipped keypad) is 25,552 at 26,496, against the ~91,200 usable of a 96 KB
 * pool.
 * Two remotes resident is 69,328, 76% of the pool, and CAP-1 already states
 * that same sum for the same document. Three is 103,992, which is 114% and is
 * not a thing that can be made to fit by being clever about it. So a
 * prev/current/next carousel is out and a two-wide window is what is left.
 *
 * TWO PANES AND NOT MORE, for a second and independent reason: lumilang.c holds
 * `LUMILANG_SHEETS` (3) containers it has rendered a document into, and the
 * settings sheet is one of them. Two panes leaves exactly one spare. A third
 * pane would be refused by lumilang_render_into() with "no sheet slot left"
 * rather than by the pool, and the two bounds happen to agree.
 *
 * ---------------------------------------------------------- what is NOT here
 *
 * No garbage collector. A pane is torn down because the window moved past it,
 * not because anything measured the pool and decided. The dynamic version -
 * evicting against free pool, which lumilang.c's registered evictors already do
 * for the settings sheet - is deliberately absent: a fixed window is what
 * makes the paragraph above checkable, and an optimisation that arrives before
 * the thing it optimises has no baseline to beat.
 *
 * No per-widget eviction. Realisation is per PAGE, whole documents at a time.
 *
 * ------------------------------------------------------------ what it refuses
 *
 * Every realisation goes through lumilang_render_into() -> render_tree() ->
 * budget_check(), so a page that will not fit is refused on arithmetic before
 * a widget is built, and the refusal is a stated reason drawn in the pane
 * rather than a blank one. @req CAP-1 @req DEV-9
 */
#include "ui_recycler.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "lvgl.h"

#include "lumilang.h"
#include "plug.h"
#include "plug_doc.h"

static const char *TAG = "recycler";

/* The realised window. Two, and the file header is why. */
#define RECYCLER_PANES 2

/* How many apps the strip can hold. A composed set is small - the shipped ones
 * are three or four apps - and #52's thirty would want the page table
 * virtualised too, which is a different change. Bounded and it says so. */
#define RECYCLER_PAGES_MAX 16

/* Drawn into a pane whose document budget_check() refused, so that a page
 * which does not fit is a page that says it does not fit. Never blank.
 * @req DEV-9 */
static const char *REFUSED_VIEW =
    "{\"lumilang\":1,\"id\":\"recycler_refused\",\"root\":{\"type\":\"col\","
    "\"width\":\"fill\",\"height\":\"fill\",\"justify\":\"center\",\"align\":\"center\","
    "\"padding\":\"3mm\",\"gap\":\"2mm\",\"children\":["
    "{\"type\":\"label\",\"id\":\"recycler_refused_title\","
    "\"text\":\"not enough pool\",\"class\":\"big\"},"
    "{\"type\":\"label\",\"id\":\"recycler_refused_why\",\"width\":\"fill\","
    "\"max_lines\":4,\"text_overflow\":\"wrap\",\"text_align\":\"center\","
    "\"text\":\"this app's screen does not fit beside the one you are "
    "swiping from. Open it from the home screen instead.\",\"class\":\"why\"}]},"
    "\"classes\":{\"big\":{\"font\":\"title\",\"color\":\"warn\"},"
    "\"why\":{\"font\":\"label\",\"color\":\"muted\"}}}";

static lv_obj_t *s_scr;
static lv_obj_t *s_track;
static lv_obj_t *s_sizer;
static lv_obj_t *s_pane[RECYCLER_PANES];
static int       s_pane_page[RECYCLER_PANES];   /* -1: nothing realised in it */

static const plug_entry_t *s_page[RECYCLER_PAGES_MAX];
static int      s_pages;
static int32_t  s_page_w;
/* The page the strip was entered on. Landing back on it is staying put, not
 * an open - otherwise the settle that follows ui_recycler_open() would
 * immediately hand the screen to the app the person was already looking at. */
static int      s_entry_page;
/* A snap animation this file started, so the scroll-end it causes is not read
 * as a second gesture. */
static bool     s_settling;

bool ui_recycler_visible(void)
{
    return s_scr != NULL && lv_screen_active() == s_scr;
}

/* Said out loud in the same @@ protocol as @@OPEN and @@VERB, because whether
 * two live screens fit in the pool is the question this whole screen exists to
 * answer and it must be readable out of the product's own stream. */
static void say_pool(const char *what, int first)
{
    lv_mem_monitor_t m;
    lv_mem_monitor(&m);
    printf("@@RECYCLER {\"at\":\"%s\",\"pages\":%d,\"first\":%d,"
           "\"pool_used\":%u,\"pool_max\":%u,\"pool_free\":%u,"
           "\"free_biggest\":%u}\n",
           what, s_pages, first,
           (unsigned) (m.total_size - m.free_size), (unsigned) m.max_used,
           (unsigned) m.free_size, (unsigned) m.free_biggest_size);
    fflush(stdout);
}

/* Everything this file holds points at widgets on s_scr. lumilang_render() loads a
 * screen of its own and deletes the one it replaced, so the ordinary way out of
 * here - the home gesture, back, an app opening - destroys the strip without
 * telling this file. This is how it finds out. */
static void on_scr_deleted(lv_event_t *e)
{
    (void) e;
    s_scr = NULL;
    s_track = NULL;
    s_sizer = NULL;
    for (int i = 0; i < RECYCLER_PANES; i++) {
        s_pane[i] = NULL;
        s_pane_page[i] = -1;
    }
    s_pages = 0;
    s_settling = false;
}

/* Put page `page` in pane `i`, or empty the pane when `page` is -1.
 *
 * The pane container itself is never deleted and never re-created: lumilang.c
 * keys its held document on the CONTAINER, so a pane that survives is a
 * `LUMILANG_SHEETS` slot that is reused rather than a new one taken. */
static void pane_set(int i, int page)
{
    lv_obj_t *pane = s_pane[i];
    if (!pane || s_pane_page[i] == page) {
        return;
    }
    if (page < 0) {
        /* The widgets go back to the pool; the parsed document stays held
         * against the container, exactly as evict_sheet() leaves the settings
         * sheet's. Pool is what a swipe is short of, and pool is what this
         * returns. */
        lv_obj_clean(pane);
        lv_obj_add_flag(pane, LV_OBJ_FLAG_HIDDEN);
        s_pane_page[i] = -1;
        return;
    }

    lv_obj_set_pos(pane, page * s_page_w, 0);
    lv_obj_remove_flag(pane, LV_OBJ_FLAG_HIDDEN);

    const plug_entry_t *p = s_page[page];
    const char *doc = (p && p->api->view) ? p->api->view() : NULL;
    if (doc == plug_view_keep) {
        doc = NULL;   /* its text is not kept; a pane cannot patch */
    }
    lumilang_report_t rep;
    uint64_t fp = 0;
    size_t len = 0;
    luminode_doc_t *tree = doc == plug_view_doc ? plug_view_tree(&fp, &len) : NULL;
    esp_err_t err = tree ? lumilang_render_into_doc(pane, tree, fp, len, NULL, &rep)
                  : doc && doc != plug_view_doc ? lumilang_render_into(pane, doc, NULL, &rep)
                  : ESP_ERR_INVALID_ARG;
    plug_doc_done();
    if (err != ESP_OK) {
        /* budget_check() refused it, or the document did not parse. Either way
         * lumilang_render_into() has already emptied the pane, so what is on the
         * glass now is decided here rather than left as a grey rectangle. */
        ESP_LOGW(TAG, "%s did not render into a slot (%s); saying so",
                 p ? p->id : "?", esp_err_to_name(err));
        if (lumilang_render_into(pane, REFUSED_VIEW, NULL, &rep) != ESP_OK) {
            ESP_LOGE(TAG, "the refusal would not render either");
        }
    }
    s_pane_page[i] = page;
}

/* Which pane holds `page`, or -1. */
static int pane_holding(int page)
{
    for (int i = 0; i < RECYCLER_PANES; i++) {
        if (s_pane_page[i] == page) return i;
    }
    return -1;
}

/* Realise the window [first, first + RECYCLER_PANES) and nothing else.
 *
 * A pane already holding a wanted page keeps it - which is the whole of the
 * recycling: a one-page step re-renders one document, not two. Dropping comes
 * before filling, so the pool holds two documents and never three; that is the
 * ordering #144 chose for lumilang_render() and for the same reason. */
static void realise(int first)
{
    if (first > s_pages - RECYCLER_PANES) first = s_pages - RECYCLER_PANES;
    if (first < 0) first = 0;

    bool changed = false;
    for (int i = 0; i < RECYCLER_PANES; i++) {
        int pg = s_pane_page[i];
        if (pg >= 0 && (pg < first || pg >= first + RECYCLER_PANES)) {
            pane_set(i, -1);
            changed = true;
        }
    }
    for (int k = 0; k < RECYCLER_PANES; k++) {
        int pg = first + k;
        if (pg >= s_pages || pane_holding(pg) >= 0) continue;
        int i = pane_holding(-1);
        if (i < 0) break;                  /* cannot happen; not asserted */
        pane_set(i, pg);
        changed = true;
    }
    if (changed) say_pool("realise", first);
}

/* Hand the screen to the app the strip settled on.
 *
 * Through plug_open(), so it is the same enter() every other open in this
 * image goes through: the outgoing app's stop() runs, the incoming one is
 * rendered by main.c's one render path onto a screen of its own, and this
 * strip is deleted by lumilang_render() on its way past. Exactly one app is
 * entered at any moment and nothing about PLG-37's lifecycle changes.
 *
 * Asynchronously, because the caller is an LVGL scroll-end callback on a
 * widget inside the screen that this deletes. */
static void open_cb(void *id)
{
    /* THE PANES GO FIRST, and this is measured rather than tidy.
     *
     * lumilang_render() only deletes the outgoing screen before building the
     * incoming one when it can put the outgoing one back - `old ==
     * s_tracked_scr` - and this strip is not a screen lumilang.c built, so
     * leaving it takes the OTHER branch: the incoming document is built beside
     * everything the strip is holding. Measured [qemu, esp32c3, 320x240]: the
     * strip steady at 19,716 bytes of pool, and pool_max 30,288 across an open
     * - the strip's two documents plus the arriving one, three resident at
     * once. That is 31% of the pool with these documents and 114% of it with
     * two Samsung remotes, which is precisely the sum this screen exists to
     * stay under.
     *
     * Emptying the panes here costs the pages nothing - they are about to be
     * replaced by a whole screen - and puts the peak back to two documents:
     * what the strip still holds, which is now nothing, plus the one arriving.
     * @req CAP-1 */
    for (int i = 0; i < RECYCLER_PANES; i++) {
        pane_set(i, -1);
    }
    plug_open((const char *) id);
}

static void on_scroll(lv_event_t *e)
{
    (void) e;
    if (!s_track || s_page_w <= 0) {
        return;
    }
    int32_t sx = lv_obj_get_scroll_x(s_track);
    if (sx < 0) {
        sx = -sx;                       /* LVGL's sign convention; a floor */
    }
    realise((int) (sx / s_page_w));
}

static void on_scroll_end(lv_event_t *e)
{
    (void) e;
    if (!s_track || s_page_w <= 0) {
        return;
    }
    int32_t sx = lv_obj_get_scroll_x(s_track);
    if (sx < 0) {
        sx = -sx;
    }
    int page = (int) ((sx + s_page_w / 2) / s_page_w);
    if (page < 0) {
        page = 0;
    }
    if (page > s_pages - 1) {
        page = s_pages - 1;
    }

    if (sx != page * s_page_w) {
        /* Not on a page. Snap, and read the scroll-end that ends the snap as
         * the settle rather than as another gesture. There is no
         * lv_obj_set_scroll_snap_x() here on purpose: snapping is a property
         * of the CHILDREN LVGL can see, and the children it can see are two
         * panes that move about.
         *
         * Once only. A snap animation that stops a pixel short would otherwise
         * arm another one from its own scroll-end, and - worse - leaving
         * s_settling set on the way out would make the NEXT real gesture
         * refuse to snap at all. Falling through here accepts where the
         * animation actually landed. */
        if (!s_settling) {
            s_settling = true;
            lv_obj_scroll_to_x(s_track, page * s_page_w, LV_ANIM_ON);
            return;
        }
    }
    s_settling = false;
    realise(page);
    say_pool("settle", page);
    if (page != s_entry_page && s_page[page]) {
        lv_async_call(open_cb, (void *) (uintptr_t) s_page[page]->id);
    }
}

/* The apps this strip has pages for, and which one the person is looking at.
 *
 * The same predicate the home screen offers a tile for, minus its exclusion of
 * the
 * home app: home is an app you can swipe to like any other, and leaving it out
 * would make the strip unable to get back to it. @req PLG-37 */
static int collect_pages(int *entry)
{
    const plug_entry_t *active = plug_active();
    int n = 0;
    *entry = 0;
    for (size_t i = 0; i < g_plug_count && n < RECYCLER_PAGES_MAX; i++) {
        const plug_entry_t *p = &g_plug_set[i];
        if (p->kind != PLUG_APP || !p->api->view ||
            plug_state(p) != PLUG_RUNNING) {
            continue;
        }
        if (p == active) *entry = n;
        s_page[n++] = p;
    }
    return n;
}

/* The screen, the track, the two panes and the sizer - all empty. Nothing here
 * touches the pool beyond a handful of containers, which is what lets the
 * caller load it before the outgoing screen is deleted. */
static void build_strip(int32_t page_h)
{
    s_scr = lv_obj_create(NULL);
    lv_obj_remove_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);
    /* The ground the document classes are drawn against. lumilang.c's
     * style_ground() is static and this is the part of it a container that
     * holds documents needs: without it LVGL's own theme grey shows through
     * between the panes while the strip is mid-swipe. @req UI-11 */
    lv_obj_set_style_bg_color(s_scr, lumilang_token("bg"), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_add_event_cb(s_scr, on_scr_deleted, LV_EVENT_DELETE, NULL);

    s_track = lv_obj_create(s_scr);
    lv_obj_set_size(s_track, s_page_w, page_h);
    lv_obj_set_pos(s_track, 0, 0);
    lv_obj_set_style_pad_all(s_track, 0, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_track, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(s_track, 0, LV_PART_MAIN);
    /* HAZARD, open: this axis is the back gesture's. gesture.h defines
     * GEST_BACK as inward from the left or right edge, so a stroke starting
     * in the 4 mm strip is claimed by panel_gesture.c and never reaches the
     * strip - measured [qemu, 320x240, strip 26 px]: from x=60 a drag became
     * a plug_back() pop and leaked a click into the screen that arrived; from
     * x=120 it is clean every time. The usable swipe region is the glass
     * minus two strips. @req UI-3 @req UI-23 */
    lv_obj_set_scroll_dir(s_track, LV_DIR_HOR);
    lv_obj_set_scrollbar_mode(s_track, LV_SCROLLBAR_MODE_OFF);
    /* Named, because nothing built in C names itself and a thing with no name
     * can only be reached by pixel coordinates - which is what
     * panel/CLAUDE.md and lumilang/TREEDUMP.md ask for. */
    lv_obj_set_user_data(s_track, (void *) "recycler_track");
    lv_obj_add_event_cb(s_track, on_scroll, LV_EVENT_SCROLL, NULL);
    lv_obj_add_event_cb(s_track, on_scroll_end, LV_EVENT_SCROLL_END, NULL);

    for (int i = 0; i < RECYCLER_PANES; i++) {
        s_pane[i] = lv_obj_create(s_track);
        s_pane_page[i] = -1;
        lv_obj_set_user_data(s_pane[i], (void *) (i ? "recycler_pane1"
                                                    : "recycler_pane0"));
        lv_obj_set_size(s_pane[i], s_page_w, page_h);
        lv_obj_set_pos(s_pane[i], 0, 0);
        lv_obj_add_flag(s_pane[i], LV_OBJ_FLAG_HIDDEN);
        /* Not scrollable on x: a document that scrolls vertically still does,
         * and nothing inside a page competes with the strip for the axis the
         * strip moves on. */
        lv_obj_set_scroll_dir(s_pane[i], LV_DIR_VER);
        lv_obj_set_style_pad_all(s_pane[i], 0, LV_PART_MAIN);
        lv_obj_set_style_border_width(s_pane[i], 0, LV_PART_MAIN);
        lv_obj_set_style_radius(s_pane[i], 0, LV_PART_MAIN);
    }

    /* The far end of the strip, so LVGL scrolls the whole of it and not just
     * as far as the two realised panes reach. lumilang_virt.inc's sizer, for its
     * reason: LVGL derives its scroll bound from the children actually
     * PRESENT. */
    s_sizer = lv_obj_create(s_track);
    lv_obj_remove_flag(s_sizer, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_opa(s_sizer, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_sizer, 0, LV_PART_MAIN);
    lv_obj_set_size(s_sizer, 1, 1);
    lv_obj_set_pos(s_sizer, s_pages * s_page_w - 1, 0);
}

void ui_recycler_open(void)
{
    if (ui_recycler_visible()) return;

    int entry = 0;
    s_pages = collect_pages(&entry);
    if (s_pages < RECYCLER_PANES) {
        /* One app is not a strip. Nothing is taken off the glass to say so:
         * the screen that is up stays up, which is the same answer
         * lumilang_render() gives a document it refuses. */
        ESP_LOGW(TAG, "a set with %d openable app(s) has nothing to swipe "
                      "between; staying where we are", s_pages);
        s_pages = 0;
        return;
    }

    /* HAZARD, open: the strip is sized from the DISPLAY, so unlike a page it
     * does not honour `when: {round: ...}`. On a round panel the pages run to
     * the bezel rather than into the inscribed square (TOUCH.md rule 13), and
     * no tier below glass reports it - which is the loss UI-20 names for a
     * widget the renderer did not build. It goes when the strip becomes a
     * lumilang document; see the ledger entry in lumilang/test_render_boundary.py.
     * @req UI-20 @req UI-23 */
    s_page_w = lv_display_get_horizontal_resolution(NULL);
    s_entry_page = entry;
    s_settling = false;

    lv_obj_t *old = lv_screen_active();
    build_strip(lv_display_get_vertical_resolution(NULL));

    /* THE ORDERING, and it is the whole of whether this fits.
     *
     * lv_screen_load() does NOT delete the screen it replaces, so a strip
     * realised before the old screen goes would hold three documents at once -
     * the outgoing app, and both panes. The heaviest pair this fleet ships is
     * already 76% of the pool; a third is not available at any price. So the
     * empty strip is loaded, the old screen is deleted into a pool that no
     * longer holds it, and only then are the panes built. #144 chose this
     * ordering for lumilang_render() and this is the same argument.
     *
     * Nothing is drawn in between: lv_timer_handler() is not running here.
     *
     * One of the pages realised is the app that was just deleted, so its
     * document is one that demonstrably fit a moment ago. The other is the
     * incremental claim, and it is the one budget_check() may refuse - which
     * costs that pane a stated reason and costs the strip nothing.
     * @req CAP-1 @req DEV-9 */
    lv_screen_load(s_scr);
    if (old && old != s_scr) lv_obj_delete(old);
    realise(entry);
    lv_obj_update_layout(s_track);
    lv_obj_scroll_to_x(s_track, entry * s_page_w, LV_ANIM_OFF);
    say_pool("open", entry);
    ESP_LOGI(TAG, "swipe strip up: %d pages, entered on %d, %d realised",
             s_pages, entry, RECYCLER_PANES);
}
