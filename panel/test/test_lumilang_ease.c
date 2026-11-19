/* UI-49: an eased binding is one sweep, and each frame of it moves every widget that reads that binding and no other.
 * Frames are delivered by hand: the sweep runs 0..1024 along its curve, so p = 512 is halfway whatever the curve.
 * Expectations come from SPEC, "A binding may ease its own value" ("every expression ... reading that entry's name reads the eased value", "the
 * device keeps one animation per eased binding (per `repeat` instance), however many widgets read it", "a value
 * arriving mid-sweep sweeps on from where it is"). @req UI-49 */
#include <math.h>
#include <stdlib.h>

#include "lumilang_math.h"
#include "lumilang_records_rig.h"

static char got[160];

#define EASE "{\"timing-function\":\"linear\",\"duration\":400}"
/* 200 px wide, as a bar hugs nothing: its fill is a whole number of pixels to read the value off, 2 to a unit. */
#define BAR(id, key, ease) \
    "{\"type\":\"bar\",\"id\":\"" id "\",\"width\":200,\"height\":\"6mm\",\"value\":{\"$\":\"" key "\",\"min\":0,\"max\":100" ease "}}"

/* Two bars on one eased key, one plain bar, a bar on a second eased key, and one more under a node the key gates. */
static const char *const BARS =
    "{\"lumilang\":1,\"id\":\"ease\",\"root\":{\"type\":\"col\",\"width\":\"fill\",\"height\":\"fill\",\"children\":["
    BAR("a", "level", ",\"ease\":" EASE) "," BAR("b", "level", ",\"ease\":" EASE) ","
    BAR("c", "plain", "") "," BAR("d", "other", ",\"ease\":" EASE) ","
    "{\"type\":\"box\",\"id\":\"gate\",\"hidden\":\"{show == 0}\",\"children\":["
    BAR("g", "level", ",\"ease\":" EASE) "]}]}}";

/* Two instances of one eased entry, each box as tall as twice what its instance reads. */
static const char *const REPEATED =
    "{\"lumilang\":1,\"id\":\"rep\",\"root\":{\"type\":\"row\",\"children\":["
    "{\"type\":\"repeat\",\"count\":2,\"binding\":{\"lv\":{\"$\":\"levels\",\"ease\":" EASE "}},\"children\":["
    "{\"type\": \"box\", \"id\": \"c\", \"width\": 20, \"height\": \"{lv * 2}\"},"
    "{\"type\": \"box\", \"id\": \"t\", \"width\": 20, \"height\": \"{lv * 3}\"},"
    "{\"type\":\"box\",\"id\":\"holder\",\"width\":200,\"height\":40,\"children\":["
    "{\"type\": \"box\", \"id\": \"p\", \"width\": 10, \"height\": 10, \"at\": [\"{lv}\", 5]}]}]}]}}";

static const char *const SNAP =
    "{\"lumilang\":1,\"id\":\"snap\",\"root\":{\"type\":\"col\",\"children\":["
    BAR("s", "v", ",\"ease\":{\"duration\":0}") "]}}";

/* A share of a fixed row: as wide as the eased value's percent of it. */
static const char *const SHARED =
    "{\"lumilang\":1,\"id\":\"share\",\"root\":{\"type\":\"row\",\"width\":200,\"height\":20,\"children\":["
    "{\"type\":\"repeat\",\"count\":1,\"binding\":{\"lv\":{\"$\":\"levels\",\"ease\":" EASE "}},\"children\":["
    "{\"type\": \"box\", \"id\": \"w\", \"height\": 10, \"width\": \"{lv * 1%}\"}]}]}}";

/* A box placing two children by an eased coordinate each. */
static const char *const PLACED =
    "{\"lumilang\":1,\"id\":\"placed\",\"root\":{\"type\":\"box\",\"width\":200,\"height\":200,\"children\":["
    "{\"type\":\"box\",\"id\":\"px\",\"width\":10,\"height\":10,\"at\":[{\"$\":\"x\",\"ease\":" EASE "},50]},"
    "{\"type\":\"box\",\"id\":\"py\",\"width\":10,\"height\":10,\"at\":[50,{\"$\":\"y\",\"ease\":" EASE "}]}]}}";

/* A bar on a follow ease: a steady cadence sweeps for its period, anything else for the value role's 300 ms. */
static const char *const FOLLOW =
    "{\"lumilang\":1,\"id\":\"follow\",\"root\":{\"type\":\"col\",\"children\":["
    BAR("f", "v", ",\"ease\":\"follow\"") "]}}";

static lumilang_report_t report;

/* On the records build a bar's value is read off its drawn fill, a place off its record's box against its parent's. */
static int bar(const char *id)
{
    return (int) rig_bar(id, 0, 100);
}

