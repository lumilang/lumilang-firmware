/* @req HW-277. The press rule of an XPT2046 (xpt2046_press.h) on a modelled glass: every corner needs about the same press, noise
 * at rest never presses, a release ends after XPT2046_LIFT_SAMPLES and moves
 * nothing, and a drag that loses contact for a moment is no tap. Plate resistances are assumed (250..850 ohm), never measured.
 *
 *   cc -Wall -Wextra -Werror -o test_xpt2046_press test_xpt2046_press.c ../main/gesture.c ../main/wake_source.c \
 *        -I../../components/board_io/include -I../main -I../../lumilang/include -lm && ./test_xpt2046_press
 *   ./test_xpt2046_press LOG    a real panel's `touch spi cs=G ... press=1` lines, and what the rule makes of them */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gesture.h"
#include "xpt2046_press.h"

#define PLACES 5
static const char *const PLACE_NAMES[PLACES] = {"X- Y+", "X+ Y+", "X- Y-", "X+ Y-", "middle"};
static const double PLACE_X[PLACES] = {.13, .90, .13, .90, .51}, PLACE_Y[PLACES] = {.87, .87, .20, .20, .54};   /* square centres on 240x320 */
static const double PLATES[4][2] = {{300, 600}, {600, 300}, {250, 850}, {500, 500}};

static int s_failed, s_checked;
static void check(bool holds, const char *what)
{
    s_checked++;
    if (!holds) {
        s_failed++;
        printf("  FAIL  %s\n", what);
    }
}

typedef struct { int z, x, y; } reading_t;
typedef struct { double plate_x, plate_y, noise, burst_share, burst; } glass_t;

static double uniform(void) { return (rand() + 1.0) / (RAND_MAX + 2.0); }

static int count_of(const glass_t *glass, double level)
{
    level += glass->noise * sqrt(-2 * log(uniform())) * cos(6.283185307 * uniform());
    level += uniform() < glass->burst_share ? glass->burst * (2 * uniform() - 1) : 0;
    return level < 0 ? 0 : level > 4095 ? 4095 : (int) (level + .5);
}

static reading_t untouched(const glass_t *glass)
{
    return (reading_t) {xpt2046_level(count_of(glass, 3), count_of(glass, 4091)), 50 + (int) (3990 * uniform()), 50 + (int) (3990 * uniform())};
}

static reading_t touched(const glass_t *glass, int place, double contact)
{
    double lower = glass->plate_x * PLACE_X[place], whole = lower + contact + glass->plate_y * (1 - PLACE_Y[place]);
    return (reading_t) {xpt2046_level(count_of(glass, 4095 * lower / whole), count_of(glass, 4095 * (lower + contact) / whole)),
                        count_of(glass, 4095 * PLACE_X[place]), count_of(glass, 4095 * PLACE_Y[place])};
}

static xpt2046_touch_t judge(xpt2046_rule_t *press, reading_t reading) { return xpt2046_press(press, reading.z, reading.x, reading.y); }

static xpt2046_rule_t rested(const glass_t *glass)
{
    xpt2046_rule_t press = {0};
    for (int sample = 0; sample < 200; sample++) {
        judge(&press, untouched(glass));
    }
    return press;
}

/* The largest contact felt in nine samples of ten; `before`: by z >= 400 alone, the rule until HW-277. */
static double lightest(const glass_t *glass, int place, bool before)
{
    double felt = 0;
    for (double contact = 100; contact < 60000; contact *= 1.05) {
        xpt2046_rule_t press = rested(glass);
        int down = 0;
        for (int sample = 0; sample < 200; sample++) {
            reading_t reading = touched(glass, place, contact);
            down += before ? xpt2046_on_glass(reading.x, reading.y) && reading.z >= XPT2046_STRONG : judge(&press, reading) == XPT2046_DOWN;
        }
        felt = down >= 180 ? contact : felt;
    }
    return felt;
}

