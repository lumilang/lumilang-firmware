/* UI-49: an eased binding is one sweep, and each frame of it moves every widget that reads that binding and no other.
 * Frames are delivered by hand: the sweep runs 0..1024 along its curve, so p = 512 is halfway whatever the curve.
 * Expectations come from SPEC, "A binding may ease its own value" ("every expression ... reading that entry's name reads the eased value", "the
 * device keeps one animation per eased binding (per `repeat` instance), however many widgets read it", "a value
 * arriving mid-sweep sweeps on from where it is"). @req UI-49 */
#include "lumilang_test_util.h"

static char got[160];

#define EASE "{\"timing_function\":\"linear\",\"duration\":400}"
#define BAR(id, key, ease) \
    "{\"type\":\"bar\",\"id\":\"" id "\",\"height\":\"6mm\",\"value\":{\"$\":\"" key "\",\"min\":0,\"max\":100" ease "}}"

/* Two bars on one eased key, one plain bar, a bar on a second eased key, and one more under a node the key gates. */
static const char *const BARS =
    "{\"lumilang\":1,\"id\":\"ease\",\"root\":{\"type\":\"col\",\"width\":\"fill\",\"height\":\"fill\",\"children\":["
    BAR("a", "level", ",\"ease\":" EASE) "," BAR("b", "level", ",\"ease\":" EASE) ","
    BAR("c", "plain", "") "," BAR("d", "other", ",\"ease\":" EASE) ","
    "{\"type\":\"box\",\"id\":\"gate\",\"hidden\":{\"expr\":\"show == 0\"},\"children\":["
    BAR("g", "level", ",\"ease\":" EASE) "]}]}}";

/* Two instances of one eased entry, each box as tall as twice what its instance reads. */
static const char *const REPEATED =
    "{\"lumilang\":1,\"id\":\"rep\",\"root\":{\"type\":\"row\",\"children\":["
    "{\"type\":\"repeat\",\"count\":2,\"binding\":{\"lv\":{\"$\":\"levels\",\"ease\":" EASE "}},\"children\":["
    "{\"type\":\"box\",\"id\":\"c\",\"width\":20,\"height\":{\"expr\":\"lv * 2\"}},"
    "{\"type\":\"box\",\"id\":\"t\",\"width\":20,\"height\":{\"expr\":\"lv * 3\"}},"
    "{\"type\":\"box\",\"id\":\"holder\",\"width\":200,\"height\":40,\"children\":["
    "{\"type\":\"box\",\"id\":\"p\",\"width\":10,\"height\":10,\"at\":[{\"expr\":\"lv\"},5]}]}]}]}}";

static const char *const SNAP =
    "{\"lumilang\":1,\"id\":\"snap\",\"root\":{\"type\":\"col\",\"children\":["
    BAR("s", "v", ",\"ease\":{\"duration\":0}") "]}}";

/* A share of a fixed row: as wide as the eased value's percent of it. */
static const char *const SHARED =
    "{\"lumilang\":1,\"id\":\"share\",\"root\":{\"type\":\"row\",\"width\":200,\"height\":20,\"children\":["
    "{\"type\":\"repeat\",\"count\":1,\"binding\":{\"lv\":{\"$\":\"levels\",\"ease\":" EASE "}},\"children\":["
    "{\"type\":\"box\",\"id\":\"w\",\"height\":10,\"width\":{\"expr\":\"lv * 1%\"}}]}]}}";

/* A box placing two children by an eased coordinate each. */
static const char *const PLACED =
    "{\"lumilang\":1,\"id\":\"placed\",\"root\":{\"type\":\"box\",\"width\":200,\"height\":200,\"children\":["
    "{\"type\":\"box\",\"id\":\"px\",\"width\":10,\"height\":10,\"at\":[{\"$\":\"x\",\"ease\":" EASE "},50]},"
    "{\"type\":\"box\",\"id\":\"py\",\"width\":10,\"height\":10,\"at\":[50,{\"$\":\"y\",\"ease\":" EASE "}]}]}}";

static int bar(const char *id)
{
    lv_obj_t *object = by_id(lv_screen_active(), id);
    return object ? (int) lv_bar_get_value(object) : -1;
}

static int tall(const char *id)
{
    lv_obj_t *object = by_id(lv_screen_active(), id);
    return object ? (int) lv_obj_get_height(object) : -1;
}

