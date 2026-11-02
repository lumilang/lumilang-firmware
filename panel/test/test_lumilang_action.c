/* @req UI-5
 * @req FMT-1
 *
 * What a document's VERBS and NAMES become, asked through the only API that
 * can answer: lumilang/engine/lumilang.c's own readers, with LVGL faked away.
 *
 *     python3 panel/test/test_lumilang_action.py
 *
 * This is the third suite against panel/test/lvmock/ and it is deliberately
 * not a second copy of either of the other two. test_lumilang_algo.c asks what
 * lumilang.c DECIDES - what it charges a document, which cascade it resolves,
 * what it deletes before it builds. test_lumilang_dev3.c asks whether a state
 * change patches instead of rebuilding. Neither has ever asked what a built
 * widget CARRIES, and until this file nothing did: `lumilang_node_verbs()`,
 * `lumilang_node_hold_verb()` and `lumilang_node_note()` had no caller in any test
 * in the tree, in panel/ or in lumilang/.
 *
 * That gap is specific rather than incidental. lumilang.h says of the verb
 * readers that "the only place that can read it back is the file that put it
 * there" - an LVGL object has one user-data slot, the id already holds it, and
 * a verb, a `note` and an item index are hung on event descriptors and found
 * again by which FUNCTION is registered. So every consumer of those readers is
 * a tree dump or a checker one tier away (lumilang/TREEDUMP.md, lumilang/uicheck.py),
 * and a renderer that hung the wrong string on the wrong widget would show up
 * there as a checker being wrong about a screen, which is the hardest possible
 * place to find it.
 *
 * ---------------------------------------------------------------------------
 * Where these assertions come from
 *
 * Every check below was a sentence in lumilang/engine/lumilang_action.inc first. That
 * is the point of the file: a comment saying what the code does is prose that
 * drifts in silence, and the same sentence as a check cannot. Where a comment
 * said only WHAT, it is gone and the check stands in its place; where it said
 * WHY - why the callback pointer is the tag, why the arena is its own heap
 * block, why `columns` and `span` are deliberately missing from KNOWN_KINDS - it
 * is still at the code, because no test can assert a reason, and a behaviour
 * with no stated reason is one the next person optimises away.
 *
 * ---------------------------------------------------------------------------
 * Every claim here has been seen failing
 *
 * panel/test/redcheck_lumilang_action.py breaks the renderer at the line that
 * decides each behaviour below, one at a time, and shows this suite going red
 * for it. Run it. A check nobody has watched fail is not evidence, and this
 * repository has now found ten that reported success without observing what
 * they claimed.
 *
 * Two kinds of line are NOT claims and are not covered that way: the
 * `... renders` assertions, which are guards saying the fixture was built at
 * all, and the `... reached the widget` ones, which say the probe found what
 * it went looking for. A guard failing means the case did not run; that is why
 * they are here and why they are not counted as behaviour.
 *
 * ---------------------------------------------------------------------------
 * What is NOT here
 *
 * No timing, no instruction count, no byte figure. The mock charges a round
 * 256 bytes a widget so that no cost can be read out of it (lv_mock.h says
 * this at length), and a share measured against it has a fictional
 * denominator - cJSON lookups were 3.3% of a render against real LVGL and 28.5%
 * against lvmock (when lumilang.c used them), the same absolute cost over a smaller total. Nothing in this
 * file may be quoted as a performance figure.
 */
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_err.h"
#include "lumilang.h"
#include "lumilang_debug.h"
#include "lv_mock.h"
#include "theme/lumilang_route_data.h"   /* LUMILANG_ROUTE_CURVE_SEGMENTS */
#include "lumilang_theme.h"
#include "lumilang_icons.h"     /* lumilang_icons_set(): the parse hooks that pack points */
#include "lumilang_doc.h"       /* lumilang_load_parsed_into(): a document the test parsed itself */
#include "luminode.h"

static int fails, checks;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

static void ok_eq(long got, long want, const char *what)
{
    checks++;
    if (got != want) {
        fails++;
        printf("  FAIL  %s: got %ld, want %ld\n", what, got, want);
    }
}

static void ok_str(const char *got, const char *want, const char *what)
{
    checks++;
    if (!got || strcmp(got, want)) {
        fails++;
        printf("  FAIL  %s: got \"%s\", want \"%s\"\n", what, got ? got : "(null)", want);
    }
}

static void ok_null(const char *got, const char *what)
{
    checks++;
    if (got) {
        fails++;
        printf("  FAIL  %s: got \"%s\", want (null)\n", what, got);
    }
}

/* The pool every render below is admitted against. Nothing here is about the
 * budget - test_lumilang_algo.c owns that - so the figure only has to be large
 * enough that budget_check() never refuses; it is the same measured total that
 * file uses, so the two suites describe one panel and not two. */
#define POOL_TOTAL LVMOCK_POOL_TOTAL   /* the single measured figure now lives in lv_mock.h, issue #498 */

/* ---------------------------------------------------------------- probes -- */

/* lumilang_load_into() cleans its parent first, so one container serves every
 * case here. The screen bookkeeping lumilang_load() does is DEV-9's subject and
 * test_lumilang_algo.c's; nothing below has an opinion about it. */
static lv_obj_t *probe;

static void world(void)
{
    lvmock_boot(800, 480);
    lumilang_set_dpi(133);
    lumilang_set_shape("rect");
    lumilang_set_scale(1.0f);
    lumilang_set_safe_inset(0);
    lumilang_set_bar_inset(0);
    probe = lv_obj_create(lv_screen_active());
}

static lumilang_report_t g_rep;

static esp_err_t render(const char *doc, const char *state)
{
    lvmock_free_measured();
    memset(&g_rep, 0, sizeof g_rep);
    return lumilang_load_into(probe, doc, state, &g_rep);
}

/* The widget a document node with `id` became, found the way lumilang/TREEDUMP.md
 * finds one: an id is the object's user data. Depth-first, so "the first" is
 * document order. */
static lv_obj_t *by_id(lv_obj_t *root, const char *id)
{
    if (!root) return NULL;
    const char *u = lumilang_obj_id(root);
    if (u && !strcmp(u, id)) return root;
    uint32_t n = lv_obj_get_child_count(root);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *hit = by_id(lv_obj_get_child(root, i), id);
        if (hit) return hit;
    }
    return NULL;
}

/* The POINTER an id was stored at, not the text. Two nodes naming the same
 * string must land on one arena slot, which is a pointer question and not a
 * strcmp one. */
static const void *id_slot(lv_obj_t *root, const char *id)
{
    lv_obj_t *o = by_id(root, id);
    return o ? lumilang_obj_id(o) : NULL;
}

static const char *tap_of(lv_obj_t *o)
{
    const char *tap = NULL, *chg = NULL;
    lumilang_node_verbs(o, &tap, &chg);
    return tap;
}

static const char *change_of(lv_obj_t *o)
{
    const char *tap = NULL, *chg = NULL;
    lumilang_node_verbs(o, &tap, &chg);
    return chg;
}

/* ============================================================== the verbs == */

/* lumilang_action.inc: "which FUNCTION is registered is the only way another file
 * can read back a verb, a `note` or an item index". That comment stays - it is
 * the reason the mechanism is what it is, and LVGL publishing no getter for a
 * descriptor's filter is not something a test can state. What a test CAN state
 * is that the reading works, in both directions, which nothing did before. */