static void test_every_place_alike(void)
{
    for (int plates = 0; plates < 4; plates++) {
        const glass_t glass = {PLATES[plates][0], PLATES[plates][1], 3, 0, 0};
        double least = 1e9, most = 0, least_before = 1e9, most_before = 0;
        for (int place = 0; place < PLACES; place++) {
            double now = lightest(&glass, place, false), before = lightest(&glass, place, true);
            printf("  plates %.0f/%.0f %-6s contact felt up to %5.0f ohm, by z >= 400 %5.0f\n", glass.plate_x, glass.plate_y, PLACE_NAMES[place], now, before);
            check(now >= before * .94, "no place needs a harder press than before");
            least = fmin(least, now), most = fmax(most, now), least_before = fmin(least_before, before), most_before = fmax(most_before, before);
        }
        check(least >= 2.3 * least_before, "the hardest place takes 2.3 times the contact it did");
        check(most <= 1.06 * most_before && most / least < 3, "none is looser than the loosest was, and the places are within 3 of each other");
    }
}

static void test_rest_never_presses(void)
{
    const glass_t noises[] = {{300, 600, 3, 0, 0}, {300, 600, 8, 0, 0}, {300, 600, 20, 0, 0}, {300, 600, 40, 0, 0}, {300, 600, 3, .02, 150}};
    for (size_t index = 0; index < sizeof noises / sizeof noises[0]; index++) {
        xpt2046_rule_t press = rested(&noises[index]);
        int pressed = 0;
        for (int sample = 0; sample < 360000; sample++) {   /* an hour of the panel's polls, X and Y anywhere on the glass */
            pressed += judge(&press, untouched(&noises[index])) != XPT2046_UP;
        }
        printf("  noise %2.0f, bursts %.0f%% of %.0f: floor %d, %d false samples an hour\n", noises[index].noise, 100 * noises[index].burst_share,
               noises[index].burst, xpt2046_floor(&press), pressed);
        check(!pressed, "an untouched glass is never pressed");
    }
    xpt2046_rule_t loud = {0};
    for (int sample = 0; sample < 2000; sample++) {
        xpt2046_rest(&loud, sample % 2 ? 4095 : 0);
    }
    check(xpt2046_floor(&loud) == XPT2046_STRONG, "however loud, the floor is no higher than what always was a press");
}

static int samples_to_lift(xpt2046_rule_t *press, reading_t reading)
{
    int samples = 1;
    while (samples < 100 && judge(press, reading) != XPT2046_UP) {
        samples++;
    }
    return samples;
}

static void test_edges_of_a_press(void)
{
    const reading_t light = {150, 600, 3500}, strong = {900, 2000, 2000}, rest = {5, 4095, 0}, lost = {0, 4095, 0}, weak = {55, 500, 3700};
    xpt2046_rule_t press = {0};
    judge(&press, rest);
    check(judge(&press, light) == XPT2046_UP && judge(&press, light) == XPT2046_DOWN, "a light press counts from its second sample");
    check(judge(&press, lost) == XPT2046_WEAK && judge(&press, light) == XPT2046_DOWN, "one lost sample does not lift it");
    check(samples_to_lift(&press, lost) == XPT2046_LIFT_SAMPLES, "a lasting loss lifts it");
    check(judge(&press, strong) == XPT2046_DOWN, "a strong press counts at once");
    check(samples_to_lift(&press, rest) == XPT2046_LIFT_SAMPLES, "and ends after as many samples at rest");
    judge(&press, strong);
    int held = 0;
    while (held < 100 && judge(&press, weak) != XPT2046_UP) {
        held++;
    }
    check(held == XPT2046_WEAK_MOST, "a level stuck just under a press lets go");
    const reading_t rail = {900, 4080, 2000};
    check(judge(&press, rail) == XPT2046_UP, "a point at the end of a plate is no finger");
}

/* A finger lifting: the contact grows by a third a sample until it opens. The worst point still called good, against z >= 400's. */
static void test_release_moves_nothing(void)
{
    const glass_t glass = {300, 600, 8, .02, 150};
    for (int place = 0; place < PLACES; place++) {
        double now = 0, before = 0;
        int late = 0;
        for (int lift = 0; lift < 2000; lift++) {
            xpt2046_rule_t press = rested(&glass);
            int after = 0;
            for (double contact = 300; after < 20; contact *= 1.35) {
                bool open = contact > 1e6;
                reading_t reading = open ? untouched(&glass) : touched(&glass, place, contact);
                xpt2046_touch_t touch = judge(&press, reading);
                double off = hypot(reading.x - 4095 * PLACE_X[place], reading.y - 4095 * PLACE_Y[place]);
                now = touch == XPT2046_DOWN ? fmax(now, off) : now;
                before = !open && reading.z >= XPT2046_STRONG ? fmax(before, off) : before;
                after += open;
                late += after >= XPT2046_LIFT_SAMPLES && touch != XPT2046_UP;
            }
        }
        printf("  release at %-6s worst point %3.0f counts off, by z >= 400 %3.0f\n", PLACE_NAMES[place], now, before);
        check(now < before + 60, "a lifting finger's point is as good as before");
        check(!late, "an open contact is up");
    }
}