static int tall(const char *id)
{
    lumilang_dump_record_t row;
    return rig_record(id, &row) ? (int) (row.area.y2 - row.area.y1 + 1) : -1;
}

static int wide(const char *id)
{
    return (int) rig_width(id);
}

/* Where the record's centre sits from its parent's centre, along x or y: what `at` places. */
static int offset(const char *id, bool along_y)
{
    int32_t x, y;
    return rig_offset(id, &x, &y) ? (int) (along_y ? y : x) : -1;
}

static int left(const char *id)
{
    return offset(id, false);
}

static int top(const char *id)
{
    return offset(id, true);
}

/* `doc` with `state`, then a frame; whether it is up. Sweeps move only by rig_sweep_to(). */
static bool load(const char *doc, const char *state)
{
    bool built = lumilang_load(doc, state, &report) == ESP_OK;
    rig_run(rig_now() + 5);
    return built;
}

static void boot(void)
{
    world();
    rig_sweeps_by_hand();
}

static void bars(void)
{
    boot();
    snprintf(got, sizeof got, "nothing was built");
    expect("the document builds", load(BARS, "{\"level\":0,\"plain\":10,\"other\":0,\"show\":1}"));
    snprintf(got, sizeof got, "%d animation(s) with nothing retargeted", rig_sweeps());
    expect("a document at rest sweeps nothing", rig_sweeps() == 0);

    /* Each bar spells its own `ease`, so each is its own eased binding: a, b and the one in the shown node. */
    load(BARS, "{\"level\":50,\"plain\":10,\"other\":0,\"show\":1}");
    snprintf(got, sizeof got, "%d animation(s) for three eased bindings retargeted; the plain one and the unmoved eased one sweep none",
             rig_sweeps());
    expect("one animation per eased binding that moved", rig_sweeps() == 3);
    snprintf(got, sizeof got, "a %d, b %d, g %d at the first frame; want 0", bar("a"), bar("b"), bar("g"));
    expect("a sweep starts from where the value was", !bar("a") && !bar("b") && !bar("g"));

    rig_sweep_to(0, 512);
    snprintf(got, sizeof got, "frame of the first: a %d, b %d, g %d, c %d, d %d; want 25 0 0 10 0", bar("a"), bar("b"),
             bar("g"), bar("c"), bar("d"));
    expect("a frame moves the reader of its own binding", bar("a") == 25);
    expect("and the others stay where their own sweeps are", !bar("b") && !bar("g") && bar("c") == 10 && !bar("d"));
    rig_sweep_to(1, 512);
    rig_sweep_to(2, 256);
    snprintf(got, sizeof got, "frames of the others: a %d, b %d, g %d; want 25 25 12/13", bar("a"), bar("b"), bar("g"));
    expect("a binding under a node that shows is a reader too", bar("a") == 25 && bar("b") == 25 && (bar("g") == 12 || bar("g") == 13));

    /* "A value arriving mid-sweep sweeps on from where it is": 25 now, 75 wanted, so halfway is 50. */
    load(BARS, "{\"level\":75,\"plain\":10,\"other\":0,\"show\":1}");
    snprintf(got, sizeof got, "after a retarget at 25: a %d, %d animation(s); want 25, 3", bar("a"), rig_sweeps());
    expect("a retarget starts from where the value is, and replaces the sweep", bar("a") == 25 && rig_sweeps() == 3);
    rig_sweep_to(rig_sweeps() - 3, 512);
    snprintf(got, sizeof got, "halfway to 75 from 25: a %d; want 50", bar("a"));
    expect("and the reader goes on from there", bar("a") == 50);
    rig_sweep_to(rig_sweeps() - 3, 1024);
    snprintf(got, sizeof got, "at the end: a %d; want 75", bar("a"));
    expect("the end of the sweep is the target", bar("a") == 75);
}

static void parked(void)
{
    boot();
    load(BARS, "{\"level\":0,\"plain\":10,\"other\":0,\"show\":0}");
    load(BARS, "{\"level\":50,\"plain\":10,\"other\":0,\"show\":0}");
    rig_sweep_to(0, 512);
    snprintf(got, sizeof got, "a %d, with the node hidden", bar("a"));
    expect("the readers outside a hidden node still sweep", bar("a") == 25);
    for (int index = 0; index < rig_sweeps(); index++) rig_sweep_to(index, 1024);
    load(BARS, "{\"level\":50,\"plain\":10,\"other\":0,\"show\":1}");
    snprintf(got, sizeof got, "g %d after the sweep finished while it was hidden; want 50", bar("g"));
    expect("a node shown after the sweep shows the value it ended on", bar("g") == 50);
}

