/*
 * UI-58 - instances of one component, each with its own frame: keys, params,
 * verbs, copies of a repeat.
 *
 *     python3 panel/test/test_lumilang_expand.py
 *
 * Siblings bind, patch, tap and emit apart, a nested one reads `a.p.v`, and a
 * repeat of instances makes the copies repeat_count says. What the instance
 * documents draw against the documents written out is test_lumilang_expand.py's.
 * @req UI-58 @req UI-75
 */
#include "lumilang_test_util.h"
#include "luminode.h"

static const char *DOC_TWO =
    "{\"lumilang\":1,\"id\":\"t\",\"components\":{"
      "\"strip\":{\"params\":{\"h\":20},\"root\":{\"type\":\"col\",\"children\":["
        "{\"type\":\"box\",\"id\":\"bar\",\"width\":10,\"height\":{\"$\":\"lvl\"}},"
        "{\"type\":\"box\",\"id\":\"base\",\"width\":10,\"height\":{\"expr\":\"lvl / 2 + h\"}},"
        "{\"type\":\"button\",\"id\":\"hit\",\"text\":\"x\",\"on\":{\"tap\":\"hit\",\"hold\":\"/all\"}},"
        "{\"type\":\"button\",\"id\":\"up\",\"text\":\"+\",\"on\":{\"tap\":{\"set\":{\"lvl\":70}}}},"
        "{\"type\":\"pad\",\"id\":\"p\"}]}},"
      "\"pad\":{\"root\":{\"type\":\"box\",\"width\":10,\"height\":{\"$\":\"v\"}}}},"
    "\"root\":{\"type\":\"row\",\"children\":["
      "{\"type\":\"strip\",\"id\":\"a\"},{\"type\":\"strip\",\"id\":\"b\",\"h\":30}]}}";

#define STATE0 "{\"a.lvl\":40,\"b.lvl\":60,\"lvl\":99,\"a.p.v\":12,\"b.p.v\":14}"
#define STATE1 "{\"a.lvl\":10,\"b.lvl\":60,\"lvl\":99,\"a.p.v\":12,\"b.p.v\":14}"

static char got[160];
static lumilang_report_t rep;

/* A fresh world with `doc` drawn against `state`. */
static render_t draw(const char *doc, const char *state)
{
    world();
    return render(doc, state, &rep);
}

#define TAP(id) lvmock_fire(by_id(lv_screen_active(), id), LV_EVENT_CLICKED)

/* Two widgets' heights, by id, into `got`; true when they are `a` and `b`. */
static bool heights(const char *ida, int32_t a, const char *idb, int32_t b)
{
    lv_obj_t *oa = by_id(lv_screen_active(), ida), *ob = by_id(lv_screen_active(), idb);
    int32_t ha = oa ? lv_obj_get_height(oa) : -1, hb = ob ? lv_obj_get_height(ob) : -1;
    snprintf(got, sizeof got, "%s is %d, %s is %d", ida, (int) ha, idb, (int) hb);
    return ha == a && hb == b;
}

static const char *tap_of(const char *id)
{
    const char *tap = NULL, *change = NULL;
    lv_obj_t *o = by_id(lv_screen_active(), id);
    if (o) lumilang_node_verbs(o, &tap, &change);
    return tap ? tap : "-";
}

/* DOC_TWO on the glass at its first state. */
static render_t two_instances(void)
{
    return draw(DOC_TWO, STATE0);
}

static void two_instances_never_share_a_key_or_a_verb(void)
{
    render_t first = two_instances();
    snprintf(got, sizeof got, "%d widgets built", first.created);
    expect("the first render builds the widgets", rebuilt(&first));
    expect("each instance reads its own key: a.lvl 40, b.lvl 60, never lvl", heights("a.bar", 40, "b.bar", 60));
    expect("an expr reads a.lvl and its instance's param: 40 / 2 + 20, 60 / 2 + 30", heights("a.base", 40, "b.base", 60));
    expect("a nested instance reads a.p.v and b.p.v, its root taking the id a.p", heights("a.p", 12, "b.p", 14));

    lv_obj_t *hit = by_id(lv_screen_active(), "a.hit");
    const char *hold = hit ? lumilang_node_hold_verb(hit) : NULL;
    snprintf(got, sizeof got, "taps %s / %s, hold %s", tap_of("a.hit"), tap_of("b.hit"), hold ? hold : "-");
    expect("each instance emits its own verb, and /all is the global one",
           !strcmp(tap_of("a.hit"), "a.hit") && !strcmp(tap_of("b.hit"), "b.hit") && hold && !strcmp(hold, "all"));
    snprintf(got, sizeof got, "an unscoped id is on the glass");
    expect("no unscoped id is left", !by_id(lv_screen_active(), "bar") && !by_id(lv_screen_active(), "p"));

    render_t r = render(DOC_TWO, STATE1, &rep);
    bool same = heights("a.bar", 10, "b.bar", 60);
    expect("a.lvl changing patches a alone, in place", same && !rebuilt(&r));
}

