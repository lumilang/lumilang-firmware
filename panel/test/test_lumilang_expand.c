/*
 * UI-58 - instances of one component, each with its own frame: keys, params,
 * verbs, copies of a repeat; on the records build, read from the dump's rows.
 *
 *     python3 panel/test/test_lumilang_expand.py
 *
 * Siblings bind, patch, tap and emit apart, a nested one reads `a.p.v`, and a
 * repeat of instances makes the copies repeat_count says. What the instance
 * documents draw against the documents written out is test_lumilang_expand.py's.
 * @req UI-58 @req UI-75
 */
#include <stdio.h>

#include "lumilang_records_rig.h"

static const char *DOC_TWO =
    "{\"lumilang\":1,\"id\":\"t\",\"components\":{"
      "\"strip\":{\"params\":{\"h\":20},\"root\":{\"type\":\"col\",\"children\":["
        "{\"type\": \"box\", \"id\": \"bar\", \"width\": 10, \"height\": \"{lvl}\"},"
        "{\"type\": \"box\", \"id\": \"base\", \"width\": 10, \"height\": \"{lvl / 2 + h}\"},"
        "{\"type\":\"button\",\"id\":\"hit\",\"text\":\"x\",\"on\":{\"tap\":\"hit\",\"hold\":\"/all\"}},"
        "{\"type\":\"button\",\"id\":\"up\",\"text\":\"+\",\"on\":{\"tap\":{\"set\":{\"lvl\":70}}}},"
        "{\"type\":\"pad\",\"id\":\"p\"}]}},"
      "\"pad\":{\"root\": {\"type\": \"box\", \"width\": 10, \"height\": \"{v}\"}}},"
    "\"root\":{\"type\":\"row\",\"children\":["
      "{\"type\":\"strip\",\"id\":\"a\"},{\"type\":\"strip\",\"id\":\"b\",\"h\":30}]}}";

#define STATE0 "{\"a.lvl\":40,\"b.lvl\":60,\"lvl\":99,\"a.p.v\":12,\"b.p.v\":14}"
#define STATE1 "{\"a.lvl\":10,\"b.lvl\":60,\"lvl\":99,\"a.p.v\":12,\"b.p.v\":14}"

static char got[160];
static lumilang_report_t rep;

/* The shown record `id`'s height in px; -1 when none is shown. */
static int32_t tall(const char *id)
{
    lumilang_dump_record_t row;
    return rig_record(id, &row) ? row.area.y2 - row.area.y1 + 1 : -1;
}

/* Two records' heights, by id, into `got`; true when they are `a` and `b`. */
static bool heights(const char *ida, int32_t a, const char *idb, int32_t b)
{
    int32_t height_a = tall(ida), height_b = tall(idb);
    snprintf(got, sizeof got, "%s is %d, %s is %d", ida, (int) height_a, idb, (int) height_b);
    return height_a == a && height_b == b;
}

/* The verb record `id` reports for a tap (`hold` false) or a hold; "-" for none. */
static const char *verb_of(const char *id, bool hold)
{
    lumilang_dump_record_t row;
    const char *verb = rig_record(id, &row) ? hold ? row.hold : row.tap : NULL;
    return verb ? verb : "-";
}

/* A tap at the middle of the shown record `id`. */
static void tap_on(const char *id)
{
    lumilang_dump_record_t row;
    if (rig_record(id, &row)) rig_tap((row.area.x1 + row.area.x2) / 2, (row.area.y1 + row.area.y2) / 2);
}

/* `doc` loaded with `state` and drawn; whether that built a screen (a patch builds none) or put another one up. */
static bool rebuilds(const char *doc, const char *state)
{
    int built = lumilang_builds_debug();
    const void *screen = rig_screen();
    rig_load(doc, state, &rep);
    return lumilang_builds_debug() != built || rig_screen() != screen;
}

/* DOC_TWO on the glass at its first state; whether that built a screen. */
static bool two_instances(void)
{
    world();
    return rebuilds(DOC_TWO, STATE0);
}