/* A finger sliding up a list, as a light slide on a resistive glass reads: it touches, is lost for up to four samples now and
 * then, and bounces once as it leaves. Each run of down samples is what the engine gets as one press; one that travelled less than
 * its 2 mm (about 180 counts) is a tap. */
typedef struct { int presses, taps; } heard_t;
typedef struct { int down, lost; } run_t;   /* samples on the glass, then off it */

static heard_t slid(const run_t *runs, size_t count, int step)
{
    xpt2046_rule_t press = {0};
    heard_t heard = {0, 0};
    bool down = false;
    int y = 3000, from = 0, last = 0;
    for (size_t run = 0; run < count; run++) {
        for (int sample = 0; sample < runs[run].down + runs[run].lost; sample++, y -= step) {
            bool touching = sample < runs[run].down;
            xpt2046_touch_t touch = judge(&press, touching ? (reading_t) {900, 2000, y} : (reading_t) {0, 4095, 0});
            if (touch == XPT2046_DOWN) {
                from = down ? from : y;
                last = y;
                heard.presses += !down;
                down = true;
            } else if (touch == XPT2046_UP && down) {
                heard.taps += abs(last - from) < 180;
                down = false;
            }
        }
    }
    return heard;
}

static void test_a_noisy_drag_is_no_tap(void)
{
    const run_t drag[] = {{2, 3}, {12, 4}, {15, 2}, {10, 3}, {1, 100}};
    heard_t heard = slid(drag, sizeof drag / sizeof drag[0], 20);
    printf("  noisy drag: %d presses, %d of them taps\n", heard.presses, heard.taps);
    check(heard.presses == 1 && !heard.taps, "a drag that loses contact is one drag and no tap");
    const run_t tap[] = {{8, 100}};
    heard = slid(tap, 1, 0);
    check(heard.presses == 1 && heard.taps == 1, "a tap is a tap");
    const run_t taps[] = {{8, XPT2046_LIFT_SAMPLES}, {8, 100}};
    heard = slid(taps, 2, 0);
    check(heard.presses == 2 && heard.taps == 2, "two taps 50 ms apart stay two");
}

/* A finger flicked in from the left edge of a 320x240 glass, 4 px a sample, and lifted: what the system gestures hear through
 * the rule and what the pointer is told of it, and the release speed they read, px/s. */
static int flicked(void)
{
    const gest_panel_t panel = {.w = 320, .h = 240, .dpi = 167};
    gest_t gesture;
    gest_init(&gesture, &panel);
    xpt2046_rule_t press = {0};
    bool down = false;
    int x = 2;
    uint32_t told_ms = 0;
    for (int sample = 0; sample < 30; sample++) {
        bool touching = sample < 8;
        x += touching && sample ? 4 : 0;
        xpt2046_touch_t touch = judge(&press, touching ? (reading_t) {900, 2000, 2000} : (reading_t) {0, 4095, 0});
        uint32_t ms = 1000 + 10 * (uint32_t) sample;
        bool now = touch != XPT2046_UP;
        if ((now || down) && xpt2046_told(now, press.gone > 0, told_ms, &ms)) {
            gest_feed(&gesture, x, 120, now, ms, false);
            told_ms = ms;
        }
        down = now;
    }
    return (int) gesture.last_speed;
}

static void test_a_flick_keeps_its_speed(void)
{
    int speed = flicked();
    printf("  flick at 400 px/s: released at %d px/s\n", speed);
    check(speed >= 250, "waiting for the lift does not slow a flick");
}

/* ---- a recording ------------------------------------------------------------------------------------------------------------ */

static int by_size(const void *one, const void *other) { return (*(const int *) one > *(const int *) other) - (*(const int *) one < *(const int *) other); }