static void the_verbs_a_widget_carries(void)
{
    world();

    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
                 "{\"type\":\"button\",\"id\":\"go\",\"text\":\"Go\","
                 "\"on\":{\"tap\":{\"emit\":\"go.pressed\"}}},"
                 "{\"type\":\"slider\",\"id\":\"dim\","
                 "\"on\":{\"change\":{\"emit\":\"dim.set\"}}},"
                 "{\"type\":\"label\",\"id\":\"plain\",\"text\":\"nothing\"}]}}",
                 NULL), ESP_OK,
          "a document with two verbs and a plain label renders");

    ok_str(tap_of(by_id(probe, "go")), "go.pressed",
           "a button's `on.tap` verb is read back off the widget");
    ok_null(change_of(by_id(probe, "go")),
            "and it carries no change verb");
    ok_str(change_of(by_id(probe, "dim")), "dim.set",
           "a slider's `on.change` verb is read back off the widget");
    ok_null(tap_of(by_id(probe, "dim")),
            "and it carries no tap verb");
    ok_null(tap_of(by_id(probe, "plain")),
            "a node with no action carries no tap verb");
    ok_null(change_of(by_id(probe, "plain")),
            "nor a change one");

    /* The distinction lumilang.h says the dump exists to make: a verb is what
     * separates a touch target from a thing LVGL merely left clickable.
     *
     * ONE DIRECTION ONLY, deliberately. "a label with no verb is not
     * clickable" is a true sentence about lumilang.c and it is NOT asserted here,
     * because the mock creates every object with no flags at all while real
     * LVGL's constructors set CLICKABLE on a button - so the check would pass
     * on an empty object and observe nothing. It would read as coverage of the
     * one half of this that actually went wrong in the field (the row inside a
     * button that ate the tap, lumilang_build.inc). That half needs real LVGL and
     * belongs to lumilang/test_layout.py's dumps. */
    ok(lv_obj_has_flag(by_id(probe, "go"), LV_OBJ_FLAG_CLICKABLE),
       "a node with a tap verb is made clickable");
}

/* A hold is delivered ONCE: LVGL's repeat event is registered only for a node
 * that asks for a run with `on.repeat` (UI-108, test_lumilang_input.c's
 * test_repeat), at the rate the device sets. ONE descriptor on the object is
 * the whole assertion: a repeat registration would be a second one. */
static void a_hold_is_registered_once(void)
{
    world();

    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"button\",\"id\":\"b\","
                 "\"on\":{\"hold\":{\"emit\":\"b.held\"}}}}", NULL), ESP_OK,
          "a button that only holds renders");
    lv_obj_t *b = by_id(probe, "b");
    ok_str(lumilang_node_hold_verb(b), "b.held",
           "an `on.hold` verb is read back off the widget");
    ok_eq((long) lv_obj_get_event_count(b), 1,
          "and it is the object's ONE callback, so no repeat was registered");

    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"button\",\"id\":\"b\","
                 "\"text\":\"x\"}}", NULL), ESP_OK,
          "a button with no action renders");
    ok_null(lumilang_node_hold_verb(by_id(probe, "b")),
            "and carries no hold verb");

    /* All three at once, with no crosstalk between the three readers - which
     * is what "the callback pointer is the tag" buys, and the only way to see
     * it is to ask all three of one widget. */
    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"button\",\"id\":\"b\","
                 "\"on\":{\"tap\":{\"emit\":\"t\"},\"hold\":{\"emit\":\"h\"},"
                 "\"change\":{\"emit\":\"c\"}}}}", NULL), ESP_OK,
          "a button carrying all three verbs renders");
    lv_obj_t *all = by_id(probe, "b");
    ok_str(tap_of(all), "t", "its tap verb is the tap verb");
    ok_str(lumilang_node_hold_verb(all), "h", "its hold verb is the hold verb");
    ok_str(change_of(all), "c", "its change verb is the change verb");
}

/* The `note` an exemption is recorded in, read back the same way. lumilang.h:
 * "no producer emitted it, so the only notes that ever reached a checker were
 * the ones in hand-typed fixtures" - which is the state this file's absence
 * left the reader in, one tier up. @req UI-5 */
static void a_note_travels_to_the_widget(void)
{
    world();

    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
                 "{\"type\":\"label\",\"id\":\"n\",\"text\":\"x\","
                 "\"note\":\"TOUCH-17: read-only readout\"},"
                 "{\"type\":\"label\",\"id\":\"m\",\"text\":\"y\"}]}}", NULL),
          ESP_OK, "a document with one noted node renders");
    ok_str(lumilang_node_note(by_id(probe, "n")), "TOUCH-17: read-only readout",
           "a node's `note` is read back off the widget");
    ok_null(lumilang_node_note(by_id(probe, "m")),
            "and a node with no note carries none");

    /* An empty `note` is not a note: `nlen` gates the whole thing, so a
     * document writing "" does not hang an empty exemption on a widget for a
     * checker to find. */
    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"label\",\"id\":\"n\","
                 "\"text\":\"x\",\"note\":\"\"}}", NULL), ESP_OK,
          "a node with an empty note renders");
    ok_null(lumilang_node_note(by_id(probe, "n")),
            "and carries no note at all");
}

/* ============================================================ the actions == */

/* #905: a string under a trigger is `{"emit": string}`; a flag takes `expr`, `ge`, `le`. */
static void a_verb_string_and_an_expression_flag(void)
{
    world();
    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
                 "{\"type\":\"button\",\"id\":\"go\",\"text\":\"Go\",\"on\":{\"tap\":\"go.pressed\"}},"
                 "{\"type\":\"button\",\"id\":\"abs\",\"text\":\"Abs\",\"on\":{\"tap\":\"/abs\"}},"
                 "{\"type\":\"label\",\"id\":\"gone\",\"text\":\"x\",\"hidden\":{\"expr\":\"n * 2 >= 4\"}},"
                 "{\"type\":\"label\",\"id\":\"kept\",\"text\":\"x\",\"hidden\":{\"$\":\"n\",\"le\":1}},"
                 "{\"type\":\"label\",\"id\":\"ge\",\"text\":\"x\",\"hidden\":{\"$\":\"n\",\"ge\":2}}]}}",
                 "{\"n\":2}"), ESP_OK, "a document with the shorthand and expression flags renders");
    ok_str(tap_of(by_id(probe, "go")), "go.pressed", "a string under `on.tap` is the verb it emits");
    const char *slashed = tap_of(by_id(probe, "abs"));
    ok(slashed && !strcmp(slashed, "/abs"), "and without `components` a leading slash is part of it");
    ok(by_id(probe, "gone") == NULL, "an `expr` flag that is true hides its node");
    ok(by_id(probe, "kept") != NULL, "`le` compares: 2 <= 1 is false, so the node stays");
    ok(by_id(probe, "ge") == NULL, "`ge` compares: 2 >= 2 hides the node");
}

/* lumilang_action.inc used to say "`nav` is delivered as the verb `nav.<target>`"
 * and "`set` is not performed at all and is counted as ignored". Both were
 * bare statements of behaviour; both are checks now. The reasons they gave -
 * the navigation stack is per app, a document does not write its own state -
 * are still at the code. */
