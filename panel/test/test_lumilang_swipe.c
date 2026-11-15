/*
 * UI-53 - a document swipe writes its `set` on the panel with no round trip;
 * an `emit` beside it reports what it wrote. Drawn on the records build.
 *
 *     python3 panel/test/test_lumilang_swipe.py
 *
 * lumilang_swipe() is what panel_gesture.c calls once per committed edge stroke;
 * the two callbacks counted here are everything that leaves the renderer for
 * MQTT, so "no traffic" is both counts at zero; it asks lumilang_claims_at()
 * on a press in a strip. @req UI-53 @req UI-57 @req UI-4
 */
#include "lumilang_input.h"
#include "lumilang_records_rig.h"

static char got[160];
static lumilang_report_t rep;
static int s_verbs, s_values;
static char s_verb[48], s_from[48];   /* copied: `from` may be a key on the caller's stack */
static double s_value;

static void on_verb(const char *verb, const char *from)
{
    s_verbs++;
    snprintf(s_verb, sizeof s_verb, "%s", verb);
    snprintf(s_from, sizeof s_from, "%s", from);
}

static void on_value(const char *verb, const char *from, double value)
{
    s_values++;
    snprintf(s_verb, sizeof s_verb, "%s", verb);
    snprintf(s_from, sizeof s_from, "%s", from);
    s_value = value;
}

static void listen(void)
{
    listen_events(on_verb, on_value);
    s_verbs = s_values = 0;
    s_verb[0] = s_from[0] = '\0';
}

/* Three pages by a local key, and the key spelled out where a patch reaches it. */
#define PAGES(swipe) \
    "{\"lumilang\":1,\"id\":\"p\",\"on\":{\"swipe\":" swipe "},\"root\":{\"type\":\"col\",\"children\":[" \
    "{\"type\": \"label\", \"id\": \"now\", \"text\": \"{page}\"}," \
    "{\"type\": \"label\", \"id\": \"p0\", \"text\": \"zero\", \"hidden\": \"{page != 0}\"}," \
    "{\"type\": \"label\", \"id\": \"p1\", \"text\": \"one\", \"hidden\": \"{page != 1}\"}," \
    "{\"type\": \"label\", \"id\": \"p2\", \"text\": \"two\", \"hidden\": \"{page != 2}\"}]}}"

#define NEXT "\"{page >= 2 ? 0 : page + 1}\""

/* The page on the glass: `now`'s text, and which page is shown. */
static bool shows(int page)
{
    char text[16], want[4], id[4];
    snprintf(text, sizeof text, "%s", rig_text("now"));   /* the rig's next read reuses its text */
    snprintf(want, sizeof want, "%d", page);
    int shown = -1, count = 0;
    for (int page_index = 0; page_index < 3; page_index++) {
        snprintf(id, sizeof id, "p%d", page_index);
        if (rig_width(id) >= 0) { shown = page_index; count++; }
    }
    snprintf(got, sizeof got, "now reads '%s', page %d shown (%d shown), %d verb(s), %d value(s)",
             text, shown, count, s_verbs, s_values);
    return !strcmp(text, want) && shown == page && count == 1;
}

static void swipe(const char *dir)
{
    lumilang_swipe(dir);
    rig_run(rig_now() + 5);
}

static void a_swipe_sets_the_page_with_no_traffic(void)
{
    world();
    rig_load(PAGES("{\"left\":{\"set\":{\"page\":" NEXT "}},\"right\":{\"set\":{\"page\":0}}}"), "{\"page\":0}", &rep);
    listen();
    expect("page 0 at first", shows(0));
    swipe("left");
    expect("a left swipe shows page 1, and nothing is sent", shows(1) && !s_verbs && !s_values);
    swipe("right");
    expect("a right swipe's literal set shows page 0, still nothing sent", shows(0) && !s_verbs && !s_values);
    snprintf(got, sizeof got, "left '%s', up %s", lumilang_swipe_verb("left") ? lumilang_swipe_verb("left") : "NULL",
             lumilang_swipe_verb("up") ? "claimed" : "NULL");
    expect("a set-only swipe is claimed with no verb; up is left to the system",
           lumilang_swipe_verb("left") && !*lumilang_swipe_verb("left") && !lumilang_swipe_verb("up") && !lumilang_swipe("up"));
}

static void rapid_swipes_change_once_each(void)
{
    world();
    rig_load(PAGES("{\"left\":{\"set\":{\"page\":" NEXT "}}}"), "{\"page\":0}", &rep);
    listen();
    const int want[] = { 1, 2, 0, 1, 2 };
    bool each = true;
    for (unsigned swipe_index = 0; swipe_index < 5; swipe_index++) { swipe("left"); each = each && shows(want[swipe_index]); }
    expect("five swipes are five changes, each one page on", each);
    lumilang_swipe("left");
    lumilang_swipe("left");   /* the second before the first's frame ran */
    rig_run(rig_now() + 5);
    expect("two swipes inside one frame still move two pages, read from the written key", shows(1));
}

static void an_emit_beside_the_set_reports_it(void)
{
    world();
    rig_load(PAGES("{\"left\":{\"set\":{\"page\":" NEXT "},\"emit\":\"page.show\"}}"), "{\"page\":2}", &rep);
    listen();
    swipe("left");
    bool page = shows(0);
    snprintf(got, sizeof got, "%d verb(s), %d value(s): %s from %s = %g", s_verbs, s_values, s_verb, s_from, s_value);
    expect("the page changes first, then one report: page.show, from page, the value set",
           page && s_values == 1 && !s_verbs && !strcmp(s_verb, "page.show") && !strcmp(s_from, "page") && s_value == 0);
}

