/* @req UI-5
 * @req FMT-1
 *
 * What a document's verbs and names become on the records build, read off its dump rows and the pixels it drew
 * (lumilang_records_rig.h):
 *
 *     python3 panel/test/test_lumilang_action.py
 *
 * Every check began as a sentence in lumilang/engine/lumilang_action.inc. panel/test/redcheck_records.py breaks the engine
 * at the line that decides each claim and shows its check failing; the `... renders` lines are fixture guards.
 */
#include <stdio.h>
#include <string.h>

#include "lumilang_doc.h"   /* lumilang_load_parsed_into(): a document the test parsed itself */
#include "lumilang_records_rig.h"
#include "theme/lumilang_route_data.h"   /* LUMILANG_ROUTE_CURVE_SEGMENTS */
#include "luminode.h"

static char got[160];

static void ok(int cond, const char *what) { check(what, cond, "it did not hold"); }

static void ok_eq(long have, long want, const char *what)
{
    snprintf(got, sizeof got, "got %ld, want %ld", have, want);
    check(what, have == want, got);
}

static void ok_str(const char *have, const char *want, const char *what)
{
    snprintf(got, sizeof got, "got \"%s\", want \"%s\"", have ? have : "(null)", want);
    check(what, have && !strcmp(have, want), got);
}

static void ok_null(const char *have, const char *what)
{
    snprintf(got, sizeof got, "got \"%s\", want (null)", have ? have : "");
    check(what, !have, got);
}

/* ---------------------------------------------------------------- probes -- */

static lumilang_report_t g_rep;
static uint16_t s_ground;   /* the screen's colour where nothing is drawn */
static void *s_pane;        /* the sheet render_sheet() drew into; NULL: the screen */

static esp_err_t render(const char *doc, const char *state)
{
    memset(&g_rep, 0, sizeof g_rep);
    s_pane = NULL;
    esp_err_t built = lumilang_load(doc, state, &g_rep);
    rig_run(rig_now() + 5);
    s_ground = rig_pixel(479, 319);
    return built;
}

/* `doc` drawn as a sheet beside the screen, where `set` is refused: only the screen's own document writes local state. */
static esp_err_t render_sheet(const char *doc, const char *state)
{
    memset(&g_rep, 0, sizeof g_rep);
    s_pane = rig_pane(false);
    esp_err_t built = lumilang_load_into(s_pane, doc, state, &g_rep);
    rig_run(rig_now() + 5);
    return built;
}

/* The shown record `id`'s dump row, kept until the next read: its verbs live in the dump's buffers. */
static lumilang_dump_record_t s_row;

static bool found(const char *id) { return rig_record_in(s_pane, id, &s_row); }

static const char *tap_of(const char *id) { return found(id) ? s_row.tap : NULL; }

static const char *change_of(const char *id) { return found(id) ? s_row.change : NULL; }

static const char *hold_of(const char *id) { return found(id) ? s_row.hold : NULL; }

static const char *note_of(const char *id) { return found(id) ? s_row.note : NULL; }

/* Record `id`'s top-left corner; (0, 0) when it is not shown. */
static void origin(const char *id, int32_t *x, int32_t *y)
{
    bool shown = found(id);
    *x = shown ? s_row.area.x1 : 0;
    *y = shown ? s_row.area.y1 : 0;
}

static bool ink(int32_t x, int32_t y) { return rig_pixel(x, y) != s_ground; }

/* How many pixels from (`left`, `top`) to (`right`, `bottom`) were drawn. */
static int ink_in(int32_t left, int32_t top, int32_t right, int32_t bottom)
{
    int count = 0;
    for (int32_t y = top; y <= bottom; y++)
        for (int32_t x = left; x <= right; x++) count += ink(x, y);
    return count;
}

/* -------------------------------------------------------------- listening -- */

static const char *s_val_verb, *s_val_from;
static char s_val_verb_text[32], s_val_from_text[32];
static double s_val_value;
static int s_val_calls, s_verb_calls;

