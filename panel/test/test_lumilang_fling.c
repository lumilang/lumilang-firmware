/* UI-91: a `fling` release carries on at the finger's speed over its last 100 ms (capped at 2.5 ranges a second), decaying as
 * e^(-t/325 ms) to rest `speed x 325 ms` on, snapped to `step`; the frames land on it and drag_end reports once. Frames are
 * delivered by hand; the numbers come from SPEC "Springs, thresholds and flings". @req UI-91 */
#include <math.h>

#include "lumilang_test_util.h"

static char got[320];
static int s_reports;
static double s_value;
static char s_verb[40], s_key[40];

static void on_value(const char *verb, const char *from, double value)
{
    s_reports++;
    s_value = value;
    snprintf(s_verb, sizeof s_verb, "%s", verb);
    snprintf(s_key, sizeof s_key, "%s", from);
}

/* A 200 px track, 5 value units to the pixel, a step of 10, flung on release; a bar shows the key it writes. */
static const char *const DOC =
    "{\"lumilang\":1,\"id\":\"fling\",\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\":\"box\",\"id\":\"track\",\"width\":200,\"height\":20,\"drag\":{\"x\":{\"set\":\"lv\",\"min\":0,\"max\":1000,"
    "\"step\":10},\"start\":\"press\",\"release\":\"fling\"},\"on\":{\"drag-end\":\"track.end\"}},"
    "{\"type\":\"bar\",\"id\":\"level\",\"height\":\"6mm\",\"value\":{\"$\":\"lv\",\"min\":0,\"max\":1000}}]}}";

#define TAU 325.0

static lv_obj_t *track(void)
{
    return by_id(lv_screen_active(), "track");
}

static int shown(void)
{
    return (int) lv_bar_get_value(by_id(lv_screen_active(), "level"));
}

static void boot_track(void)
{
    world();
    lumilang_report_t report;
    render_t built = render(DOC, "{\"lv\":0}", &report);
    check("setup: the document built", rebuilt(&built), "nothing was built");
    listen_events(NULL, on_value);
    s_reports = 0;
}

/* The finger down at `x`, then a move every `gap` ms to each of `positions`, lifted where the last one is `lift_after` ms on. */
static void swipe(int32_t first, const int32_t *positions, int count, uint32_t gap, uint32_t lift_after)
{
    uint32_t now = 1000;
    lvmock_tick(now);
    lvmock_point(first, 5);
    lvmock_fire(track(), LV_EVENT_PRESSED);
    for (int index = 0; index < count; index++) {
        now += gap;
        lvmock_tick(now);
        lvmock_point(positions[index], 5);
        lvmock_fire(track(), LV_EVENT_PRESSING);
    }
    lvmock_tick(now + lift_after);
    lvmock_fire(track(), LV_EVENT_RELEASED);
}

/* The spec's value `elapsed` ms into a fling from `from` to `rest` that takes `length` ms: the decay e^(-t/tau),
 * rescaled so the last frame lands on the rest. */
static double decay(double from, double rest, double elapsed, double length)
{
    return from + (rest - from) * (1 - exp(-elapsed / TAU)) / (1 - exp(-length / TAU));
}

static void carried_on(void)
{
    boot_track();
    const int32_t positions[] = { 105, 109, 113 };
    swipe(101, positions, 3, 20, 0);   /* 505, 525, 545, 565: 1 unit a ms over the last 100 ms, lifted at 565 */
    snprintf(got, sizeof got, "%d sweep(s), %d report(s), the bar at %d", lvmock_sweeps(), s_reports, shown());
    expect("a flung release starts one sweep, reports nothing yet, and leaves the value where it lifted",
           lvmock_sweeps() == 1 && s_reports == 0 && shown() == 565);

    /* 565 + 1 unit/ms x 325 ms = 890, already on a step of 10. */
    int32_t length = lvmock_sweep_end(0);
    snprintf(got, sizeof got, "the sweep runs %d ms", (int) length);
    expect("and runs for some time", length > 0);
    bool on_the_decay = true, shrinking = true;
    int previous = 565, previous_step = 1 << 20, frames = 0;
    for (int32_t elapsed = 33; elapsed < length; elapsed += 33, frames++) {   /* a frame every 33 ms */
        lvmock_sweep_to(0, elapsed);
        double want = decay(565, 890, elapsed, length);
        on_the_decay &= fabs(shown() - want) <= 1.0;
        shrinking &= shown() >= previous && shown() - previous <= previous_step + 1;
        previous_step = shown() - previous;
        previous = shown();
        if (!on_the_decay || !shrinking) {
            snprintf(got, sizeof got, "%d ms in: the bar at %d (decay %.1f), a step of %d after one of %d", (int) elapsed, shown(), want,
                     previous_step, previous_step);
            break;
        }
    }
    expect("the value follows the decay e^(-t/325 ms), rescaled to land on the rest", on_the_decay && frames > 10);
    expect("and every frame moves it on, by no more than the one before", shrinking && s_reports == 0);

    lvmock_sweep_to(0, length - 1);
    snprintf(got, sizeof got, "the frame before the end reports %d time(s), the bar at %d", s_reports, shown());
    expect("nothing is reported before it lands", s_reports == 0);
    lvmock_sweep_to(0, length);
    snprintf(got, sizeof got, "%d report(s): %s from %s = %g, the bar at %d; want one track.end from lv = 890", s_reports,
             s_verb, s_key, s_value, shown());
    expect("it lands on the rest, and on.drag-end reports it once, from the key",
           shown() == 890 && s_reports == 1 && s_value == 890 && !strcmp(s_verb, "track.end") && !strcmp(s_key, "lv"));
}