static void instances(void)
{
    boot();
    load(REPEATED, "{\"levels\":[10,10]}");
    snprintf(got, sizeof got, "heights %d and %d; want 20 and 20", tall("c_0"), tall("c_1"));
    expect("each instance reads its own entry", tall("c_0") == 20 && tall("c_1") == 20);
    load(REPEATED, "{\"levels\":[40,10]}");
    snprintf(got, sizeof got, "%d animation(s) for one instance retargeted of two", rig_sweeps());
    expect("one animation per eased instance that moved", rig_sweeps() == 1);
    rig_sweep_to(0, 512);
    snprintf(got, sizeof got, "halfway: heights %d and %d, triple %d; want 50 and 20, 75", tall("c_0"), tall("c_1"), tall("t_0"));
    expect("an expression reading an eased name reads the eased value, in its own instance", tall("c_0") == 50 && tall("c_1") == 20);
    expect("and every expression reading it, by the one animation", tall("t_0") == 75 && tall("t_1") == 30);
    snprintf(got, sizeof got, "positions %d and %d; want -50 and -80 (centre at lv %% of 200 wide)", left("p_0"), left("p_1"));
    expect("a position reading it too: `at` puts the centre at that percent of the box", left("p_0") == -50 && left("p_1") == -80);
    rig_sweep_to(0, 1024);
    snprintf(got, sizeof got, "at the end: heights %d and %d; want 80 and 20", tall("c_0"), tall("c_1"));
    expect("and the target at the end of it", tall("c_0") == 80 && tall("c_1") == 20);

    load(REPEATED, "{\"levels\":[40,30]}");
    rig_sweep_to(rig_sweeps() - 1, 512);
    snprintf(got, sizeof got, "second instance halfway: heights %d and %d; want 80 and 40", tall("c_0"), tall("c_1"));
    expect("the other instance sweeps alone", tall("c_0") == 80 && tall("c_1") == 40);
}

static void snapped(void)
{
    boot();
    load(SNAP, "{\"v\":0}");
    load(SNAP, "{\"v\":60}");
    snprintf(got, sizeof got, "%d animation(s), bar at %d; want none and 60", rig_sweeps(), bar("s"));
    expect("an ease of 0 ms snaps: no sweep, the target at once", rig_sweeps() == 0 && bar("s") == 60);
}

static void shared(void)
{
    boot();
    load(SHARED, "{\"levels\":[10]}");
    snprintf(got, sizeof got, "width %d; want 20 (10 %% of 200)", wide("w_0"));
    expect("a share of its row", wide("w_0") == 20);
    load(SHARED, "{\"levels\":[50]}");
    rig_sweep_to(0, 512);
    snprintf(got, sizeof got, "halfway: width %d; want 60 (30 %% of 200)", wide("w_0"));
    expect("an eased share is placed with its box through the sweep", wide("w_0") == 60);
}

static void placed(void)
{
    boot();
    load(PLACED, "{\"x\":0,\"y\":0}");
    load(PLACED, "{\"x\":50,\"y\":0}");
    snprintf(got, sizeof got, "%d animation(s) for one coordinate moved", rig_sweeps());
    expect("only the coordinate that moved sweeps", rig_sweeps() == 1);
    rig_sweep_to(0, 512);
    snprintf(got, sizeof got, "halfway: x %d, y %d; want -50 (centre at 25 %% of 200) and 0", left("px"), top("px"));
    expect("an eased x coordinate places the widget through the sweep", left("px") == -50 && top("px") == 0);
    load(PLACED, "{\"x\":50,\"y\":80}");
    rig_sweep_to(rig_sweeps() - 1, 512);
    snprintf(got, sizeof got, "halfway: x %d y %d of the second, x %d y %d of the first; want 0 and -20, then -50 and 0 (left where its own frame put it)", left("py"), top("py"),
             left("px"), top("px"));
    expect("an eased y coordinate does too, and moves only its own widget", left("py") == 0 && top("py") == -20 && left("px") == -50 && top("px") == 0);
}

/* fixed_sweep() against the exact sweep in 64 bits at both ends of every scale a slot is read on (SPEC): a reading held at
 * 2^29 steps, a size of 4096 px or 32767 hundredths, a `rotate` and an `at` of any finite number, a name to +-3.4e38.
 * Each pair shares the shift a retarget picks; p runs the curve to 1300, an overshoot's peak. @req UI-49 */
static int64_t swept(int64_t from, int64_t to, int64_t p)
{
    int64_t number = from * 1024 + (to - from) * p, whole = number / 1024, rest = number % 1024;
    return whole + (2 * (rest < 0 ? -rest : rest) >= 1024 ? (number < 0 ? -1 : 1) : 0);
}