static int left(const char *id)
{
    lv_obj_t *object = by_id(lv_screen_active(), id);
    int32_t x, y;
    return lvmock_align_of(object, &x, &y) ? (int) x : -1;
}

static bool load(const char *doc, const char *state)
{
    lumilang_report_t report;
    render_t built = render(doc, state, &report);
    return rebuilt(&built);
}

static void bars(void)
{
    world();
    snprintf(got, sizeof got, "nothing was built");
    expect("the document builds", load(BARS, "{\"level\":0,\"plain\":10,\"other\":0,\"show\":1}"));
    snprintf(got, sizeof got, "%d animation(s) with nothing retargeted", lvmock_sweeps());
    expect("a document at rest sweeps nothing", lvmock_sweeps() == 0);

    /* Each bar spells its own `ease`, so each is its own eased binding: a, b and the one in the shown node. */
    load(BARS, "{\"level\":50,\"plain\":10,\"other\":0,\"show\":1}");
    snprintf(got, sizeof got, "%d animation(s) for three eased bindings retargeted; the plain one and the unmoved eased one sweep none",
             lvmock_sweeps());
    expect("one animation per eased binding that moved", lvmock_sweeps() == 3);
    snprintf(got, sizeof got, "a %d, b %d, g %d at the first frame; want 0", bar("a"), bar("b"), bar("g"));
    expect("a sweep starts from where the value was", !bar("a") && !bar("b") && !bar("g"));

    lvmock_sweep_to(0, 512);
    snprintf(got, sizeof got, "frame of the first: a %d, b %d, g %d, c %d, d %d; want 25 0 0 10 0", bar("a"), bar("b"),
             bar("g"), bar("c"), bar("d"));
    expect("a frame moves the reader of its own binding", bar("a") == 25);
    expect("and the others stay where their own sweeps are", !bar("b") && !bar("g") && bar("c") == 10 && !bar("d"));
    lvmock_sweep_to(1, 512);
    lvmock_sweep_to(2, 256);
    snprintf(got, sizeof got, "frames of the others: a %d, b %d, g %d; want 25 25 12/13", bar("a"), bar("b"), bar("g"));
    expect("a binding under a node that shows is a reader too", bar("a") == 25 && bar("b") == 25 && (bar("g") == 12 || bar("g") == 13));

    /* "A value arriving mid-sweep sweeps on from where it is": 25 now, 75 wanted, so halfway is 50. */
    load(BARS, "{\"level\":75,\"plain\":10,\"other\":0,\"show\":1}");
    snprintf(got, sizeof got, "after a retarget at 25: a %d, %d animation(s); want 25, 3", bar("a"), lvmock_sweeps());
    expect("a retarget starts from where the value is, and replaces the sweep", bar("a") == 25 && lvmock_sweeps() == 3);
    lvmock_sweep_to(lvmock_sweeps() - 3, 512);
    snprintf(got, sizeof got, "halfway to 75 from 25: a %d; want 50", bar("a"));
    expect("and the reader goes on from there", bar("a") == 50);
    lvmock_sweep_to(lvmock_sweeps() - 3, 1024);
    snprintf(got, sizeof got, "at the end: a %d; want 75", bar("a"));
    expect("the end of the sweep is the target", bar("a") == 75);
}

static void parked(void)
{
    world();
    load(BARS, "{\"level\":0,\"plain\":10,\"other\":0,\"show\":0}");
    load(BARS, "{\"level\":50,\"plain\":10,\"other\":0,\"show\":0}");
    lvmock_sweep_to(0, 512);
    snprintf(got, sizeof got, "a %d, with the node hidden", bar("a"));
    expect("the readers outside a hidden node still sweep", bar("a") == 25);
    for (int index = 0; index < lvmock_sweeps(); index++) lvmock_sweep_to(index, 1024);
    load(BARS, "{\"level\":50,\"plain\":10,\"other\":0,\"show\":1}");
    snprintf(got, sizeof got, "g %d after the sweep finished while it was hidden; want 50", bar("g"));
    expect("a node shown after the sweep shows the value it ended on", bar("g") == 50);
}

