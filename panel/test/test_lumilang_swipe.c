/*
 * UI-53 - a document swipe writes its `set` on the panel, as a tap's does,
 * with no round trip; an `emit` beside it reports what it wrote, and an
 * emit-only swipe is what it was.
 *
 *     python3 panel/test/test_lumilang_swipe.py
 *
 * lumilang_swipe() is what panel_gesture.c calls once per committed edge stroke;
 * the two callbacks counted here are everything that leaves the renderer for
 * MQTT, so "no traffic" is both counts at zero. @req UI-53 @req UI-57
 */
#include "lumilang_test_util.h"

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
    "{\"type\":\"label\",\"id\":\"now\",\"text\":{\"$\":\"page\"}}," \
    "{\"type\":\"label\",\"id\":\"p0\",\"text\":\"zero\",\"hidden\":{\"expr\":\"page != 0\"}}," \
    "{\"type\":\"label\",\"id\":\"p1\",\"text\":\"one\",\"hidden\":{\"expr\":\"page != 1\"}}," \
    "{\"type\":\"label\",\"id\":\"p2\",\"text\":\"two\",\"hidden\":{\"expr\":\"page != 2\"}}]}}"

#define NEXT "{\"expr\":\"page >= 2 ? 0 : page + 1\"}"

/* The page on the glass: `now`'s text, and which page was built. */
static bool shows(int page)
{
    lv_obj_t *now = by_id(lv_screen_active(), "now");
    const char *t = now ? lv_label_get_text(now) : "";
    char want[4], id[4];
    snprintf(want, sizeof want, "%d", page);
    int built = -1, n = 0;
    for (int k = 0; k < 3; k++) {
        snprintf(id, sizeof id, "p%d", k);
        if (by_id(lv_screen_active(), id)) { built = k; n++; }
    }
    snprintf(got, sizeof got, "now reads '%s', page %d built (%d built), %d verb(s), %d value(s)",
             t, built, n, s_verbs, s_values);
    return !strcmp(t, want) && built == page && n == 1;
}

static void swipe(const char *dir)
{
    lumilang_swipe(dir);
    lvmock_run_async();
}

static void a_swipe_sets_the_page_with_no_traffic(void)
{
    world();
    render_t r = render(PAGES("{\"left\":{\"set\":{\"page\":" NEXT "}},\"right\":{\"set\":{\"page\":0}}}"), "{\"page\":0}", &rep);
    listen();
    expect("page 0 at first", rebuilt(&r) && shows(0));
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
    render(PAGES("{\"left\":{\"set\":{\"page\":" NEXT "}}}"), "{\"page\":0}", &rep);
    listen();
    const int want[] = { 1, 2, 0, 1, 2 };
    bool each = true;
    for (unsigned i = 0; i < 5; i++) { swipe("left"); each = each && shows(want[i]); }
    expect("five swipes are five changes, each one page on", each);
    lumilang_swipe("left");
    lumilang_swipe("left");   /* the second before the first's rebuild ran */
    lvmock_run_async();
    expect("two swipes inside one frame still move two pages, read from the written key", shows(1));
}

static void an_emit_beside_the_set_reports_it(void)
{
    world();
    render(PAGES("{\"left\":{\"set\":{\"page\":" NEXT "},\"emit\":\"page.show\"}}"), "{\"page\":2}", &rep);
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
    render(PAGES("{\"left\":{\"emit\":\"page.next\"}}"), "{\"page\":0}", &rep);
    listen();
    bool claimed = lumilang_swipe("left");
    lvmock_run_async();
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
    render(PAGES("{\"left\":{\"emit\":\"page.next\"}}"), "{\"page\":0}", &rep);
    listen();
    bool claimed = lumilang_swipe_verb("left") != NULL;
    lv_obj_t *old = lv_screen_active(), *mine = lv_obj_create(NULL);
    lv_screen_load(mine);
    lv_obj_delete(old);
    bool still = lumilang_swipe_verb("left") != NULL, reported = lumilang_swipe("left");
    snprintf(got, sizeof got, "claimed %d before; after: claimed %d, swipe reported %d, %d verb(s)", claimed, still, reported, s_verbs);
    expect("a swipe is claimed while its document is up, and by nobody once its screen is deleted", claimed && !still && !reported && !s_verbs);
}

RUN_ALL(a_swipe_sets_the_page_with_no_traffic, rapid_swipes_change_once_each,
        an_emit_beside_the_set_reports_it, an_emit_only_swipe_is_unchanged,
        a_screen_somebody_else_deletes_claims_no_swipe)