static void capped(void)
{
    boot_track();
    const int32_t positions[] = { 11, 21 };
    swipe(0, positions, 2, 10, 0);   /* 0, 55, 105 in 20 ms: 5 units a ms, far over 2.5 ranges a second = 2.5 units a ms */
    int32_t length = lvmock_sweep_end(0);
    lvmock_sweep_to(0, length);
    /* 105 + 2.5 units/ms x 325 ms = 917.5, nearest step of 10 is 920. */
    snprintf(got, sizeof got, "rests at %d with %d report(s) of %g; want 920", shown(), s_reports, s_value);
    expect("a faster finger rests at the cap, 2.5 ranges a second times 325 ms on", shown() == 920 && s_reports == 1 && s_value == 920);
}

static void end_stop(void)
{
    boot_track();
    const int32_t positions[] = { 185, 190 };
    swipe(180, positions, 2, 10, 0);   /* 900, 925, 950 in 20 ms, then 812 units further on: past the end */
    int32_t length = lvmock_sweep_end(0);
    bool inside = true;
    for (int32_t elapsed = 1; elapsed < length; elapsed += length / 7) {
        lvmock_sweep_to(0, elapsed);
        inside &= shown() <= 1000;
    }
    lvmock_sweep_to(0, length);
    snprintf(got, sizeof got, "rests at %d with %d report(s) of %g; want 1000", shown(), s_reports, s_value);
    expect("a fling past the end stops at the end, never beyond it", inside && shown() == 1000 && s_reports == 1 && s_value == 1000);
}

static void stopped_finger(void)
{
    boot_track();
    const int32_t positions[] = { 105, 109, 114 };
    swipe(101, positions, 3, 20, 340);   /* the finger stops at 570 and lifts 340 ms later */
    snprintf(got, sizeof got, "%d sweep(s), %d report(s) of %g, the bar at %d; want none, one of 570", lvmock_sweeps(), s_reports,
             s_value, shown());
    expect("a finger that stopped before lifting stays where it lifted, snapped, reported once",
           lvmock_sweeps() == 0 && shown() == 570 && s_reports == 1 && s_value == 570);
}

static void touched(void)
{
    boot_track();
    const int32_t positions[] = { 105, 109, 113 };
    swipe(101, positions, 3, 20, 0);
    lvmock_sweep_to(0, 500);   /* about 821.9 on the way to 890 */
    snprintf(got, sizeof got, "the bar at %d, %d report(s)", shown(), s_reports);
    expect("setup: the fling is under way", lvmock_sweeps() == 1 && s_reports == 0 && shown() >= 821 && shown() <= 823);
    lvmock_tick(3000);
    lvmock_point(100, 5);
    lvmock_fire(track(), LV_EVENT_PRESSED);
    snprintf(got, sizeof got, "%d sweep(s), %d report(s) of %g; want none, one of 820", lvmock_sweeps(), s_reports, s_value);
    expect("a touch stops it where it stands, snapped, and reports that",
           lvmock_sweeps() == 0 && s_reports == 1 && s_value == 820 && !strcmp(s_verb, "track.end"));
}

static void last_move_in_the_lift(void)
{
    boot_track();
    lvmock_tick(1000);
    lvmock_point(101, 5);
    lvmock_fire(track(), LV_EVENT_PRESSED);
    for (int index = 1; index <= 2; index++) {
        lvmock_tick(1000 + 20 * index);
        lvmock_point(101 + 4 * index, 5);
        lvmock_fire(track(), LV_EVENT_PRESSING);
    }
    lvmock_tick(1060);
    lvmock_point(113, 5);   /* the last 4 px are in the lift's own sample: 505, 525, 545 and 565 at 0, 20, 40, 60 ms */
    lvmock_fire(track(), LV_EVENT_RELEASED);
    lvmock_sweep_to(0, lvmock_sweep_end(0));
    snprintf(got, sizeof got, "rests at %d with %d report(s) of %g; want 890", shown(), s_reports, s_value);
    expect("a flick whose last move is in the lift's own sample is read like any other", shown() == 890 && s_reports == 1 && s_value == 890);
}

RUN_ALL(carried_on, capped, end_stop, stopped_finger, touched, last_move_in_the_lift)