static void a_nav_becomes_a_prefixed_verb(void)
{
    world();

    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"button\",\"id\":\"s\","
                 "\"text\":\"Settings\",\"on\":{\"tap\":{\"nav\":\"settings\"}}}}",
                 NULL), ESP_OK, "a button that navigates renders");
    ok_str(tap_of(by_id(probe, "s")), "nav.settings",
           "a `nav` target arrives at the reader as `nav.<target>`");
    ok_eq(g_rep.ignored_props, 0, "and nothing about it is reported unread");
}

static void a_set_action_is_refused_and_counted(void)
{
    world();

    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"button\",\"id\":\"s\","
                 "\"text\":\"Write\",\"on\":{\"tap\":{\"set\":{\"x\":1}}}}}",
                 NULL), ESP_OK, "a button asking to write the state renders");
    ok_null(tap_of(by_id(probe, "s")),
            "and emits nothing: `set` is not performed");
    ok_eq(g_rep.ignored_props, 1, "and it is counted as ignored");

    /* An `emit` that resolves to no string is the other refusal on this path,
     * and it is counted the same way rather than passing silently. */
    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"button\",\"id\":\"s\","
                 "\"text\":\"Go\",\"on\":{\"tap\":{\"emit\":{\"$\":\"absent\"}}}}}",
                 "{\"other\":1}"), ESP_OK,
          "a button bound to a verb the state does not carry renders");
    ok_null(tap_of(by_id(probe, "s")), "and emits nothing");
    ok_eq(g_rep.ignored_props, 1, "and that is counted too");
}

/* A `nav` verb lives in the document's arena, sized for every one it names:
 * seventeen buttons, once past the old 16-slot pool, each carry their OWN verb. */
static void every_nav_carries_its_own_verb(void)
{
    world();

    char doc[4096];
    int at = snprintf(doc, sizeof doc,
                      "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":[");
    for (int i = 0; i < 17; i++) {
        at += snprintf(doc + at, sizeof(doc) - (size_t) at,
                       "%s{\"type\":\"button\",\"id\":\"b%d\","
                       "\"on\":{\"tap\":{\"nav\":\"n%d\"}}}",
                       i ? "," : "", i, i);
    }
    snprintf(doc + at, sizeof(doc) - (size_t) at, "]}}");

    ok_eq(render(doc, NULL), ESP_OK, "seventeen navigating buttons render");

    int carried = 0;
    for (int i = 0; i < 17; i++) {
        char id[8], want[16];
        snprintf(id, sizeof id, "b%d", i);
        snprintf(want, sizeof want, "nav.n%d", i);
        const char *v = tap_of(by_id(probe, id));
        if (v && !strcmp(v, want)) carried++;
    }
    ok_eq(carried, 17, "all seventeen carry their own verb");
    ok_eq(g_rep.ignored_props, 0, "and none is reported unread");
}

/* lumilang_action.inc: "a BOUND `emit` is copied and hung on the widget - which
 * is what makes it survive a virtualised list". The copy is what the check
 * below is for: the verb a widget carries is the STATE's string, and it is
 * still readable after the render that made it has returned. @req UI-15 */
static void a_bound_emit_is_the_state_s_string(void)
{
    world();

    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"button\",\"id\":\"b\","
                 "\"text\":\"Go\",\"on\":{\"tap\":{\"emit\":{\"$\":\"verb\"}}}}}",
                 "{\"verb\":\"lamp.toggle\"}"), ESP_OK,
          "a button whose verb comes from the state renders");
    ok_str(tap_of(by_id(probe, "b")), "lamp.toggle",
           "and carries the state's verb, not the binding");
    ok_eq(g_rep.ignored_props, 0, "with nothing reported unread");

    /* The same state, a different key: the reader has to follow the document's
     * binding and not the first string in the state. */
    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"button\",\"id\":\"b\","
                 "\"text\":\"Go\",\"on\":{\"tap\":{\"emit\":{\"$\":\"other\"}}}}}",
                 "{\"verb\":\"lamp.toggle\",\"other\":\"lamp.off\"}"), ESP_OK,
          "a button bound to the other key renders");
    ok_str(tap_of(by_id(probe, "b")), "lamp.off",
           "and carries that key's verb");
}

/* ============================================================== the names == */

/* Two nodes naming the same string land on ONE arena slot. The comment that
 * says so stays at the code, because what it goes on to say - that this is
 * what makes sizing the arena in a single walk correct, when virt_build_item()
 * re-enters build() over the same template on every window move - is a reason
 * and not a behaviour. This is the behaviour half, and it is a POINTER
 * comparison: two equal strings at two addresses would pass a strcmp and mean
 * the arena had been charged twice for one name. */
static void a_name_is_stored_once(void)
{
    world();

    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
                 "{\"type\":\"label\",\"id\":\"same\",\"text\":\"a\"},"
                 "{\"type\":\"label\",\"id\":\"other\",\"text\":\"b\"}]}}", NULL),
          ESP_OK, "two labels with different ids render");
    const void *a = id_slot(probe, "same");
    const void *b = id_slot(probe, "other");
    ok(a && b && a != b,
       "two different names are two different arena slots, both reachable");

    /* An id and a note with the SAME text: one slot, because the arena is
     * keyed on the text and not on which key it came from. */
    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"label\",\"id\":\"dup\","
                 "\"text\":\"x\",\"note\":\"dup\"}}", NULL), ESP_OK,
          "a node whose note repeats its id renders");
    lv_obj_t *o = by_id(probe, "dup");
    ok(o != NULL, "and the id reached the widget");
    ok(o && (const void *) lumilang_node_note(o) == (const void *) lumilang_obj_id(o),
       "the note and the id are one arena slot, not two copies");

    /* Only an escaped string is decoded into the arena; a plain one is the
     * document pool's own copy, so the reuse is seen through escapes. */
    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"label\",\"id\":\"\\u0065sc\","
                 "\"text\":\"x\",\"note\":\"\\u0065sc\"}}", NULL), ESP_OK,
          "a node whose escaped note repeats its escaped id renders");
    o = by_id(probe, "esc");
    ok(o && (const void *) lumilang_node_note(o) == (const void *) lumilang_obj_id(o),
       "a decoded name already in the arena is returned, not copied again");
}

/* ====================================================== the unread report == */

/* lumilang_action.inc used to say "A key the schema does not name arrives as
 * LUMIK_UNKNOWN and is reported" and, of KNOWN_KINDS, "anything else is counted
 * and named". Both are checks now.
 *
 * What is still at the code, and must be: that `columns` and `span` are
 * DELIBERATELY absent from that table because build() names them itself and
 * better. Without that sentence the table looks like it has two holes in it,
 * and the last two checks here are what make the sentence auditable - the
 * report still counts them, from somewhere else. @req FMT-1 */