static void on_event(const lumilang_event_t *event)
{
    if (event->kind != LUMILANG_EVENT_VALUE) {
        s_verb_calls++;
        return;
    }
    snprintf(s_val_verb_text, sizeof s_val_verb_text, "%s", event->verb ? event->verb : "");
    snprintf(s_val_from_text, sizeof s_val_from_text, "%s", event->from ? event->from : "");
    s_val_verb = s_val_verb_text;
    s_val_from = s_val_from_text;
    s_val_value = event->value;
    s_val_calls++;
}

static void listen(void)
{
    lumilang_on_event(on_event);
    s_val_calls = s_verb_calls = 0;
    s_val_verb = s_val_from = NULL;
    s_val_value = -1;
}

static void unlisten(void) { lumilang_on_event(NULL); }

/* A finger on record `id`, `along` thousandths across it at its middle, held `held` ms, then lifted. */
static void press(const char *id, int along, uint32_t held)
{
    if (!found(id)) return;
    int32_t x = (s_row.area.x2 - s_row.area.x1) * along / 1000, y = (s_row.area.y2 - s_row.area.y1) / 2;
    uint32_t from = rig_now() + 20;
    for (uint32_t ms = 0; ms <= held; ms += 20) rig_finger_on(id, true, x, y, from + ms);
    rig_finger_on(id, false, x, y, from + held + 20);
}

/* ============================================================== the verbs == */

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

    ok_str(tap_of("go"), "go.pressed",
           "a button's `on.tap` verb is read back off the widget");
    ok_null(change_of("go"),
            "and it carries no change verb");
    ok_str(change_of("dim"), "dim.set",
           "a slider's `on.change` verb is read back off the widget");
    ok_null(tap_of("dim"),
            "and it carries no tap verb");
    ok_null(tap_of("plain"),
            "a node with no action carries no tap verb");
    ok_null(change_of("plain"),
            "nor a change one");

    /* One direction only: whether a label with no verb takes a press is lumilang/test_layout.py's dumps' question. */
    ok(found("go") && s_row.clickable,
       "a node with a tap verb is made clickable");
}

/* A hold is delivered ONCE: a run is only for a node that asks for one with `on.repeat` (UI-108). */
static void a_hold_is_registered_once(void)
{
    world();

    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"button\",\"id\":\"b\","
                 "\"on\":{\"hold\":{\"emit\":\"b.held\"}}}}", NULL), ESP_OK,
          "a button that only holds renders");
    ok_str(hold_of("b"), "b.held",
           "an `on.hold` verb is read back off the widget");
    listen();
    press("b", 500, 1500);
    unlisten();
    ok_eq(s_verb_calls, 1,
          "and it is the object's ONE callback, so no repeat was registered");

    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"button\",\"id\":\"b\","
                 "\"text\":\"x\"}}", NULL), ESP_OK,
          "a button with no action renders");
    ok_null(hold_of("b"),
            "and carries no hold verb");

    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"button\",\"id\":\"b\","
                 "\"on\":{\"tap\":{\"emit\":\"t\"},\"hold\":{\"emit\":\"h\"},"
                 "\"change\":{\"emit\":\"c\"}}}}", NULL), ESP_OK,
          "a button carrying all three verbs renders");
    ok_str(tap_of("b"), "t", "its tap verb is the tap verb");
    ok_str(hold_of("b"), "h", "its hold verb is the hold verb");
    ok(found("b") && !s_row.change && g_rep.ignored_props == 1,
       "and no change verb: a button has no value to change, so its `on.change` is counted unread");
}