static void a_tap_that_sets_writes_its_own_instance_only(void)
{
    two_instances();
    TAP("a.up");
    expect("a.up's set writes a.lvl: a.bar 70, b.bar still 60", heights("a.bar", 70, "b.bar", 60));
    TAP("b.up");
    expect("b.up's set writes b.lvl: both 70", heights("a.bar", 70, "b.bar", 70));
}

/* A document whose repeat of `cell` instances is written with the `count` member that `%s` stands for. */
#define REPEAT_OF_CELLS \
    "{\"lumilang\":1,\"id\":\"t\",\"components\":{\"cell\":{\"root\":{\"type\":\"label\",\"text\":\"n\"}}}," \
    "\"root\":{\"type\":\"col\",\"children\":[{\"type\":\"repeat\"%s,\"children\":[" \
    "{\"type\":\"cell\",\"id\":\"c\"}]}]}}"

static const char *copy_id(int i)
{
    static char id[16];
    snprintf(id, sizeof id, "c_%d", i);
    return id;
}

/* The copies a repeat written with `count` drew, counted up to the first gap. */
static int copies_drawn(const char *count)
{
    char text[512];
    snprintf(text, sizeof text, REPEAT_OF_CELLS, count);
    draw(text, "{}");
    int n;
    for (n = 0; n < 260 && by_id(lv_screen_active(), copy_id(n)); n++) {}
    snprintf(got, sizeof got, "%d copies for count %s", n, count[0] ? count : "(missing)");
    return n;
}

/* What `repeat_count` makes of each way to write a count (UI-75). */
static const struct count_case { const char *what, *count; int want; } COUNT_CASES[] = {
    {"count 2 is two copies", ",\"count\":2", 2},
    {"count 3.0 is three copies", ",\"count\":3.0", 3},
    {"count 0 is none", ",\"count\":0", 0},
    {"a negative count is none", ",\"count\":-1", 0},
    {"count 256 is clamped to 255", ",\"count\":256", 255},
    {"a missing count is none", "", 0},
    {"a text count is none", ",\"count\":\"3\"", 0},
};

static void a_repeat_of_instances_makes_repeat_count_copies(void)
{
    lumilang_set_max_nodes(300);   /* 255 copies, one widget each, past the default board's room */
    lvmock_pool(200000, 256);  /* and past its byte budget */
    for (const struct count_case *c = COUNT_CASES; c < COUNT_CASES + sizeof COUNT_CASES / sizeof *COUNT_CASES; c++)
        expect(c->what, copies_drawn(c->count) == c->want);
    unsigned before = lumilang_guard().sizes_clamped;
    copies_drawn(",\"count\":255");
    unsigned at_ceiling = lumilang_guard().sizes_clamped - before;
    copies_drawn(",\"count\":256");
    unsigned past_ceiling = lumilang_guard().sizes_clamped - before - at_ceiling;
    snprintf(got, sizeof got, "%u held at 255, %u at 256", at_ceiling, past_ceiling);
    expect("a count past 255 is counted as held, one at 255 is not (CAP-1)", at_ceiling == 0 && past_ceiling == 1);
    lumilang_set_max_nodes(0);
    lvmock_pool(LVMOCK_POOL_TOTAL, 256);
}

RUN_ALL(two_instances_never_share_a_key_or_a_verb, a_tap_that_sets_writes_its_own_instance_only,
        a_repeat_of_instances_makes_repeat_count_copies)