static void an_unread_property_is_counted_and_named(void)
{
    world();

    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"label\",\"id\":\"l\","
                 "\"text\":\"x\"}}", NULL), ESP_OK, "a plain label renders");
    ok_eq(g_rep.ignored_props, 0, "and reports nothing unread");

    /* A key the schema does not name at all. */
    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"label\",\"id\":\"l\","
                 "\"text\":\"x\",\"glow\":3}}", NULL), ESP_OK,
          "a label carrying a key this renderer does not know renders");
    ok_eq(g_rep.ignored_props, 1, "and the key is counted");

    /* A key the schema knows, on a node kind that does not read it. This is
     * the half KNOWN_KINDS decides, and the half that let `wrap` sit in the
     * schema unread for months. */
    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"bar\",\"id\":\"v\","
                 "\"value\":50,\"text\":\"50\"}}", NULL), ESP_OK,
          "a bar carrying `text` renders");
    ok_eq(g_rep.ignored_props, 1, "and `text` on a bar is counted: a bar draws none");
    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"label\",\"id\":\"v\","
                 "\"text\":\"50\"}}", NULL), ESP_OK,
          "the same key on a label renders");
    ok_eq(g_rep.ignored_props, 0, "and is not counted: a label is what reads it");

    /* Inside a `when` patch too, which is where an unread key is least
     * visible - the patch may not even be for this panel's size class. */
    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"label\",\"id\":\"l\","
                 "\"text\":\"x\",\"when\":{\"wide\":{\"glow\":3}}}}", NULL),
          ESP_OK, "a label whose breakpoint says something unreadable renders");
    ok_eq(g_rep.ignored_props, 1, "and that is counted as well");

    /* And the pair the table deliberately omits. `columns` on a `col` and `span`
     * outside a grid are both reported - by build(), which can say which shape
     * the document meant. A silent zero here would mean the omission had
     * become a hole. */
    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"col\",\"columns\":2,"
                 "\"children\":[{\"type\":\"label\",\"text\":\"a\"}]}}", NULL),
          ESP_OK, "a col carrying `cols` renders");
    ok_eq(g_rep.ignored_props, 1, "and `cols` on a col is reported by build()");
    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
                 "{\"type\":\"label\",\"text\":\"a\",\"span\":2}]}}", NULL),
          ESP_OK, "a col whose child claims a span renders");
    ok_eq(g_rep.ignored_props, 1, "and `span` outside a grid is reported by build()");
}

/* =============================================================== the lines == */

/* @req UI-29 - a `line` draws itself onto a bare lv_obj (lumilang_build.inc's
 * LUMIVV_LINE case), so there is no widget-level state a getter like
 * lvmock_arc_from() could read - lvmock_fire_draw() asks the node's own
 * LV_EVENT_DRAW_MAIN handler to run and lvmock_line_draw() is what it drew,
 * the same "ask the callback, not the object" shape the verb tests above
 * already use. */
static void a_line_draws_its_points_and_style(void)
{
    world();

    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"line\",\"id\":\"ln\","
                 "\"width\":40,\"height\":10,\"points\":[[0,50],[100,50]]}}", NULL),
          ESP_OK, "a two-point line renders");
    lv_obj_t *ln = by_id(probe, "ln");
    lvmock_fire_draw(ln);
    ok_eq(lvmock_line_draws(), 1, "two points is one segment");
    const lv_draw_line_dsc_t *d0 = lvmock_line_draw(0);
    ok(d0 && d0->p1.x == 0 && d0->p1.y == 5, "the first point is 0%,50% of a 40x10 box: (0,5)");
    ok(d0 && d0->p2.x == 40 && d0->p2.y == 5, "the second is 100%,50%: (40,5)");
    ok(d0 && d0->width == 2, "the default stroke width is 2px, unstyled");

    ok_eq(render("{\"lumilang\":1,\"classes\":{\"thick\":{\"stroke-width\":9}},"
                 "\"root\":{\"type\":\"line\",\"id\":\"ln\",\"class\":\"thick\","
                 "\"width\":40,\"height\":10,\"points\":[[0,0],[50,50],[100,0]]}}", NULL),
          ESP_OK, "a three-point styled line renders");
    ln = by_id(probe, "ln");
    lvmock_fire_draw(ln);
    ok_eq(lvmock_line_draws(), 2, "three points is two segments");
    const lv_draw_line_dsc_t *d1 = lvmock_line_draw(1);
    ok(d1 && d1->width == 9, "line_w reaches the second segment too, not only the first");

    /* A `fill` box resolves only when laid out, which this tier does not do. @req UI-50 */
    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
                 "{\"type\":\"line\",\"id\":\"ln\",\"width\":\"fill\",\"height\":10,"
                 "\"points\":[[0,0],[100,100]]}]}}", NULL),
          ESP_OK, "a line whose own width is 'fill' renders");
    ok_eq(g_rep.ignored_props, 0, "and is not refused: its points wait for the laid-out box");

    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"line\",\"id\":\"ln\","
                 "\"width\":10,\"height\":10,\"points\":[[0,0]]}}", NULL), ESP_OK,
          "a line with one point renders");
    ln = by_id(probe, "ln");
    lvmock_fire_draw(ln);
    ok_eq(lvmock_line_draws(), 0, "one point is not a line, drawn or not");
    ok_eq(g_rep.ignored_props, 1, "and is reported the same way");
}

/* @req UI-50 @req UI-93 - every polygon, clipped or not, fills in one pass: no triangle draw, its spans as rows. */
#define PG(pts) "{\"type\":\"polygon\",\"id\":\"pg\",\"width\":40,\"height\":40,\"points\":" pts "}"
#define PG_TRI PG("[[50,0],[100,100],[0,100]]")
struct fill_case { const char *doc; int rows; const char *what; };
static void a_polygon_fills_in_one_pass(void)
{
    static const struct fill_case cases[] = {
        { "{\"lumilang\":1,\"root\":" PG_TRI "}", -1,
          "an unclipped 3-point polygon fills in spans, no triangle draw" },
        { "{\"lumilang\":1,\"root\":" PG("[[0,0],[100,0],[100,100],[0,100]]") "}", 40,
          "a 4-point polygon fills one span per row of its 40px box" },
        { "{\"lumilang\":1,\"root\":" PG("[[10,10],[50,50],[90,90]]") "}", 0,
          "a zero-area 3-point polygon draws nothing" },
        { "{\"lumilang\":1,\"classes\":{\"c\":{\"clip\":true,\"border-radius\":8}},\"root\":{\"type\":\"box\","
          "\"class\":\"c\",\"width\":40,\"height\":40,\"children\":[" PG_TRI "]}}", -1,
          "a clipped 3-point polygon fills in spans too" },
    };
    world();
    for (size_t k = 0; k < sizeof cases / sizeof cases[0]; k++) {
        bool built = render(cases[k].doc, NULL) == ESP_OK;
        if (built) lvmock_fire_draw(by_id(probe, "pg"));
        int tris = lvmock_triangle_draws(), rows = lvmock_rect_draws();
        ok(built && tris == 0
           && (cases[k].rows < 0 ? rows > 0 : rows == cases[k].rows), cases[k].what);
    }
}
/* A packed `points` array's data slots are coordinates, not nodes: names_needed() must step over them. 16.18 is
 * 0x0652 in hundredths and lands where a slot keeps its key and type - LUMIN_STRING under `nav` - with 100 (10000)
 * where a string's length goes, so a walk that reads the data as nodes sizes a ~10 KB arena for nothing and
 * reads the pool's chunk table at index 39. */
static void packed_points_are_not_read_as_names(void)
{
    lumilang_icons_set(NULL);   /* the renderer's parse hooks, point packing among them */
    world();
    ok_eq(lumilang_load("{\"lumilang\":1,\"root\":" PG("[[100,100],[16.18,50],[50,0]]") "}", NULL, &g_rep), ESP_OK,
          "a polygon whose packed points spell a nav string renders");
    ok(lumilang_names_debug_cap() < 64, "and no names arena is sized from its coordinates");
}
#undef PG_TRI
#undef PG