/* @req UI-5 */
static void a_note_travels_to_the_widget(void)
{
    world();

    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
                 "{\"type\":\"label\",\"id\":\"n\",\"text\":\"x\","
                 "\"note\":\"TOUCH-17: read-only readout\"},"
                 "{\"type\":\"label\",\"id\":\"m\",\"text\":\"y\"}]}}", NULL),
          ESP_OK, "a document with one noted node renders");
    ok_str(note_of("n"), "TOUCH-17: read-only readout",
           "a node's `note` is read back off the widget");
    ok_null(note_of("m"),
            "and a node with no note carries none");

    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"label\",\"id\":\"n\","
                 "\"text\":\"x\",\"note\":\"\"}}", NULL), ESP_OK,
          "a node with an empty note renders");
    ok_null(note_of("n"),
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
                 "{\"type\": \"label\", \"id\": \"gone\", \"text\": \"x\", \"hidden\": \"{n * 2 >= 4}\"},"
                 "{\"type\": \"label\", \"id\": \"kept\", \"text\": \"x\", \"hidden\": \"{n <= 1}\"},"
                 "{\"type\": \"label\", \"id\": \"ge\", \"text\": \"x\", \"hidden\": \"{n >= 2}\"}]}}",
                 "{\"n\":2}"), ESP_OK, "a document with the shorthand and expression flags renders");
    ok_str(tap_of("go"), "go.pressed", "a string under `on.tap` is the verb it emits");
    const char *slashed = tap_of("abs");
    ok(slashed && !strcmp(slashed, "/abs"), "and without `components` a leading slash is part of it");
    ok(!found("gone"), "an `expr` flag that is true hides its node");
    ok(found("kept"), "`le` compares: 2 <= 1 is false, so the node stays");
    ok(!found("ge"), "`ge` compares: 2 >= 2 hides the node");
}

static void a_nav_becomes_a_prefixed_verb(void)
{
    world();

    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"button\",\"id\":\"s\","
                 "\"text\":\"Settings\",\"on\":{\"tap\":{\"nav\":\"settings\"}}}}",
                 NULL), ESP_OK, "a button that navigates renders");
    ok_str(tap_of("s"), "nav.settings",
           "a `nav` target arrives at the reader as `nav.<target>`");
    ok_eq(g_rep.ignored_props, 0, "and nothing about it is reported unread");
}

static void a_set_action_is_refused_and_counted(void)
{
    world();

    ok_eq(render_sheet("{\"lumilang\":1,\"root\":{\"type\":\"button\",\"id\":\"s\","
                 "\"text\":\"Write\",\"on\":{\"tap\":{\"set\":{\"x\":1}}}}}",
                 NULL), ESP_OK, "a button asking to write the state renders");
    ok_null(tap_of("s"),
            "and emits nothing: `set` is not performed");
    ok_eq(g_rep.ignored_props, 1, "and it is counted as ignored");

    ok_eq(render_sheet("{\"lumilang\":1,\"root\":{\"type\":\"button\",\"id\":\"s\","
                 "\"text\":\"Go\",\"on\":{\"tap\":{\"emit\":{\"$\":\"absent\"}}}}}",
                 "{\"other\":1}"), ESP_OK,
          "a button bound to a verb the state does not carry renders");
    ok_null(tap_of("s"), "and emits nothing");
    ok_eq(g_rep.ignored_props, 0, "and that is not counted: a key the state does not hold keeps the default quietly");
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
        const char *v = tap_of(id);
        if (v && !strcmp(v, want)) carried++;
    }
    ok_eq(carried, 17, "all seventeen carry their own verb");
    ok_eq(g_rep.ignored_props, 0, "and none is reported unread");
}