static int in_halves(int z, int x, int y)   /* contact in tenths of a half of both plates in series, as XPT2046_CONTACT_MOST counts them */
{
    return z > 0 ? (int) (10.0 * (x + 4095 - y) * (4095 - z) / (4095.0 * z)) : 99999;
}

typedef struct {
    int levels[2000], contacts[2000];
    int taken, felt, felt_before, on, most, loudest;
    xpt2046_rule_t press;
} replay_t;

static void replay_group(replay_t *seen, const char *name)   /* one place and press: its line, and the counters start again */
{
    int on = seen->on;
    if (strstr(name, "rest")) {
        printf("%s  %5d   loudest %d, floor %d; false: %d now, %d by z >= 400\n", name, seen->taken, seen->loudest, xpt2046_floor(&seen->press),
               seen->felt, seen->felt_before);
    } else if (on) {
        qsort(seen->levels, (size_t) on, sizeof seen->levels[0], by_size);
        qsort(seen->contacts, (size_t) on, sizeof seen->contacts[0], by_size);
        int contact = seen->contacts[on / 2];
        printf("%s  %5d   %6d     %.1f                                          %3d%%       %3d%%\n", name, seen->taken, seen->levels[on / 2],
               contact / 10.0, 100 * seen->felt / on, 100 * seen->felt_before / on);
        seen->most = contact > seen->most ? contact : seen->most;
    } else {
        printf("%s  %5d   nothing touched it, or too lightly to tell from rest\n", name, seen->taken);
    }
    seen->taken = seen->felt = seen->felt_before = seen->on = 0;
}

static void replay_sample(replay_t *seen, bool rest, int level, int x, int y)
{
    seen->taken++;
    if (rest && level > seen->loudest) {
        seen->loudest = level;
    }
    bool now_felt = xpt2046_press(&seen->press, level, x, y) != XPT2046_UP, on_glass = xpt2046_on_glass(x, y);
    bool finger = !rest && seen->on < 2000 && on_glass && level > 2 * seen->loudest && level > 20;   /* whatever the rule says */
    if (finger) {
        seen->levels[seen->on] = level;
        seen->contacts[seen->on++] = in_halves(level, x, y);
    }
    if (rest || finger) {
        seen->felt += now_felt;
        seen->felt_before += on_glass && level >= XPT2046_STRONG;
    }
}

static int replay(const char *path)
{
    static replay_t seen;
    char line[512], phase[16], place[16], now[40], was[40] = "";
    int chip_select, z1, z2, x, y;
    FILE *file = fopen(path, "r");
    if (!file) {
        printf("cannot read %s\n", path);
        return 2;
    }
    puts("place         press    samples  z median   contact (limit is XPT2046_CONTACT_MOST)   felt now   by z >= 400");
    while (fgets(line, sizeof line, file)) {
        const char *record = strstr(line, "{\"t\":\"xpt2046\",\"phase\":\"");
        if (!record || sscanf(record, "{\"t\":\"xpt2046\",\"phase\":\"%15[a-z]\",\"cs\":%d,\"s\":[%d,%d,%d,%d],\"place\":\"%15[a-z-]\"", phase,
                              &chip_select, &z1, &z2, &x, &y, place) != 7) {
            continue;
        }
        snprintf(now, sizeof now, "%-13s %-7s", place, phase);
        if (was[0] && strcmp(now, was)) {
            replay_group(&seen, was);
        }
        strcpy(was, now);
        replay_sample(&seen, !strcmp(phase, "rest"), xpt2046_level(z1, z2), x, y);
    }
    fclose(file);
    if (was[0]) {
        replay_group(&seen, was);
    }
    printf("The lightest press recorded needs XPT2046_CONTACT_MOST %d (now %d) and XPT2046_FLOOR_MIN over %d (now %d).\n", (seen.most + 9) / 10,
           XPT2046_CONTACT_MOST, seen.loudest, XPT2046_FLOOR_MIN);
    return 0;
}

int main(int count, char **words)
{
    if (count > 1) {
        return replay(words[1]);
    }
    srand(1);
    test_every_place_alike();
    test_rest_never_presses();
    test_edges_of_a_press();
    test_release_moves_nothing();
    test_a_noisy_drag_is_no_tap();
    test_a_flick_keeps_its_speed();
    printf("%d checks, %d failed\n", s_checked, s_failed);
    return s_failed != 0;
}