/* @req UI-29 - a real regression: line_draw_cb() first drew ld->pt[] as
 * lv_draw_line()'s own coordinates unchanged, which are LAYER-ABSOLUTE, not
 * the object's local ones - a document percentage the way every other
 * `line` fact in this file is. It happened to draw *something* for an
 * object near the screen's own origin (nothing here caught it) and drew
 * nothing at all for one placed anywhere else, which a document author
 * only discovers by looking at a real screenshot (lumilang-line-node PR
 * report). This is the check that would have failed: an object moved away
 * from (0,0) must still draw at its OWN position, points added to it. */
static void a_line_draws_at_its_own_position_not_the_origin(void)
{
    world();

    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"line\",\"id\":\"ln\","
                 "\"width\":40,\"height\":10,\"points\":[[0,50],[100,50]]}}", NULL),
          ESP_OK, "a line renders");
    lv_obj_t *ln = by_id(probe, "ln");
    lv_obj_set_pos(ln, 200, 80);
    lvmock_fire_draw(ln);
    const lv_draw_line_dsc_t *d = lvmock_line_draw(0);
    ok(d && d->p1.x == 200 && d->p1.y == 85,
       "moved to (200,80), the first point is the object's position plus "
       "its own local (0,5), not (0,5) alone");
    ok(d && d->p2.x == 240 && d->p2.y == 85,
       "and the second is the position plus (40,5)");
}

/* @req UI-30 - a needle's own closed shape (lumilang.schema.json), the exact
 * trig lv_scale_set_line_needle_value() computes (vendored lv_scale.c):
 * pivot is the box centre, and 0/90/180 degrees are exact integers under
 * cos/sin - chosen so this checks real arithmetic, not a rounding
 * coincidence. On a 100x100 box, length 100 (so length_px = 50): value 0
 * (angle 0 deg, three o'clock) -> tip (100,50); value 25 (angle 90 deg, six
 * o'clock - screen y grows downward) -> tip (50,100); value 50 (angle 180
 * deg, nine o'clock) -> tip (0,50). */
static void a_needle_computes_lv_scale_s_own_trig(void)
{
    world();

    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"line\",\"id\":\"ln\","
                 "\"width\":100,\"height\":100,\"needle\":{\"value\":0,"
                 "\"length\":50,\"from\":0,\"to\":360}}}", NULL), ESP_OK,
          "a needle at value 0 renders");
    lv_obj_t *ln = by_id(probe, "ln");
    lvmock_fire_draw(ln);
    ok_eq(lvmock_line_draws(), 1, "a needle is always one segment, pivot to tip");
    const lv_draw_line_dsc_t *d = lvmock_line_draw(0);
    ok(d && d->p1.x == 50 && d->p1.y == 50, "the pivot is the box centre");
    ok(d && d->p2.x == 100 && d->p2.y == 50, "value 0 points at three o'clock");

    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"line\",\"id\":\"ln\","
                 "\"width\":100,\"height\":100,\"needle\":{\"value\":25,"
                 "\"length\":50,\"from\":0,\"to\":360}}}", NULL), ESP_OK,
          "a needle at value 25 renders");
    lvmock_fire_draw(by_id(probe, "ln"));
    d = lvmock_line_draw(0);
    ok(d && d->p2.x == 50 && d->p2.y == 100, "a quarter turn points at six o'clock");

    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"line\",\"id\":\"ln\","
                 "\"width\":100,\"height\":100,\"needle\":{\"value\":50,"
                 "\"length\":50,\"from\":0,\"to\":360}}}", NULL), ESP_OK,
          "a needle at value 50 renders");
    lvmock_fire_draw(by_id(probe, "ln"));
    d = lvmock_line_draw(0);
    ok(d && d->p2.x == 0 && d->p2.y == 50, "half a turn points at nine o'clock");
}

/* @req UI-30 - `from`/`to` wrap the same way arc's own do (SPEC.md,
 * apply_arc_sweep()): equal values are the full circle starting there (a
 * clock's 12-o'clock start, `from`/`to` both 270 - the same case, not a
 * `to` past 360), and `to` below `from` wraps past 360 the plain way
 * (arc's own documented example, 315 to 45 is the 90 degrees across the
 * top). Neither needs `to` to exceed the schema's 0-360 range - re-derived
 * against arc's real convention rather than widening the cap. */
static void a_needle_s_from_to_wraps_the_way_arc_s_does(void)
{
    world();

    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"line\",\"id\":\"ln\","
                 "\"width\":100,\"height\":100,\"needle\":{\"value\":0,"
                 "\"length\":50,\"from\":270,\"to\":270}}}", NULL), ESP_OK,
          "a needle whose from equals to (270, a clock's 12 o'clock) renders");
    lvmock_fire_draw(by_id(probe, "ln"));
    const lv_draw_line_dsc_t *d = lvmock_line_draw(0);
    ok(d && d->p2.x == 50 && d->p2.y == 0,
       "value at min points straight up - twelve o'clock, not clipped to a "
       "zero-length sweep the way `to - from = 0` would give");

    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"line\",\"id\":\"ln\","
                 "\"width\":100,\"height\":100,\"needle\":{\"value\":50,"
                 "\"length\":50,\"from\":270,\"to\":270}}}", NULL), ESP_OK,
          "the same needle at value 50 renders");
    lvmock_fire_draw(by_id(probe, "ln"));
    d = lvmock_line_draw(0);
    ok(d && d->p2.x == 50 && d->p2.y == 100,
       "halfway round a full circle from twelve o'clock is six o'clock");

    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"line\",\"id\":\"ln\","
                 "\"width\":100,\"height\":100,\"needle\":{\"value\":50,"
                 "\"length\":50,\"from\":315,\"to\":45}}}", NULL), ESP_OK,
          "a needle whose to (45) is below its from (315) renders");
    lvmock_fire_draw(by_id(probe, "ln"));
    d = lvmock_line_draw(0);
    ok(d && d->p2.x == 100 && d->p2.y == 50,
       "arc's own documented 315-to-45 sweep (90 degrees across the top) "
       "at its midpoint points at three o'clock");

    /* from > to sweeps 270 the long way; v=50 is where that and the 90-degree short path disagree. */
    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"line\",\"id\":\"ln\","
                 "\"width\":100,\"height\":100,\"needle\":{\"value\":50,"
                 "\"length\":50,\"from\":135,\"to\":45}}}", NULL), ESP_OK,
          "the 135-to-45 gauge at its midpoint renders");
    lvmock_fire_draw(by_id(probe, "ln"));
    d = lvmock_line_draw(0);
    ok(d && d->p2.x == 50 && d->p2.y == 0,
       "135 down to 45 the long way (270 degrees) puts the midpoint at "
       "twelve o'clock, not frozen at 45 degrees and not the 90-degree "
       "short path across the gap");
}