/* The shift a slot holds `from` and `to` at: 0 for a whole-number reader, else the finer both keep, as a retarget picks. */
static int pair_shift(bool whole, double from, double to)
{
    if (whole) return 0;
    int a = fixed_sweep_shift((float) from), b = fixed_sweep_shift((float) to);
    return a < b ? a : b;
}

/* One pair swept over the curve against swept(); false, `got` saying where. */
static bool pair_holds(bool whole, double from, double to, int *cases)
{
    static const int32_t P[] = { 0, 1, 512, 1023, 1024, 1300 };
    int shift = pair_shift(whole, from, to);
    int64_t f = llround(ldexp(whole ? from : (float) from, shift)), t = llround(ldexp(whole ? to : (float) to, shift));
    if (llabs(f) > (1 << 29) || llabs(t) > (1 << 29)) {
        snprintf(got, sizeof got, "%g -> %g at shift %d is %lld -> %lld steps, past 2^29", from, to, shift, (long long) f, (long long) t);
        return false;
    }
    for (size_t k = 0; k < sizeof P / sizeof P[0]; k++) {
        int64_t want = swept(f, t, P[k]), have = fixed_sweep((int32_t) f, (int32_t) t, P[k]);
        ++*cases;
        if (have != want) {
            snprintf(got, sizeof got, "%g -> %g at shift %d, p %d: %lld, want %lld", from, to, shift, P[k], (long long) have,
                     (long long) want);
            return false;
        }
    }
    return true;
}

static void ranges(void)
{
    static const struct { const char *scale; bool whole; double v[8]; int n; } SCALES[] = {
        { "a reading (its own grid)", true, { 536870912.0, -536870912.0, 536870911.0, 1.0, 0.0, -7.0 }, 6 },
        { "a size (whole px or hundredths)", true, { 4096.0, -4096.0, 32767.0, -32767.0, 1.0, 0.0 }, 6 },
        { "a turn (its own scale)", false, { 0.0, 359.99, -720.0, 131071.0, 131072.0, 1e6, 1e30, -3.4e38 }, 8 },
        { "an at coordinate (its own scale)", false, { 0.0, 100.0, -1e6, 33.333, 1e30, -1e30, 50.0 }, 7 },
        { "a name (its own scale)", false, { 3.4e38, -3.4e38, 1e-30, -1e-30, 0.001, 1.0, 0.0 }, 7 },
    };
    for (size_t at = 0; at < sizeof SCALES / sizeof SCALES[0]; at++) {
        int cases = 0;
        bool holds = true;
        got[0] = '\0';
        for (int a = 0; a < SCALES[at].n && holds; a++)
            for (int b = 0; b < SCALES[at].n && holds; b++)
                holds = pair_holds(SCALES[at].whole, SCALES[at].v[a], SCALES[at].v[b], &cases);
        char what[96];
        snprintf(what, sizeof what, "the sweep holds %s exactly in 32 bits (%d cases)", SCALES[at].scale, cases);
        expect(what, holds && cases > 0);
    }
}

/* A slot keeps the tick's low 24 bits: 4 h 40 min is 2^24 ms + 22,784 ms, so a cadence of 22,784 ms is what it
 * would read if the gap were not held (ease_tick()). */
#define CADENCE_MS 22784u
#define LATE_MS (((4u * 60u) + 40u) * 60u * 1000u)

/* First: a sweep runs with the clock until a test takes sweeps by hand (rig_sweeps_by_hand()), for the rest of the run. */
static void late(void)
{
    world();
    uint32_t start = rig_now();
    load(FOLLOW, "{\"v\":0}");
    rig_run(start + CADENCE_MS);
    load(FOLLOW, "{\"v\":10}");
    rig_run(start + 2 * CADENCE_MS);
    load(FOLLOW, "{\"v\":20}");
    rig_run(rig_now() + 400);
    snprintf(got, sizeof got, "f %d 400 ms into the second retarget on the cadence; want under 20", bar("f"));
    expect("a steady cadence sweeps for the follow period", bar("f") >= 10 && bar("f") < 20);
    rig_run(start + 2 * CADENCE_MS + 2000);
    rig_run(start + 2 * CADENCE_MS + LATE_MS);
    load(FOLLOW, "{\"v\":30}");
    int first = bar("f");
    rig_run(rig_now() + 400);
    snprintf(got, sizeof got, "f %d at the retarget 4 h 40 min later, %d 400 ms on; want 20 or 21, then 30", first, bar("f"));
    expect("a retarget 4 h 40 min later starts where the value rests", first == 20 || first == 21);
    expect("and sweeps for the value role, not a follow period it never had", bar("f") == 30);
}

RUN_ALL(late, bars, parked, instances, snapped, placed, shared, ranges)