/* @req UI-15 */
static void a_bound_emit_is_the_state_s_string(void)
{
    world();

    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"button\",\"id\":\"b\","
                 "\"text\":\"Go\",\"on\":{\"tap\":{\"emit\":{\"$\":\"verb\"}}}}}",
                 "{\"verb\":\"lamp.toggle\"}"), ESP_OK,
          "a button whose verb comes from the state renders");
    ok_str(tap_of("b"), "lamp.toggle",
           "and carries the state's verb, not the binding");
    ok_eq(g_rep.ignored_props, 0, "with nothing reported unread");

    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"button\",\"id\":\"b\","
                 "\"text\":\"Go\",\"on\":{\"tap\":{\"emit\":{\"$\":\"other\"}}}}}",
                 "{\"verb\":\"lamp.toggle\",\"other\":\"lamp.off\"}"), ESP_OK,
          "a button bound to the other key renders");
    ok_str(tap_of("b"), "lamp.off",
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
    const void *a = found("same") ? s_row.id : NULL;
    const void *b = found("other") ? s_row.id : NULL;
    ok(a && b && a != b,
       "two different names are two different arena slots, both reachable");

    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"label\",\"id\":\"dup\","
                 "\"text\":\"x\",\"note\":\"dup\"}}", NULL), ESP_OK,
          "a node whose note repeats its id renders");
    bool reached = found("dup");
    ok(reached, "and the id reached the widget");
    ok(reached && (const void *) s_row.note == (const void *) s_row.id,
       "the note and the id are one arena slot, not two copies");

    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"label\",\"id\":\"\\u0065sc\","
                 "\"text\":\"x\",\"note\":\"\\u0065sc\"}}", NULL), ESP_OK,
          "a node whose escaped note repeats its escaped id renders");
    ok(found("esc") && (const void *) s_row.note == (const void *) s_row.id,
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

    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"label\",\"id\":\"l\","
                 "\"text\":\"x\",\"glow\":3}}", NULL), ESP_OK,
          "a label carrying a key this renderer does not know renders");
    ok_eq(g_rep.ignored_props, 1, "and the key is counted");

    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"bar\",\"id\":\"v\","
                 "\"value\":50,\"text\":\"50\"}}", NULL), ESP_OK,
          "a bar carrying `text` renders");
    ok_eq(g_rep.ignored_props, 1, "and `text` on a bar is counted: a bar draws none");
    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"label\",\"id\":\"v\","
                 "\"text\":\"50\"}}", NULL), ESP_OK,
          "the same key on a label renders");
    ok_eq(g_rep.ignored_props, 0, "and is not counted: a label is what reads it");

    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"label\",\"id\":\"l\","
                 "\"text\":\"x\",\"when\":{\"wide\":{\"glow\":3}}}}", NULL),
          ESP_OK, "a label whose breakpoint says something unreadable renders");
    ok_eq(g_rep.ignored_props, 1, "and that is counted as well");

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

/* @req UI-29 - a line's points and stroke, read off the pixels it drew inside its box. */
static void a_line_draws_its_points_and_style(void)
{
    world();
    int32_t x, y;

    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"line\",\"id\":\"ln\","
                 "\"width\":40,\"height\":10,\"points\":[[0,50],[100,50]]}}", NULL),
          ESP_OK, "a two-point line renders");
    origin("ln", &x, &y);
    ok(ink_in(x + 2, y + 5, x + 37, y + 5) == 36 && ink_in(x, y, x + 39, y + 2) + ink_in(x, y + 8, x + 39, y + 9) == 0,
       "two points is one segment");
    ok(ink(x, y + 5) && !ink(x, y + 1), "the first point is 0%,50% of a 40x10 box: (0,5)");
    ok(ink(x + 39, y + 5) && !ink(x + 39, y + 1), "the second is 100%,50%: (40,5)");
    ok(ink_in(x + 20, y, x + 20, y + 9) == 2, "the default stroke width is 2px, unstyled");

    ok_eq(render("{\"lumilang\":1,\"classes\":{\"thick\":{\"stroke-width\":9}},"
                 "\"root\":{\"type\":\"line\",\"id\":\"ln\",\"class\":\"thick\","
                 "\"width\":40,\"height\":10,\"points\":[[0,0],[50,50],[100,0]]}}", NULL),
          ESP_OK, "a three-point styled line renders");
    origin("ln", &x, &y);
    ok(ink(x + 10, y + 5) && ink(x + 20, y + 9) && ink(x + 30, y + 5), "three points is two segments");
    ok(ink_in(x + 30, y, x + 30, y + 9) >= 7, "line_w reaches the second segment too, not only the first");

    /* @req UI-50 */
    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
                 "{\"type\":\"line\",\"id\":\"ln\",\"width\":\"fill\",\"height\":10,"
                 "\"points\":[[0,0],[100,100]]}]}}", NULL),
          ESP_OK, "a line whose own width is 'fill' renders");
    ok_eq(g_rep.ignored_props, 0, "and is not refused: its points wait for the laid-out box");

    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"line\",\"id\":\"ln\","
                 "\"width\":10,\"height\":10,\"points\":[[0,0]]}}", NULL), ESP_OK,
          "a line with one point renders");
    origin("ln", &x, &y);
    ok(ink_in(x, y, x + 9, y + 9) == 0, "one point is not a line, drawn or not");
    ok_eq(g_rep.ignored_props, 1, "and is reported the same way");
}

