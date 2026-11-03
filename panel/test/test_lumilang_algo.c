/* @req CAP-1
 * @req DEV-9
 * @req UI-5
 *
 * What lumilang/engine/lumilang.c decides, asked directly, with LVGL faked away.
 *
 *     python3 panel/test/test_lumilang_algo.py          (builds, runs)
 *
 * There is already a lumilang suite and this is not a second copy of it.
 * lumilang/test_layout.py's 45 recorded dumps, lumilang/test_uicheck.py and
 * lumilang/test_lumilang.py render through *real* host-compiled LVGL and grade what
 * comes out - the laid-out tree, in pixels and millimetres. That is the only
 * way to know a screen is right, and nothing here replaces it.
 *
 * What that tier is a poor place to ask is the arithmetic. `budget_check()`
 * refusing a document is a decision taken before a single widget exists, out
 * of a byte count and a free figure; `P()` resolving a size-class cascade is a
 * lookup; the DEV-9 restore path is an ordering. None of the three is legible
 * in a rendered dump, all three are cheap to get subtly wrong, and two of them
 * have been wrong in this tree already - CAP-1's note records a charge that
 * was "wrong in both directions at once", and the ordering DEV-9 turns on was
 * only found by probing inside a render (~/research/lumilang-lvgl-efficiency.md
 * section 2). So: the same file, compiled against panel/test/lvmock/, asked
 * about its own decisions.
 *
 * ---------------------------------------------------------------------------
 * Where the numbers come from
 *
 * Every byte figure asserted below is measured on real LVGL by somebody else,
 * and is cited where it is used. None of it is derived from the mock, which
 * charges a round 256 bytes a widget precisely so that it cannot be mistaken
 * for evidence (panel/test/lvmock/lv_mock.h says this at length). The two
 * sources are:
 *
 *   - the per-widget table in lumilang.c's own node_bytes() header, measured on
 *     the host tier at 480x320 with `--nav buttons`, and repeated in CAP-1;
 *   - ~/research/lumilang-render-double-tree-fix.md sections 2.4 and 2.5, which
 *     forced two synthetic documents through the real renderer and quoted what
 *     it charged them: 269,728 bytes for 301 nodes and 99,488 for 111.
 *
 * The estimate itself is file-static and not callable. It is read back through
 * the decision instead - budget_check() admits exactly when
 * `need + LUMILANG_POOL_RESERVE <= free`, so bisecting the free figure for the
 * smallest value that admits a document reads `need` straight out of the
 * behaviour. need_of() below is that bisection, and it means every byte
 * assertion here is a black-box one: nothing is #included that lumilang.c did not
 * choose to publish.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
/* The system heap the checks below read is counted, not sampled: lvglcmp's cmp_heap.c wraps malloc/calloc/realloc/free
 * (test_lumilang_algo.py links it with --wrap) and keeps the bytes asked for and not yet freed, so a reading is exact and
 * the same on every libc, where mallinfo2() moved by 16-48 B from run to run with the allocator's own reuse. */
#include "lvglcmp/cmp_heap.h"
#include "lvglcmp/cmp_heap.c"

static size_t heap_now(void)
{
    cmp_heap_t h;
    cmp_heap_read(&h);
    return h.live;
}

#include "esp_log.h"
#include "esp_err.h"
#include "lumilang.h"
bool lumilang_scale_text_debug(lv_obj_t *object, uint32_t index, char *text, size_t capacity);
#include "lumilang_expr.h"
#include "lumilang_assets.h"
#include "lumilang_colors.h"
#include "lumilang_doc.h"
#include "lumilang_input.h"
#include "lumilang_debug.h"
#include "lumilang_imath.h"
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

/* The measured pool of the panel every figure below was taken on -
 * panel/test/lvmock/lv_mock.h has the measurement and the reason. */
#define POOL_TOTAL LVMOCK_POOL_TOTAL

/* --------------------------------------------------------------- probes --- */

/* A container to render into. lumilang_load_into() cleans it first, so it can
 * be used over and over without the screen bookkeeping lumilang_load() does -
 * which is what makes it the right probe for the arithmetic and the wrong one
 * for DEV-9's orderings, which are about the screen. */
static lv_obj_t *probe;

static void world(int32_t w, int32_t h, int dpi, const char *shape)
{
    lvmock_boot(w, h);
    lumilang_set_dpi(dpi);
    lumilang_set_shape(shape);
    lumilang_set_scale(1.0f);
    lumilang_set_safe_inset(0);
    lumilang_set_bar_inset(0);
    probe = lv_obj_create(lv_screen_active());
}

/* What lumilang.c charges `doc`, read out of the admit/refuse boundary.
 * Returns (size_t) -1 if no free figure at all admits it - which is what a
 * document over the node ceiling does, since that refusal does not depend on
 * the pool. */
static size_t need_of(const char *doc)
{
    lumilang_report_t rep;
    size_t lo = 0, hi = 4u * 1024 * 1024;

    /* A bisection refuses a document about twenty times on the way to the
     * answer and lumilang.c logs every refusal at ERROR, correctly. Twenty
     * expected refusals a document would bury the one line that says a check
     * failed, so the level goes down for the search and back up after it. */
    esp_log_level_set(NULL, ESP_LOG_NONE);
    lvmock_free_report(hi);
    if (lumilang_load_into(probe, doc, NULL, &rep) != ESP_OK) {
        lvmock_free_measured();
        esp_log_level_set(NULL, ESP_LOG_WARN);
        return (size_t) -1;
    }
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        lvmock_free_report(mid);
        if (lumilang_load_into(probe, doc, NULL, &rep) == ESP_OK) hi = mid;
        else lo = mid + 1;
    }
    lvmock_free_measured();
    esp_log_level_set(NULL, ESP_LOG_WARN);
    return lo - LUMILANG_POOL_RESERVE;
}

/* The document a bisection is run against: one root node, spelled out. */
static char docbuf[1 << 16];

static const char *root(const char *node_json)
{
    snprintf(docbuf, sizeof(docbuf), "{\"lumilang\":1,\"root\":%s}", node_json);
    return docbuf;
}

/* A column of `n` children of one kind - the shape both synthetic documents in
 * ~/research/lumilang-render-double-tree-fix.md are. */
