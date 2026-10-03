/* @req LAB-23
 * @req DEV-20
 *
 * Injected strokes against a touch controller that lies, and an LVGL that
 * reads late. "A click" is what LVGL's indev makes of the reads: a press edge
 * and then a release edge.
 *
 *     cc -Wall -Wextra -Werror -o test_ctrl_stroke test_ctrl_stroke.c \
 *        ../main/ctrl_stroke.c -I../main
 */
#include <stdio.h>

#include "ctrl_stroke.h"

static int fails, checks;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

/* LVGL's side: one indev read per call, edges counted. */
static struct {
    uint32_t now;
    stroke_pt_t hw;            /* what the controller reports */
    bool seen_down;
    int presses, releases;
    int press_x[8], press_y[8];
    int last_x, last_y, rel_x;
    int tapends, holds, swipeends;
} L;

static void world(void)
{
    stroke_reset();
    L = (typeof(L)) { 0 };
    L.now = 1000;
}

static void read_once(void)
{
    stroke_pt_t out;
    if (!stroke_read(L.now, L.hw, &out)) {
        out = L.hw;
    }
    if (out.pressed && !L.seen_down && L.presses < 8) {
        L.press_x[L.presses] = out.x;
        L.press_y[L.presses] = out.y;
        L.presses++;
    }
    if (!out.pressed && L.seen_down) {
        L.releases++;
        L.rel_x = out.x;
    }
    L.seen_down = out.pressed;
    L.last_x = out.x;
    L.last_y = out.y;
    stroke_note_t n;
    if (stroke_take_note(&n)) {
        L.tapends += n.name[0] == 'T';
        L.holds += n.name[5] == 'H';
        L.swipeends += n.name[5] == 'E';
    }
}

static void run(int ms, int step)
{
    for (int t = 0; t < ms; t += step) {
        L.now += step;
        read_once();
    }
}

static void tap_with_stuck_hardware(void)
{
    world();
    L.hw = (stroke_pt_t) { true, 5, 5 };
    run(200, 33);                       /* LVGL is already pressed by the phantom */
    ok(L.presses == 1 && L.releases == 0, "phantom: LVGL starts pressed");

    ok(stroke_push(STROKE_TAP, 100, 50, 0, 0, 0, 0, false), "tap queued");
    run(400, 33);
    ok(L.presses == 2 && L.press_x[1] == 100 && L.press_y[1] == 50,
       "the tap is a fresh press edge at its own point, over a held hardware press");
    ok(L.releases == 2, "and LVGL read its release, after the phantom's own");
    ok(L.tapends == 1, "TAPEND once");
    ok(!L.seen_down, "the phantom no longer reaches LVGL after the stroke");

    L.hw.pressed = false;
    run(100, 33);
    L.hw = (stroke_pt_t) { true, 7, 7 };
    run(100, 33);
    ok(L.seen_down && L.last_x == 7, "a hardware press after the lift passes through again");
}

static void hardware_press_during_stroke(void)
{
    world();
    stroke_push(STROKE_TAP, 100, 50, 0, 0, 0, 0, false);
    run(66, 33);
    L.hw = (stroke_pt_t) { true, 200, 200 };
    run(33, 33);
    ok(L.last_x == 100 && L.last_y == 50, "a finger on the glass does not move the stroke");
    run(400, 33);
    ok(L.presses == 1 && L.releases == 1, "one press and one release");
    ok(!L.seen_down, "and the finger that arrived mid-stroke is ignored until it lifts");
}

static void slow_lvgl(void)
{
    world();
    stroke_push(STROKE_TAP, 30, 40, 0, 0, 0, 0, false);
    L.now += 5000;                      /* LVGL busy; the old 150 ms timer would be long gone */
    read_once();
    ok(L.presses == 1, "a tap queued 5 s ago is still pressed on LVGL's first read");
    L.now += 3400;
    read_once();
    ok(L.releases == 1 && L.tapends == 1, "and released on the read after a 3.4 s stall");

    world();
    stroke_push(STROKE_TAP, 30, 40, 0, 0, 0, 0, false);
    L.now += 33;
    read_once();
    L.now += 100;
    read_once();
    ok(L.seen_down, "released no sooner than 150 ms after the press was read");
    L.now += 60;
    read_once();
    ok(!L.seen_down && L.releases == 1, "released after it");
}