/* @req UI-50 @req UI-93 - every polygon, clipped or not, fills in one pass, read off its pixels: a 3-point one inks
 * its middle and not its corner, a square every row of its box, a zero-area one nothing. */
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
        int32_t x, y;
        origin("pg", &x, &y);
        int rows = 0;
        for (int32_t row = y; row < y + 40; row++) rows += ink(x + 20, row);
        ok(built && (cases[k].rows < 0 ? ink(x + 20, y + 27) && !ink(x + 2, y + 2) : rows == cases[k].rows
                                                                                      && ink_in(x, y, x + 39, y + 39) == 40 * rows),
           cases[k].what);
    }
}
/* A packed `points` array's data slots are coordinates, not nodes: names_needed() must step over them. 16.18 is
 * 0x0652 in hundredths and lands where a slot keeps its key and type - LUMIN_STRING under `nav` - with 100 (10000)
 * where a string's length goes, so a walk that reads the data as nodes sizes a ~10 KB arena for nothing and
 * reads the pool's chunk table at index 39. */
static void packed_points_are_not_read_as_names(void)
{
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

    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":[{\"type\":\"box\",\"width\":10,\"height\":80},"
                 "{\"type\":\"row\",\"children\":[{\"type\":\"box\",\"width\":200,\"height\":10},{\"type\":\"line\",\"id\":\"ln\","
                 "\"width\":40,\"height\":10,\"points\":[[0,50],[100,50]]}]}]}}", NULL),
          ESP_OK, "a line renders");
    int32_t x, y;
    origin("ln", &x, &y);
    ok(x >= 200 && y >= 80 && ink(x, y + 5) && ink_in(0, 0, 39, 9) == 0,
       "moved to (200,80), the first point is the object's position plus "
       "its own local (0,5), not (0,5) alone");
    ok(ink(x + 39, y + 5) && !ink(x + 39, y + 1),
       "and the second is the position plus (40,5)");
}

/* @req UI-36 - dots are spaced by path LENGTH: on a two-segment path whose
 * legs are 3:1, the halfway dot sits two thirds along the long leg, not at
 * the vertex. Read off the frame the flow starts on: the dots at 0 and 1/2. */
static void flow_dots_are_spaced_by_length(void)
{
    world();
    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
                 "{\"type\":\"line\",\"id\":\"l\",\"width\":100,\"height\":100,"
                 "\"points\":[[0,0],[60,0],[60,20]],"
                 "\"motion\":{\"kind\":\"flow\",\"count\":2}}]}}", NULL), ESP_OK,
          "a line with a flow renders");
    int32_t x = -1, y = -1;
    ok_eq(lumilang_line_debug_flow("l", 0, &x, &y) && x == 0 && y == 0, 1,
          "the start of the path is its first point");
    origin("l", &x, &y);
    ok_eq(ink(x + 40, y + 2) && !ink(x + 50, y + 2), 1,
          "halfway by length is 40 along the 60-unit leg, not the vertex");
    ok_eq(lumilang_line_debug_flow("l", 1000, &x, &y) && x == 60 && y == 20, 1,
          "the end of the path is its last point");
    ok_eq(found("nope"), 0,
          "a node that is not a line has no path");
}

/* @req UI-37 - a routed line registers, fills its parent outside the flow,
 * and takes its points from the anchors at the refresh hook; an end that
 * names nothing drops the route. The boxes stand 40 px apart, so the stroke
 * between them is read off the pixels. */
static esp_err_t render_route(const char *styles, const char *line_keys)
{
    char doc[512];
    snprintf(doc, sizeof doc,
             "{\"lumilang\":1,%s\"root\":{\"type\":\"row\",\"gap\":40,\"children\":["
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
    ok_eq(found("a") && s_row.area.x1 == s_row.parent_box.x1, 1, "the connector takes no flex cell");
    ok_eq(lumilang_route_refresh(), 1, "one line is routed");
    rig_run(rig_now() + 5);
    int32_t ax, ay, bx, by;
    origin("a", &ax, &ay);
    origin("b", &bx, &by);
    ok_eq(ink(ax + 41, ay + 10) && !ink(ax + 34, ay + 10), 1,
          "the route leaves a's east side centre (40,10)");
    ok_eq(ink(bx - 2, by + 10) && !ink(bx + 5, by + 10), 1,
          "and arrives at b's west side centre (0,10)");
    ok_eq(lumilang_route_short(NULL, 0), 0, "no side ran out of room");

    world();
    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"row\",\"children\":["
                 "{\"type\":\"line\",\"id\":\"ab\",\"route\":{\"from\":\"a\",\"to\":\"nope\"}},"
                 "{\"type\":\"box\",\"id\":\"a\",\"width\":40,\"height\":20}]}}", NULL), ESP_OK,
          "a route to a missing id still renders the rest");
    ok_eq(lumilang_route_refresh(), 0, "and that route is dropped, not drawn");
}