static const char *column_of(int n, const char *child)
{
    int at = snprintf(docbuf, sizeof(docbuf),
                      "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":[");
    for (int i = 0; i < n; i++)
        at += snprintf(docbuf + at, sizeof(docbuf) - (size_t) at, "%s%s",
                       i ? "," : "", child);
    snprintf(docbuf + at, sizeof(docbuf) - (size_t) at, "]}}");
    return docbuf;
}

/* The class of the widget the root node built, after a render into `probe`. */
static const char *built_class(const char *doc)
{
    lumilang_report_t rep;
    lvmock_free_measured();
    if (lumilang_load_into(probe, doc, NULL, &rep) != ESP_OK) return "(refused)";
    return lvmock_class(lv_obj_get_child(probe, 0));
}

/* ================================================================ ceiling == */

/* CAP-1's first accepts line: the maximum widgets per screen is a stated
 * number. It is derived from the pool this build has, once, and kept. */
static void the_stated_ceiling(void)
{
    world(480, 320, 150, "rect");

    /* LVMOCK_POOL_TOTAL / LUMILANG_NODE_BYTES_MIN. The cheapest widget sets the
     * bound, so the number means what CAP-1 says it means: the maximum
     * widgets a screen can hold, whatever they are. This ceiling moved with
     * issue #498's pool rebase (94,832 / 384 = 246, replacing the stale
     * 128 KB-pool figure of 331 that
     * ~/research/lumilang-render-double-tree-fix.md section 2.4 measured
     * against and quotes verbatim - that citation now describes a pool this
     * panel no longer ships, not this assertion). */
    ok_eq(lumilang_max_nodes(), 246, "246 widgets is the ceiling a 94,832-byte pool states");

    /* And it does not move afterwards. lv_mem_monitor()'s total_size is the
     * sum of the allocator's blocks and shrinks as the pool fills; re-deriving
     * gave a ceiling that wandered between 79 and 71 while nothing about the
     * board changed (CAP-1's note, and finding 12 of
     * ~/research/lumilang-lvgl-efficiency.md). Derived once and kept is the fix,
     * and this is the check that it stayed fixed. */
    lvmock_pool(64u * 1024, 256);
    ok_eq(lumilang_max_nodes(), 246, "the ceiling is derived once and kept, not re-read");
    lvmock_pool(POOL_TOTAL, 256);

    lumilang_set_max_nodes(60);
    ok_eq(lumilang_max_nodes(), 60, "a stated ceiling overrides the derived one");
    lumilang_set_max_nodes(0);
    ok_eq(lumilang_max_nodes(), 246, "and zero hands it back");

    /* Over the ceiling is refused whatever is free, because it is over the
     * ceiling on an empty panel too. 247 nodes: a col plus 246 sliders. */
    ok(need_of(column_of(246, "{\"type\":\"slider\"}")) == (size_t) -1,
       "a 247-node document is refused however much pool is free");
    /* One under it is not. */
    ok(need_of(column_of(245, "{\"type\":\"slider\"}")) != (size_t) -1,
       "a 246-node document is not refused by the ceiling");
}

/* `depth` levels of build(): a box holding an instance of the first of `k`
 * components, each a box holding an instance of the next, the last box holding
 * `extra` more nested boxes, 1 + 2k + extra. A raw document cannot nest this
 * deep (LUMINODE_MAX_DEPTH counts JSON levels, two a widget), so the components
 * are what reach the bound. `*boxes` is how many widgets it builds. */
static const char *nested(int depth, int *boxes)
{
    int k = (depth - 1) / 2 > 7 ? 7 : (depth - 1) / 2, extra = depth - 1 - 2 * k;
    *boxes = 1 + k + extra;
    int at = snprintf(docbuf, sizeof(docbuf), "{\"lumilang\":1,\"id\":\"t\",\"components\":{");
    for (int i = 0; i < k; i++) {
        at += snprintf(docbuf + at, sizeof(docbuf) - (size_t) at, "%s\"c%d\":{\"root\":{\"type\":\"box\"",
                       i ? "," : "", i);
        if (i < k - 1) {
            at += snprintf(docbuf + at, sizeof(docbuf) - (size_t) at,
                           ",\"children\":[{\"type\":\"c%d\",\"id\":\"i\"}]}}", i + 1);
            continue;
        }
        for (int e = 0; e < extra; e++)
            at += snprintf(docbuf + at, sizeof(docbuf) - (size_t) at, ",\"children\":[{\"type\":\"box\"");
        for (int e = 0; e < extra; e++)
            at += snprintf(docbuf + at, sizeof(docbuf) - (size_t) at, "}]");
        at += snprintf(docbuf + at, sizeof(docbuf) - (size_t) at, "}}");
    }
    snprintf(docbuf + at, sizeof(docbuf) - (size_t) at,
             "},\"root\":{\"type\":\"box\",\"children\":[{\"type\":\"c0\",\"id\":\"i\"}]}}");
    return docbuf;
}

/* DEV-21: the LVGL task's stack is bounded from LUMILANG_MAX_DEPTH levels of
 * build(), so a document nested deeper is refused before a widget exists. */
static void nesting_past_the_bound_is_refused(void)
{
    world(480, 320, 150, "rect");
    lumilang_report_t rep;
    int boxes;
    ok_eq(LUMILANG_MAX_DEPTH, 14, "the bound these documents are built around");
    ok(lumilang_load_into(probe, nested(LUMILANG_MAX_DEPTH, &boxes), NULL, &rep) == ESP_OK,
       "a document nested LUMILANG_MAX_DEPTH deep is built");
    ok_eq(rep.nodes, boxes, "...every box of it");
    ok(lumilang_load_into(probe, nested(LUMILANG_MAX_DEPTH + 1, &boxes), NULL, &rep) == ESP_ERR_INVALID_SIZE,
       "one level deeper is refused");
}

/* lumilang_fit_nodes() is the effective ceiling: what is free right now, less the
 * draw's reserve, over the average widget in this tree. The two figures below
 * are the pool as it was measured on both sides of the double-tree fix -
 * probe C (both trees resident) and probe E (old one deleted) of
 * ~/research/lumilang-lvgl-efficiency.md section 2. */
static void what_fits_right_now(void)
{
    world(480, 320, 150, "rect");

    lvmock_free_report(71408);
    ok_eq(lumilang_fit_nodes(), 120, "71,408 free - a redraw holding two trees - is 120 more widgets");
    lvmock_free_report(92888);
    ok_eq(lumilang_fit_nodes(), 157, "92,888 free - the old tree deleted first - is 157");

    /* Under the reserve there is room for nothing, and it says zero rather
     * than a small positive number taken out of the draw's own bytes. */
    lvmock_free_report(LUMILANG_POOL_RESERVE);
    ok_eq(lumilang_fit_nodes(), 0, "the reserve is not available to widgets");
    lvmock_free_report(0);
    ok_eq(lumilang_fit_nodes(), 0, "and an empty pool fits nothing");
    lvmock_free_measured();
}

/* ================================================================= charge == */

/* The per-kind table in lumilang.c's node_bytes() header. Each entry is asserted
 * twice: the charge itself, and the property the header claims for it - that
 * the charge is over the measured cost, because over-estimating refuses a
 * render that would have fitted and under-estimating halts the panel in
 * LV_ASSERT_MALLOC's `while (1)`.
 *
 * LUMILANG_SCREEN_BYTES is on every figure: cost_doc() charges the screen the
 * document is built on before it walks the root. */
static void what_a_widget_is_charged(void)
{
    world(480, 320, 150, "rect");

    struct { const char *type; long charged; long measured; } tbl[] = {
        { "spacer", 384, 328 },
        { "box",    416, 312 },
        { "row",    416, 360 },
        { "col",    416, 360 },
        { "label",  512, 448 },
        { "button", 640, 565 },
        { "bar",    704, 615 },
        { "arc",    736, 668 },
        { "toggle", 800, 735 },
        { "slider", 896, 804 },
    };
    for (unsigned i = 0; i < sizeof(tbl) / sizeof(tbl[0]); i++) {
        char node[64];
        snprintf(node, sizeof(node), "{\"type\":\"%s\"}", tbl[i].type);
        long got = (long) need_of(root(node)) - LUMILANG_SCREEN_BYTES;
        ok_eq(got, tbl[i].charged, tbl[i].type);
        ok(tbl[i].charged > tbl[i].measured,
           "the charge is over the measured cost, which is the safe direction");
    }

    /* A type this build has never heard of is charged the dearest widget, not
     * the 24x24 placeholder it will actually fall back to building: a document
     * written against a newer renderer is exactly where guessing low is
     * unaffordable, and over-charging by 584 bytes is the affordable half. */
    ok_eq((long) need_of(root(
              "{\"type\":\"col\",\"children\":[{\"type\":\"hologram\"}]}")) - LUMILANG_SCREEN_BYTES,
          416 + 896, "an unknown type is charged the dearest widget");
    ok_eq((long) need_of(root(
              "{\"type\":\"col\",\"children\":[{}]}")) - LUMILANG_SCREEN_BYTES,
          416 + 896, "and so is a node with no type at all");

    /* Both are still counted for the caller. The placeholder is built and
     * named, and it is deliberately not counted as a node - which has a
     * consequence at the root that nothing else in the tree has: a document
     * whose ROOT is an unknown type builds a placeholder, reports no nodes at
     * all, and is refused by "refuse to show nothing" rather than showing the
     * placeholder. Recorded here because it is the forward-compatibility path
     * (a newer document meeting an older panel) reaching the one refusal it
     * was written to avoid; ~/research/lumilang-algorithm-test-suite.md puts it
     * to the orchestrator. */
    lumilang_report_t rep;
    lvmock_free_measured();
    ok_eq(lumilang_load_into(probe, root(
              "{\"type\":\"col\",\"children\":[{\"type\":\"hologram\"}]}"), NULL, &rep), ESP_OK,
          "an unknown type inside a document renders");
    ok_eq(rep.unknown_types, 1, "and is named in the report");
    ok_eq(rep.nodes, 1, "though the placeholder itself is not counted a node");
    ok_eq(lumilang_load_into(probe, root("{\"type\":\"hologram\"}"), NULL, &rep),
          ESP_ERR_INVALID_RESPONSE,
          "so a document that is nothing but an unknown type shows nothing, and is refused");
}

/* A label copies its text into the pool, so the string is part of the charge -
 * and a binding is charged a line's worth, because what it will resolve to is
 * not known here and a ceiling that depended on the state would not be a
 * ceiling. */
static void what_a_label_s_text_is_charged(void)
{
    world(480, 320, 150, "rect");

    long bare = (long) need_of(root("{\"type\":\"label\"}"));
    ok_eq(bare - LUMILANG_SCREEN_BYTES, 512, "a label with no text is the widget alone");
    ok_eq((long) need_of(root("{\"type\":\"label\",\"text\":\"AC\"}")) - bare, 3,
          "and two characters cost three bytes: the string and its terminator");
    ok_eq((long) need_of(root("{\"type\":\"label\",\"text\":{\"$\":\"total\"}}")) - bare, 64,
          "a bound text is charged a line, because its value is not known yet");

    /* @req UI-132 @req CAP-1 - a text list: its literals, 64 a key, 20 an expression, at most 129. */
    ok_eq((long) need_of(root("{\"type\":\"label\",\"text\":[\"ab\",{\"$\":\"k\"}]}")) - bare, 1 + 2 + 64,
          "a text list is charged its literals, a key's line and its end");
    ok_eq((long) need_of(root("{\"type\":\"label\",\"text\":[{\"expr\":\"k\"},\":\",{\"expr\":\"j\",\"digits\":2}]}")) - bare, 1 + 20 + 1 + 20,
          "an expression part is charged a number's width");
    ok_eq((long) need_of(root("{\"type\":\"label\",\"text\":[{\"$\":\"a\"},{\"$\":\"b\"},{\"$\":\"c\"}]}")) - bare, 129,
          "and no list more than its longest line");
    ok_eq((long) need_of(root("{\"type\":\"button\",\"text\":[\"Go \",{\"$\":\"n\"}]}")) - need_of(root("{\"type\":\"button\"}")),
          512 + 4 + 64, "a button's list is charged beside its label widget");

    /* A button or an arc carrying text is two widgets: build() centres a label
     * inside it. Counting it as one under-counted the densest screen in this
     * tree by 67% - CAP-1's note - so this is the regression test for the
     * number that was wrong. */
    long button = (long) need_of(root("{\"type\":\"button\"}"));
    ok_eq((long) need_of(root("{\"type\":\"button\",\"text\":\"7\"}")) - button, 514,
          "a button with text is charged its own label as well");
    long arc = (long) need_of(root("{\"type\":\"arc\"}"));
    ok_eq((long) need_of(root("{\"type\":\"arc\",\"text\":\"42\"}")) - arc, 515,
          "and so is an arc with a reading in it");
    /* A slider with text is not: build() centres a label in a button and an
     * arc, and in nothing else. */
    long slider = (long) need_of(root("{\"type\":\"slider\"}"));
    ok_eq((long) need_of(root("{\"type\":\"slider\",\"text\":\"x\"}")) - slider, 0,
          "a slider's text buys it no second widget");
}

/* A grid cell is not a widget - lv_obj_set_grid_cell() creates nothing - but
 * it writes six local style properties on a child that is already there, and
 * lumilang.c charges 64 bytes for them rather than letting them come quietly out
 * of the table's headroom. Measured at 47 bytes on the 64-bit host and 36 on a
 * 32-bit target; the header has the arithmetic. */
static void what_a_grid_cell_is_charged(void)
{
    world(480, 320, 150, "rect");

    long flat = (long) need_of(root(
        "{\"type\":\"row\",\"children\":[{\"type\":\"label\"},{\"type\":\"label\"}]}"));
    long grid = (long) need_of(root(
        "{\"type\":\"row\",\"columns\":2,\"children\":[{\"type\":\"label\"},{\"type\":\"label\"}]}"));
    ok_eq(flat - LUMILANG_SCREEN_BYTES, 416 + 2 * 512, "a row of two labels");
    ok_eq(grid - flat, 2 * 64, "declaring columns costs 64 bytes a child");
    long rep = (long) need_of(root(
        "{\"type\":\"row\",\"columns\":2,\"children\":[{\"type\":\"repeat\",\"count\":3,"
        "\"children\":[{\"type\":\"label\"},{\"type\":\"label\"}]}]}"));
    ok_eq(rep - LUMILANG_SCREEN_BYTES, 416 + 6 * (512 + 64), "each widget a repeat puts in a grid takes a cell (#1007)");

    /* The cell is charged off the document, not off the resolved size class,
     * for the reason the header gives: a ceiling that moved with the geometry
     * would not be a ceiling anybody could state. "Off the document" now means
     * every place the document could state `columns` - its own key, any of its
     * `when` patches, and any class it names - and not the one the panel this
     * run happens to be resolves to. See the_charge_is_read_off_the_document
     * below, which is where that stops being a nicety. */
}

/* `each` is charged the smaller of its stated maximum and the realised window,
 * never the length of the array the state happens to carry - a ceiling that
 * moved with the state would not be a ceiling.
 *
 * The window is virt_window(margin) in lumilang.c: fourteen items span a
 * viewport, one more for the straddle, and `margin` either side. With the
 * scroller's default margin of one that is 17. Below it nothing moved, which
 * is the point of the min() and is why the first two cases here are the ones
 * this test has always made. @req UI-15 @req CAP-1 */
/* `need_of()` for a document under `state`. */
static size_t need_in(const char *doc, const char *state)
{
    lumilang_report_t rep;
    size_t lo = 0, hi = 4u * 1024 * 1024;
    esp_log_level_set(NULL, ESP_LOG_NONE);
    lvmock_free_report(hi);
    bool fits = lumilang_load_into(probe, doc, state, &rep) == ESP_OK;
    while (fits && lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        lvmock_free_report(mid);
        if (lumilang_load_into(probe, doc, state, &rep) == ESP_OK) hi = mid;
        else lo = mid + 1;
    }
    lvmock_free_measured();
    esp_log_level_set(NULL, ESP_LOG_WARN);
    return fits ? lo - LUMILANG_POOL_RESERVE : (size_t) -1;
}

/* `n` pages on KEY `page`, page i a column of `spacers[i]` spacers shown on N `ns[i]` (NULL: i);
 * `extra` is spliced into page 0. */
static const char *pages_of(int n, const int *spacers, const int *ns, const char *extra)
{
    int at = snprintf(docbuf, sizeof(docbuf), "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":[");
    for (int i = 0; i < n; i++) {
        at += snprintf(docbuf + at, sizeof(docbuf) - (size_t) at,
                       "%s{\"type\":\"col\",%s\"hidden\":{\"expr\":\"page != %d\"},\"children\":[",
                       i ? "," : "", i == 0 && extra ? extra : "", ns ? ns[i] : i);
        for (int k = 0; k < spacers[i]; k++)
            at += snprintf(docbuf + at, sizeof(docbuf) - (size_t) at, "%s{\"type\":\"spacer\"}", k ? "," : "");
        at += snprintf(docbuf + at, sizeof(docbuf) - (size_t) at, "]}");
    }
    snprintf(docbuf + at, sizeof(docbuf) - (size_t) at, "]}}");
    return docbuf;
}

/* #1445: pages one KEY shows one at a time are charged the dearest, not the sum; what cannot be shown
 * exclusive keeps the sum; and a build that shows a second page anyway checks it against the live pool
 * and is refused whole when it does not fit. @req CAP-1 */
static void pages_are_charged_the_dearest(void)
{
    world(480, 320, 150, "rect");
    const size_t base = LUMILANG_SCREEN_BYTES + 416, page = 416, sp = 384;
    const int three[] = { 1, 3, 2 };

    ok_eq((long) need_in(pages_of(3, three, NULL, NULL), "{\"page\":1}"), (long) (base + page + 3 * sp),
          "three pages on one key are charged the dearest");
    ok_eq((long) need_in(pages_of(3, three, NULL, NULL), "{\"page\":0}"), (long) (base + page + 3 * sp),
          "whichever page the state shows");
    const int same_n[] = { 0, 1, 0 };   /* the third page on N 0, as the first */
    ok_eq((long) need_in(pages_of(3, three, same_n, NULL), "{\"page\":1}"), (long) (base + 3 * page + 6 * sp),
          "two pages on one N show together, so the run keeps the sum");
    ok_eq((long) need_in(pages_of(3, three, NULL, "\"when\":{\"compact\":{\"gap\":0}},"), "{\"page\":1}"),
          (long) (base + (page + sp) + (page + 3 * sp)), "a page with a `when` is charged beside the dearest of the rest");

    /* The issue's document: twelve pages of 21 widgets, 265 widgets summed against a 246 ceiling. */
    int twelve[12];
    for (int i = 0; i < 12; i++) twelve[i] = 20;
    ok_eq((long) need_in(pages_of(12, twelve, NULL, NULL), "{\"page\":3}"), (long) (base + page + 20 * sp),
          "twelve pages of 21 widgets are charged one, under the ceiling");

    /* No `page`: every page shows. Admitted on the dearest page's charge, each further page is checked
     * against the pool as it is then: at 512 B a widget, the first page (2,560 B with the root) leaves
     * 2,440 of 5,000, short of the second's 800 + the reserve. */
    const int dearest_first[] = { 3, 1, 2 };
    const char *doc = pages_of(3, dearest_first, NULL, NULL);
    lumilang_report_t rep;
    esp_log_level_set(NULL, ESP_LOG_NONE);
    lvmock_pool(5000, 512);
    ok(lumilang_load_into(probe, doc, "{\"page\":0}", &rep) == ESP_OK, "the dearest page builds in its charge");
    lvmock_pool(5000, 512);
    ok(lumilang_load_into(probe, doc, "{}", &rep) == ESP_ERR_NO_MEM,
       "with no page set every page shows, and the second, short of pool, refuses the build");
    lvmock_pool(POOL_TOTAL, 256);
    ok(lumilang_load_into(probe, doc, "{}", &rep) == ESP_OK, "with room, every page builds");
    ok_eq(rep.nodes, 1 + 3 + 6, "all three pages and their spacers");
    lumilang_set_max_nodes(8);   /* the charge is 5 widgets, every page 10 */
    ok(lumilang_load_into(probe, doc, "{\"page\":0}", &rep) == ESP_OK, "under a ceiling of 8 the dearest page builds");
    ok(lumilang_load_into(probe, doc, "{}", &rep) == ESP_ERR_NO_MEM, "and every page, 10 widgets, is refused at the ceiling");
    ok(lumilang_load(doc, "{\"page\":0}", &rep) == ESP_OK, "the retained document opens on its dearest page");
    ok(lumilang_patch("{}", &rep) == ESP_ERR_NO_MEM, "and a state that shows every page refuses its rebuild too");
    lumilang_set_max_nodes(0);
    esp_log_level_set(NULL, ESP_LOG_WARN);
}

/* The steps one load takes through a parent's children: every luminode_next() lumilang.c calls, counted by the wrapper that
 * test_lumilang_algo.py links in (--wrap=luminode_next). It reads the work of a walk without a clock. */
extern uint16_t __real_luminode_next(const luminode_doc_t *doc, uint16_t handle);
static unsigned long s_walk_steps;

uint16_t __wrap_luminode_next(const luminode_doc_t *doc, uint16_t handle)
{
    s_walk_steps++;
    return __real_luminode_next(doc, handle);
}

static char crowd[1 << 18];

/* One column of `plain` spacers and then `pages` spacers that are pages: all on KEY `page`, each on its own N, or each
 * on a KEY of its own (`own_keys`, the dearest shape to walk). */
static const char *crowd_of(int plain, int pages, bool own_keys)
{
    int at = snprintf(crowd, sizeof(crowd), "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":[");
    for (int spacer = 0; spacer < plain; spacer++)
        at += snprintf(crowd + at, sizeof(crowd) - (size_t) at, "%s{\"type\":\"spacer\"}", spacer ? "," : "");
    for (int page = 0; page < pages; page++) {
        char key[16];
        if (own_keys) snprintf(key, sizeof(key), "p%d", page);
        else snprintf(key, sizeof(key), "page");
        at += snprintf(crowd + at, sizeof(crowd) - (size_t) at,
                       "%s{\"type\":\"spacer\",\"hidden\":{\"expr\":\"%s != %d\"}}",
                       page || plain ? "," : "", key, own_keys ? 0 : page);
    }
    snprintf(crowd + at, sizeof(crowd) - (size_t) at, "]}}");
    return crowd;
}

/* What loading `doc` returns, and in `*steps` how many children it stepped past on the way. */
static long crowd_load(const char *doc, unsigned long *steps)
{
    lumilang_report_t report;
    s_walk_steps = 0;
    long result = (long) lumilang_load_into(probe, doc, "{\"page\":5}", &report);
    *steps = s_walk_steps;
    return result;
}

/* #3794: a parent that holds a page asks every sibling about every page, so 800 pages took 322,000 reads to admit and
 * 1,600 four times that. A parent with a page and more than LUMILANG_PAGE_KIDS_MAX children is refused at its first page,
 * before the pages are walked, said (F189) and counted; at the limit the pages are admitted, their walk bounded. @req CAP-1 */
static void a_crowded_parent_is_refused_before_its_pages_are_walked(void)
{
    world(480, 320, 150, "rect");
    const int cap = LUMILANG_PAGE_KIDS_MAX;
    unsigned long steps, steps_800, steps_1600;
    unsigned counted = lumilang_guard().pages_refused;

    ok_eq(cap, 128, "the limit these documents are built around");
    esp_log_level_set(NULL, ESP_LOG_NONE);
    lumilang_set_max_nodes(2000);
    lvmock_pool(POOL_TOTAL, 256);

    /* At the limit: admitted and not counted, and the walk is bounded by the limit squared (the dearest shape reads
     * 1.5 times that, with a few steps a child for everything else the load does). */
    ok_eq(crowd_load(crowd_of(0, cap, false), &steps), ESP_OK, "128 pages on one KEY are admitted");
    ok(steps > 0 && steps < 4ul * cap * cap, "and walked in a bounded number of steps");
    ok_eq(crowd_load(crowd_of(0, cap, true), &steps), ESP_OK, "128 pages on a KEY each are admitted");
    ok(steps > 0 && steps < 4ul * cap * cap, "and walked in a bounded number of steps too");
    ok_eq(crowd_load(crowd_of(cap - 1, 1, false), &steps), ESP_OK, "a page among 127 other children is admitted");
    ok_eq(crowd_load(crowd_of(cap + 22, 0, false), &steps), ESP_OK, "150 children with no page are not limited by it");
    ok_eq((long) (lumilang_guard().pages_refused - counted), 0, "none of those is counted");

    /* One over: refused, whichever of its children is the page, and counted. */
    ok_eq(crowd_load(crowd_of(0, cap + 1, false), &steps), ESP_ERR_INVALID_SIZE, "129 pages are refused");
    ok_eq(crowd_load(crowd_of(cap, 1, false), &steps), ESP_ERR_INVALID_SIZE, "so is one page among 128 other children");
    ok_eq((long) (lumilang_guard().pages_refused - counted), 2, "each refusal is counted");

    /* The stress documents: refused, and twice the pages take no more than twice the steps (none at all while the pages
 * are not walked; the walk took four times as many for twice the pages, 322,000 and 1,284,000 on one KEY). */
    for (int own_keys = 0; own_keys < 2; own_keys++) {
        counted = lumilang_guard().pages_refused;
        ok_eq(crowd_load(crowd_of(0, 800, own_keys), &steps_800), ESP_ERR_INVALID_SIZE,
              own_keys ? "800 pages on a KEY each are refused" : "800 pages on one KEY are refused");
        ok_eq(crowd_load(crowd_of(0, 1600, own_keys), &steps_1600), ESP_ERR_INVALID_SIZE,
              own_keys ? "1,600 pages on a KEY each are refused" : "1,600 pages on one KEY are refused");
        ok_eq((long) (lumilang_guard().pages_refused - counted), 2, "both are counted");
        printf("  pages: %lu steps for 800, %lu for 1,600\n", steps_800, steps_1600);
        ok(steps_1600 < 3 * steps_800 + cap, "and their pages are never walked: twice the pages, under three times the steps");
    }

    /* Refused for its crowd first, and not at the node ceiling, which a document without a page meets. */
    lumilang_set_max_nodes(8);
    ok_eq(crowd_load(crowd_of(cap + 22, 1, false), &steps), ESP_ERR_INVALID_SIZE, "a crowded parent is refused for that, before the node ceiling");
    ok_eq(crowd_load(crowd_of(cap + 22, 0, false), &steps), ESP_ERR_NO_MEM, "and the same children with no page meet the ceiling");

    lumilang_set_max_nodes(0);
    esp_log_level_set(NULL, ESP_LOG_WARN);
}

static void what_a_list_is_charged(void)
{
    world(480, 320, 150, "rect");

    ok_eq((long) need_of(root(
              "{\"type\":\"col\",\"each\":{\"$\":\"rooms\",\"limit\":5},"
              "\"children\":[{\"type\":\"label\"}]}")) - LUMILANG_SCREEN_BYTES,
          416 + 5 * 512, "an each of max 5 labels is charged five of them");
    ok_eq((long) need_of(root(
              "{\"type\":\"col\",\"each\":{\"$\":\"rooms\"},"
              "\"children\":[{\"type\":\"label\"}]}")) - LUMILANG_SCREEN_BYTES,
          416 + 16 * 512, "and an each with no stated max is charged sixteen");

    /* The change this test exists to pin: a list longer than the window is
     * charged the window. Before this, `max` was charged whole, so a 200-room
     * list cost 200 widgets and was refused - and virtualisation raised the
     * longest renderable list from 35 to 35. */
    ok_eq((long) need_of(root(
              "{\"type\":\"col\",\"each\":{\"$\":\"rooms\",\"limit\":200},"
              "\"children\":[{\"type\":\"label\"}]}")) - LUMILANG_SCREEN_BYTES,
          416 + 17 * 512, "an each of max 200 is charged the 17-item window");
    ok_eq((long) need_of(root(
              "{\"type\":\"col\",\"each\":{\"$\":\"rooms\",\"limit\":17},"
              "\"children\":[{\"type\":\"label\"}]}")) - LUMILANG_SCREEN_BYTES,
          416 + 17 * 512, "a max of exactly the window is charged unchanged");

    /* `margin` is the document's, so the window is too. A pager realises one
     * page and no margin either side; a scroller told to keep three. */
    ok_eq((long) need_of(root(
              "{\"type\":\"col\",\"each\":{\"$\":\"rooms\",\"limit\":200,"
              "\"overflow\":\"page\"},\"children\":[{\"type\":\"label\"}]}"))
              - LUMILANG_SCREEN_BYTES,
          416 + 15 * 512, "a pager keeps no margin, so its window is 15");
    ok_eq((long) need_of(root(
              "{\"type\":\"col\",\"each\":{\"$\":\"rooms\",\"limit\":200,"
              "\"overscan\":3},\"children\":[{\"type\":\"label\"}]}"))
              - LUMILANG_SCREEN_BYTES,
          416 + 21 * 512, "and a margin of three widens it to 21");
    ok_eq((long) need_of(root(
              "{\"type\":\"col\",\"each\":{\"$\":\"rooms\",\"limit\":200,"
              "\"overscan\":100},\"children\":[{\"type\":\"label\"}]}"))
              - LUMILANG_SCREEN_BYTES,
          416 + 31 * 512, "a margin past the schema's 8 is held to 8, a window of 31");
    ok_eq((long) need_of(root(
              "{\"type\":\"col\",\"each\":{\"$\":\"rooms\",\"limit\":200,"
              "\"overscan\":-4},\"children\":[{\"type\":\"label\"}]}"))
              - LUMILANG_SCREEN_BYTES,
          416 + 15 * 512, "and a margin below zero keeps none");

    /* A wrapping list is charged its whole max, so that max is read here: held to the schema's 64, and a
     * decimal cut to its whole part. */
    ok_eq((long) need_of(root(
              "{\"type\":\"row\",\"wrap\":true,\"each\":{\"$\":\"keys\",\"limit\":200},"
              "\"children\":[{\"type\":\"label\"}]}")) - LUMILANG_SCREEN_BYTES,
          416 + 64 * 512, "a limit past the schema's 64 is held to 64");
    ok_eq((long) need_of(root(
              "{\"type\":\"row\",\"wrap\":true,\"each\":{\"$\":\"keys\",\"limit\":2.5},"
              "\"children\":[{\"type\":\"label\"}]}")) - LUMILANG_SCREEN_BYTES,
          416 + 2 * 512, "and a limit of 2.5 is two");

    /* A wrapping container puts an unknown number of items on each line, so
     * it is not bounded by the window and keeps the whole `max` charge -
     * including when only a `when` patch would make it wrap, which is the
     * safe direction here because it can only make the node dearer. */
    ok_eq((long) need_of(root(
              "{\"type\":\"row\",\"wrap\":true,\"each\":{\"$\":\"keys\",\"limit\":40},"
              "\"children\":[{\"type\":\"label\"}]}")) - LUMILANG_SCREEN_BYTES,
          416 + 40 * 512, "a wrapping each is still charged its whole max");
    ok_eq((long) need_of(root(
              "{\"type\":\"row\",\"when\":{\"wide\":{\"wrap\":true}},"
              "\"each\":{\"$\":\"keys\",\"limit\":40},"
              "\"children\":[{\"type\":\"label\"}]}")) - LUMILANG_SCREEN_BYTES,
          416 + 40 * 512, "and so is one only a when patch would make wrap");

    /* But saying `wrap: false` out loud is not saying `wrap`. The renderer
     * resolves it with lumiv_is_true(), so a document that declares it does not
     * wrap must get the window - charging it `max` for being explicit would
     * refuse long lists for nothing. */
    ok_eq((long) need_of(root(
              "{\"type\":\"row\",\"wrap\":false,\"each\":{\"$\":\"keys\",\"limit\":200},"
              "\"children\":[{\"type\":\"label\"}]}")) - LUMILANG_SCREEN_BYTES,
          416 + 17 * 512, "an explicit wrap:false still gets the window");
    ok_eq((long) need_of(root(
              "{\"type\":\"row\",\"when\":{\"wide\":{\"wrap\":false}},"
              "\"each\":{\"$\":\"keys\",\"limit\":200},"
              "\"children\":[{\"type\":\"label\"}]}")) - LUMILANG_SCREEN_BYTES,
          416 + 17 * 512, "and so does a when patch that turns wrapping off");
}

/* The two documents ~/research/lumilang-render-double-tree-fix.md forced through
 * the real renderer, and the bytes the real renderer charged them. These are
 * the end-to-end check on everything above: the table, the screen, the walk. */
static void what_the_measured_documents_are_charged(void)
{
    world(480, 320, 150, "rect");

    /* Section 2.4: "a col of 300 sliders - 301 nodes, under the stated
     * ceiling of 331 ... charged 269,728 bytes." 301 is now OVER issue
     * #498's rebased 246-node ceiling, so unforced this hits parse_doc()'s
     * node-count refusal before reaching the byte budget this line checks -
     * see the PR for why. lumilang_set_max_nodes() keeps this on the real
     * prior measurement instead of an unmeasured substitute; the ceiling's
     * own boundary is the_stated_ceiling()'s job. */
    lumilang_set_max_nodes(301);
    ok_eq((long) need_of(column_of(300, "{\"type\":\"slider\"}")), 269728,
          "300 sliders in a column are charged 269,728 bytes");
    lumilang_set_max_nodes(0);

    /* Section 2.5: "110 sliders, 111 nodes, charged 99,488 bytes", refused
     * against the 92,600 free the old ordering left and admitted against the
     * 114,088 the new one does. Both figures are quoted from the same run. */
    const char *fits110 = column_of(110, "{\"type\":\"slider\"}");
    ok_eq((long) need_of(fits110), 99488, "110 sliders are charged 99,488");

    lumilang_report_t rep;
    lvmock_free_report(92600);
    ok_eq(lumilang_load_into(probe, fits110, NULL, &rep), ESP_ERR_NO_MEM,
          "and 92,600 free - what a redraw used to see - refuses it");
    lvmock_free_report(114088);
    ok_eq(lumilang_load_into(probe, fits110, NULL, &rep), ESP_OK,
          "while 114,088 - what it sees now - opens it");
    lvmock_free_measured();
}

/* The reserve is not padding: the render returns with the widgets built and
 * the frame not yet drawn, and the draw takes pool too. A document admitted
 * with nothing at all to spare would build and then halt in the draw. */
static void the_reserve_is_held_back(void)
{
    world(480, 320, 150, "rect");

    const char *doc = root("{\"type\":\"label\",\"text\":\"hello\"}");
    long need = (long) need_of(doc);
    lumilang_report_t rep;

    lvmock_free_report((size_t) need + LUMILANG_POOL_RESERVE);
    ok_eq(lumilang_load_into(probe, doc, NULL, &rep), ESP_OK,
          "the document plus the reserve exactly fits");
    lvmock_free_report((size_t) need + LUMILANG_POOL_RESERVE - 1);
    ok_eq(lumilang_load_into(probe, doc, NULL, &rep), ESP_ERR_NO_MEM,
          "one byte under it does not");
    lvmock_free_measured();
}

/* ================================================================= finger == */

/* The drag threshold is stated in millimetres and pushed onto every pointer
 * device the moment a document declares a scrolling node. @req UI-5
 *
 * LVGL's own is a fixed 10 device pixels, which is 1.5 mm on the bench and
 * 0.55 mm on the densest round panel here - a finger's own tremor - and a
 * press that wobbles becomes a scroll, after which LVGL suppresses the click
 * and the button reads as dead. 2 mm is the number; what a panel gets is that
 * number through its own density, and this is where that arithmetic can be
 * seen at all: nothing about it is visible in a screenshot. */
/* lvmock's object classes: an instance of a class of LumiLang's own shape (an lv_obj_t first, fields after), made with
 * lv_obj_class_create_obj() and set up by lv_obj_class_init_obj() with the base class's constructor first. */
typedef struct { lv_obj_t base; int32_t own; } class_probe_t;
static int s_class_log[4], s_class_n;
static void probe_base_make(const lv_obj_class_t *cls, lv_obj_t *object) { (void) cls; (void) object; s_class_log[s_class_n++] = 1; }
static void probe_make(const lv_obj_class_t *cls, lv_obj_t *object) { (void) cls; ((class_probe_t *) object)->own = 7; s_class_log[s_class_n++] = 2; }
static void probe_unmake(const lv_obj_class_t *cls, lv_obj_t *object) { (void) cls; (void) object; s_class_log[s_class_n++] = 3; }
static const lv_obj_class_t probe_base_class = {
    .base_class = &lv_obj_class, .constructor_cb = probe_base_make, .instance_size = sizeof(lv_obj_t), .name = "probe_base",
};
static const lv_obj_class_t probe_class = {
    .base_class = &probe_base_class, .constructor_cb = probe_make, .destructor_cb = probe_unmake,
    .instance_size = sizeof(class_probe_t), .name = "probe",
};

static void a_class_made_object_is_whole(void)
{
    lvmock_boot(480, 320);
    lv_obj_t *parent = lv_obj_create(lv_screen_active());
    s_class_n = 0;
    lv_obj_t *object = lv_obj_class_create_obj(&probe_class, parent);
    ok_eq(s_class_n, 0, "creating a class object runs no constructor yet");
    lv_obj_class_init_obj(object);
    ok(s_class_n == 2 && s_class_log[0] == 1 && s_class_log[1] == 2, "the base class's constructor runs before the class's");
    ok_eq(((class_probe_t *) object)->own, 7, "the class's own field is writable past the lv_obj_t");
    ok(lv_obj_get_class(object) == &probe_class, "the object reports its class");
    ok(lv_obj_check_type(object, &probe_class) && lv_obj_check_type(object, &probe_base_class) && lv_obj_check_type(object, &lv_obj_class),
       "it is of its class, its base and the root class");
    ok(!lv_obj_check_type(object, &lv_arc_class), "it is not an arc");
    ok(lv_obj_get_parent(object) == parent && lv_obj_get_child_count(parent) == 1, "it hangs under its parent");
    lv_obj_delete(parent);
    ok(s_class_n == 3 && s_class_log[2] == 3, "deleting it runs the class's destructor");
}

/* The shipped button: lumilang.c builds it from its own class (lumilang_button.inc), not the mock's button widget. */
static void a_button_is_the_shipped_class(void)
{
    lvmock_boot(480, 320);
    lv_obj_t *probe = lv_obj_create(lv_screen_active());
    lumilang_report_t report = { 0 };
    ok_eq(lumilang_load_into(probe, "{\"lumilang\":1,\"root\":{\"type\":\"button\",\"text\":\"go\"}}", NULL, &report), ESP_OK,
          "a button document renders");
    lv_obj_t *button = lv_obj_get_child(probe, 0);
    const lv_obj_class_t *cls = button ? lv_obj_get_class(button) : NULL;
    ok(cls && cls->name && !strcmp(cls->name, "button"), "the object is a button");
    ok(cls && cls->base_class == &lv_obj_class && cls->constructor_cb && cls->event_cb && cls->group_def == LV_OBJ_CLASS_GROUP_DEF_TRUE,
       "of LumiLang's own class: an lv_obj with a constructor, an event handler and a group");
    ok(cls && cls->width_def == LV_SIZE_CONTENT && cls->height_def == LV_SIZE_CONTENT, "which hugs its content");
    ok_eq(lv_obj_get_child_count(button), 1, "and holds its label");
}

/* The shipped toggle: its own class and instance record (travel field after the lv_obj_t), not the mock's switch. */
static void a_toggle_is_the_shipped_class(void)
{
    lvmock_boot(480, 320);
    lv_obj_t *probe = lv_obj_create(lv_screen_active());
    lumilang_report_t report = { 0 };
    ok_eq(lumilang_load_into(probe, "{\"lumilang\":1,\"root\":{\"type\":\"toggle\"}}", NULL, &report), ESP_OK, "a toggle document renders");
    lv_obj_t *toggle = lv_obj_get_child(probe, 0);
    const lv_obj_class_t *cls = toggle ? lv_obj_get_class(toggle) : NULL;
    ok(cls && cls->name && !strcmp(cls->name, "toggle"), "the object is a toggle");
    ok(cls && cls->base_class == &lv_obj_class && cls->constructor_cb && cls->destructor_cb && cls->event_cb && cls->instance_size > sizeof(lv_obj_t),
       "of LumiLang's own class: constructor, destructor, event handler and a record longer than an lv_obj_t");
    ok(!lv_obj_check_type(toggle, &lv_switch_class), "and not the mock's switch");
}

/* The shipped bar: its own class, and a value the document sets reads back through the record that follows the lv_obj_t. */
static void a_bar_is_the_shipped_class(void)
{
    lvmock_boot(480, 320);
    lv_obj_t *probe = lv_obj_create(lv_screen_active());
    lumilang_report_t report = { 0 };
    ok_eq(lumilang_load_into(probe, "{\"lumilang\":1,\"root\":{\"type\":\"bar\",\"min\":0,\"max\":50,\"value\":20}}", NULL, &report), ESP_OK,
          "a bar document renders");
    lv_obj_t *bar = lv_obj_get_child(probe, 0);
    const lv_obj_class_t *cls = bar ? lv_obj_get_class(bar) : NULL;
    ok(cls && cls->name && !strcmp(cls->name, "bar") && cls != &lv_bar_class, "the object is LumiLang's bar, not the mock's");
    ok(cls && cls->base_class == &lv_obj_class && cls->constructor_cb && cls->event_cb && cls->instance_size > sizeof(lv_obj_t),
       "an lv_obj with a constructor, an event handler and a record of its own");
    ok_eq(lv_bar_get_value(bar), 20, "and holds the document's value");
}

/* The shipped arc: its own class and record, editable as the keys need, not the mock's arc. */
static void an_arc_is_the_shipped_class(void)
{
    lvmock_boot(480, 320);
    lv_obj_t *probe = lv_obj_create(lv_screen_active());
    lumilang_report_t report = { 0 };
    ok_eq(lumilang_load_into(probe, "{\"lumilang\":1,\"root\":{\"type\":\"arc\",\"min\":0,\"max\":100,\"value\":30}}", NULL, &report), ESP_OK,
          "an arc document renders");
    lv_obj_t *arc = lv_obj_get_child(probe, 0);
    const lv_obj_class_t *cls = arc ? lv_obj_get_class(arc) : NULL;
    ok(cls && cls->name && !strcmp(cls->name, "arc") && cls != &lv_arc_class, "the object is LumiLang's arc, not the mock's");
    ok(cls && cls->base_class == &lv_obj_class && cls->constructor_cb && cls->destructor_cb && cls->event_cb && cls->instance_size > sizeof(lv_obj_t),
       "an lv_obj with a constructor, a destructor, an event handler and a record of its own");
    ok(arc && lv_obj_is_editable(arc), "which a key edits");
}

/* The shipped scale: its own class, and the numbers it writes at each tick, which the mock could not answer before. */
static void a_scale_is_the_shipped_class(void)
{
    lvmock_boot(480, 320);
    lv_obj_t *probe = lv_obj_create(lv_screen_active());
    lumilang_report_t report = { 0 };
    ok_eq(lumilang_load_into(probe, "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"width\":\"fill\",\"height\":\"fill\",\"children\":["
                                  "{\"type\":\"scale\",\"id\":\"s\",\"height\":200,\"scale-mode\":\"vertical-left\",\"min\":0,\"max\":100,"
                                  "\"scale-ticks\":5,\"scale-major-every\":2}]}}", NULL, &report), ESP_OK, "a scale document renders");
    lv_obj_t *scale = lv_obj_get_child(lv_obj_get_child(probe, 0), 0);
    const lv_obj_class_t *cls = scale ? lv_obj_get_class(scale) : NULL;
    ok(cls && cls->name && !strcmp(cls->name, "scale"), "the object is a scale");
    char text[16];
    ok(lumilang_scale_text_debug(scale, 0, text, sizeof text) && !strcmp(text, "0"), "its first tick reads 0");
    ok(lumilang_scale_text_debug(scale, 2, text, sizeof text) && !strcmp(text, "50"), "its middle tick reads 50");
    ok(lumilang_scale_text_debug(scale, 4, text, sizeof text) && !strcmp(text, "100"), "and its last 100");
    ok(!lumilang_scale_text_debug(scale, 5, text, sizeof text), "a tick past the last has no number");
}

static void the_drag_threshold_is_millimetres(void)
{
    lumilang_report_t rep;
    const char *scroller = root("{\"type\":\"col\",\"scroll\":\"y\",\"id\":\"list\","
                                "\"children\":[{\"type\":\"label\",\"text\":\"row\"}]}");
    struct { int dpi; int px; } tbl[] = {
        { 133, 11 },   /* the widest panel: 800x480 */
        { 150, 12 },   /* the stated default */
        { 167, 14 },   /* the bench, and the board this project owns */
        { 188, 15 },   /* the 1.28" round panel */
        { 461, 37 },   /* the 1.43" round panel, the densest here */
    };
    for (unsigned i = 0; i < sizeof(tbl) / sizeof(tbl[0]); i++) {
        world(480, 320, tbl[i].dpi, "rect");
        lvmock_add_pointer(false);
        lvmock_free_measured();
        ok_eq(lumilang_load_into(probe, scroller, NULL, &rep), ESP_OK, "the scroller rendered");
        ok_eq(lvmock_scroll_limit(0), tbl[i].px, "2 mm, in this panel's pixels");
    }

    /* A panel whose touch controller never came up has no pointer to tell,
     * and the renderer walks an empty list rather than assuming one. */
    world(480, 320, 167, "rect");
    lvmock_free_measured();
    ok_eq(lumilang_load_into(probe, scroller, NULL, &rep), ESP_OK,
          "a document with a scroller renders on a panel with no pointer at all");

    /* lumilang_touch_down() is how the rest of the panel asks whether a finger is
     * on the glass, and it is a question about the devices, not the tree. */
    world(480, 320, 167, "rect");
    ok(!lumilang_touch_down(), "no pointer, no finger");
    lvmock_add_pointer(false);
    ok(!lumilang_touch_down(), "a pointer that is not pressed is not a finger");
    lvmock_add_pointer(true);
    ok(lumilang_touch_down(), "and one that is, is");
}

/* ================================================================ classes == */

/* resolve_classes(): which size classes a panel is in. Every geometry below is
 * a board in the fleet or a boundary between two of them, and the expected
 * string is the one lumilang_report_t.classes carries into the tree dump. */
static void the_classes_a_panel_resolves(void)
{
    lumilang_report_t rep;
    const char *doc = root("{\"type\":\"box\"}");
    struct { int32_t w, h; int dpi; const char *shape, *want; } tbl[] = {
        /* The bench, and the board this project owns. */
        { 480, 320, 150, "rect",  "regular,landscape" },
        { 320, 240, 167, "rect",  "compact,landscape" },
        /* Round panels. `round` is not a function of the resolution, which is
         * why a 466x466 panel used to come out as regular,landscape. */
        { 466, 466, 461, "round", "round,compact,landscape" },
        { 240, 240, 188, "round", "round,compact,landscape" },
        /* The widest panel in lumilang/TOUCH.md section 13. */
        { 800, 480, 133, "rect",  "regular,wide,landscape" },
        /* The same glass stood up. */
        { 320, 480, 150, "rect",  "regular,portrait" },
        /* 42 mm is the compact boundary, and at 150 dpi it lands between 248
         * and 249 device pixels: 248 px is 41.99 mm and 249 px is 42.16. */
        { 480, 248, 150, "rect",  "compact,landscape" },
        { 480, 249, 150, "rect",  "regular,landscape" },
    };
    for (unsigned i = 0; i < sizeof(tbl) / sizeof(tbl[0]); i++) {
        world(tbl[i].w, tbl[i].h, tbl[i].dpi, tbl[i].shape);
        lvmock_free_measured();
        ok_eq(lumilang_load_into(probe, doc, NULL, &rep), ESP_OK, "the probe rendered");
        ok_str(rep.classes, tbl[i].want, tbl[i].want);
        /* The announce's, before and without a render: the same rule. @req DEV-25 */
        char announced[64];
        ok(lumilang_display_classes(announced, sizeof(announced)), "the display's classes are known");
        ok_str(announced, tbl[i].want, "the announce says what a render resolves");
    }

    /* A panel that was told no density is graded against 150 dpi, and that
     * default costs the two boards here nothing: both land on the same side of
     * the boundary as their measured density does. */
    world(320, 240, 150, "rect");
    lvmock_free_measured();
    lumilang_load_into(probe, doc, NULL, &rep);
    ok_str(rep.classes, "compact,landscape", "the 150 dpi default puts the small board where 167 does");
}

/* ================================================================ cascade == */

/* P(): a node's effective property is the last ACTIVE size-class patch that
 * defines it, otherwise the node's own value. "Last" is by CLASS_ORDER -
 * round, compact, regular, wide, portrait, landscape - not by the order the
 * document wrote them in.
 *
 * Read through `type`, because `type` decides which widget is created, so the answer
 * is an object that exists rather than a value nobody can see. The table is
 * the extension point: when the style-classes work adds levels to this cascade
 * (a class's `when` patch, then a class's own property - see
 * ~/research/lumilang-style-classes.md section 6.2), a new level is new rows here
 * and a `classes` column, not a new test. */
static void the_cascade_a_node_resolves(void)
{
    /* 800x480 at 133 dpi is regular + wide + landscape: three active classes,
     * two of which a document may patch on in a defined order. */
    world(800, 480, 133, "rect");

    ok_str(built_class(root("{\"type\":\"label\"}")), "lumilang_text",
           "with no when block, the node's own value stands");
    ok_str(built_class(root("{\"type\":\"label\",\"when\":{\"regular\":{\"type\":\"button\"}}}")),
           "button", "an active class's patch wins over the node's own value");
    ok_str(built_class(root("{\"type\":\"label\",\"when\":{\"compact\":{\"type\":\"button\"}}}")),
           "lumilang_text", "an inactive class's patch is not read");
    ok_str(built_class(root("{\"type\":\"label\",\"when\":{\"regular\":{\"type\":\"button\"},"
                            "\"wide\":{\"type\":\"slider\"}}}")),
           "slider", "of two active classes, the later one in the ladder wins");
    ok_str(built_class(root("{\"type\":\"label\",\"when\":{\"wide\":{\"type\":\"slider\"},"
                            "\"landscape\":{\"type\":\"bar\"}}}")),
           "bar", "and landscape is later than wide, whatever order they are written in");
    ok_str(built_class(root("{\"type\":\"label\",\"when\":{\"landscape\":{\"type\":\"bar\"},"
                            "\"wide\":{\"type\":\"slider\"}}}")),
           "bar", "written the other way round, the same class still wins");
    ok_str(built_class(root("{\"type\":\"label\",\"when\":{\"wide\":{\"width\":\"fill\"}}}")),
           "lumilang_text", "a patch that says nothing about this key falls through to the node");

    /* `round` is first in the ladder, so a round panel's own patch is the one
     * every other active class overrides - which is the right way round: the
     * shape is the coarsest statement about a panel and the geometry is the
     * finer one. */
    world(466, 466, 461, "round");
    ok_str(built_class(root("{\"type\":\"label\",\"when\":{\"round\":{\"type\":\"arc\"}}}")),
           "arc", "a round panel reads the round patch");
    ok_str(built_class(root("{\"type\":\"label\",\"when\":{\"round\":{\"type\":\"arc\"},"
                            "\"compact\":{\"type\":\"bar\"}}}")),
           "bar", "and compact, being later in the ladder, overrides it");
    world(480, 320, 150, "rect");
    ok_str(built_class(root("{\"type\":\"label\",\"when\":{\"round\":{\"type\":\"arc\"}}}")),
           "lumilang_text", "a rectangular panel does not");
}

/* The one place the two halves of CAP-1 do not agree, recorded rather than
 * endorsed.
 *
 * cost_walk() reads a node's type with lumiv_get() - the document's
 * own `type` - while build() reads it through P(). So a `when` patch that
 * promotes a node to a dearer widget is built at the dearer cost and charged
 * at the cheaper one. Nothing states that, and the direction is the unsafe one
 * - under-charging is what CAP-1's note calls the failure this arithmetic
 * exists to prevent. This test asserts what the code does today so that a
 * change to it is a decision somebody takes, and it is written up as an open
 * question for the orchestrator in ~/research/lumilang-algorithm-test-suite.md.
 *
 * `columns` used to sit on the same seam and no longer does. UI-19 made `columns` a
 * key a class may carry, so a charge that read the node's own `columns` alone
 * would count a four-column grid's cells as nothing the moment a document
 * moved `columns` into a class - the unsafe direction again. lumilang.c's
 * states_cols()/cost_cols() answer the question over the whole declaration
 * instead: the node's key, any of its `when` patches, and any class it names,
 * whatever size class the panel resolves to. The ceiling is still the
 * document's and still does not move with the geometry; there is just more of
 * the document in it. The two assertions below are that rule, and the first
 * of them is the one that used to read "a when-introduced grid is charged no
 * cells" - closing what lumilang.c's own header calls a quiet under-charge that
 * predates classes. @req CAP-1 @req UI-19 */
static void the_charge_is_read_off_the_document(void)
{
    world(800, 480, 133, "rect");   /* regular, wide, landscape */

    const char *promoted = root("{\"type\":\"spacer\",\"when\":{\"wide\":{\"type\":\"slider\"}}}");
    ok_str(built_class(promoted), "slider", "a when patch promotes a spacer to a slider");
    ok_eq((long) need_of(promoted) - LUMILANG_SCREEN_BYTES, 384,
          "but it is still charged a spacer's 384 bytes, not a slider's 896");

    const char *gridded = root(
        "{\"type\":\"row\",\"when\":{\"wide\":{\"columns\":2}},"
        "\"children\":[{\"type\":\"label\"},{\"type\":\"label\"}]}");
    ok_eq((long) need_of(gridded) - LUMILANG_SCREEN_BYTES, 416 + 2 * 512 + 2 * 64,
          "a grid a `when` patch introduces is charged its cells");

    /* And so is one a class carries, which is the case UI-19 created. The
     * `when` here is `compact`, which this 800x480 panel is NOT in, so the
     * cells are charged for a grid this run will not even lay out - which is
     * the point: the charge is the document's, not this panel's. */
    snprintf(docbuf, sizeof(docbuf),
             "{\"lumilang\":1,\"classes\":{\"grid2\":{\"when\":{\"compact\":{\"columns\":2}}}},"
             "\"root\":{\"type\":\"row\",\"class\":\"grid2\","
             "\"children\":[{\"type\":\"label\"},{\"type\":\"label\"}]}}");
    ok_eq((long) need_of(docbuf) - LUMILANG_SCREEN_BYTES, 416 + 2 * 512 + 2 * 64,
          "and so is one reached only through a class the node names");

    /* `wrap` is the other key UI-15 reads off the document to decide whether a
     * virtualised list keeps its `max` charge, and UI-19 made it class-carried
     * too. A wrapping list is charged `max` rather than the realised window,
     * so a `wrap` the charge could not see would price 40 items as 12. */
    snprintf(docbuf, sizeof(docbuf),
             "{\"lumilang\":1,\"classes\":{\"wrapping\":{\"wrap\":true}},"
             "\"root\":{\"type\":\"row\",\"class\":\"wrapping\","
             "\"each\":{\"$\":\"xs\",\"limit\":40},"
             "\"children\":[{\"type\":\"label\"}]}}");
    long wrapped = (long) need_of(docbuf) - LUMILANG_SCREEN_BYTES;
    snprintf(docbuf, sizeof(docbuf),
             "{\"lumilang\":1,\"classes\":{\"wrapping\":{\"wrap\":true}},"
             "\"root\":{\"type\":\"row\","
             "\"each\":{\"$\":\"xs\",\"limit\":40},"
             "\"children\":[{\"type\":\"label\"}]}}");
    long unwrapped = (long) need_of(docbuf) - LUMILANG_SCREEN_BYTES;
    ok(wrapped > unwrapped,
       "a `wrap` a class carries takes the list off the virtualised charge, "
       "the way one written on the node does");
}

/* ============================================================ UI-19 cascade == */

/* The width the root node came out, after a render into `probe`. Pixels, so
 * that what is asserted is the value the cascade chose and not what a
 * percentage resolved to. */
static int32_t built_w(const char *doc)
{
    lumilang_report_t rep;
    lvmock_free_measured();
    if (lumilang_load_into(probe, doc, NULL, &rep) != ESP_OK) return -1;
    return lv_obj_get_width(lv_obj_get_child(probe, 0));
}

static int32_t built_height(const char *doc)
{
    lumilang_report_t report;
    lvmock_free_measured();
    if (lumilang_load_into(probe, doc, NULL, &report) != ESP_OK) return -1;
    return lv_obj_get_height(lv_obj_get_child(probe, 0));
}

/* A kind with no content to hug (toggle, line, polygon, image) takes its own size on a side the document leaves
 * unstated, and only on that side. @req UI-50 */
static void a_side_left_unstated_takes_its_kinds_default(void)
{
    world(480, 320, 150, "rect");
    const struct { const char *type; int width, height; } kinds[] = {
        { "toggle", 52, 28 }, { "line", 24, 24 }, { "polygon", 24, 24 }, { "image", 48, 48 },
    };
    for (unsigned kind = 0; kind < sizeof kinds / sizeof kinds[0]; kind++) {
        char both[96], wide[96], tall[96], label[96];
        snprintf(both, sizeof both, "{\"lumilang\":1,\"root\":{\"type\":\"%s\"}}", kinds[kind].type);
        snprintf(wide, sizeof wide, "{\"lumilang\":1,\"root\":{\"type\":\"%s\",\"width\":90}}", kinds[kind].type);
        snprintf(tall, sizeof tall, "{\"lumilang\":1,\"root\":{\"type\":\"%s\",\"height\":70}}", kinds[kind].type);
        snprintf(label, sizeof label, "a %s with no size is %d by %d", kinds[kind].type, kinds[kind].width, kinds[kind].height);
        ok(built_w(both) == kinds[kind].width && built_height(both) == kinds[kind].height, label);
        snprintf(label, sizeof label, "a %s with a width keeps it and takes the default height", kinds[kind].type);
        ok(built_w(wide) == 90 && built_height(wide) == kinds[kind].height, label);
        snprintf(label, sizeof label, "a %s with a height keeps it and takes the default width", kinds[kind].type);
        ok(built_w(tall) == kinds[kind].width && built_height(tall) == 70, label);
    }
}

/* SPEC.md section 5's four levels, one assertion each and one for every
 * ordering rule between them. This is the whole of what UI-19 adds to the
 * format, and it is stated in the spec before it is implemented precisely so
 * that a renderer cannot quietly answer a different question. @req UI-19 */
static void the_cascade_a_class_takes_part_in(void)
{
    world(800, 480, 133, "rect");   /* regular, wide, landscape */

    ok_eq(built_w("{\"lumilang\":1,\"classes\":{\"k\":{\"width\":40}},"
                  "\"root\":{\"type\":\"box\",\"class\":\"k\"}}"), 40,
          "a class carries `w` and the node it names it on is that wide");

    ok_eq(built_w("{\"lumilang\":1,\"classes\":{\"k\":{\"width\":40}},"
                  "\"root\":{\"type\":\"box\",\"class\":\"k\",\"width\":20}}"), 20,
          "the node's own value beats every class it names");

    ok_eq(built_w("{\"lumilang\":1,\"classes\":{\"a\":{\"width\":40},\"b\":{\"width\":60}},"
                  "\"root\":{\"type\":\"box\",\"class\":[\"a\",\"b\"]}}"), 60,
          "of two classes, the later one in the `s` list wins");

    ok_eq(built_w("{\"lumilang\":1,"
                  "\"classes\":{\"a\":{\"when\":{\"wide\":{\"width\":40}}},"
                              "\"b\":{\"width\":60}},"
                  "\"root\":{\"type\":\"box\",\"class\":[\"a\",\"b\"]}}"), 60,
          "and it still wins against an earlier class's active breakpoint - a "
          "`when` refines the declaration it sits in, not the ones beside it");

    ok_eq(built_w("{\"lumilang\":1,"
                  "\"classes\":{\"k\":{\"width\":40,\"when\":{\"wide\":{\"width\":70}}}},"
                  "\"root\":{\"type\":\"box\",\"class\":\"k\"}}"), 70,
          "inside one class, an active size class's patch beats its own value");

    ok_eq(built_w("{\"lumilang\":1,"
                  "\"classes\":{\"k\":{\"width\":40,\"when\":{\"compact\":{\"width\":70}}}},"
                  "\"root\":{\"type\":\"box\",\"class\":\"k\"}}"), 40,
          "and an inactive one is not read, exactly as on a node");

    ok_eq(built_w("{\"lumilang\":1,\"classes\":{\"k\":{\"width\":40}},"
                  "\"root\":{\"type\":\"box\",\"class\":\"k\","
                  "\"when\":{\"wide\":{\"width\":90}}}}"), 90,
          "the node's own `when` patch beats the class outright");

    /* `type` is not a class key and must stay unreadable through one: the widget
     * budget counts a document's structure without resolving any class, so a
     * class that could change `type` would make a document's cost unknowable
     * from the document. The schema refuses this; the renderer has to as
     * well, because lumilangcheck is not on the wire. */
    ok_str(built_class("{\"lumilang\":1,\"classes\":{\"k\":{\"type\":\"slider\"}},"
                       "\"root\":{\"type\":\"box\",\"class\":\"k\"}}"),
           "obj", "a class cannot change what a node IS");
}

/* SPEC section 10: a document is told what the device dropped. `classes` was
 * the one place nothing was - eight keys were read and anything else fell off
 * the end silently, which is exactly what a document hoisting `width` into a class
 * would meet on a renderer too old to read it. @req UI-19 */
static void an_unread_style_key_is_counted(void)
{
    world(800, 480, 133, "rect");
    lumilang_report_t rep;

    lvmock_free_measured();
    ok_eq(lumilang_load_into(probe,
              "{\"lumilang\":1,\"classes\":{\"k\":{\"background-color\":\"surface-1\",\"width\":40}},"
              "\"root\":{\"type\":\"box\",\"class\":\"k\"}}", NULL, &rep), ESP_OK,
          "a class of paint and layout renders");
    ok_eq(rep.ignored_props, 0, "and nothing in it is reported unread");

    lvmock_free_measured();
    ok_eq(lumilang_load_into(probe,
              "{\"lumilang\":1,\"classes\":{\"k\":{\"background-color\":\"surface-1\",\"glow\":3}},"
              "\"root\":{\"type\":\"box\",\"class\":\"k\"}}", NULL, &rep), ESP_OK,
          "a class with a key this renderer does not read still renders");
    ok_eq(rep.ignored_props, 1, "and the key is counted");

    /* Once per map, not once per reference: a class forty nodes name says the
     * same wrong thing once. */
    lvmock_free_measured();
    ok_eq(lumilang_load_into(probe,
              "{\"lumilang\":1,\"classes\":{\"k\":{\"glow\":3}},"
              "\"root\":{\"type\":\"col\",\"children\":["
              "{\"type\":\"box\",\"class\":\"k\"},{\"type\":\"box\",\"class\":\"k\"},"
              "{\"type\":\"box\",\"class\":\"k\"}]}}", NULL, &rep), ESP_OK,
          "three nodes naming the same unreadable class render");
    ok_eq(rep.ignored_props, 1, "and it is counted once, not three times");

    /* Inside a class's own `when` as well, which is the half a checker that
     * only walked the top level would miss. */
    lvmock_free_measured();
    ok_eq(lumilang_load_into(probe,
              "{\"lumilang\":1,\"classes\":{\"k\":{\"when\":{\"wide\":{\"glow\":3}}}},"
              "\"root\":{\"type\":\"box\",\"class\":\"k\"}}", NULL, &rep), ESP_OK,
          "a class whose breakpoint says something unreadable renders");
    ok_eq(rep.ignored_props, 1, "and that is counted too");

    /* A `_` member is a note, not a key: unread at every depth, and never counted. @req FMT-6 */
    lvmock_free_measured();
    esp_err_t noted = lumilang_load_into(probe,
              "{\"_doc\":\"x\",\"lumilang\":1,\"classes\":{\"_doc\":\"x\",\"k\":{\"_doc\":\"x\",\"background-color\":\"surface-1\","
              "\"when\":{\"_doc\":\"x\",\"wide\":{\"_doc\":\"x\",\"width\":40}}}},"
              "\"root\":{\"_doc\":{\"why\":[1,{\"glow\":3}]},\"type\":\"box\",\"class\":\"k\",\"style\":{\"_doc\":\"x\",\"width\":50},"
              "\"width\":{\"$\":\"v\",\"_doc\":\"x\"},\"children\":[{\"_doc\":\"x\",\"type\":\"label\",\"text\":\"t\"}]}}",
              "{\"v\":60,\"_doc\":\"x\"}", &rep);
    ok_eq(noted, ESP_OK, "a note in every object renders");
    ok_eq(rep.ignored_props + rep.unknown_types, 0, "and none is reported, as a key or as a type");
    ok_eq(rep.nodes, 2, "nor is it a node");
}

/* ================================================================ issue 65 == */

/* A percentage where a LENGTH belongs is refused, named, and counted.
 *
 * This is issue #65's whole shape, and it is worth stating what used to
 * happen because the number is what makes it a bug rather than a nuisance:
 * `size_of()` returned an LVGL *coordinate*, `lv_pct(50)` is
 * `50 | (1 << LV_COORD_TYPE_SHIFT)`, LV_COORD_TYPE_SHIFT is 29, and LVGL
 * decodes those bits for width and height and NOT for padding. So
 * `{"padding": "50%"}` was a **536,870,962-pixel** inset: the content box was
 * nowhere, every laid-out number was internally consistent, and uicheck could
 * not see it.
 *
 * The schema has always refused it - `padding` is `$defs/length`, an integer or
 * `"Nmm"`, no `%` - so a document that went through `lumilangcheck` never
 * carried one. What was missing is the renderer's own refusal, for a document
 * that did not: a plugin composing one at runtime, or an OTA push.
 *
 * Two mechanisms close it and this exercises both. The parser will not
 * classify `"50%"` as a percentage under a key whose schema class does not
 * admit one, so it arrives as free text; and `length_of()` admits only what a
 * length may be and says which node and which property it refused.
 *
 * The `width` case is here for the other direction. Making the renderer stricter
 * is only correct if the domain that DOES take a percentage still does.
 * @req UI-7 */
static void a_percentage_where_a_length_belongs(void)
{
    world(800, 480, 133, "rect");
    lumilang_report_t rep;

    lvmock_free_measured();
    ok_eq(lumilang_load_into(probe,
              "{\"lumilang\":1,\"root\":{\"type\":\"box\",\"padding\":\"50%\"}}", NULL, &rep),
          ESP_OK, "a document with a percentage pad still renders");
    ok_eq(rep.ignored_props, 1, "and the pad is counted as ignored");
    ok_eq(lv_obj_get_style_pad_right(lv_obj_get_child(probe, 0), LV_PART_MAIN), 0,
          "and the inset is 0, not 536,870,962");

    lvmock_free_measured();
    ok_eq(lumilang_load_into(probe,
              "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"gap\":\"50%\"}}", NULL, &rep),
          ESP_OK, "the same for a percentage gap");
    ok_eq(rep.ignored_props, 1, "which is counted");
    ok_eq(lv_obj_get_style_pad_row(lv_obj_get_child(probe, 0), LV_PART_MAIN), 0,
          "and leaves no half-billion-pixel row gap");

    /* margin: a side beats `margin`, only a flow keeps it, and a growing child's main axis refuses it. */
    lvmock_free_measured();
    ok_eq(lumilang_load_into(probe,
              "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":[{\"type\":\"box\",\"margin\":3,\"margin-top\":7}]}}", NULL, &rep),
          ESP_OK, "a child's margin renders");
    ok_eq(lv_obj_get_style_margin_top(lv_obj_get_child(lv_obj_get_child(probe, 0), 0), LV_PART_MAIN), 7, "its own side beats margin");
    ok_eq(lv_obj_get_style_margin_left(lv_obj_get_child(lv_obj_get_child(probe, 0), 0), LV_PART_MAIN), 3, "and margin fills the rest");
    ok_eq(rep.ignored_props, 0, "and nothing is ignored");

    lvmock_free_measured();
    ok_eq(lumilang_load_into(probe,
              "{\"lumilang\":1,\"root\":{\"type\":\"box\",\"children\":[{\"type\":\"box\",\"margin\":5}]}}", NULL, &rep),
          ESP_OK, "a margin in a box renders");
    ok_eq(rep.ignored_props, 1, "and is counted as ignored");
    ok_eq(lv_obj_get_style_margin_left(lv_obj_get_child(lv_obj_get_child(probe, 0), 0), LV_PART_MAIN), 0, "and sets nothing");

    lvmock_free_measured();
    ok_eq(lumilang_load_into(probe,
              "{\"lumilang\":1,\"root\":{\"type\":\"row\",\"children\":[{\"type\":\"box\",\"grow\":1,\"margin-left\":5,\"margin-top\":4}]}}", NULL, &rep),
          ESP_OK, "a growing child's margin renders");
    ok_eq(rep.ignored_props, 1, "and its main axis is counted as ignored");
    ok_eq(lv_obj_get_style_margin_left(lv_obj_get_child(lv_obj_get_child(probe, 0), 0), LV_PART_MAIN), 0, "that side is dropped");
    ok_eq(lv_obj_get_style_margin_top(lv_obj_get_child(lv_obj_get_child(probe, 0), 0), LV_PART_MAIN), 4, "the cross axis stays");

    /* The three style lengths, which had the same two return domains. */
    lvmock_free_measured();
    ok_eq(lumilang_load_into(probe,
              "{\"lumilang\":1,\"classes\":{\"k\":{\"border-width\":\"50%\"}},"
              "\"root\":{\"type\":\"box\",\"class\":\"k\"}}", NULL, &rep),
          ESP_OK, "a style with a percentage border width renders");
    ok_eq(rep.ignored_props, 1, "and it is counted");
    ok_eq(lv_obj_get_style_border_width(lv_obj_get_child(probe, 0), LV_PART_MAIN), 0,
          "and the border is 0");

    /* Millimetres are what a length may be besides pixels, and they still
     * work: 7 mm at 133 dpi is 36.65 px, which rounds up to 37 (TOUCH.md
     * rule 1's table). A refusal that also refused the legal unit would pass
     * the three checks above and be useless. */
    lvmock_free_measured();
    ok_eq(lumilang_load_into(probe,
              "{\"lumilang\":1,\"root\":{\"type\":\"box\",\"padding\":\"7mm\"}}", NULL, &rep),
          ESP_OK, "a millimetre pad renders");
    ok_eq(rep.ignored_props, 0, "and is not counted as ignored");
    ok_eq(lv_obj_get_style_pad_right(lv_obj_get_child(probe, 0), LV_PART_MAIN), 37,
          "and is 37 px at 133 dpi");

    /* And a bare number is still device pixels, which is what every document
     * in the tree writes. */
    lvmock_free_measured();
    ok_eq(lumilang_load_into(probe,
              "{\"lumilang\":1,\"root\":{\"type\":\"box\",\"padding\":8}}", NULL, &rep),
          ESP_OK, "a plain number pad renders");
    ok_eq(rep.ignored_props, 0, "and is not counted");
    ok_eq(lv_obj_get_style_pad_right(lv_obj_get_child(probe, 0), LV_PART_MAIN), 8,
          "and is 8 px");
}

/* ================================================================== DEV-9 == */

static const char *DOC_A =
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\":\"label\",\"text\":\"alpha\"},{\"type\":\"label\",\"text\":\"beta\"},"
    "{\"type\":\"button\",\"text\":\"go\"}]}}";
static const char *DOC_B =
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\":\"label\",\"text\":\"gamma\"},{\"type\":\"label\",\"text\":\"delta\"}]}}";

static char trace_line[32];

static const char *del(int serial)
{
    snprintf(trace_line, sizeof(trace_line), "delete #%d", serial);
    return trace_line;
}

/* The first render of a run replaces a screen lumilang.c did not build - LVGL's
 * default at boot. It cannot put that screen back if the replacement is
 * refused, so it builds beside it and deletes it only once the new one has
 * loaded. main.c's boot-time DEV-9 check reads the screen's identity across a
 * render, and this ordering is what preserves it. */
static void the_first_render_builds_beside_what_it_replaces(void)
{
    world(480, 320, 150, "rect");
    lvmock_free_measured();
    int boot_scr = lvmock_serial(lv_screen_active());

    lumilang_report_t rep;
    lvmock_trace_reset();
    ok_eq(lumilang_load(DOC_A, NULL, &rep), ESP_OK, "the first document renders");

    int deleted = lvmock_find(del(boot_scr), 0);
    /* The screen object itself is the first create of the render; the first
     * label is the first widget of the document. */
    int first_widget = lvmock_find_prefix("create lumilang_text", 0);
    int loaded = lvmock_find_prefix("load ", 0);
    ok(deleted >= 0, "the boot screen was deleted");
    ok(first_widget >= 0 && first_widget < deleted,
       "the replacement was built before the screen it replaces went");
    ok(loaded >= 0 && loaded < deleted,
       "and the new screen was loaded before the old one was deleted");
    if (!(first_widget >= 0 && loaded >= 0 && first_widget < deleted && loaded < deleted))
        lvmock_trace_dump();   /* which came first IS the question */
}

/* Every render after it replaces a screen lumilang.c did build, and still holds
 * the text it was built from. So it deletes that screen FIRST and builds the
 * replacement into a pool that no longer holds it. That is the change
 * ~/research/lumilang-render-double-tree-fix.md measured: a 38-node keypad
 * redrawing itself peaked at 51,096 bytes of pool against a finished screen of
 * 31,872, and 32,168 afterwards. */
static void a_redraw_deletes_first(void)
{
    lumilang_report_t rep;
    world(480, 320, 150, "rect");
    lvmock_free_measured();
    ok_eq(lumilang_load(DOC_A, NULL, &rep), ESP_OK, "the first document renders");

    int old_scr = lvmock_serial(lv_screen_active());
    size_t resident = lvmock_pool_used();
    lvmock_reset_peak();
    lvmock_trace_reset();

    ok_eq(lumilang_load(DOC_B, NULL, &rep), ESP_OK, "and the second replaces it");

    int deleted = lvmock_find(del(old_scr), 0);
    int first_widget = lvmock_find_prefix("create lumilang_text", 0);
    ok(deleted >= 0 && first_widget >= 0, "both the delete and the rebuild happened");
    ok(deleted < first_widget,
       "the outgoing tree went before the replacement was built");
    if (!(deleted >= 0 && first_widget > deleted)) lvmock_trace_dump();

    /* The consequence, which is the reason the ordering was changed: the pool
     * never holds two documents. The old tree was `resident` bytes; the peak
     * across the redraw stays within one screen object of it rather than
     * approaching twice it. */
    ok(lvmock_pool_peak() <= resident + 2 * lvmock_obj_bytes(),
       "so the peak across a redraw is one tree, not two");
}

/* DEV-9's guarantee on the retry path. The screen has been deleted, the
 * replacement is refused, and the previous document goes back up from the parsed
 * tree lumilang.c kept on the heap. What is on the glass is still the last
 * thing that worked - and the screen OBJECT is new, which is why the harness
 * reports `restored` separately from `rebuilt`. */
static void a_refused_redraw_puts_the_previous_document_back(void)
{
    lumilang_report_t rep;
    world(480, 320, 150, "rect");
    lvmock_free_measured();
    lumilang_load(DOC_A, NULL, &rep);

    int nodes_before = rep.nodes;
    int scr_before = lvmock_serial(lv_screen_active());
    int live_before = lvmock_subtree(lv_screen_active());
    char text_before[512];
    snprintf(text_before, sizeof(text_before), "%s", lvmock_all_text(lv_screen_active()));

    /* 300 sliders, charged the 269,728 bytes section 2.4 quotes above -
     * over the current 246-node ceiling (issue #498), so left alone this
     * would now be refused by parse_doc()'s node-count gate, which runs
     * before lv_screen_active() is ever replaced - the opposite of what this
     * test checks. lumilang_set_max_nodes() forces the same byte-budget
     * refusal path budget_check() gives after a new screen object already
     * exists, which is what "the screen object is new" below depends on. */
    lumilang_set_max_nodes(301);
    lvmock_trace_reset();
    ok_eq(lumilang_load(column_of(300, "{\"type\":\"slider\"}"), NULL, &rep), ESP_ERR_NO_MEM,
          "a document that fits no pool is refused");
    lumilang_set_max_nodes(0);

    ok_eq(lvmock_subtree(lv_screen_active()), live_before,
          "and the previous document is back up, widget for widget");
    ok_str(lvmock_all_text(lv_screen_active()), text_before,
           "with the same text on it");
    ok_eq(lumilang_last_report()->nodes, nodes_before,
          "and the report describes the screen that is actually up");
    ok(lvmock_serial(lv_screen_active()) != scr_before,
       "the screen object is new: DEV-9 is about the content, not the identity");

    /* The caller still gets the refusal for the document it sent. */
    lvmock_free_measured();
    ok_eq(lumilang_load(DOC_B, NULL, &rep), ESP_OK,
          "and the panel takes the next document that does fit");
}

/* A refused document asked for again with a new state - a clock's every second - is refused without
 * being built again, until the pool has more room than at the refusal. @req CAP-1 */
static void a_refused_document_is_not_rebuilt_every_state(void)
{
    lumilang_report_t report;
    const char *big = column_of(40, "{\"type\":\"slider\"}");   /* about 36 KB: past 20,000 B, inside the pool */
    world(480, 320, 150, "rect");
    lvmock_free_measured();
    lumilang_load(DOC_A, NULL, &report);
    lvmock_free_report(20000);
    ok_eq(lumilang_load(big, "{\"t\":1}", &report), ESP_ERR_NO_MEM, "a document past the pool is refused");
    lvmock_trace_reset();
    ok_eq(lumilang_load(big, "{\"t\":2}", &report), ESP_ERR_NO_MEM, "asked again with the next state");
    ok_eq(lvmock_created(), 0, "it is refused before anything is built");
    lvmock_free_report(20600);   /* the refused build's own screen gone again: a little more, not enough */
    lvmock_trace_reset();
    ok_eq(lumilang_load(big, "{\"t\":3}", &report), ESP_ERR_NO_MEM, "a few hundred bytes more free");
    ok_eq(lvmock_created(), 0, "is still not enough to try again");
    lvmock_free_measured();
    ok_eq(lumilang_load(big, "{\"t\":4}", &report), ESP_OK, "and built once the pool has room");
    lumilang_load(DOC_A, NULL, &report);
}

/* The floor under DEV-9, which no other tier has ever executed: the screen is
 * gone, the replacement was refused, and the previous document will not go
 * back up either. Two objects and a legible sentence, rather than a blank -
 * "a blank panel is indistinguishable from a dead device". */
static void a_refusal_that_cannot_be_undone_says_so(void)
{
    lumilang_report_t rep;
    world(480, 320, 150, "rect");
    lvmock_free_measured();
    lumilang_load(DOC_A, NULL, &rep);

    /* The pool reports empty from here on, so the replacement is refused and
     * so is the rebuild of the document that was up. */
    lvmock_free_report(0);
    ok_eq(lumilang_load(DOC_B, NULL, &rep), ESP_ERR_NO_MEM, "the replacement is refused");

    lv_obj_t *scr = lv_screen_active();
    ok_eq(lvmock_subtree(scr), 2, "what is on the glass is a screen and one label");
    const char *said = lvmock_all_text(scr);
    ok(said && strstr(said, "Screen refused: ESP_ERR_NO_MEM") != NULL,
       "which names the error the document was refused with");
    ok(said && strstr(said, "Previous screen not restored: ESP_ERR_NO_MEM") != NULL,
       "and the error the restore failed with");

    /* The held text no longer describes a screen that fits and the report no
     * longer describes the glass, so neither is used again: the next render of
     * the document that was up is a real render, not the skip. */
    lvmock_free_measured();
    lvmock_trace_reset();
    ok_eq(lumilang_load(DOC_A, NULL, &rep), ESP_OK, "and the panel recovers");
    ok(lvmock_find_prefix("create lumilang_text", 0) >= 0,
       "by building the document again rather than trusting a stale report");
}

/* Nothing changed, so nothing is built. The geometry and the density are part
 * of the comparison because they are not properties of the document. */
int32_t lumilang_trig_debug(bool *building);

/* @req UI-66 - a refused replacement leaves the screen's animation memory, and
 * no build open: the loop on the glass goes on from where it was. */
static void a_refused_redraw_keeps_the_animation(void)
{
    static const char *PULSE = "{\"lumilang\":1,\"id\":\"p\",\"root\":{\"type\":\"box\",\"width\":40,\"height\":40,"
        "\"while\":[{\"expr\":\"1\",\"opacity\":40,\"duration\":400,\"repeat\":-1}]}}";
    lumilang_report_t rep;
    bool building;
    world(480, 320, 150, "rect");
    lvmock_free_measured();
    lvmock_tick(100);
    ok_eq(lumilang_load(PULSE, NULL, &rep), ESP_OK, "a pulsing box");
    ok_eq(lumilang_trig_debug(&building), 100, "its loop counts from the tick it was built at");
    lvmock_tick(500);
    lumilang_set_max_nodes(301);
    ok_eq(lumilang_load(column_of(300, "{\"type\":\"slider\"}"), NULL, &rep), ESP_ERR_NO_MEM, "a replacement that fits no pool");
    lumilang_set_max_nodes(0);
    ok_eq(lumilang_trig_debug(&building), 100, "is refused, and the loop still counts from 100, not from the refusal");
    ok(!building, "and no build is left open");
    lvmock_tick(0);
    lumilang_load(DOC_A, NULL, &rep);   /* a document with no `while`: its memory goes, for the heap checks after */
}

static void an_unchanged_document_is_not_rebuilt(void)
{
    lumilang_report_t rep;
    world(480, 320, 150, "rect");
    lvmock_free_measured();
    lumilang_load(DOC_A, NULL, &rep);
    int nodes = rep.nodes;

    lvmock_trace_reset();
    ok_eq(lumilang_load(DOC_A, NULL, &rep), ESP_OK, "the same document again");
    ok_eq(lvmock_created(), 0, "builds nothing at all");
    ok_eq(rep.nodes, nodes, "and answers with the report of the screen that is up");

    /* The same document at a different density is a different screen. */
    lumilang_set_dpi(188);
    lvmock_trace_reset();
    ok_eq(lumilang_load(DOC_A, NULL, &rep), ESP_OK, "the same document at another density");
    ok(lvmock_created() > 0, "is built again, because the layout is not the same");
    lumilang_set_dpi(150);
}

/* @req UI-43 (#6) - a `vh`-only point (no `tick`, no named state) has no
 * trigger but its box's size; lv_obj_set_size() stands in for a real layout
 * pass (lvmock runs no flex/grid engine of its own). */
static void a_geometry_only_points_expr_moves_when_its_box_is_resized(void)
{
    lumilang_report_t rep;
    world(480, 320, 150, "rect");
    const char *doc =
        "{\"lumilang\":1,\"root\":{\"type\":\"box\",\"width\":100,\"height\":50,\"children\":["
        "{\"type\":\"line\",\"id\":\"ln\",\"width\":100,\"height\":50,"
        "\"points\":[[0,0],[0,{\"expr\":\"20vh\"}]]}]}}";
    ok_eq(lumilang_load(doc, NULL, &rep), ESP_OK, "a line with a vh-only point renders");

    lv_obj_t *box = lv_obj_get_child(lv_screen_active(), 0);
    lv_obj_t *line = lv_obj_get_child(box, 0);

    lvmock_fire_draw(line);
    ok_eq(lvmock_line_draws(), 1, "one segment drawn before the resize");
    int32_t y_before = lvmock_line_draw(0)->p2.y;
    ok_eq((long) y_before, 10, "20vh of a 50px-tall box is 10px");

    lv_obj_set_size(line, 100, 100);
    lvmock_fire_draw(line);
    ok_eq(lvmock_line_draws(), 1, "one segment drawn after the resize");
    int32_t y_after = lvmock_line_draw(0)->p2.y;
    ok_eq((long) y_after, 20, "20vh of the box's NEW 100px height is 20px - "
                             "the point re-evaluated off the new size alone, "
                             "no tick, no named state");
}

/* @req UI-50 - a shape is laid out once per size of its box: never at build,
 * once when first drawn, not again at that size however often it draws or
 * LVGL announces a size, and once more when the size changes. */
static void a_shape_is_laid_out_once_per_size(void)
{
    lumilang_report_t rep;
    world(480, 320, 150, "rect");
    const char *doc =
        "{\"lumilang\":1,\"root\":{\"type\":\"box\",\"width\":100,\"height\":100,\"children\":["
        "{\"type\":\"line\",\"id\":\"pg\",\"width\":100,\"height\":50,"
        "\"points\":[[0,0],[100,0],{\"radius\":50,\"angle\":90}],\"rotate\":0}]}}";
    uint32_t before = lumilang_layout_debug_count();
    ok_eq(lumilang_load(doc, NULL, &rep), ESP_OK, "a turned line renders");
    lv_obj_t *pg = lv_obj_get_child(lv_obj_get_child(lv_screen_active(), 0), 0);
    ok_eq((long) (lumilang_layout_debug_count() - before), 0, "the build lays nothing out");
    lvmock_fire_draw(pg);
    lvmock_fire_draw(pg);
    lvmock_fire_size_changed(pg);
    ok_eq((long) (lumilang_layout_debug_count() - before), 1, "two draws at one size lay it out once");
    ok(lvmock_line_draws() == 2 && lvmock_line_draw(1)->p2.y == 50,
       "against the box as laid out: 100% of 50px");
    lv_obj_set_size(pg, 100, 80);
    lvmock_fire_draw(pg);
    lvmock_fire_draw(pg);
    ok_eq((long) (lumilang_layout_debug_count() - before), 2, "a new size lays it out once more");
    ok(lvmock_line_draws() == 2 && lvmock_line_draw(1)->p2.y == 80,
       "and the polar point follows the new height");
}

/* ============================================= a state change is patched == */

/* lumilang.c patches a structure-stable state change into the widgets that are
 * already up rather than rebuilding the tree. That is DEV-3's business and
 * panel/test/test_lumilang_dev3.c is where it is asserted, by name, with the
 * fallbacks that make it safe.
 *
 * What belongs HERE is the pool consequence, which is CAP-1's: a render that
 * builds nothing must charge the pool nothing. The old path deleted a screen
 * and built a replacement, so a redraw moved the account even when the picture
 * barely changed; this one must leave both the resident figure and the
 * high-water mark exactly where it found them. @req CAP-1 */
static const char *DOC_S =
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\":\"label\",\"id\":\"t\",\"text\":{\"$\":\"time\"}},"
    "{\"type\":\"bar\",\"id\":\"b\",\"width\":\"fill\",\"height\":8,"
      "\"value\":{\"$\":\"pct\",\"min\":0,\"max\":100}}]}}";

static void a_patched_render_charges_the_pool_nothing(void)
{
    lumilang_report_t rep;
    world(480, 320, 150, "rect");
    lvmock_free_measured();
    ok_eq(lumilang_load(DOC_S, "{\"time\":\"10:20:30\",\"pct\":40}", &rep),
          ESP_OK, "a document with two bound properties renders");

    size_t resident = lvmock_pool_used();
    lvmock_reset_peak();
    ok_eq(lumilang_load(DOC_S, "{\"time\":\"10:20:31\",\"pct\":41}", &rep),
          ESP_OK, "and the same document with a moved state renders again");

    ok_eq((long) lvmock_pool_used(), (long) resident,
          "leaving the pool holding exactly what it held before");
    ok_eq((long) lvmock_pool_peak(), (long) resident,
          "and never peaking above it - no screen was made to peak with");
}

/* ============================================== one refresh per object ===== */

/* lumilang.c suppresses LVGL's per-write style refresh for the duration of a
 * build and pays one refresh per object at the end - the same idiom
 * lv_obj_class_init_obj() uses per constructor, moved out one level
 * (~/research/lumilang-style-batch.md). Two claims a widget tree cannot carry,
 * and this is the only tier that can assert either cheaply.
 *
 * The switch is one global bool in real LVGL, so leaving it off does not
 * break this render; it breaks the NEXT thing in the process that writes a
 * style - a plugin, the nav bar, LVGL's own theme. That is a fault with no
 * failing render anywhere near it, which is exactly the kind this file
 * exists to catch. */
/* The retained set goes when the screen does.
 *
 * lumilang_load() owns the swap from one document to the next, but a screen
 * this file built can also be taken down by somebody who is not a render -
 * main.c loading a screen of its own, ui_wifi.c putting its hand-built
 * password page up over an app - and that path used to release nothing at
 * all. The live allocation set with no screen up was byte-identical to the
 * set with the screen up: 3-37 KB of internal DRAM held for a screen nobody
 * is looking at, measured in ~/research/reports/lumilang-heap-attribution.md.
 *
 * mallinfo2() is the instrument, because what is being asserted lives on the
 * SYSTEM heap - the parsed document, parsed state and their owned pools -
 * which is exactly why lvmock, which accounts for the pool, cannot see it.
 * Directional and not a byte figure: what is asserted is that most of
 * what the render took comes back, because glibc's own arena arithmetic is
 * not this file's business and a byte assertion on it would be a test of
 * glibc.
 *
 * IT NEEDS THE ALLOCATOR'S THREAD CACHE OFF, and test_lumilang_algo.py runs it
 * that way. mallinfo2() walks the arena's bins; a chunk in the per-thread
 * tcache is in none of them, so glibc reports memory this file has already
 * freed as still in use. With the cache on, this check read 224 bytes held
 * against 2,576 taken on the tree of 2026-09-06 and passed - and reading
 * 944 against 1,776 after a change that freed 816 bytes MORE is what showed
 * that the margin was tcache residue rather than the renderer. With it off
 * both readings are 0 held, which is the claim.
 *
 * The document is styles-heavy and widget-light on purpose. The mock's
 * lv_obj_t is a few hundred bytes of the same glibc heap, so a document with
 * many widgets would put the mock's own bookkeeping in the denominator and
 * blunt the check; forty style values behind two widgets puts the parsed
 * document there instead, which is the thing under test. */
static void the_document_goes_when_the_screen_does(void)
{
    static const char *DOC_STYLED =
        "{\"lumilang\":1,\"classes\":{"
        "\"s0\":{\"background-color\":\"surface-1\",\"color\":\"fg\",\"border-radius\":\"1mm\",\"padding\":\"1mm\"},"
        "\"s1\":{\"background-color\":\"surface-2\",\"color\":\"fg\",\"border-radius\":\"1mm\",\"padding\":\"1mm\"},"
        "\"s2\":{\"background-color\":\"surface-3\",\"color\":\"fg\",\"border-radius\":\"1mm\",\"padding\":\"1mm\"},"
        "\"s3\":{\"background-color\":\"surface-1\",\"color\":\"muted\",\"border-radius\":\"2mm\",\"padding\":\"1mm\"},"
        "\"s4\":{\"background-color\":\"surface-2\",\"color\":\"muted\",\"border-radius\":\"2mm\",\"padding\":\"1mm\"},"
        "\"s5\":{\"background-color\":\"surface-3\",\"color\":\"muted\",\"border-radius\":\"2mm\",\"padding\":\"1mm\"},"
        "\"s6\":{\"background-color\":\"accent\",\"color\":\"on-accent\",\"border-radius\":\"3mm\",\"padding\":\"2mm\"},"
        "\"s7\":{\"background-color\":\"outline\",\"color\":\"on-accent\",\"border-radius\":\"3mm\",\"padding\":\"2mm\"}"
        "},\"root\":{\"type\":\"col\",\"children\":["
        "{\"type\":\"label\",\"text\":\"alpha\",\"class\":\"s0\"}]}}";

    lumilang_report_t rep;
    world(480, 320, 150, "rect");
    lvmock_free_measured();

    size_t before = heap_now();
    ok_eq(lumilang_load(DOC_STYLED, NULL, &rep), ESP_OK, "a document renders");
    size_t up = heap_now();
    ok(up > before, "and it took system heap to do it");

    /* Deleted by somebody who is not a render, exactly as main.c and
     * ui_wifi.c do it: load a screen of your own, then delete the one that
     * was there. lumilang_load()'s own two orderings both clear s_scr before
     * they delete, so neither of them reaches this path. */
    lv_obj_t *old = lv_screen_active();
    lv_obj_t *mine = lv_obj_create(NULL);
    lv_screen_load(mine);
    lv_obj_delete(old);

    size_t down = heap_now();
    size_t took = up - before, left = down > before ? down - before : 0;
    ok(left * 4 < took,
       "and most of it came back when the screen was deleted by somebody else");
    if (!(left * 4 < took))
        printf("        the render took %zu bytes of system heap and %zu of "
               "them are still held\n", took, left);

    /* And the renderer is still usable afterwards, which is the half a memory
     * fix can get wrong. The same document renders again, and it REBUILDS:
     * the fast path's spec table points into the document that has just gone,
     * so it must not fire. @req DEV-3 */
    lvmock_trace_reset();
    ok_eq(lumilang_load(DOC_STYLED, NULL, &rep), ESP_OK,
          "the same document renders again afterwards");
    ok(lvmock_created() > 0,
       "and it rebuilt rather than patching against a document that is gone");
}

/* ------------------------------------------------------------ an image --- */

#include <pthread.h>
#include "luminode.h"
#include "lumilang_icons.h"
#include "lumilang_theme.h"

static char s_img_doc[2048], s_img_src[1500];
static lumilang_report_t s_img_rep;
static size_t s_heap_free = SIZE_MAX;
static size_t heap_free_fake(void) { return s_heap_free; }

/* A 320 x 240 panel, which an image at most 640 wide fits. */
static lumilang_report_t *image_world(void)
{
    world(320, 240, 150, "rect");
    return &s_img_rep;
}

/* `{"data": ...}`: LVGL's binary header, then `body` bytes of `fill`, in base64. */
static const char *inline_src(uint8_t cf, uint16_t w, uint16_t h, uint16_t stride, size_t body, uint8_t fill)
{
    static const char A[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    uint8_t raw[1024] = { 0x19, cf, 0, 0, (uint8_t) w, (uint8_t) (w >> 8), (uint8_t) h,
                          (uint8_t) (h >> 8), (uint8_t) stride, (uint8_t) (stride >> 8) };
    size_t n = 12 + body, o = strlen(strcpy(s_img_src, "{\"data\":\""));
    memset(raw + 12, fill, body);
    for (size_t at = 0; at < n; at += 3) {
        uint32_t v = (uint32_t) raw[at] << 16 | (at + 1 < n ? raw[at + 1] << 8 : 0) | (at + 2 < n ? raw[at + 2] : 0);
        s_img_src[o++] = A[v >> 18 & 63];
        s_img_src[o++] = A[v >> 12 & 63];
        s_img_src[o++] = at + 1 < n ? A[v >> 6 & 63] : '=';
        s_img_src[o++] = at + 2 < n ? A[v & 63] : '=';
    }
    strcpy(s_img_src + o, "\"}");
    return s_img_src;
}

static const char *image_doc(const char *src)
{
    snprintf(s_img_doc, sizeof s_img_doc,
             "{\"lumilang\":1,\"root\":{\"type\":\"row\",\"children\":["
             "{\"type\":\"image\",\"alt\":\"Art\",\"width\":40,\"height\":30,\"tint\":\"accent\",\"src\":%s}]}}",
             src);
    return s_img_doc;
}

static lv_obj_t *the_image(void)
{
    return lv_obj_get_child(lv_obj_get_child(lv_screen_active(), 0), 0);
}

/* The image document drawn with `src` and `state`: the picture it shows, NULL for the placeholder. */
static const void *image_shown(const char *src, const char *state, lumilang_report_t *rep, const char *what)
{
    ok_eq(lumilang_load(image_doc(src), state, rep), ESP_OK, what);
    return lv_image_get_src(the_image());
}

/* ------------------------------------------------------ the icon store --- */

/* The test tree's own icon set: a 24 x 24 A8 `play`, static as a table in flash
 * is, and whatever lumilang's RAM store was given. @req UI-70 @req UI-71 */
static const uint8_t s_play_px[24 * 24];
static const lv_image_dsc_t s_play = {
    .header = { .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_A8, .w = 24, .h = 24, .stride = 24 },
    .data_size = sizeof s_play_px, .data = s_play_px,
};
static char s_asked[8][16];     /* the keys get() was asked, in order */
static int s_n_asked, s_released, s_reclaims;
static size_t s_reclaim_gives;  /* what a reclaim frees: the fake heap grows by it */
static size_t s_pool_after;     /* and the pool free after it, when set */

static const lv_image_dsc_t *fixture_get(const char *key, size_t len, lumilang_icon_t *held)
{
    if (s_n_asked < 8) snprintf(s_asked[s_n_asked++], sizeof s_asked[0], "%.*s", (int) len, key);
    *held = 0;
    return len == 4 && !memcmp(key, "play", 4) ? &s_play : lumilang_icons_ram.get(key, len, held);
}

static void fixture_release(lumilang_icon_t h)
{
    s_released++;
    lumilang_icons_ram.release(h);
}

static size_t fixture_reclaim(size_t need)
{
    (void) need;
    s_reclaims++;
    s_heap_free += s_reclaim_gives;
    if (s_pool_after) lvmock_free_report(s_pool_after);
    return s_reclaim_gives;
}

static const lumilang_icon_store_t s_fixture = { .get = fixture_get, .release = fixture_release,
                                              .reclaim = fixture_reclaim };

/* A 4 x 4 A8 icon streamed into lumilang's RAM store in two writes; 0 when refused. */
static lumilang_icon_t put_icon(const char *key, unsigned flags)
{
    uint8_t img[12 + 16] = { 0x19, LV_COLOR_FORMAT_A8, 0, 0, 4, 0, 4, 0, 4, 0, 0, 0 };
    lumilang_icon_t h = lumilang_icons_ram.put_begin(key, strlen(key), sizeof img, flags);
    bool whole = h && lumilang_icons_ram.put_write(h, img, 5) && lumilang_icons_ram.put_write(h, img + 5, sizeof img - 5)
                 && lumilang_icons_ram.put_end(h);
    return whole ? h : 0;
}

static bool ram_has(const char *key)
{
    lumilang_icon_t h = 0;
    const lv_image_dsc_t *pic = lumilang_icons_ram.get(key, strlen(key), &h);
    lumilang_icons_ram.release(h);
    return pic != NULL;
}

/* `doc` parsed, then drawn with 512 bytes above the reserve and a reclaim that
 * frees `gives`: whether its picture shows. Parsed first, so the short reserve
 * reaches the image and not the parser. */
static bool shown_short(const char *doc, size_t len, uint64_t fp, size_t gives, lumilang_report_t *rep)
{
    luminode_doc_t *d = luminode_parse(doc, len, NULL);
    size_t (*was)(void) = luminode_heap_free;
    luminode_heap_free = heap_free_fake;
    s_heap_free = LUMINODE_HEAP_RESERVE + 512;
    s_reclaim_gives = gives;
    s_reclaims = 0;
    esp_err_t err = lumilang_load_parsed(d, fp, len, NULL, rep);
    luminode_heap_free = was;
    s_reclaim_gives = 0;
    return err == ESP_OK && lv_image_get_src(the_image()) != NULL;
}

/* An icon draws from the store, tinted by the theme it is drawn in; a name the
 * store lacks and a `sha256:` not yet delivered draw `alt` and are counted. @req UI-60 */
static void an_image_draws_or_holds_its_place(lumilang_report_t *rep)
{
    ok(image_shown("\"play\"", NULL, rep, "an icon renders") == &s_play, "showing the store's picture");
    ok_str(lvmock_class(the_image()), "lumilang_image", "as LumiLang's own picture class");
    ok_eq(rep->image_placeholders, 0, "and nothing is a placeholder");
    ok_eq(lvmock_image_recolor(the_image()), lumilang_token("accent").hex, "tinted by its token");

    lumilang_theme_cfg_t dark = *lumilang_theme_cfg();
    lumilang_theme_set(dark.direction, dark.seed, LUMILANG_MODE_LIGHT, dark.display, dark.palette);
    uint32_t light = lumilang_token("accent").hex;
    ok(light != lvmock_image_recolor(the_image()), "(the light theme's accent differs)");
    image_world();
    image_shown("\"play\"", NULL, rep, "the same document in the light theme");
    ok_eq(lvmock_image_recolor(the_image()), light, "takes that theme's accent");
    lumilang_theme_set(dark.direction, dark.seed, dark.mode, dark.display, dark.palette);

    static const char *const absent[] = { "\"rain\"",
        "\"sha256:0000000000000000000000000000000000000000000000000000000000000000\"", NULL };
    for (const char *const *a = absent; *a; a++) {
        ok(image_shown(*a, NULL, rep, "an absent picture renders") == NULL, "with no picture");
        ok_str(lvmock_all_text(the_image()), "Art", "naming its alt");
        ok_eq(rep->image_placeholders, 1, "counted in the report");
    }
}

/* Inline data that lies about itself is refused before anything is held, and
 * data that passes every check but the reserve leaves the heap where a
 * refusal after the allocation does. @req UI-60 @req CAP-6 */
static void an_inline_image_the_panel_refuses_holds_nothing(lumilang_report_t *rep)
{
    static const struct bad_image { uint8_t cf; uint16_t w, h, stride; size_t body; const char *why; } bad[] = {
        { 0x12, 16, 16, 32, 511, "a length its header disagrees with" },
        { 0x12, 641, 1, 1282, 0, "wider than twice the panel" },
        { 0x10, 8, 8, 32, 256, "a format the manifest lacks" },
        { 0x12, 16, 16, 30, 480, "a stride short of its width" },
        { .why = NULL },
    };
    /* What a refused picture's placeholder adds: its alt, a text object that holds its own string. */
    lumilang_load(root("{\"type\":\"box\"}"), NULL, rep);
    size_t bare = heap_now();
    lumilang_load(root("{\"type\":\"box\",\"children\":[{\"type\":\"label\",\"text\":\"Art\"}]}"), NULL, rep);
    size_t label_cost = heap_now() - bare;
    for (const struct bad_image *b = bad; b->why; b++) {
        const char *src = inline_src(b->cf, b->w, b->h, b->stride, b->body, 0x5A);
        ok(image_shown(src, NULL, rep, b->why) == NULL && rep->image_placeholders == 1,
           "is refused and draws the placeholder; the document stays up");
    }
    const char *src = inline_src(0x12, 16, 16, 32, 512, 0x5A);
    ok(image_shown(src, NULL, rep, "a 16 x 16 RGB565 image inline") != NULL, "is shown");
    size_t len = strlen(s_img_doc), held = heap_now(), after[2];
    char good[sizeof s_img_doc], bad_px[sizeof s_img_doc];
    memcpy(good, s_img_doc, len + 1);
    memcpy(bad_px, s_img_doc, len + 1);
    bad_px[len - 40] = '!';   /* a pixel character, never the header's */
    for (int round = 0; round < 2; round++) {
        ok(!shown_short(good, len, 1, 0, rep), "the same, with the reserve short, is refused");
        after[0] = heap_now();
        luminode_doc_t *d = luminode_parse(bad_px, len, NULL);
        ok_eq(lumilang_load_parsed(d, 2, len, NULL, rep), ESP_OK, "pixels that are not base64");
        ok(lv_image_get_src(the_image()) == NULL, "are refused after the allocation");
        after[1] = heap_now();
    }
    ok_eq((long) after[1], (long) after[0], "and either refusal leaves the heap where the other does");
    ok(after[0] <= held + label_cost, "and the refusal holds nothing the picture's render did not, but the alt label its placeholder shows");
}

/* A bound `src` patches in place: the picture arrives in the box the
 * placeholder held, and the same data again decodes nothing. @req UI-60 */
static void a_bound_image_is_patched(lumilang_report_t *rep)
{
    char state[1600];
    const char *bound = "{\"$\":\"art\"}";
    ok(image_shown(bound, "{\"n\":0}", rep, "a bound image with nothing to show") == NULL
       && rep->image_placeholders == 1, "draws the placeholder");
    lv_obj_t *img = the_image();

    snprintf(state, sizeof state, "{\"n\":1,\"art\":%s}", inline_src(0x0E, 16, 16, 16, 256, 0xFF));
    lvmock_trace_reset();
    const void *shown = image_shown(bound, state, rep, "its picture arrives");
    ok_eq(lvmock_created(), 0, "patched, not rebuilt");
    ok(the_image() == img && shown != NULL, "into the same widget");
    ok_eq((long) lv_obj_get_child_count(img), 0, "and the placeholder's alt is gone");
    state[5] = '2';
    ok(image_shown(bound, state, rep, "another state, the same picture") == shown, "keeps the block it decoded");

    const void *play = image_shown(bound, "{\"n\":3,\"art\":\"play\"}", rep, "an icon instead");
    ok(play != shown && play != NULL, "replaces it");
    ok(image_shown(bound, "{\"n\":4}", rep, "and the picture goes") == NULL, "back to the placeholder");
    ok_str(lvmock_all_text(img), "Art", "naming its alt again");
}

/* A tint document: class `ic` is muted, and light while checked. Four live at once. */
static const char *tint_doc(const char *node_extra)
{
    static char docs[4][512];
    static int next;
    char *out = docs[next++ % 4];
    snprintf(out, sizeof docs[0],
             "{\"lumilang\":1,\"classes\":{\"ic\":{\"tint\":\"muted\",\"while\":[{\"state\":\"checked\",\"tint\":\"light\"}]}},"
             "\"root\":{\"type\":\"row\",\"children\":[{\"type\":\"image\",\"alt\":\"Lamp\",\"src\":\"play\","
             "\"class\":\"ic\"%s}]}}", node_extra);
    return out;
}

/* The image's tint after rendering `doc` with `state`; `patched` when no widget was made. */
static uint32_t tint_after(const char *doc, const char *state, lumilang_report_t *rep, bool *patched)
{
    lvmock_trace_reset();
    ok_eq(lumilang_load(doc, state, rep), ESP_OK, "a tint document renders");
    if (patched) *patched = lvmock_created() == 0;
    return lvmock_image_recolor(the_image());
}

/* An icon's tint says its state as a label's colour does: by class, by `checked`, by
 * binding or condition, patched in place; the node's own beats its class's. @req UI-60 */
static void a_tint_follows_state_in_place(lumilang_report_t *rep)
{
    uint32_t muted = lumilang_token("muted").hex, light = lumilang_token("light").hex;
    bool patched = false;
    const char *checked = tint_doc(",\"checked\":{\"$\":\"on\"}");
    /* Grey snaps every look: the mock runs no timers, and test_while.py draws the move. @req UI-66 */
    lumilang_theme_cfg_t was = *lumilang_theme_cfg();
    lumilang_theme_set(was.direction, was.seed, was.mode, LUMILANG_DISPLAY_GREY, was.palette);
    uint32_t grey_muted = lumilang_token("muted").hex, grey_light = lumilang_token("light").hex;
    ok_eq(tint_after(checked, "{\"on\":0}", rep, NULL), grey_muted, "a class tints the icon");
    lv_obj_t *img = the_image();
    ok_eq(tint_after(checked, "{\"on\":1}", rep, &patched), grey_light, "its `checked` look while checked");
    ok(patched && the_image() == img, "patched, not rebuilt");
    lumilang_theme_set(was.direction, was.seed, was.mode, was.display, was.palette);

    const char *bound = tint_doc(",\"tint\":{\"$\":\"t\"}");
    ok_eq(tint_after(bound, "{\"t\":\"muted\"}", rep, NULL), muted, "a bound tint takes the state's token");
    img = the_image();
    ok_eq(tint_after(bound, "{\"t\":\"light\"}", rep, &patched), light, "and the next one");
    ok(patched && the_image() == img, "patched, not rebuilt");

    const char *cond = tint_doc(",\"tint\":{\"$\":\"on\",\"eq\":1,\"then\":\"light\",\"else\":\"muted\"}");
    ok_eq(tint_after(cond, "{\"on\":0}", rep, NULL), muted, "a condition's else");
    img = the_image();
    ok_eq(tint_after(cond, "{\"on\":1}", rep, &patched), light, "then its then");
    ok(patched && the_image() == img, "patched, not rebuilt");

    ok_eq(tint_after(tint_doc(",\"tint\":\"cool\""), NULL, rep, NULL), lumilang_token("cool").hex,
          "a node's own tint beats its class's");

    int n = lumilang_theme_count();
    uint32_t from[LUMILANG_THEME_MAX], to[LUMILANG_THEME_MAX];
    ok_eq(tint_after(bound, "{\"t\":\"accent\"}", rep, NULL), lumilang_token("accent").hex, "a bound token");
    for (int i = 0; i < n; i++) from[i] = lumilang_theme_rgb_at(i);
    lumilang_theme_cfg_t dark = *lumilang_theme_cfg();
    lumilang_theme_set(dark.direction, dark.seed, LUMILANG_MODE_LIGHT, dark.display, dark.palette);
    for (int i = 0; i < n; i++) to[i] = lumilang_theme_rgb_at(i);
    img = the_image();
    lumilang_retheme(from, to, n);
    ok(the_image() == img && lvmock_image_recolor(img) == lumilang_token("accent").hex,
       "follows a theme change in place");
    lumilang_theme_set(dark.direction, dark.seed, dark.mode, dark.display, dark.palette);
}

/* A look over a bound tint: a patch of the tint moves what lies beneath, and the look stays on top. @req UI-66 */
static void a_look_over_a_patched_tint(lumilang_report_t *rep)
{
    const char *doc = tint_doc(",\"tint\":{\"$\":\"t\"},\"while\":[{\"$\":\"on\",\"tint\":\"light\",\"duration\":0}]");
    bool patched = false;
    uint32_t light = lumilang_token("light").hex, cool = lumilang_token("cool").hex;
    ok_eq(tint_after(doc, "{\"t\":\"muted\",\"on\":1}", rep, NULL), light, "the look over the bound tint");
    ok_eq(tint_after(doc, "{\"t\":\"cool\",\"on\":1}", rep, &patched), light, "the tint patched beneath: the look stays");
    ok(patched, "patched, not rebuilt");
    ok_eq(tint_after(doc, "{\"t\":\"cool\",\"on\":0}", rep, &patched), cool, "the look goes: the patched tint, not the first one");
}

/* A sheet's nodes have their looks, drawn with the render: nothing waits for a frame. @req UI-66 */
static void a_sheet_draws_its_looks(lumilang_report_t *rep)
{
    const char *doc = tint_doc(",\"while\":[{\"$\":\"on\",\"tint\":\"light\"}]");
    ok_eq(lumilang_load_into(probe, doc, "{\"on\":1}", rep), ESP_OK, "a sheet with a look renders");
    lv_obj_t *img = lv_obj_get_child(lv_obj_get_child(probe, 0), 0);
    ok_eq(lvmock_image_recolor(img), lumilang_token("light").hex, "a sheet's image has its look at once");
    ok_eq(lumilang_load_into(probe, doc, "{\"on\":0}", rep), ESP_OK, "and without it");
    img = lv_obj_get_child(lv_obj_get_child(probe, 0), 0);
    ok_eq(lvmock_image_recolor(img), lumilang_token("muted").hex, "its class's tint, the condition off");
}

/* A theme change rewrites every drawn look under the state its node is in, not only the three the tree rescans. @req UI-66 */
static void a_retheme_rewrites_a_look_in_any_state(lumilang_report_t *rep, lv_state_t st, const char *what)
{
    const char *doc = tint_doc(",\"checked\":{\"$\":\"c\"},\"while\":[{\"$\":\"on\",\"tint\":\"light\"}]");
    ok_eq(lumilang_load(doc, "{\"on\":1,\"c\":1}", rep), ESP_OK, "a checkable image with a tint look renders");
    lv_obj_t *img = the_image();
    lv_obj_set_state(img, st, true);
    int n = lumilang_theme_count();
    uint32_t from[LUMILANG_THEME_MAX], to[LUMILANG_THEME_MAX];
    for (int i = 0; i < n; i++) from[i] = lumilang_theme_rgb_at(i);
    lumilang_theme_cfg_t was = *lumilang_theme_cfg();
    lumilang_theme_set(was.direction, was.seed, was.mode == LUMILANG_MODE_LIGHT ? LUMILANG_MODE_DARK : LUMILANG_MODE_LIGHT, was.display,
                    was.palette);
    for (int i = 0; i < n; i++) to[i] = lumilang_theme_rgb_at(i);
    uint32_t light = lumilang_token("light").hex;
    lumilang_retheme(from, to, n);
    ok_eq(lvmock_image_recolor(img), light, what);
    lumilang_theme_set(was.direction, was.seed, was.mode, was.display, was.palette);
}

/* A theme sent again, every colour as it was (the HA editor sends one with each document): no node or look is
 * rewritten, nothing is redrawn. @req UI-61 */
static void a_theme_sent_again_rewrites_nothing(lumilang_report_t *rep)
{
    const char *doc = tint_doc(",\"checked\":{\"$\":\"c\"},\"while\":[{\"$\":\"on\",\"tint\":\"light\"}]");
    ok_eq(lumilang_load(doc, "{\"on\":1,\"c\":1}", rep), ESP_OK, "a checkable image with a tint look renders");
    lv_obj_t *img = the_image();
    int n = lumilang_theme_count();
    uint32_t same[LUMILANG_THEME_MAX];
    for (int i = 0; i < n; i++) same[i] = lumilang_theme_rgb_at(i);
    lvmock_style_refreshes_reset();
    int drawn = lvmock_refr_nows();
    ok(!lumilang_retheme(same, same, n), "an unchanged theme rebuilds nothing");
    ok_eq(lvmock_style_refreshes(), 0, "and refreshes no style");
    ok_eq(lvmock_refr_nows() - drawn, 0, "and forces no redraw");
    ok(the_image() == img, "the tree is the one that was there");
}

size_t lumilang_looks_debug(int *nodes, int *moving, uint32_t *frames, uint32_t *visits, int *carried);

/* Leaving a page for a screen of the OS's own: its looks go with it, nothing carried for a build that never comes. @req UI-66 */
static void leaving_holds_no_look_memory(lumilang_report_t *rep)
{
    const char *doc = tint_doc(",\"while\":[{\"$\":\"on\",\"tint\":\"light\"},{\"state\":\"pressed\",\"tint\":\"cool\"}]");
    ok_eq(lumilang_load(doc, "{\"on\":1}", rep), ESP_OK, "a page with looks renders");
    int nodes, moving, carried;
    uint32_t frames, visits;
    ok(lumilang_looks_debug(&nodes, &moving, &frames, &visits, &carried) > 0 && nodes > 0, "its looks hold memory while up");
    lv_obj_t *page = lv_screen_active(), *os = lv_obj_create(NULL);
    lv_screen_load(os);
    lv_obj_delete(page);
    size_t bytes = lumilang_looks_debug(&nodes, &moving, &frames, &visits, &carried);
    ok(bytes == 0 && nodes == 0 && carried == 0, "an OS screen in its place: no look, no carry, no heap left");
}

/* One LVGL RGB565 image of `w` x `h` in memory lumilang_image_begin() gave, `bytes` long. */
static void *frame_of(uint16_t w, uint16_t h, size_t bytes)
{
    uint8_t *img = lumilang_image_begin(bytes);
    if (img) {
        memset(img, 0x5A, bytes);
        memcpy(img, (uint8_t[]) { 0x19, 0x12, 0, 0, (uint8_t) w, (uint8_t) (w >> 8), (uint8_t) h,
                                  (uint8_t) (h >> 8), (uint8_t) (w * 2), (uint8_t) (w * 2 >> 8), 0, 0 }, 12);
    }
    return img;
}

/* A bound link is a slot a plugin fills: the frame arrives in the placeholder's
 * box, a rotated link keeps it, and a frame that lies about itself, or has no
 * slot to go to, is freed. @req PLG-95 */
static void a_linked_image_takes_frames(lumilang_report_t *rep)
{
    const char *bound = "{\"$\":\"cam\"}";
    lumilang_image_want_t want;
    ok(image_shown(bound, "{\"cam\":\"https://ha.local/api/c/tok1\"}", rep, "a camera link") == NULL
       && rep->image_placeholders == 1, "draws the placeholder until a frame comes");
    lv_obj_t *img = the_image();
    ok(lumilang_image_want(0, &want) && !strcmp(want.src, "https://ha.local/api/c/tok1") && !lumilang_image_want(1, &want),
       "and is the one slot waiting");
    lumilang_image_want(0, &want);
    uint32_t slot = want.slot;
    ok(!want.full, "a 40 x 30 box is not the glass");

    ok(lumilang_image_put(slot, frame_of(40, 30, 12 + 40 * 30 * 2), 12 + 40 * 30 * 2), "a frame is taken");
    const void *shown = lv_image_get_src(img);
    ok(shown != NULL && lv_obj_get_child_count(img) == 0, "and drawn where the placeholder was");

    lvmock_trace_reset();
    ok(image_shown(bound, "{\"cam\":\"https://ha.local/api/c/tok2\"}", rep, "the link rotates") == shown,
       "keeping the frame");
    ok_eq(lvmock_created(), 0, "patched, not rebuilt");
    ok(lumilang_image_want(0, &want) && want.slot == slot && !strcmp(want.src, "https://ha.local/api/c/tok2"),
       "the same slot, naming the new link");

    ok(!lumilang_image_put(slot, frame_of(40, 30, 12 + 40 * 30 * 2 - 1), 12 + 40 * 30 * 2 - 1),
       "a frame shorter than its header says is refused");
    ok(!lumilang_image_put(slot + 99, frame_of(40, 30, 12 + 40 * 30 * 2), 12 + 40 * 30 * 2),
       "a frame for no slot is refused");
    ok(lv_image_get_src(img) == shown, "and the frame shown stays");

    size_t (*was)(void) = luminode_heap_free;
    luminode_heap_free = heap_free_fake;
    s_heap_free = LUMINODE_HEAP_RESERVE + 1000;
    ok(lumilang_image_begin(12 + 40 * 30 * 2) == NULL, "no room above the reserve: nothing is allocated");
    size_t n = 0;
    uint8_t *lent = lumilang_image_lend(slot, &n);
    ok(lent != NULL && n == 12 + 40 * 30 * 2, "but the frame on the glass is lent, its size with it");
    memset(lent + 12, 0xA5, n - 12);
    ok(lumilang_image_put(slot, lent, n) && lv_image_get_src(img) == shown, "written in place and redrawn, not replaced");
    lent = lumilang_image_lend(slot, &n);
    memset(lent, 0, 12);
    ok(!lumilang_image_put(slot, lent, n) && lv_image_get_src(img) == NULL,
       "one whose header changed under it drops to the placeholder");
    luminode_heap_free = was;
    ok(lumilang_image_put(slot, frame_of(40, 30, 12 + 40 * 30 * 2), 12 + 40 * 30 * 2), "and the next frame is taken");
    shown = lv_image_get_src(img);
    luminode_heap_free = heap_free_fake;
    lent = lumilang_image_lend(slot, &n);
    luminode_heap_free = was;
    ok(image_shown(bound, "{\"cam\":\"play\"}", rep, "the node lets go while its frame is lent") != shown,
       "draws the icon");
    lumilang_image_abandon(lent);   /* the fetch ends: the frame is freed now, not before (ASan) */
    ok(image_shown(bound, "{\"cam\":\"https://ha.local/api/c/tok3\"}", rep, "a link again") == NULL,
       "holds its place");
    ok(lumilang_image_want(0, &want), "in a slot");
    slot = want.slot;

    ok(image_shown(bound, "{\"cam\":\"play\"}", rep, "an icon instead") != shown, "replaces the frame");
    ok(!lumilang_image_want(0, &want), "and the slot is gone");
}


/* A name is asked of the store and only a name: a link or inline data never
 * reaches it, and with no store set lumilang's own draws the placeholder. @req UI-71 */
static void icons_come_from_the_store(lumilang_report_t *rep)
{
    s_n_asked = 0;
    ok(image_shown("\"play\"", NULL, rep, "a name") == &s_play, "is drawn from the store");
    ok(s_n_asked == 1 && !strcmp(s_asked[0], "play"), "asked of it once, by that name");
    s_n_asked = 0;
    image_shown("\"https://ha.local/a.png\"", NULL, rep, "a link");
    image_shown(inline_src(0x0E, 4, 4, 4, 16, 0xFF), NULL, rep, "inline data");
    ok_eq(s_n_asked, 0, "neither is asked of the store");
    lumilang_icons_set(NULL);
    ok(image_shown("\"mdi:play\"", NULL, rep, "no store set") == NULL && rep->image_placeholders == 1,
       "lumilang's RAM store has no icon: the placeholder");
    lumilang_icons_set(&s_fixture);
}

/* A held icon is released with the widget that showed it, never reclaimed before. @req UI-71 */
static void a_held_icon_goes_with_its_widget(lumilang_report_t *rep)
{
    const char *bound = "{\"$\":\"art\"}";
    size_t after[3];
    for (int round = 0; round < 3; round++) {
        lumilang_icon_t h = put_icon("dot", 0);
        const void *dot = image_shown(bound, "{\"n\":1,\"art\":\"dot\"}", rep, "an icon streamed into the store");
        ok(h && dot && dot != &s_play, "is drawn from the bytes put");
        lumilang_icons_ram.release(h);
        ok_eq((long) lumilang_icons_ram.reclaim(SIZE_MAX), 0, "the widget holds it: nothing is reclaimed");
        s_released = 0;
        ok(image_shown(bound, "{\"n\":2,\"art\":\"play\"}", rep, "another icon") == &s_play && s_released == 1,
           "lets go of the first");
        ok(lumilang_icons_ram.reclaim(SIZE_MAX) > 0 && !ram_has("dot"), "which reclaim then frees");
        h = put_icon("dot", 0);
        image_shown(bound, "{\"n\":3,\"art\":\"dot\"}", rep, "shown again");
        lumilang_icons_ram.release(h);
        s_released = 0;
        ok_eq(lumilang_load(image_doc("\"play\""), NULL, rep), ESP_OK, "a document with no such widget");
        ok_eq(s_released, 1, "lets go of it with the widget");
        lumilang_icons_ram.reclaim(SIZE_MAX);
        after[round] = heap_now();
    }
    ok_eq((long) after[2], (long) after[1], "and a round gives back every byte it put");
}

/* Oldest let go of first, a pinned icon never while held, a torn put never found. @req UI-71 */
static void the_ram_store_reclaims_oldest_first_never_a_pinned_icon(void)
{
    size_t before = heap_now();
    lumilang_icon_t a = put_icon("a", LUMILANG_ICON_PINNED), b = put_icon("b", 0), c = put_icon("c", 0);
    ok(a && b && c, "three icons are put");
    lumilang_icons_ram.release(c);
    lumilang_icons_ram.release(b);
    ok(lumilang_icons_ram.reclaim(1) > 0 && !ram_has("c") && ram_has("b"), "reclaim frees the one let go of first");
    ok(lumilang_icons_ram.reclaim(SIZE_MAX) > 0 && !ram_has("b") && ram_has("a"), "and all it may, but the pinned");
    ok_eq((long) lumilang_icons_ram.reclaim(SIZE_MAX), 0, "which no reclaim takes");
    lumilang_icons_ram.release(a);
    ok(!ram_has("a"), "its holder gone, it goes too");
    lumilang_icon_t t = lumilang_icons_ram.put_begin("t", 1, 12 + 16, 0);
    ok(t && lumilang_icons_ram.put_write(t, (const uint8_t *) "0123456789", 10) && !lumilang_icons_ram.put_end(t)
       && !ram_has("t"), "a put short of its length is refused and never found");
    t = lumilang_icons_ram.put_begin("t", 1, 12 + 16, 0);
    ok(!lumilang_icons_ram.put_write(t, s_play_px, 12 + 17), "a write past its length is refused");
    lumilang_icons_ram.put_abort(t);
    t = lumilang_icons_ram.put_begin("t", 1, 12 + 16, 0);
    ok(t && lumilang_icons_ram.put_write(t, s_play_px, 12 + 16) && !lumilang_icons_ram.put_end(t) && !ram_has("t"),
       "bytes whose header is not an LVGL image's are refused whole");
    ok_eq((long) heap_now(), (long) before, "and every byte is given back");
}

/* The reserve short: the store is asked once and the allocation retried; a
 * reclaim that frees nothing refuses, and neither leaks. @req UI-71 @req CAP-6 */
static void a_short_reserve_reclaims_once_then_refuses(lumilang_report_t *rep)
{
    image_shown(inline_src(0x12, 16, 16, 32, 512, 0x5A), NULL, rep, "an inline image");
    size_t len = strlen(s_img_doc), after[4];
    char doc[sizeof s_img_doc];
    memcpy(doc, s_img_doc, len + 1);
    for (int round = 0; round < 4; round++) {
        ok(shown_short(doc, len, 7, 4096, rep) && s_reclaims == 1,
           "the reserve short, a reclaim that frees enough is asked once and the picture drawn");
        ok(!shown_short(doc, len, 8, 0, rep) && s_reclaims == 1,
           "one that frees nothing is asked once, not in a loop, and refused");
        after[round] = heap_now();
    }
    /* The last two: malloc's reuse of freed chunks settles after the first rounds. */
    ok_eq((long) after[3], (long) after[2], "a round of both leaves the heap where the last did");
}

static void *worker_begin(void *out)
{
    *(void **) out = lumilang_image_begin(12 + 64);
    return NULL;
}

/* Reclaim runs on the UI task only: a worker short of the reserve is refused. @req UI-71 */
static void a_worker_is_refused_never_reclaimed_for(void)
{
    size_t (*was)(void) = luminode_heap_free;
    luminode_heap_free = heap_free_fake;
    s_heap_free = LUMINODE_HEAP_RESERVE + 10;
    s_reclaim_gives = 4096;
    s_reclaims = 0;
    void *img = &img;
    pthread_t t;
    ok(!pthread_create(&t, NULL, worker_begin, &img) && !pthread_join(t, NULL), "a worker asks for a frame");
    ok(img == NULL && s_reclaims == 0, "is refused, and nothing is reclaimed for it");
    s_heap_free = LUMINODE_HEAP_RESERVE + 10;
    img = lumilang_image_begin(12 + 64);
    ok(img != NULL && s_reclaims == 1, "the UI task, as short, reclaims once and gets the room");
    lumilang_image_abandon(img);
    luminode_heap_free = was;
    s_reclaim_gives = 0;
}

/* A short pool asks the store. @req UI-71 @req CAP-1 */
static void a_short_pool_asks_the_store_first(void)
{
    lumilang_report_t rep;
    world(480, 320, 150, "rect");
    const char *doc = root("{\"type\":\"label\",\"text\":\"hello\"}");
    size_t need = need_of(doc);
    s_reclaims = 0;
    s_reclaim_gives = 1;
    s_pool_after = need + LUMILANG_POOL_RESERVE + 100;
    lvmock_free_report(need + LUMILANG_POOL_RESERVE - 1);
    ok_eq(lumilang_load_into(probe, doc, NULL, &rep), ESP_OK, "a document one byte over, the store freeing pool");
    ok(s_reclaims == 1, "asks the store once");
    s_reclaim_gives = 0;
    s_pool_after = 0;
    lvmock_free_measured();
}

static void the_style_refresh_switch_is_left_on(void)
{
    lumilang_report_t rep;
    world(480, 320, 150, "rect");
    lvmock_free_measured();

    lvmock_style_refreshes_reset();
    ok_eq(lumilang_load(DOC_A, NULL, &rep), ESP_OK, "a document renders");

    ok(lvmock_style_refresh_enabled(),
       "style refreshing is back on when lumilang_load() returns");

    /* And the refreshes were actually delivered rather than suppressed and
     * forgotten.
     *
     * The floor has to be TWO per object, not one, and the difference is the
     * whole value of this assertion. Every object is refreshed once by its own
     * construction - lv_obj_class_init_obj() ends in one, and lvmock counts it
     * (lv_mock.c) exactly as LVGL does. So `>= objs` is satisfied by building
     * the tree and is true with batch_finish() deleted: measured, a six-object
     * document gives 12 refreshes with batch_finish() and 6 without, and a
     * floor of `objs` passes both. `>= objs * 2` is the one that separates
     * them - construction's refresh plus the one lumilang.c owes for the ~20
     * style writes it suppressed while styling that object.
     *
     * This is the only check in the tree that can see a missed batch_finish()
     * at all: a rendered framebuffer cannot, because at the host tier the
     * extended draw size is refreshed by the layout pass anyway and lumilang.c
     * writes no property that makes an LVGL layer - four arms over 131
     * framebuffers, including one that never refreshes, are byte-identical
     * (~/research/lumilang-style-batch.md §3). So if this floor is ever lowered,
     * nothing else goes red. */
    int objs = lvmock_subtree(lv_screen_active());
    ok(lvmock_style_refreshes() >= objs * 2,
       "every object built got its own style refresh, on top of the one its "
       "construction already did");

    /* A refused document takes the other path out of render_tree(), and it
     * must leave the switch on too: whatever was built is about to be
     * cleaned up by a caller that has its own styles to write. */
    lvmock_style_refreshes_reset();
    ok(lumilang_load("{\"lumilang\":1,\"root\":{\"nope\":1}}", NULL, &rep) != ESP_OK,
       "a root node with no type builds nothing and is refused");
    ok(lvmock_style_refresh_enabled(),
       "...and style refreshing is back on after the refusal too");
}

/* =================================================================== main == */

/* @req UI-7: a bound number shows its binding's `step` in decimals, whatever its value. */
static void a_number_shows_its_step(void)
{
    static const struct { const char *step, *value, *want; } cases[] = {
        { ",\"step\":0.5",  "20",    "20.0" },
        { ",\"step\":0.1",  "-0.04", "0.0" },
        { ",\"step\":0.25", "3",     "3.00" },
        { ",\"step\":5",    "42.4",  "42" },
        { "",                "20.5",  "20.5" },
    };
    world(480, 320, 150, "rect");
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        char node[96], state[48], what[96];
        snprintf(node, sizeof node, "{\"type\":\"label\",\"text\":{\"$\":\"t\"%s}}", cases[i].step);
        snprintf(state, sizeof state, "{\"t\":%s}", cases[i].value);
        lumilang_report_t rep;
        ok_eq(lumilang_load(root(node), state, &rep), ESP_OK, "a bound number renders");
        snprintf(what, sizeof what, "%s at step%s reads %s", cases[i].value, cases[i].step, cases[i].want);
        ok_str(lvmock_all_text(lv_screen_active()), cases[i].want, what);
    }
}

/* DEV-21/DEV-23: an expression compiles in heap scratch, not on whichever stack asks; with no heap it is refused. */
static void an_expression_without_memory_is_refused(void)
{
    lumiexpr_t e;
    cmp_heap_fail_at_least(256);
    ok(lumiexpr_compile("1+2", 3, &e) == LUMIEXPR_E_NOMEM && !e.valid, "with no memory for its scratch a compile is refused");
    cmp_heap_fail_at_least(0);
    ok(lumiexpr_compile("1+2", 3, &e) == LUMIEXPR_OK, "with memory again it compiles");
    lumiexpr_free(&e);
}

/* DEV-21/DEV-23: a theme's derivation borrows its scratch from the heap, not
 * from whichever stack asks first; with no heap the change is refused and the
 * theme in force stays, tokens and all. */
static void a_theme_without_memory_keeps_the_one_in_force(void)
{
    lumilang_theme_cfg_t was = *lumilang_theme_cfg();
    char id[64];
    snprintf(id, sizeof id, "%s", lumilang_theme_id());
    uint32_t accent = lumilang_token("accent").hex;
    lumilang_mode_t other = was.mode == LUMILANG_MODE_LIGHT ? LUMILANG_MODE_DARK : LUMILANG_MODE_LIGHT;

    cmp_heap_fail_at_least(256);
    ok(!lumilang_theme_set(was.direction, was.seed, other, was.display, was.palette),
       "with no memory for its scratch a theme change is refused");
    cmp_heap_fail_at_least(0);
    ok_str(lumilang_theme_id(), id, "...and the theme in force stays");
    ok_eq(lumilang_token("accent").hex, accent, "...its tokens with it");

    ok(lumilang_theme_set(was.direction, was.seed, other, was.display, was.palette),
       "with memory again the same change is made");
    ok(lumilang_token("accent").hex != accent, "...and the tokens move");
    lumilang_theme_set(was.direction, was.seed, was.mode, was.display, was.palette);
}

/* ======================================================== placement maths == */

/* `numerator` / `divisor` rounded half away from zero, the long way: a quotient and a remainder in 64 bits. */
static int64_t rounded_reference(int64_t numerator, int64_t divisor)
{
    int64_t quotient = numerator / divisor, remainder = numerator % divisor;
    if (2 * (remainder < 0 ? -remainder : remainder) >= divisor) quotient += numerator < 0 ? -1 : 1;
    return quotient;
}

/* `at`, `%` sizes and millimetres are decimal or whole at their source, so their pixels are exact integer rounding:
 * lround()'s half away from zero, and UI-7's 1/20 px slack. The double they replace erred only on exact halves and
 * exact slacks (swept: 6,940 of 121,024 `at` halves, 22,743 of 29,789 mm slacks). @req UI-51
 * @req UI-55 @req UI-7 */
static void placement_rounds_exactly(void)
{
    static const int32_t sides[] = { 0, 1, 2, 3, 99, 100, 319, 320, 480, 1375, 2625, 4095, 4096, 63999, 64000,
                                     64001, 100000, 1 << 20, 1 << 29 };
    long wrong = 0, ties = 0;
    for (int32_t units = 0; units <= 65535; units++) {
        int32_t from_centre = units - 32000;
        for (int32_t side = -64; side <= 64; side++)
            wrong += lumim_scale_rounded(from_centre, side, 64000) != rounded_reference((int64_t) from_centre * side, 64000);
        for (unsigned k = 0; k < sizeof sides / sizeof sides[0]; k++)
            for (int sign = -1; sign <= 1; sign += 2) {
                int64_t product = (int64_t) from_centre * sides[k] * sign;
                ties += product % 64000 == 32000 || product % 64000 == -32000;
                wrong += lumim_scale_rounded(from_centre, sides[k] * sign, 64000) != rounded_reference(product, 64000);
            }
    }
    ok_eq(wrong, 0, "an `at` offset is (units - 50%) x side / 100%, rounded half away, for every unit and side");
    ok(ties > 0, "and the sides tried put some offsets on an exact half");
    ok_eq(lumim_scale_rounded(2048 - 32000, 1375, 64000), -644, "3.2% of a 1375 px box is -643.5 px from its centre: -644");
    ok_eq(lumim_scale_rounded(61952 - 32000, 1375, 64000), 644, "and 96.8% is +643.5 px: 644");
    ok_eq(lumim_scale_rounded(0 - 32000, 4096, 64000), -2048, "0% of 4096 px is the box's left edge");
    ok_eq(lumim_scale_rounded(65535 - 32000, -(1 << 29), 64000), (long) rounded_reference((int64_t) 33535 * -(1 << 29), 64000),
          "the largest unit on the largest side stays exact");
    ok_eq(lumim_divide_rounded(32000, 64000), 1, "a half rounds up");
    ok_eq(lumim_divide_rounded(-32000, 64000), -1, "a negative half rounds down");
    ok_eq(lumim_divide_rounded(31999, 64000), 0, "under a half rounds to zero");
    ok_eq(lumim_divide_rounded(-31999, 64000), 0, "and from below as well");

    wrong = 0;
    for (int32_t share = -32768; share <= 32767; share++)
        for (unsigned k = 0; k < sizeof sides / sizeof sides[0] - 2; k++)
            for (int sign = -1; sign <= 1; sign += 2)
                wrong += lumim_scale_rounded(share, sides[k] * sign, 10000)
                         != rounded_reference((int64_t) share * sides[k] * sign, 10000);
    ok_eq(wrong, 0, "a bound `%` size's hundredths of a percent of its box round half away, for every share");

    wrong = 0;
    long slack = 0;
    for (uint32_t dpi = 60; dpi <= 700; dpi++)
        for (uint32_t milli = 0; milli <= 25400 + 100; milli++) {   /* every remainder of milli x dpi by 25400 */
            uint64_t scaled = (uint64_t) milli * dpi, down = scaled / 25400;
            uint64_t want = 20 * (scaled - down * 25400) > 25400 ? down + 1 : down;
            slack += scaled % 25400 == 1270;
            wrong += lumim_millimetres_px(milli, dpi) != want;
        }
    uint32_t largest = 4096u * 25400u / 60u;   /* mm_milli_px()'s bound at the lowest dpi: 4096 px */
    wrong += lumim_millimetres_px(largest, 60) != (uint32_t) ((uint64_t) largest * 60 / 25400 + ((uint64_t) largest * 60 % 25400 > 1270));
    ok_eq(wrong, 0, "millimetres round up past 1/20 px, exactly, at every dpi a panel may state");
    ok(slack > 0, "and some lengths land on the slack itself, which stays down");

    world(480, 320, 61, "rect");
    ok_eq(built_w("{\"lumilang\":1,\"root\":{\"type\":\"box\",\"width\":\"1.27mm\"}}"), 3,
          "1.27 mm at 61 dpi is 3.05 px, on the slack: 3 (the double gave 4)");
    world(480, 320, 150, "rect");
    ok_eq(built_w("{\"lumilang\":1,\"root\":{\"type\":\"box\",\"width\":\"7mm\"}}"), 42, "7 mm at 150 dpi is 41.34 px: 42");
    ok_eq(built_w("{\"lumilang\":1,\"root\":{\"type\":\"box\",\"width\":\"5000mm\"}}"), 4096,
          "a length past LUMILANG_SIZE_MAX is held to it");
}

int main(void)
{
    /* lumilang_fnv64 is standard FNV-1a 64 from the standard basis: the published vectors, and a split feed lands where one
     * pass does (plug_doc.c streams a document in pieces and must reach lumilang.c's identity). */
    ok(LUMILANG_FNV64_BASIS == 0xCBF29CE484222325ULL, "fnv64 basis is the standard one");
    ok(lumilang_fnv64(LUMILANG_FNV64_BASIS, "", 0) == 0xCBF29CE484222325ULL, "fnv64 of nothing is the basis");
    ok(lumilang_fnv64(LUMILANG_FNV64_BASIS, "a", 1) == 0xAF63DC4C8601EC8CULL, "fnv64 of a");
    ok(lumilang_fnv64(LUMILANG_FNV64_BASIS, "foobar", 6) == 0x85944171F73967E8ULL, "fnv64 of foobar");
    ok(lumilang_fnv64(lumilang_fnv64(LUMILANG_FNV64_BASIS, "foo", 3), "bar", 3) == lumilang_fnv64(LUMILANG_FNV64_BASIS, "foobar", 6), "fnv64 split feed");

    /* The pool every figure in this file was measured against, set before the
     * first lumilang_* call: lumilang_max_nodes() derives its ceiling from whatever
     * lv_mem_monitor() reports the first time it is asked and then keeps it,
     * which the_stated_ceiling() asserts and the rest of the suite depends on. */
    lvmock_pool(POOL_TOTAL, 256);
    lumilang_icons_set(&s_fixture);

    the_stated_ceiling();
    what_fits_right_now();
    nesting_past_the_bound_is_refused();
    a_theme_without_memory_keeps_the_one_in_force();
    an_expression_without_memory_is_refused();
    what_a_widget_is_charged();
    what_a_label_s_text_is_charged();
    what_a_grid_cell_is_charged();
    what_a_list_is_charged();
    pages_are_charged_the_dearest();
    a_crowded_parent_is_refused_before_its_pages_are_walked();
    what_the_measured_documents_are_charged();
    the_reserve_is_held_back();
    the_drag_threshold_is_millimetres();
    a_class_made_object_is_whole();
    a_button_is_the_shipped_class();
    a_toggle_is_the_shipped_class();
    a_bar_is_the_shipped_class();
    an_arc_is_the_shipped_class();
    a_scale_is_the_shipped_class();
    placement_rounds_exactly();
    the_classes_a_panel_resolves();
    the_cascade_a_node_resolves();
    the_charge_is_read_off_the_document();
    the_cascade_a_class_takes_part_in();
    a_side_left_unstated_takes_its_kinds_default();
    an_unread_style_key_is_counted();
    a_percentage_where_a_length_belongs();
    the_first_render_builds_beside_what_it_replaces();
    a_redraw_deletes_first();
    a_refused_redraw_puts_the_previous_document_back();
    a_refused_redraw_keeps_the_animation();
    a_refused_document_is_not_rebuilt_every_state();
    a_refusal_that_cannot_be_undone_says_so();
    an_unchanged_document_is_not_rebuilt();
    a_geometry_only_points_expr_moves_when_its_box_is_resized();
    a_shape_is_laid_out_once_per_size();
    the_document_goes_when_the_screen_does();
    the_style_refresh_switch_is_left_on();
    a_patched_render_charges_the_pool_nothing();
    an_image_draws_or_holds_its_place(image_world());
    an_inline_image_the_panel_refuses_holds_nothing(image_world());
    a_bound_image_is_patched(image_world());
    a_tint_follows_state_in_place(image_world());
    a_look_over_a_patched_tint(image_world());
    a_sheet_draws_its_looks(image_world());
    a_retheme_rewrites_a_look_in_any_state(image_world(), LV_STATE_DISABLED, "a retheme rewrites a disabled node's look");
    a_retheme_rewrites_a_look_in_any_state(image_world(), LV_STATE_PRESSED, "a retheme rewrites a checked and pressed look");
    a_theme_sent_again_rewrites_nothing(image_world());
    leaving_holds_no_look_memory(image_world());
    a_linked_image_takes_frames(image_world());
    icons_come_from_the_store(image_world());
    a_held_icon_goes_with_its_widget(image_world());
    the_ram_store_reclaims_oldest_first_never_a_pinned_icon();
    a_short_reserve_reclaims_once_then_refuses(image_world());
    a_worker_is_refused_never_reclaimed_for();
    a_short_pool_asks_the_store_first();
    a_number_shows_its_step();

    printf("lumilang algorithms: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