/* @req UI-30 - a bound needle reads the SAME value out of the state that a
 * literal one is written with directly, and draws the identical geometry -
 * the read half of the mechanism the animation bridge sweeps between. The
 * PATCH half (a bound value moving without a rebuild, DEV-3's own claim)
 * needs lumilang_load()'s screen-owning path to exercise at all -
 * lumilang_load_into() (this file's own render(), a probe container) never
 * records a patch table, the same reason arc's own patch behaviour is not
 * independently re-tested here either; UI-28's arc_animate_to() this reuses
 * byte-for-byte is the precedent this leans on for that half. */
static void a_bound_needle_reads_the_state_like_a_literal_one(void)
{
    world();
    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"line\",\"id\":\"ln\","
                 "\"width\":100,\"height\":100,\"needle\":{"
                 "\"value\":{\"$\":\"v\",\"min\":0,\"max\":100},"
                 "\"length\":50,\"from\":0,\"to\":360}}}", "{\"v\":25}"),
          ESP_OK, "a needle bound to state renders");
    lvmock_fire_draw(by_id(probe, "ln"));
    const lv_draw_line_dsc_t *d = lvmock_line_draw(0);
    ok(d && d->p2.x == 50 && d->p2.y == 100,
       "state v=25 draws exactly where the literal value 25 case drew");
}

/* @req UI-36 - dots are spaced by path LENGTH: on a two-segment path whose
 * legs are 3:1, the halfway dot sits two thirds along the long leg, not at
 * the vertex. Exact values at 0, 1/2 and 1 of the way. */
static void flow_dots_are_spaced_by_length(void)
{
    world();
    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
                 "{\"type\":\"line\",\"id\":\"l\",\"width\":100,\"height\":100,"
                 "\"points\":[[0,0],[60,0],[60,20]],"
                 "\"motion\":{\"kind\":\"flow\",\"count\":2}}]}}", NULL), ESP_OK,
          "a line with a flow renders");
    lv_obj_t *l = by_id(probe, "l");
    int32_t x = -1, y = -1;
    ok_eq(lumilang_line_flow_point(l, 0, &x, &y) && x == 0 && y == 0, 1,
          "the start of the path is its first point");
    ok_eq(lumilang_line_flow_point(l, 500, &x, &y) && x == 40 && y == 0, 1,
          "halfway by length is 40 along the 60-unit leg, not the vertex");
    ok_eq(lumilang_line_flow_point(l, 1000, &x, &y) && x == 60 && y == 20, 1,
          "the end of the path is its last point");
    ok_eq(lumilang_line_flow_point(by_id(probe, "nope"), 500, &x, &y), 0,
          "a node that is not a line has no path");
}

/* @req UI-37 - a routed line registers, fills its parent outside the flow,
 * and takes its points from the anchors at the refresh hook; an end that
 * names nothing drops the route. The mock lays nothing out (both boxes sit
 * at the origin), so this proves the plumbing; the geometry is
 * lumilang/test_route.py's twins and plugin/host/render/test_route_layout.py. */
/* The two boxes a route runs between and the line that connects them: one
 * document, with `classes` and the line's own keys left to the case. */
static esp_err_t render_route(const char *styles, const char *line_keys)
{
    char doc[512];
    snprintf(doc, sizeof doc,
             "{\"lumilang\":1,%s\"root\":{\"type\":\"row\",\"children\":["
             "{\"type\":\"line\",\"id\":\"ab\",%s},"
             "{\"type\":\"box\",\"id\":\"a\",\"width\":40,\"height\":20},"
             "{\"type\":\"box\",\"id\":\"b\",\"width\":40,\"height\":20}]}}",
             styles, line_keys);
    return render(doc, NULL);
}

static void a_route_takes_its_points_from_the_layout(void)
{
    world();
    ok_eq(render_route("", "\"route\":{\"from\":\"a.e\",\"to\":\"b.w\","
                           "\"shape\":\"straight\"}"), ESP_OK,
          "a routed line renders");
    lv_obj_t *l = by_id(probe, "ab");
    ok_eq(lv_obj_has_flag(l, LV_OBJ_FLAG_IGNORE_LAYOUT), 1, "the connector takes no flex cell");
    ok_eq(lumilang_route_refresh(), 1, "one line is routed");
    lv_mock_refr();
    int32_t x = -1, y = -1;
    /* The mock's coords are x1..x1+w (one wider than LVGL's), so a's east
     * side is at 40 or 41 depending on which convention a reader assumes. */
    ok_eq(lumilang_line_flow_point(l, 0, &x, &y) && x >= 40 && x <= 41 && y == 10, 1,
          "the route leaves a's east side centre (40,10)");
    ok_eq(lumilang_line_flow_point(l, 1000, &x, &y) && x == 0 && y == 10, 1,
          "and arrives at b's west side centre (0,10)");
    ok_eq(lumilang_route_short(NULL, 0), 0, "no side ran out of room");

    world();
    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"row\",\"children\":["
                 "{\"type\":\"line\",\"id\":\"ab\",\"route\":{\"from\":\"a\",\"to\":\"nope\"}},"
                 "{\"type\":\"box\",\"id\":\"a\",\"width\":40,\"height\":20}]}}", NULL), ESP_OK,
          "a route to a missing id still renders the rest");
    ok_eq(lumilang_route_refresh(), 0, "and that route is dropped, not drawn");
}

/* @req UI-37 - a sheet drawn beside another leaves the first one's connector routed: a connector leaves the registry with its line, not with another document's render. */
static void a_second_sheet_leaves_the_first_ones_connector(void)
{
    world();
    ok_eq(render_route("", "\"route\":{\"from\":\"a.e\",\"to\":\"b.w\",\"shape\":\"straight\"}"), ESP_OK, "a routed line renders");
    ok_eq(lumilang_route_refresh(), 1, "one line is routed");
    lumilang_report_t second_report;
    lv_obj_t *second = lv_obj_create(lv_screen_active());
    ok_eq(lumilang_load_into(second, "{\"lumilang\":1,\"root\":{\"type\":\"box\",\"width\":10,\"height\":10}}", NULL, &second_report), ESP_OK,
          "a second sheet renders");
    ok_eq(lumilang_route_refresh(), 1, "the first sheet's line is still routed");
    lv_obj_delete(probe);
    ok_eq(lumilang_route_refresh(), 0, "and leaves the registry when its sheet goes");
}

/* @req UI-19 - a sheet reads its own node's `when`, not the one memoised for a document that stood at its address: the first
 * leaves the memo naming its root's `when`, and the second is parsed there with another member in that place, shaped as a `when`. */
static void a_sheet_does_not_read_a_freed_documents_when(void)
{
    static const char first_text[] = "{\"lumilang\":1,\"root\":{\"type\":\"box\",\"id\":\"r\",\"width\":30,\"height\":30,"
                                      "\"when\":{\"landscape\":{\"width\":50}}}}";
    static const char second_text[] = "{\"lumilang\":1,\"root\":{\"type\":\"box\",\"id\":\"r\",\"width\":30,\"height\":30,"
                                       "\"decoy\":{\"landscape\":{\"width\":70}}}}";
    world();
    lumilang_report_t report;
    ok_eq(lumilang_load("{\"lumilang\":1,\"root\":{\"type\":\"box\"}}", NULL, &report), ESP_OK, "a screen first, which starts the memo empty");
    lv_obj_t *holder = lv_obj_create(lv_screen_active());
    struct luminode_doc *first = luminode_parse(first_text, sizeof first_text - 1, NULL);
    ok_eq(lumilang_load_parsed_into(holder, first, 0, sizeof first_text - 1, NULL, &report), ESP_OK, "the first sheet renders");
    ok_eq(lv_obj_get_width(by_id(holder, "r")), 50, "its landscape `when` applies");
    lv_obj_delete(holder);
    struct luminode_doc *second = luminode_parse(second_text, sizeof second_text - 1, NULL);
    ok(second == first, "the second document is parsed where the first stood");
    holder = lv_obj_create(lv_screen_active());
    ok_eq(lumilang_load_parsed_into(holder, second, 0, sizeof second_text - 1, NULL, &report), ESP_OK, "the second sheet renders");
    ok_eq(lv_obj_get_width(by_id(holder, "r")), 30, "and takes no `when` of the first");
}