static void two_instances_never_share_a_key_or_a_verb(void)
{
    bool built = two_instances();
    snprintf(got, sizeof got, "%d records built", rep.nodes);
    expect("the first render builds the records", built);
    expect("each instance reads its own key: a.lvl 40, b.lvl 60, never lvl", heights("a.bar", 40, "b.bar", 60));
    expect("an expr reads a.lvl and its instance's param: 40 / 2 + 20, 60 / 2 + 30", heights("a.base", 40, "b.base", 60));
    expect("a nested instance reads a.p.v and b.p.v, its root taking the id a.p", heights("a.p", 12, "b.p", 14));

    snprintf(got, sizeof got, "taps %s / %s, hold %s", verb_of("a.hit", false), verb_of("b.hit", false), verb_of("a.hit", true));
    expect("each instance emits its own verb, and /all is the global one",
           !strcmp(verb_of("a.hit", false), "a.hit") && !strcmp(verb_of("b.hit", false), "b.hit")
           && !strcmp(verb_of("a.hit", true), "all"));
    lumilang_dump_record_t row;
    snprintf(got, sizeof got, "an unscoped id is on the glass");
    expect("no unscoped id is left", !rig_record("bar", &row) && !rig_record("p", &row));

    bool rebuilt = rebuilds(DOC_TWO, STATE1);
    bool same = heights("a.bar", 10, "b.bar", 60);
    expect("a.lvl changing patches a alone, in place", same && !rebuilt);
}

static void a_tap_that_sets_writes_its_own_instance_only(void)
{
    two_instances();
    tap_on("a.up");
    expect("a.up's set writes a.lvl: a.bar 70, b.bar still 60", heights("a.bar", 70, "b.bar", 60));
    tap_on("b.up");
    expect("b.up's set writes b.lvl: both 70", heights("a.bar", 70, "b.bar", 70));
}

/* A document whose repeat of `cell` instances is written with the `count` member that `%s` stands for. */
#define REPEAT_OF_CELLS \
    "{\"lumilang\":1,\"id\":\"t\",\"components\":{\"cell\":{\"root\":{\"type\":\"label\",\"text\":\"n\"}}}," \
    "\"root\":{\"type\":\"col\",\"children\":[{\"type\":\"repeat\"%s,\"children\":[" \
    "{\"type\":\"cell\",\"id\":\"c\"}]}]}}"

/* The copies a repeat written with `count` drew, counted up to the first gap, hidden ones too; -1: refused. */
static int copies_drawn(const char *count)
{
    char text[512], id[16];
    snprintf(text, sizeof text, REPEAT_OF_CELLS, count);
    world();
    if (lumilang_load(text, "{}", &rep) != ESP_OK) {
        snprintf(got, sizeof got, "count %s refused", count);
        return -1;
    }
    rig_run(rig_now() + 5);
    lumilang_dump_record_t row;
    int copies = 0;
    for (int index = 0; rig_row(index, &row); index++) {
        snprintf(id, sizeof id, "c_%d", copies);
        if (row.id && !strcmp(row.id, id)) copies++;
    }
    snprintf(got, sizeof got, "%d copies for count %s", copies, count[0] ? count : "(missing)");
    return copies;
}

/* What `repeat_count` makes of each way to write a count (UI-75). */
static const struct count_case { const char *what, *count; int want; } COUNT_CASES[] = {
    {"count 2 is two copies", ",\"count\":2", 2},
    {"count 3.0 is three copies", ",\"count\":3.0", 3},
    {"count 0 is none", ",\"count\":0", 0},
    {"a negative count is none", ",\"count\":-1", 0},
    {"count 256 is clamped to 255", ",\"count\":256", 255},
    {"a missing count is none", "", 0},
    {"a text count draws none: the records build refuses it by name", ",\"count\":\"3\"", -1},
};

static void a_repeat_of_instances_makes_repeat_count_copies(void)
{
    lumilang_set_max_nodes(300);   /* 255 copies, one record each, past the default board's room */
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
}

RUN_ALL(two_instances_never_share_a_key_or_a_verb, a_tap_that_sets_writes_its_own_instance_only,
        a_repeat_of_instances_makes_repeat_count_copies)
