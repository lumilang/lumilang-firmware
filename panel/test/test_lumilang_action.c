/* @req UI-5
 * @req FMT-1
 *
 * What a document's VERBS and NAMES become, asked through the only API that
 * can answer: panel/main/lumilang.c's own readers, with LVGL faked away.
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
 * Every check below was a sentence in panel/main/lumilang_action.inc first. That
 * is the point of the file: a comment saying what the code does is prose that
 * drifts in silence, and the same sentence as a check cannot. Where a comment
 * said only WHAT, it is gone and the check stands in its place; where it said
 * WHY - why the callback pointer is the tag, why the arena is its own heap
 * block, why `cols` and `span` are deliberately missing from KNOWN_KINDS - it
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
 * denominator - cJSON lookups are 3.3% of a render against real LVGL and 28.5%
 * against lvmock, the same absolute cost over a smaller total. Nothing in this
 * file may be quoted as a performance figure.
 */
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "lumilang.h"
#include "lv_mock.h"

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
#define POOL_TOTAL 127168

/* ---------------------------------------------------------------- probes -- */

/* lumilang_render_into() cleans its parent first, so one container serves every
 * case here. The screen bookkeeping lumilang_render() does is DEV-9's subject and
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
    return lumilang_render_into(probe, doc, state, &g_rep);
}

/* The widget a document node with `id` became, found the way lumilang/TREEDUMP.md
 * finds one: an id is the object's user data. Depth-first, so "the first" is
 * document order. */