/* @req UI-37 - a sheet drawn beside the screen leaves the screen's connector routed: a connector leaves the registry with its line, not with another document's render. */
static void a_second_sheet_leaves_the_first_ones_connector(void)
{
    world();
    ok_eq(render_route("", "\"route\":{\"from\":\"a.e\",\"to\":\"b.w\",\"shape\":\"straight\"}"), ESP_OK, "a routed line renders");
    ok_eq(lumilang_route_refresh(), 1, "one line is routed");
    lumilang_report_t second_report;
    ok_eq(lumilang_load_into(rig_pane(false), "{\"lumilang\":1,\"root\":{\"type\":\"box\",\"width\":10,\"height\":10}}", NULL,
                          &second_report), ESP_OK,
          "a second sheet renders");
    ok_eq(lumilang_route_refresh(), 1, "the first sheet's line is still routed");
    rig_screen_replace();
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
    lumilang_dump_record_t row;
    ok_eq(lumilang_load("{\"lumilang\":1,\"root\":{\"type\":\"box\"}}", NULL, &report), ESP_OK, "a screen first, which starts the memo empty");
    void *holder = rig_pane(false);
    struct luminode_doc *first = luminode_parse(first_text, sizeof first_text - 1, NULL);
    ok_eq(lumilang_load_parsed_into(holder, first, 0, sizeof first_text - 1, NULL, &report), ESP_OK, "the first sheet renders");
    rig_run(rig_now() + 5);
    ok_eq(rig_record_in(holder, "r", &row) ? row.area.x2 - row.area.x1 + 1 : -1, 50, "its landscape `when` applies");
    rig_pane_delete(holder);
    struct luminode_doc *second = luminode_parse(second_text, sizeof second_text - 1, NULL);
    ok(second == first, "the second document is parsed where the first stood");
    holder = rig_pane(false);
    ok_eq(lumilang_load_parsed_into(holder, second, 0, sizeof second_text - 1, NULL, &report), ESP_OK, "the second sheet renders");
    rig_run(rig_now() + 5);
    ok_eq(rig_record_in(holder, "r", &row) ? row.area.x2 - row.area.x1 + 1 : -1, 30, "and takes no `when` of the first");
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
    int32_t ax, ay, bx, by, gx, gy;
    origin("a", &ax, &ay);
    origin("b", &bx, &by);
    origin("g", &gx, &gy);
    ok(found("a") && found("b") && ay == by, "the grid has one row, not two");
    ok(found("a") && ax == gx && ay == gy, "the first box takes the first cell");
    ok(found("b") && by == ay && bx > ax, "the second box takes the second cell, on the same row");
    ok(found("ab") && s_row.span == 0, "the connector is given no cell");
}

/* @req UI-37 - the router flattens a curve into at most LUMILANG_ROUTE_CURVE_SEGMENTS chords at the stroke's tolerance;
 * route_take() thins them again over the whole path, and the drawn rail must end where the route does. */