/* Whether the trace holds "<what> #<serial of id> <rest>". */
static bool traced(const char *what, const char *id, const char *rest)
{
    char want[48];
    snprintf(want, sizeof want, "%s #%d %s", what, lvmock_serial(by_id(probe, id)), rest);
    return lvmock_find_prefix(want, 0) != -1;
}

/* @req UI-37 @req UI-16 - a connector takes no grid cell either: listed first
 * in a two-column row, it leaves both boxes on one row, in cells 0 and 1. */
static void a_route_takes_no_grid_cell(void)
{
    const char *doc =
        "{\"lumilang\":1,\"root\":{\"type\":\"row\",\"id\":\"g\",\"columns\":2,\"children\":["
        "{\"type\":\"line\",\"route\":{\"from\":\"a\",\"to\":\"b\"},\"id\":\"ab\"},"
        "{\"type\":\"box\",\"id\":\"a\",\"height\":20},{\"type\":\"box\",\"id\":\"b\",\"height\":20}]}}";
    world();
    esp_err_t built = render(doc, NULL);
    ok_eq(built, ESP_OK, "a route in a grid renders");
    ok(traced("grid", "g", "rows 1"), "the grid has one row, not two");
    ok(traced("cell", "a", "0,0"), "the first box takes the first cell");
    ok(traced("cell", "b", "1,0"), "the second box takes the second cell, on the same row");
    ok(!traced("cell", "ab", ""), "the connector is given no cell");
}

/* @req UI-37 - the router flattens a curve into LUMILANG_ROUTE_CURVE_SEGMENTS
 * chords whatever the rail's size; route_take() thins them to the ones the
 * stroke can tell apart. THE ASSERTION THAT MATTERS IS THE SEGMENT COUNT:
 * thinning ld->pt[] without thinning ld->n leaves line_flow_point() and the
 * draw loop walking a rewritten prefix plus a stale tail, which still draws a
 * plausible rail - it was the first defect the investigation behind this hit
 * (research/lvgl-polyline.md), and the count is where it shows. */
static void a_route_is_simplified_to_its_own_stroke(void)
{
    world();
    ok_eq(render_route("\"classes\":{\"rail\":{\"stroke-width\":12}},",
                       "\"class\":\"rail\",\"route\":{\"from\":\"a.e\","
                       "\"to\":\"b.w\",\"shape\":\"curve\"}"), ESP_OK,
          "a curved route renders");
    lv_obj_t *l = by_id(probe, "ab");
    ok_eq(lumilang_route_refresh(), 1, "the curved rail is routed too");
    lv_mock_refr();
    lvmock_fire_draw(l);
    const int drawn = lvmock_line_draws();
    ok(drawn > 0 && drawn < LUMILANG_ROUTE_CURVE_SEGMENTS,
       "the drawn segments are fewer than the chords the router flattened, so "
       "ld->n was thinned with the points and not left behind");
    const lv_draw_line_dsc_t *first = lvmock_line_draw(0);
    const lv_draw_line_dsc_t *last = lvmock_line_draw(drawn - 1);
    /* The path accessor answers in the node's own coordinates; a draw
     * descriptor is in the layer's, which is the box's origin plus them. */
    lv_area_t box;
    lv_obj_get_coords(l, &box);
    int32_t x = -1, y = -1;
    ok(first && lumilang_line_flow_point(l, 0, &x, &y)
       && first->p1.x == box.x1 + x && first->p1.y == box.y1 + y,
       "the simplified rail still starts where the route starts");
    ok(last && lumilang_line_flow_point(l, 1000, &x, &y)
       && last->p2.x == box.x1 + x && last->p2.y == box.y1 + y,
       "and still ends where it ends");
}

/* @req PLG-92 - a change carries its value to the plugin's second callback,
 * and a gesture is one callback: s_verb_calls counts the other one. */
static const char *s_val_verb, *s_val_from;
static double s_val_value;
static int s_val_calls, s_verb_calls;

static void remember_value(const char *verb, const char *from, double value)
{
    s_val_verb = verb; s_val_from = from; s_val_value = value; s_val_calls++;
}

static void count_verb(const char *verb, const char *from)
{
    (void) verb; (void) from;
    s_verb_calls++;
}

static void on_event(const lumilang_event_t *event)
{
    if (event->kind == LUMILANG_EVENT_VALUE) remember_value(event->verb, event->from, event->value);
    else count_verb(event->verb, event->from);
}

static void listen(void)
{
    lumilang_on_event(on_event);
    s_val_calls = s_verb_calls = 0;
}

static void unlisten(void)
{
    lumilang_on_event(NULL);
}

/* The on.change callback registered on a widget, found the way
 * lumilang_node_verbs() finds its verb: by the user-data pointer it carries. */
static lv_event_cb_t verb_cb_of(lv_obj_t *o, const void *verb)
{
    uint32_t n = lv_obj_get_event_count(o);
    for (uint32_t i = 0; verb && i < n; i++) {
        lv_event_dsc_t *d = lv_obj_get_event_dsc(o, i);
        if (d && lv_event_dsc_get_user_data(d) == verb) return lv_event_dsc_get_cb(d);
    }
    return NULL;
}

static void a_change_carries_its_value(void)
{
    world();
    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
                 "{\"type\":\"slider\",\"id\":\"dim\",\"value\":42,"
                 "\"on\":{\"change\":{\"emit\":\"dim.set\"}}},"
                 "{\"type\":\"bar\",\"id\":\"lvl\",\"value\":7},"
                 "{\"type\":\"label\",\"id\":\"plain\",\"text\":\"x\"}]}}",
                 NULL), ESP_OK, "a slider, a bar and a label render");
    int32_t v = -1;
    ok_eq(lumilang_node_value(by_id(probe, "dim"), &v) && v == 42, 1,
          "a slider's value reads back");
    ok_eq(lumilang_node_value(by_id(probe, "lvl"), &v) && v == 7, 1,
          "a bar's value reads back");
    ok_eq(lumilang_node_value(by_id(probe, "plain"), &v), 0,
          "a label has no value to read");

    listen();
    lv_obj_t *dim = by_id(probe, "dim");
    lv_event_cb_t cb = verb_cb_of(dim, change_of(dim));
    ok_eq(cb != NULL, 1, "the slider carries an on.change callback");
    if (cb) cb(lv_mock_event(dim, (void *) change_of(dim), LV_EVENT_VALUE_CHANGED));
    ok_eq(s_val_calls, 1, "firing it calls the value callback once");
    ok_str(s_val_verb, "dim.set", "with the verb");
    ok_str(s_val_from, "dim", "and the node id");
    ok_eq(s_val_value == 42.0, 1, "and the slider's own value");
    ok_eq(s_verb_calls, 0, "and not the verb callback too: one change, one emit");
    unlisten();
}

