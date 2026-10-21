/* @req UI-120
 *
 *     cc -Wall -Wextra -Werror -o test_panel_brightness test_panel_brightness.c ../main/panel_brightness.c -I../main
 *
 * The range, the dim share, the coalesced flash write and the coalesced notice of the backlight level, against a fake store and a
 * fake clock. redcheck_brightness.py breaks each rule and expects this to turn red.
 */
#include <stdio.h>
#include <string.h>

#include "panel_brightness.h"

static int fails, checks;

static void ok(int condition, const char *what)
{
    checks++;
    if (!condition) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

typedef struct {
    int  kept;          /* what flash holds, 0 for none */
    int  writes, shown, shows, changes;
    bool refuse;        /* the store fails */
} rig_t;

static int rig_stored(void *context) { return ((rig_t *) context)->kept; }
static bool rig_store(void *context, int level)
{
    rig_t *rig = context;
    rig->writes++;
    if (rig->refuse) {
        return false;
    }
    rig->kept = level;
    return true;
}
static void rig_show(void *context, int level) { rig_t *rig = context; rig->shown = level; rig->shows++; }
static void rig_changed(void *context) { ((rig_t *) context)->changes++; }

static panel_brightness_io_t io_of(rig_t *rig)
{
    return (panel_brightness_io_t) {rig, rig_stored, rig_store, rig_show, rig_changed};
}

static void start_levels(void)
{
    rig_t rig = {0};
    panel_brightness_io_t io = io_of(&rig);
    panel_brightness_t brightness;
    panel_brightness_start(&brightness, &io);
    ok(brightness.level == 100 && rig.shown == 100 && rig.shows == 1, "nothing stored: 100, shown once");
    ok(panel_brightness_poll(&brightness, 5000) == -1 && rig.writes == 0 && rig.changes == 0, "and the default is neither written nor said");
    static const int KEPT[][2] = {{40, 40}, {1, 1}, {100, 100}, {-3, 100}, {101, 100}, {9999, 100}};
    for (size_t index = 0; index < sizeof KEPT / sizeof KEPT[0]; index++) {
        rig = (rig_t) {.kept = KEPT[index][0]};
        panel_brightness_start(&brightness, &io);
        char what[48];
        snprintf(what, sizeof what, "stored %d starts at %d", KEPT[index][0], KEPT[index][1]);
        ok(brightness.level == KEPT[index][1] && rig.shown == KEPT[index][1] && panel_brightness_poll(&brightness, 0) == -1 && rig.writes == 0, what);
    }
}

static void set_levels(void)
{
    rig_t rig = {.kept = 60};
    panel_brightness_io_t io = io_of(&rig);
    panel_brightness_t brightness;
    panel_brightness_start(&brightness, &io);
    int shows = rig.shows;
    ok(!panel_brightness_set(&brightness, 0) && !panel_brightness_set(&brightness, 101) && !panel_brightness_set(&brightness, -1) &&
           brightness.level == 60 && rig.shows == shows, "0, 101 and -1 are refused and nothing moves");
    ok(panel_brightness_poll(&brightness, 0) == -1 && rig.changes == 0, "and nothing is said");
    ok(panel_brightness_set(&brightness, 1) && brightness.level == 1 && rig.shown == 1 && rig.changes == 0, "1 is taken and shown at once, and said by the poll");
    panel_brightness_poll(&brightness, 0);
    ok(rig.changes == 1, "the first notice is at once");
    ok(panel_brightness_set(&brightness, 100) && brightness.level == 100 && rig.shown == 100, "100 is taken");
    shows = rig.shows;
    ok(panel_brightness_set(&brightness, 100) && rig.shows == shows, "the same level shows nothing");
}

static void notices(void)
{
    rig_t rig = {.kept = 60};
    panel_brightness_io_t io = io_of(&rig);
    panel_brightness_t brightness;
    panel_brightness_start(&brightness, &io);
    panel_brightness_set(&brightness, 61);
    panel_brightness_poll(&brightness, 10000);
    ok(rig.changes == 1, "a move is said");
    panel_brightness_set(&brightness, 62);
    int64_t wait = panel_brightness_poll(&brightness, 10100);
    ok(rig.changes == 1 && wait == PANEL_BRIGHTNESS_NOTICE_INTERVAL_MS - 100, "a second move within the interval waits it out and says how long");
    panel_brightness_set(&brightness, 63);
    panel_brightness_poll(&brightness, 10499);
    ok(rig.changes == 1, "still waiting a millisecond early");
    panel_brightness_poll(&brightness, 10500);
    ok(rig.changes == 2, "said when the interval is up, once for the moves between");
    panel_brightness_poll(&brightness, 11000);
    ok(rig.changes == 2, "and not again for a level already said");
    int said = rig.changes;
    for (int step = 0; step < 100; step++) {
        panel_brightness_set(&brightness, 1 + step % 100);
        panel_brightness_poll(&brightness, 20000 + step * 10);
    }
    ok(rig.changes - said <= 3, "a drag of a second is said at most three times");
    panel_brightness_poll(&brightness, 30000);
    ok(brightness.noticed, "and its last level is always said");
    said = rig.changes;
    panel_brightness_dim(&brightness, true);
    panel_brightness_poll(&brightness, 40000);
    ok(rig.changes == said, "a dim moves no level and says nothing");
}

static void dim_share(void)
{
    rig_t rig = {0};
    panel_brightness_io_t io = io_of(&rig);
    panel_brightness_t brightness;
    panel_brightness_start(&brightness, &io);
    panel_brightness_dim(&brightness, true);
    ok(rig.shown == 33 && brightness.level == 100, "dim shows a third of 100 and moves no level");
    ok(panel_brightness_poll(&brightness, 0) == -1 && rig.writes == 0 && rig.changes == 0, "and writes and says nothing");
    int shows = rig.shows;
    panel_brightness_dim(&brightness, true);
    ok(rig.shows == shows, "dim twice shows once");
    panel_brightness_set(&brightness, 60);
    ok(rig.shown == 20, "a level set while dim shows its share");
    panel_brightness_set(&brightness, 2);
    ok(rig.shown == 1, "a share under 1 is 1");
    panel_brightness_dim(&brightness, false);
    ok(rig.shown == 2, "active shows the whole level again");
    panel_brightness_set(&brightness, 1);
    panel_brightness_dim(&brightness, true);
    ok(rig.shown == 1, "level 1 dim is 1, never off");
}

static void coalescing(void)
{
    rig_t rig = {.kept = 80};
    panel_brightness_io_t io = io_of(&rig);
    panel_brightness_t brightness;
    panel_brightness_start(&brightness, &io);
    ok(panel_brightness_poll(&brightness, 1000) == -1 && rig.writes == 0, "an unchanged level writes nothing");
    panel_brightness_set(&brightness, 40);
    ok(panel_brightness_poll(&brightness, 1000) == -1 && rig.writes == 1 && rig.kept == 40, "the first change is written at once");
    panel_brightness_set(&brightness, 50);
    panel_brightness_set(&brightness, 51);
    panel_brightness_set(&brightness, 52);
    int64_t wait = panel_brightness_poll(&brightness, 2000);
    ok(wait == PANEL_BRIGHTNESS_WRITE_INTERVAL_MS - 1000 && rig.writes == 1, "a second change waits out the minute and says how long");
    ok(panel_brightness_poll(&brightness, 60999) > 0 && rig.writes == 1, "still waiting a millisecond early");
    ok(panel_brightness_poll(&brightness, 61000) == -1 && rig.writes == 2 && rig.kept == 52, "written on the minute, the last level winning");
    ok(panel_brightness_poll(&brightness, 61500) == -1, "and nothing waits after it");
    panel_brightness_set(&brightness, 40);
    panel_brightness_set(&brightness, 52);
    ok(panel_brightness_poll(&brightness, 200000) == -1 && rig.writes == 2, "back to what flash holds writes nothing");
}

static void an_hour_of_dragging(void)
{
    rig_t rig = {.kept = 50};
    panel_brightness_io_t io = io_of(&rig);
    panel_brightness_t brightness;
    panel_brightness_start(&brightness, &io);
    int changes = 0;
    for (int64_t second = 0; second < 3600; second++) {
        if (second % 3 == 0) {
            panel_brightness_set(&brightness, 1 + (int) (second / 3) % 100);
            changes++;
        }
        panel_brightness_poll(&brightness, second * 1000);
    }
    ok(changes == 1200 && rig.writes <= 60 && rig.writes >= 59, "1200 changes in an hour make at most 60 writes");
    panel_brightness_poll(&brightness, 3600000 + PANEL_BRIGHTNESS_WRITE_INTERVAL_MS);
    ok(rig.kept == brightness.level, "and the last level reached flash");
}

static void flush_and_failure(void)
{
    rig_t rig = {.kept = 80};
    panel_brightness_io_t io = io_of(&rig);
    panel_brightness_t brightness;
    panel_brightness_start(&brightness, &io);
    panel_brightness_flush(&brightness, 10);
    ok(rig.writes == 0, "a flush with nothing changed writes nothing");
    panel_brightness_set(&brightness, 30);
    panel_brightness_poll(&brightness, 1000);
    panel_brightness_set(&brightness, 31);
    panel_brightness_flush(&brightness, 2000);
    ok(rig.writes == 2 && rig.kept == 31, "a flush writes at once, whatever the interval");
    rig.refuse = true;
    panel_brightness_set(&brightness, 32);
    ok(panel_brightness_poll(&brightness, 70000) == PANEL_BRIGHTNESS_WRITE_INTERVAL_MS && rig.writes == 3 && brightness.stored == 31,
       "a refused write is kept pending and tried again a minute on");
    ok(panel_brightness_poll(&brightness, 70500) > 0 && rig.writes == 3, "not at once");
    rig.refuse = false;
    ok(panel_brightness_poll(&brightness, 130000) == -1 && rig.kept == 32, "and lands when the store takes it");
}

int main(void)
{
    start_levels();
    set_levels();
    notices();
    dim_share();
    coalescing();
    an_hour_of_dragging();
    flush_and_failure();
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