static void a_route_is_simplified_to_its_own_stroke(void)
{
    world();
    ok_eq(render_route("\"classes\":{\"rail\":{\"stroke-width\":12}},",
                       "\"class\":\"rail\",\"route\":{\"from\":\"a.e\","
                       "\"to\":\"b.w\",\"shape\":\"curve\"}"), ESP_OK,
          "a curved route renders");
    ok_eq(lumilang_route_refresh(), 1, "the curved rail is routed too");
    rig_run(rig_now() + 5);
    int32_t ax, ay, bx, by;
    origin("a", &ax, &ay);
    origin("b", &bx, &by);
    /* The 12 px stroke's round cap inks 6 px into each box: a rail longer than its route inks past that. */
    ok(ink(ax + 41, ay + 10) && !ink(ax + 30, ay + 10), "the simplified rail still starts where the route starts");
    ok(ink(bx - 2, by + 10) && !ink(bx + 10, by + 10), "and still ends where it ends");
    /* A level rail is one chord: this bend from a's foot to b's head is flattened to every chord, then thinned. */
    world();
    (void) render_route("\"classes\":{\"rail\":{\"stroke-width\":2}},",
                        "\"class\":\"rail\",\"route\":{\"from\":\"a.s\",\"to\":\"b.n\",\"shape\":\"curve\"}");
    lumilang_route_refresh();
    rig_run(rig_now() + 5);
    int held = lumilang_line_debug_points("ab", NULL, 0);
    ok(held >= 2 && held - 1 < LUMILANG_ROUTE_CURVE_SEGMENTS,
       "the drawn segments are fewer than the chords the router flattened, so "
       "ld->n was thinned with the points and not left behind");
}

/* @req PLG-92 - a change carries its value to the plugin's second callback,
 * and a gesture is one callback: s_verb_calls counts the other one. */
static void a_change_carries_its_value(void)
{
    world();
    ok_eq(render("{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
                 "{\"type\":\"slider\",\"id\":\"dim\",\"value\":42,\"width\":200,"
                 "\"on\":{\"change\":{\"emit\":\"dim.set\"}}},"
                 "{\"type\":\"bar\",\"id\":\"lvl\",\"value\":7,\"width\":200},"
                 "{\"type\":\"label\",\"id\":\"plain\",\"text\":\"x\"}]}}",
                 NULL), ESP_OK, "a slider, a bar and a label render");
    ok_eq(found("dim") && s_row.text && !strcmp(s_row.text, "42"), 1,
          "a slider's value reads back");
    ok_eq(rig_bar("lvl", 0, 100) == 7, 1,
          "a bar's value reads back");
    ok_eq(found("plain") ? !strcmp(s_row.type, "slider") || !strcmp(s_row.type, "bar") : -1, 0,
          "a label has no value to read");

    ok_eq(change_of("dim") != NULL, 1, "the slider carries an on.change callback");
    listen();
    press("dim", 420, 0);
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
        "{\"type\":\"row\",\"id\":\"lamp\",\"width\":200,\"height\":40,\"checked\":{\"$\":\"on\"},\"on\":{\"tap\":\"lamp.set\"}},"
        "{\"type\":\"row\",\"id\":\"go\",\"width\":200,\"height\":40,\"on\":{\"tap\":\"go\"}}]}}";
    world();
    for (int on = 0; on <= 1; on++) {
        ok_eq(render(DOC, on ? "{\"on\":1}" : "{\"on\":0}"), ESP_OK, "a checked row renders");
        ok_eq(found("lamp") && s_row.checked, on, "it is built checked exactly when its binding is true");
        listen();
        press("lamp", 500, 0);
        ok_eq(s_val_calls, 1, "a tap reports a value");
        ok_str(s_val_verb, "lamp.set", "with its verb");
        ok_eq(s_val_value, !on, "the value is the requested !checked");
        ok_eq(s_verb_calls, 0, "and no plain report beside it: one tap, one emit");
        ok_eq(found("lamp") && s_row.checked, on, "and the node is not flipped locally");
    }
    listen();
    press("go", 500, 0);
    ok_eq(s_val_calls, 0, "a tap on a node without `checked` reports no value");
    ok_eq(s_verb_calls, 1, "and its verb once");
    unlisten();
}

/* @req UI-38 - a trend keeps the readings and draws them against the live box: 4 samples in a 100x100 line, 0..100,
 * so the newest sample sits on the right edge at the height its value maps to; read off the drawn polyline. */
static const char *TREND_DOC =
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\":\"line\",\"id\":\"tr\",\"width\":100,\"height\":100,"
    "\"poc-trend\":{\"value\":{\"$\":\"v\"},\"count\":4,\"min\":0,\"max\":100}}]}}";