/* @req UI-56 - a tap on a checked node asks for the flip and does not make it. */
static void a_checked_tap_asks_and_does_not_flip(void)
{
    static const char *DOC =
        "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
        "{\"type\":\"row\",\"id\":\"lamp\",\"checked\":{\"$\":\"on\"},\"on\":{\"tap\":\"lamp.set\"}},"
        "{\"type\":\"row\",\"id\":\"go\",\"on\":{\"tap\":\"go\"}}]}}";
    world();
    for (int on = 0; on <= 1; on++) {
        ok_eq(render(DOC, on ? "{\"on\":1}" : "{\"on\":0}"), ESP_OK, "a checked row renders");
        lv_obj_t *lamp = by_id(probe, "lamp");
        ok_eq(lv_obj_has_state(lamp, LV_STATE_CHECKED), on, "it is built checked exactly when its binding is true");
        listen();
        lv_event_cb_t cb = verb_cb_of(lamp, tap_of(lamp));
        if (cb) cb(lv_mock_event(lamp, (void *) tap_of(lamp), LV_EVENT_CLICKED));
        ok_eq(s_val_calls, 1, "a tap reports a value");
        ok_str(s_val_verb, "lamp.set", "with its verb");
        ok_eq(s_val_value, !on, "the value is the requested !checked");
        ok_eq(s_verb_calls, 0, "and no plain report beside it: one tap, one emit");
        ok_eq(lv_obj_has_state(lamp, LV_STATE_CHECKED), on, "and the node is not flipped locally");
    }
    lv_obj_t *go = by_id(probe, "go");
    listen();
    lv_event_cb_t cb = verb_cb_of(go, tap_of(go));
    if (cb) cb(lv_mock_event(go, (void *) tap_of(go), LV_EVENT_CLICKED));
    ok_eq(s_val_calls, 0, "a tap on a node without `checked` reports no value");
    ok_eq(s_verb_calls, 1, "and its verb once");
    unlisten();
}

/* @req UI-38 - a trend keeps the readings and draws them against the live
 * box: 4 samples in a 100x100 line, 0..100, so the newest sample sits on the
 * right edge at the height its value maps to, and one patch shifts the ring
 * by exactly one place. The path accessor reads the drawn polyline, which is
 * what a person would see. */
static const char *TREND_DOC =
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\":\"line\",\"id\":\"tr\",\"width\":100,\"height\":100,"
    "\"poc-trend\":{\"value\":{\"$\":\"v\"},\"count\":4,\"min\":0,\"max\":100}}]}}";

static void a_trend_keeps_the_readings_and_draws_them(void)
{
    world();
    ok_eq(render(TREND_DOC, "{\"v\":0}"), ESP_OK, "a trend line renders");
    lv_obj_t *l = by_id(probe, "tr");
    int32_t x = -1, y = -1;
    ok_eq(lumilang_line_flow_point(l, 0, &x, &y) && x == 0 && y == 100, 1,
          "the oldest sample is at the left edge, 0 at the bottom");
    ok_eq(lumilang_line_flow_point(l, 1000, &x, &y) && x == 100 && y == 100, 1,
          "and the newest is at the right edge, still at the bottom");

    /* A document that ARRIVES at 100 starts flat at 100 rather than spiking
     * from zero: the ring is seeded with the reading it came with. (Appending
     * a sample is the patch path, which this tier cannot reach -
     * lumilang_load_into() is the sheet path and never records one; the
     * shifting itself is plugin/host/render/test_trend_history.py.) */
    ok_eq(render(TREND_DOC, "{\"v\":100}"), ESP_OK, "the same document at a new reading renders");
    l = by_id(probe, "tr");
    ok_eq(lumilang_line_flow_point(l, 0, &x, &y) && y == 0, 1,
          "its oldest sample is at the top too - seeded, not spiking from zero");
    ok_eq(lumilang_line_flow_point(l, 1000, &x, &y) && y == 0, 1,
          "and so is its newest");
}

/* @req UI-66 - a pressed look is a `while` entry: timed on the look clock, not by an LVGL
 * transition descriptor, so none is put on the object; test_while.py draws its frames. */
static const char *PRESS_DOC =
    "{\"lumilang\":1,\"classes\":{"
    "\"k\":{\"background-color\":\"surface-2\",\"while\":[{\"state\":\"pressed\",\"background-color\":\"surface-3\"}]},"
    "\"plain\":{\"background-color\":\"surface-2\"}},\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\":\"row\",\"id\":\"k\",\"class\":\"k\",\"on\":{\"tap\":\"k.go\"}},"
    "{\"type\":\"row\",\"id\":\"i\",\"style\":{\"while\":[{\"state\":\"pressed\",\"color\":\"fg\"}]},\"on\":{\"hold\":\"i.go\"}},"
    "{\"type\":\"row\",\"id\":\"w\",\"while\":[{\"state\":\"pressed\",\"color\":\"fg\"}],\"on\":{\"tap\":\"w.go\"}}]}}";

static void a_pressed_look_needs_no_transition(void)
{
    world();
    ok_eq(render(PRESS_DOC, NULL), ESP_OK, "a document with pressed looks renders");
    ok_eq(lvmock_transitions(by_id(probe, "k")), 0, "a class's pressed look puts no LVGL transition on the node");
    ok_eq(lvmock_transitions(by_id(probe, "w")), 0, "nor does the node's own `while`");
    ok_eq(lvmock_transitions(by_id(probe, "i")), 0, "nor does an inline style's");
}

int main(void)
{
    /* Set before the first lumilang_* call, as in test_lumilang_algo.c:
     * lumilang_max_nodes() derives its ceiling from whatever lv_mem_monitor()
     * reports the first time it is asked and then keeps it. */
    lvmock_pool(POOL_TOTAL, 256);

    the_verbs_a_widget_carries();
    flow_dots_are_spaced_by_length();
    a_route_takes_its_points_from_the_layout();
    a_second_sheet_leaves_the_first_ones_connector();
    a_sheet_does_not_read_a_freed_documents_when();
    a_route_takes_no_grid_cell();
    a_route_is_simplified_to_its_own_stroke();
    a_trend_keeps_the_readings_and_draws_them();
    a_change_carries_its_value();
    a_hold_is_registered_once();
    a_note_travels_to_the_widget();
    a_nav_becomes_a_prefixed_verb();
    a_verb_string_and_an_expression_flag();
    a_set_action_is_refused_and_counted();
    every_nav_carries_its_own_verb();
    a_bound_emit_is_the_state_s_string();
    a_name_is_stored_once();
    an_unread_property_is_counted_and_named();
    a_line_draws_its_points_and_style();
    a_polygon_fills_in_one_pass();
    packed_points_are_not_read_as_names();
    a_line_draws_at_its_own_position_not_the_origin();
    a_needle_computes_lv_scale_s_own_trig();
    a_needle_s_from_to_wraps_the_way_arc_s_does();
    a_bound_needle_reads_the_state_like_a_literal_one();
    a_pressed_look_needs_no_transition();
    a_checked_tap_asks_and_does_not_flip();

    printf("lumilang actions and names: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