static lv_obj_t *by_id(lv_obj_t *root, const char *id)
{
    if (!root) return NULL;
    const char *u = (const char *) lv_obj_get_user_data(root);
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
    return o ? lv_obj_get_user_data(o) : NULL;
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

    ok_eq(render("{\"lumilang\":1,\"root\":{\"t\":\"col\",\"children\":["
                 "{\"t\":\"button\",\"id\":\"go\",\"text\":\"Go\","
                 "\"on\":{\"tap\":{\"emit\":\"go.pressed\"}}},"
                 "{\"t\":\"slider\",\"id\":\"dim\","
                 "\"on\":{\"change\":{\"emit\":\"dim.set\"}}},"
                 "{\"t\":\"label\",\"id\":\"plain\",\"text\":\"nothing\"}]}}",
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

/* lumilang_action.inc used to say "A hold is delivered ONCE: LVGL's repeat event
 * is not registered". The reason - a document cannot say how often it wants to
 * be told - is still at the code; the claim is here.
 *
 * ONE descriptor on the object is the whole assertion: a repeat registration
 * would be a second one. Counting them, rather than reading the codes, is
 * deliberate - LV_EVENT_LONG_PRESSED_REPEAT is a name lumilang.c never writes, so
 * the fake LVGL does not define it and a test must not invent one. */
static void a_hold_is_registered_once(void)
{
    world();

    ok_eq(render("{\"lumilang\":1,\"root\":{\"t\":\"button\",\"id\":\"b\","
                 "\"on\":{\"hold\":{\"emit\":\"b.held\"}}}}", NULL), ESP_OK,
          "a button that only holds renders");
    lv_obj_t *b = by_id(probe, "b");
    ok_str(lumilang_node_hold_verb(b), "b.held",
           "an `on.hold` verb is read back off the widget");
    ok_eq((long) lv_obj_get_event_count(b), 1,
          "and it is the object's ONE callback, so no repeat was registered");

    ok_eq(render("{\"lumilang\":1,\"root\":{\"t\":\"button\",\"id\":\"b\","
                 "\"text\":\"x\"}}", NULL), ESP_OK,
          "a button with no action renders");
    ok_null(lumilang_node_hold_verb(by_id(probe, "b")),
            "and carries no hold verb");

    /* All three at once, with no crosstalk between the three readers - which
     * is what "the callback pointer is the tag" buys, and the only way to see
     * it is to ask all three of one widget. */
    ok_eq(render("{\"lumilang\":1,\"root\":{\"t\":\"button\",\"id\":\"b\","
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

    ok_eq(render("{\"lumilang\":1,\"root\":{\"t\":\"col\",\"children\":["
                 "{\"t\":\"label\",\"id\":\"n\",\"text\":\"x\","
                 "\"note\":\"TOUCH-17: read-only readout\"},"
                 "{\"t\":\"label\",\"id\":\"m\",\"text\":\"y\"}]}}", NULL),
          ESP_OK, "a document with one noted node renders");
    ok_str(lumilang_node_note(by_id(probe, "n")), "TOUCH-17: read-only readout",
           "a node's `note` is read back off the widget");
    ok_null(lumilang_node_note(by_id(probe, "m")),
            "and a node with no note carries none");

    /* An empty `note` is not a note: `nlen` gates the whole thing, so a
     * document writing "" does not hang an empty exemption on a widget for a
     * checker to find. */
    ok_eq(render("{\"lumilang\":1,\"root\":{\"t\":\"label\",\"id\":\"n\","
                 "\"text\":\"x\",\"note\":\"\"}}", NULL), ESP_OK,
          "a node with an empty note renders");
    ok_null(lumilang_node_note(by_id(probe, "n")),
            "and carries no note at all");
}

/* ============================================================ the actions == */

/* lumilang_action.inc used to say "`nav` is delivered as the verb `nav.<target>`"
 * and "`set` is not performed at all and is counted as ignored". Both were
 * bare statements of behaviour; both are checks now. The reasons they gave -
 * the navigation stack is per app, a document does not write its own state -
 * are still at the code. */
static void a_nav_becomes_a_prefixed_verb(void)
{
    world();

    ok_eq(render("{\"lumilang\":1,\"root\":{\"t\":\"button\",\"id\":\"s\","
                 "\"text\":\"Settings\",\"on\":{\"tap\":{\"nav\":\"settings\"}}}}",
                 NULL), ESP_OK, "a button that navigates renders");
    ok_str(tap_of(by_id(probe, "s")), "nav.settings",
           "a `nav` target arrives at the reader as `nav.<target>`");
    ok_eq(g_rep.ignored_props, 0, "and nothing about it is reported unread");
}

static void a_set_action_is_refused_and_counted(void)
{
    world();

    ok_eq(render("{\"lumilang\":1,\"root\":{\"t\":\"button\",\"id\":\"s\","
                 "\"text\":\"Write\",\"on\":{\"tap\":{\"set\":{\"x\":1}}}}}",
                 NULL), ESP_OK, "a button asking to write the state renders");
    ok_null(tap_of(by_id(probe, "s")),
            "and emits nothing: `set` is not performed");
    ok_eq(g_rep.ignored_props, 1, "and it is counted as ignored");

    /* An `emit` that resolves to no string is the other refusal on this path,
     * and it is counted the same way rather than passing silently. */
    ok_eq(render("{\"lumilang\":1,\"root\":{\"t\":\"button\",\"id\":\"s\","
                 "\"text\":\"Go\",\"on\":{\"tap\":{\"emit\":{\"$\":\"absent\"}}}}}",
                 "{\"other\":1}"), ESP_OK,
          "a button bound to a verb the state does not carry renders");
    ok_null(tap_of(by_id(probe, "s")), "and emits nothing");
    ok_eq(g_rep.ignored_props, 1, "and that is counted too");
}

/* The nav pool is a fixed LUMILANG_NAV_VERBS per render, and a document past it
 * is told rather than quietly given somebody else's verb. The bound is 16; the
 * seventeenth is the one this asks about.
 *
 * The bound is not written into the assertion as a number twice: the test
 * builds seventeen and counts how many carry their OWN verb, so the day the
 * bound moves this fails saying how many fitted rather than with an arithmetic
 * mismatch somewhere else. */
static void the_nav_pool_has_a_stated_bound(void)
{
    world();

    char doc[4096];
    int at = snprintf(doc, sizeof doc,
                      "{\"lumilang\":1,\"root\":{\"t\":\"col\",\"children\":[");
    for (int i = 0; i < 17; i++) {
        at += snprintf(doc + at, sizeof(doc) - (size_t) at,
                       "%s{\"t\":\"button\",\"id\":\"b%d\","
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
    ok_eq(carried, 16, "sixteen of them carry their own verb");
    ok_null(tap_of(by_id(probe, "b16")),
            "and the seventeenth carries none, rather than another's");
    ok_eq(g_rep.ignored_props, 1, "the one that did not fit is counted");
}

/* lumilang_action.inc: "a BOUND `emit` is copied and hung on the widget - which
 * is what makes it survive a virtualised list". The copy is what the check
 * below is for: the verb a widget carries is the STATE's string, and it is
 * still readable after the render that made it has returned. @req UI-15 */
static void a_bound_emit_is_the_state_s_string(void)
{
    world();

    ok_eq(render("{\"lumilang\":1,\"root\":{\"t\":\"button\",\"id\":\"b\","
                 "\"text\":\"Go\",\"on\":{\"tap\":{\"emit\":{\"$\":\"verb\"}}}}}",
                 "{\"verb\":\"lamp.toggle\"}"), ESP_OK,
          "a button whose verb comes from the state renders");
    ok_str(tap_of(by_id(probe, "b")), "lamp.toggle",
           "and carries the state's verb, not the binding");
    ok_eq(g_rep.ignored_props, 0, "with nothing reported unread");

    /* The same state, a different key: the reader has to follow the document's
     * binding and not the first string in the state. */
    ok_eq(render("{\"lumilang\":1,\"root\":{\"t\":\"button\",\"id\":\"b\","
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

    ok_eq(render("{\"lumilang\":1,\"root\":{\"t\":\"col\",\"children\":["
                 "{\"t\":\"label\",\"id\":\"same\",\"text\":\"a\"},"
                 "{\"t\":\"label\",\"id\":\"other\",\"text\":\"b\"}]}}", NULL),
          ESP_OK, "two labels with different ids render");
    const void *a = id_slot(probe, "same");
    const void *b = id_slot(probe, "other");
    ok(a && b && a != b,
       "two different names are two different arena slots, both reachable");

    /* An id and a note with the SAME text: one slot, because the arena is
     * keyed on the text and not on which key it came from. */
    ok_eq(render("{\"lumilang\":1,\"root\":{\"t\":\"label\",\"id\":\"dup\","
                 "\"text\":\"x\",\"note\":\"dup\"}}", NULL), ESP_OK,
          "a node whose note repeats its id renders");
    lv_obj_t *o = by_id(probe, "dup");
    ok(o != NULL, "and the id reached the widget");
    ok(o && (const void *) lumilang_node_note(o) == (const void *) lv_obj_get_user_data(o),
       "the note and the id are one arena slot, not two copies");
}

/* ====================================================== the unread report == */

/* lumilang_action.inc used to say "A key the schema does not name arrives as
 * LUMIK_UNKNOWN and is reported" and, of KNOWN_KINDS, "anything else is counted
 * and named". Both are checks now.
 *
 * What is still at the code, and must be: that `cols` and `span` are
 * DELIBERATELY absent from that table because build() names them itself and
 * better. Without that sentence the table looks like it has two holes in it,
 * and the last two checks here are what make the sentence auditable - the
 * report still counts them, from somewhere else. @req FMT-1 */
static void an_unread_property_is_counted_and_named(void)
{
    world();

    ok_eq(render("{\"lumilang\":1,\"root\":{\"t\":\"label\",\"id\":\"l\","
                 "\"text\":\"x\"}}", NULL), ESP_OK, "a plain label renders");
    ok_eq(g_rep.ignored_props, 0, "and reports nothing unread");

    /* A key the schema does not name at all. */
    ok_eq(render("{\"lumilang\":1,\"root\":{\"t\":\"label\",\"id\":\"l\","
                 "\"text\":\"x\",\"glow\":3}}", NULL), ESP_OK,
          "a label carrying a key this renderer does not know renders");
    ok_eq(g_rep.ignored_props, 1, "and the key is counted");

    /* A key the schema knows, on a node kind that does not read it. This is
     * the half KNOWN_KINDS decides, and the half that let `wrap` sit in the
     * schema unread for months. */
    ok_eq(render("{\"lumilang\":1,\"root\":{\"t\":\"bar\",\"id\":\"v\","
                 "\"value\":50,\"text\":\"50\"}}", NULL), ESP_OK,
          "a bar carrying `text` renders");
    ok_eq(g_rep.ignored_props, 1, "and `text` on a bar is counted: a bar draws none");
    ok_eq(render("{\"lumilang\":1,\"root\":{\"t\":\"label\",\"id\":\"v\","
                 "\"text\":\"50\"}}", NULL), ESP_OK,
          "the same key on a label renders");
    ok_eq(g_rep.ignored_props, 0, "and is not counted: a label is what reads it");

    /* Inside a `when` patch too, which is where an unread key is least
     * visible - the patch may not even be for this panel's size class. */
    ok_eq(render("{\"lumilang\":1,\"root\":{\"t\":\"label\",\"id\":\"l\","
                 "\"text\":\"x\",\"when\":{\"wide\":{\"glow\":3}}}}", NULL),
          ESP_OK, "a label whose breakpoint says something unreadable renders");
    ok_eq(g_rep.ignored_props, 1, "and that is counted as well");

    /* And the pair the table deliberately omits. `cols` on a `col` and `span`
     * outside a grid are both reported - by build(), which can say which shape
     * the document meant. A silent zero here would mean the omission had
     * become a hole. */
    ok_eq(render("{\"lumilang\":1,\"root\":{\"t\":\"col\",\"cols\":2,"
                 "\"children\":[{\"t\":\"label\",\"text\":\"a\"}]}}", NULL),
          ESP_OK, "a col carrying `cols` renders");
    ok_eq(g_rep.ignored_props, 1, "and `cols` on a col is reported by build()");
    ok_eq(render("{\"lumilang\":1,\"root\":{\"t\":\"col\",\"children\":["
                 "{\"t\":\"label\",\"text\":\"a\",\"span\":2}]}}", NULL),
          ESP_OK, "a col whose child claims a span renders");
    ok_eq(g_rep.ignored_props, 1, "and `span` outside a grid is reported by build()");
}

int main(void)
{
    /* Set before the first lumilang_* call, as in test_lumilang_algo.c:
     * lumilang_max_nodes() derives its ceiling from whatever lv_mem_monitor()
     * reports the first time it is asked and then keeps it. */
    lvmock_pool(POOL_TOTAL, 256);

    the_verbs_a_widget_carries();
    a_hold_is_registered_once();
    a_note_travels_to_the_widget();
    a_nav_becomes_a_prefixed_verb();
    a_set_action_is_refused_and_counted();
    the_nav_pool_has_a_stated_bound();
    a_bound_emit_is_the_state_s_string();
    a_name_is_stored_once();
    an_unread_property_is_counted_and_named();

    printf("lumilang actions and names: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