static void a_trend_keeps_the_readings_and_draws_them(void)
{
    world();
    int32_t x, y;
    ok_eq(render(TREND_DOC, "{\"v\":0}"), ESP_OK, "a trend line renders");
    origin("tr", &x, &y);
    ok_eq(ink(x + 1, y + 99) && !ink(x + 1, y + 90), 1,
          "the oldest sample is at the left edge, 0 at the bottom");
    ok_eq(ink(x + 98, y + 99) && !ink(x + 98, y + 90), 1,
          "and the newest is at the right edge, still at the bottom");

    /* A document that ARRIVES at 100 starts flat at 100: the ring is seeded with the reading it came with. */
    world();
    ok_eq(render(TREND_DOC, "{\"v\":100}"), ESP_OK, "the same document at a new reading renders");
    origin("tr", &x, &y);
    ok_eq(ink(x + 1, y) && !ink(x + 1, y + 10), 1,
          "its oldest sample is at the top too - seeded, not spiking from zero");
    ok_eq(ink(x + 98, y) && !ink(x + 98, y + 10), 1,
          "and so is its newest");
}

/* @req UI-66 - a pressed look is a `while` entry timed on the look clock: no LVGL transition runs while it plays, as
 * test_while.py draws its frames. */
static const char *PRESS_DOC =
    "{\"lumilang\":1,\"classes\":{"
    "\"k\":{\"background-color\":\"surface-2\",\"while\":[{\"state\":\"pressed\",\"background-color\":\"surface-3\"}]},"
    "\"plain\":{\"background-color\":\"surface-2\"}},\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\":\"row\",\"id\":\"k\",\"class\":\"k\",\"height\":40,\"on\":{\"tap\":\"k.go\"}},"
    "{\"type\":\"row\",\"id\":\"i\",\"height\":40,\"style\":{\"while\":[{\"state\":\"pressed\",\"color\":\"fg\"}]},\"on\":{\"hold\":\"i.go\"}},"
    "{\"type\":\"row\",\"id\":\"w\",\"height\":40,\"while\":[{\"state\":\"pressed\",\"color\":\"fg\"}],\"on\":{\"tap\":\"w.go\"}}]}}";

/* How many sweeps run while a finger holds record `id`. */
static int sweeps_while_held(const char *id)
{
    if (!found(id)) return -1;
    int32_t x = (s_row.area.x2 - s_row.area.x1) / 2, y = (s_row.area.y2 - s_row.area.y1) / 2;
    rig_finger_on(id, true, x, y, rig_now() + 20);
    int running = rig_sweeps();
    rig_finger_on(id, false, x, y, rig_now() + 20);
    return running;
}

static void a_pressed_look_needs_no_transition(void)
{
    world();
    ok_eq(render(PRESS_DOC, NULL), ESP_OK, "a document with pressed looks renders");
    ok_eq(sweeps_while_held("k"), 0, "a class's pressed look puts no LVGL transition on the node");
    ok_eq(sweeps_while_held("w"), 0, "nor does the node's own `while`");
    ok_eq(sweeps_while_held("i"), 0, "nor does an inline style's");
}

RUN_ALL(the_verbs_a_widget_carries, flow_dots_are_spaced_by_length, a_route_takes_its_points_from_the_layout,
        a_second_sheet_leaves_the_first_ones_connector, a_sheet_does_not_read_a_freed_documents_when,
        a_route_takes_no_grid_cell, a_route_is_simplified_to_its_own_stroke, a_trend_keeps_the_readings_and_draws_them,
        a_change_carries_its_value, a_hold_is_registered_once, a_note_travels_to_the_widget, a_nav_becomes_a_prefixed_verb,
        a_verb_string_and_an_expression_flag, a_set_action_is_refused_and_counted, every_nav_carries_its_own_verb,
        a_bound_emit_is_the_state_s_string, a_name_is_stored_once, an_unread_property_is_counted_and_named,
        a_line_draws_its_points_and_style, a_polygon_fills_in_one_pass, packed_points_are_not_read_as_names,
        a_line_draws_at_its_own_position_not_the_origin, a_pressed_look_needs_no_transition,
        a_checked_tap_asks_and_does_not_flip)