static void instances(void)
{
    world();
    load(REPEATED, "{\"levels\":[10,10]}");
    snprintf(got, sizeof got, "heights %d and %d; want 20 and 20", tall("c_0"), tall("c_1"));
    expect("each instance reads its own entry", tall("c_0") == 20 && tall("c_1") == 20);
    load(REPEATED, "{\"levels\":[40,10]}");
    snprintf(got, sizeof got, "%d animation(s) for one instance retargeted of two", lvmock_sweeps());
    expect("one animation per eased instance that moved", lvmock_sweeps() == 1);
    lvmock_sweep_to(0, 512);
    snprintf(got, sizeof got, "halfway: heights %d and %d, triple %d; want 50 and 20, 75", tall("c_0"), tall("c_1"), tall("t_0"));
    expect("an expression reading an eased name reads the eased value, in its own instance", tall("c_0") == 50 && tall("c_1") == 20);
    expect("and every expression reading it, by the one animation", tall("t_0") == 75 && tall("t_1") == 30);
    snprintf(got, sizeof got, "positions %d and %d; want -50 and -80 (centre at lv %% of 200 wide)", left("p_0"), left("p_1"));
    expect("a position reading it too: `at` puts the centre at that percent of the box", left("p_0") == -50 && left("p_1") == -80);
    lvmock_sweep_to(0, 1024);
    snprintf(got, sizeof got, "at the end: heights %d and %d; want 80 and 20", tall("c_0"), tall("c_1"));
    expect("and the target at the end of it", tall("c_0") == 80 && tall("c_1") == 20);

    load(REPEATED, "{\"levels\":[40,30]}");
    lvmock_sweep_to(lvmock_sweeps() - 1, 512);
    snprintf(got, sizeof got, "second instance halfway: heights %d and %d; want 80 and 40", tall("c_0"), tall("c_1"));
    expect("the other instance sweeps alone", tall("c_0") == 80 && tall("c_1") == 40);
}

static int top(const char *id)
{
    int32_t x, y;
    return lvmock_align_of(by_id(lv_screen_active(), id), &x, &y) ? (int) y : -1;
}

static void snapped(void)
{
    world();
    load(SNAP, "{\"v\":0}");
    load(SNAP, "{\"v\":60}");
    snprintf(got, sizeof got, "%d animation(s), bar at %d; want none and 60", lvmock_sweeps(), bar("s"));
    expect("an ease of 0 ms snaps: no sweep, the target at once", lvmock_sweeps() == 0 && bar("s") == 60);
}

static int wide(const char *id)
{
    lv_obj_t *object = by_id(lv_screen_active(), id);
    return object ? (int) lv_obj_get_width(object) : -1;
}

static void shared(void)
{
    world();
    load(SHARED, "{\"levels\":[10]}");
    snprintf(got, sizeof got, "width %d; want 20 (10 %% of 200)", wide("w_0"));
    expect("a share of its row", wide("w_0") == 20);
    load(SHARED, "{\"levels\":[50]}");
    lvmock_sweep_to(0, 512);
    snprintf(got, sizeof got, "halfway: width %d; want 60 (30 %% of 200)", wide("w_0"));
    expect("an eased share is placed with its box through the sweep", wide("w_0") == 60);
}

static void placed(void)
{
    world();
    load(PLACED, "{\"x\":0,\"y\":0}");
    load(PLACED, "{\"x\":50,\"y\":0}");
    snprintf(got, sizeof got, "%d animation(s) for one coordinate moved", lvmock_sweeps());
    expect("only the coordinate that moved sweeps", lvmock_sweeps() == 1);
    lvmock_sweep_to(0, 512);
    snprintf(got, sizeof got, "halfway: x %d, y %d; want -50 (centre at 25 %% of 200) and 0", left("px"), top("px"));
    expect("an eased x coordinate places the widget through the sweep", left("px") == -50 && top("px") == 0);
    load(PLACED, "{\"x\":50,\"y\":80}");
    lvmock_sweep_to(lvmock_sweeps() - 1, 512);
    snprintf(got, sizeof got, "halfway: x %d y %d of the second, x %d y %d of the first; want 0 and -20, then -50 and 0 (left where its own frame put it)", left("py"), top("py"),
             left("px"), top("px"));
    expect("an eased y coordinate does too, and moves only its own widget", left("py") == 0 && top("py") == -20 && left("px") == -50 && top("px") == 0);
}

RUN_ALL(bars, parked, instances, snapped, placed, shared)