static void an_emit_only_swipe_is_unchanged(void)
{
    world();
    rig_load(PAGES("{\"left\":{\"emit\":\"page.next\"}}"), "{\"page\":0}", &rep);
    listen();
    bool claimed = lumilang_swipe("left");
    rig_run(rig_now() + 5);
    snprintf(got, sizeof got, "claimed %d, %d verb(s) %s from %s, %d value(s)", claimed, s_verbs,
             s_verb, s_from, s_values);
    expect("an old document's swipe emits its verb from swipe.left, once, and writes nothing",
           claimed && s_verbs == 1 && !s_values && !strcmp(s_verb, "page.next") && !strcmp(s_from, "swipe.left"));
    expect("the page stays where the server put it", shows(0));
}

/* The claimed verbs are names in the document's arena, which goes with its screen: a stale claim would read freed memory. */
static void a_screen_somebody_else_deletes_claims_no_swipe(void)
{
    world();
    rig_load(PAGES("{\"left\":{\"emit\":\"page.next\"}}"), "{\"page\":0}", &rep);
    listen();
    bool claimed = lumilang_swipe_verb("left") != NULL;
    rig_screen_replace();
    bool still = lumilang_swipe_verb("left") != NULL, reported = lumilang_swipe("left");
    snprintf(got, sizeof got, "claimed %d before; after: claimed %d, swipe reported %d, %d verb(s)", claimed, still, reported, s_verbs);
    expect("a swipe is claimed while its document is up, and by nobody once its screen is deleted", claimed && !still && !reported && !s_verbs);
}

/* A record's centre claimed, as panel_gesture.c asks it, and its dump row's gesture field saying so. */
static bool claimed_on(const char *id)
{
    lumilang_dump_record_t row;
    if (!rig_record(id, &row)) return false;
    return (lumilang_claims_at((row.area.x1 + row.area.x2) / 2, (row.area.y1 + row.area.y2) / 2) & LUMILANG_CLAIM_STRIP) && row.strip_claimed;
}

static void a_drag_or_touch_action_none_claims_the_strip(void)
{
    world();
    rig_load("{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
             "{\"type\":\"box\",\"id\":\"claim\",\"width\":40,\"height\":40,\"touch-action\":\"none\"},"
             "{\"type\":\"box\",\"id\":\"pad\",\"width\":40,\"height\":40,\"drag\":{\"x\":{\"set\":\"v\",\"min\":0,\"max\":10}}},"
             "{\"type\":\"box\",\"id\":\"plain\",\"width\":40,\"height\":40}]}}", "{\"v\":0}", &rep);
    bool claim = claimed_on("claim"), drag = claimed_on("pad"), plain = claimed_on("plain");
    snprintf(got, sizeof got, "excluded %d; touch-action %d, drag %d, plain %d", rep.excluded, claim, drag, plain);
    expect("the touch-action node and the drag claim their strip, counted once each, and the plain one does not",
           rep.excluded == 2 && claim && drag && !plain);
}

/* The x a record `id` stands at, or INT32_MIN when it is not shown. */
static int32_t left_of(const char *id)
{
    lumilang_dump_record_t row;
    return rig_record(id, &row) && rig_width(id) >= 0 ? row.area.x1 : INT32_MIN;
}

/* @req UI-98: a page drag moves the screen; one shown while the finger is down follows it and rests as a fresh build puts it. */
static void a_record_shown_during_a_page_drag_rests_in_place(void)
{
    const char *doc = PAGES("{\"left\":{\"set\":{\"page\":" NEXT "}}}");
    world();
    rig_load(doc, "{\"page\":1}", &rep);
    int32_t fresh_shown = left_of("p1"), fresh_kept = left_of("now");
    world();
    rig_load(doc, "{\"page\":0}", &rep);
    lumilang_screen_shift(60);
    lumilang_patch("{\"page\":1}", &rep);
    rig_run(rig_now() + 5);
    int32_t during_shown = left_of("p1"), during_kept = left_of("now");
    lumilang_screen_shift(0);
    rig_run(rig_now() + 5);
    int32_t rest_shown = left_of("p1"), rest_kept = left_of("now");
    snprintf(got, sizeof got, "p1 x: fresh %d, dragged 60 %d, released %d; now x: fresh %d, dragged %d, released %d",
             (int) fresh_shown, (int) during_shown, (int) rest_shown, (int) fresh_kept, (int) during_kept, (int) rest_kept);
    expect("a record shown mid-drag moves with the page and, as one shown before, rests where a fresh build puts it",
           fresh_shown != INT32_MIN && during_shown == fresh_shown + 60 && rest_shown == fresh_shown
           && during_kept == fresh_kept + 60 && rest_kept == fresh_kept);
}

RUN_ALL(a_swipe_sets_the_page_with_no_traffic, rapid_swipes_change_once_each,
        an_emit_beside_the_set_reports_it, an_emit_only_swipe_is_unchanged,
        a_screen_somebody_else_deletes_claims_no_swipe, a_drag_or_touch_action_none_claims_the_strip,
        a_record_shown_during_a_page_drag_rests_in_place)