static void queue_in_order(void)
{
    world();
    ok(stroke_push(STROKE_TAP, 1, 1, 0, 0, 0, 0, false), "1");
    ok(stroke_push(STROKE_TAP, 2, 2, 0, 0, 0, 0, false), "2");
    ok(stroke_push(STROKE_TAP, 3, 3, 0, 0, 0, 0, false), "3");
    run(2000, 33);
    ok(L.presses == 3 && L.press_x[0] == 1 && L.press_x[1] == 2 && L.press_x[2] == 3,
       "three taps sent together are three clicks, in order");
    ok(L.releases == 3 && L.tapends == 3, "each with its release and TAPEND");

    world();
    int taken = 0;
    for (int i = 0; i < 20; i++) {
        taken += stroke_push(STROKE_TAP, i, i, 0, 0, 0, 0, false);
    }
    ok(taken < 20 && taken > 0, "a full queue refuses instead of dropping silently");

    world();
    stroke_push(STROKE_DOWN, 10, 10, 0, 0, 0, 0, false);
    for (int i = 0; i < 100; i++) {
        ok(stroke_push(STROKE_MOVE, 20 + i, 10, 0, 0, 0, 0, false), "move accepted");
    }
    stroke_push(STROKE_UP, 0, 0, 0, 0, 0, 0, false);
    run(300, 33);
    ok(L.presses == 1 && L.press_x[0] == 10 && L.releases == 1 && L.rel_x == 119,
       "a MOVE flood coalesces: press where it began, release where it ended");
}

static void held_stroke(void)
{
    world();
    stroke_push(STROKE_DOWN, 10, 10, 0, 0, 0, 0, false);
    stroke_push(STROKE_TAP, 50, 50, 0, 0, 0, 0, false);
    run(1000, 33);
    ok(L.presses == 2 && L.press_x[1] == 50 && L.tapends == 1,
       "a stroke sent while a DOWN is held ends the DOWN first");

    world();
    stroke_push(STROKE_DOWN, 10, 10, 0, 0, 0, 0, false);
    run(29000, 100);
    ok(L.seen_down, "a DOWN is held while its UP is awaited");
    run(2000, 100);
    ok(!L.seen_down && L.releases == 1, "and released after 30 s without one");
}

static void swipe(void)
{
    world();
    stroke_push(STROKE_SWIPE, 0, 100, 200, 100, 200, 100, false);
    int prev = -1;
    bool mono = true;
    for (int t = 0; t < 1000; t += 33) {
        L.now += 33;
        read_once();
        if (L.seen_down) {
            mono = mono && L.last_x >= prev;
            prev = L.last_x;
        }
    }
    ok(mono && prev == 200, "a swipe reaches its far end, never backwards");
    ok(L.presses == 1 && L.releases == 1 && L.rel_x == 200, "released at the end");
    ok(L.holds == 1 && L.swipeends == 1, "SWIPEHOLD then SWIPEEND, once each");
}

static void stuck(void)
{
    world();
    stroke_pt_t down = { true, 3, 4 }, up = { false, 0, 0 };
    unsigned s = 0;
    ok(!stroke_stuck(1000, down, &s), "first press");
    ok(!stroke_stuck(60999, down, &s), "59.999 s is not stuck");
    ok(stroke_stuck(61000, down, &s) && s == 60, "60 s is, and says so");
    ok(!stroke_stuck(120000, down, &s), "once per press");
    ok(!stroke_stuck(120100, up, &s), "lifted");
    ok(!stroke_stuck(121000, down, &s), "pressed again");
    ok(stroke_stuck(181000, down, &s), "and warned again");
}

int main(void)
{
    tap_with_stuck_hardware();
    hardware_press_during_stroke();
    slow_lvgl();
    queue_in_order();
    held_stroke();
    swipe();
    stuck();
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
