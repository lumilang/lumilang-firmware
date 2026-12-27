/* Which lines only read the panel (NET-3), when an agent has taken control and when it has let go: which lines count, what extends it, when it lapses,
 * the clock wrapping, and a verb stamped on another task after the display task read its clock (display-fleet#2618).
 * @req DEV-41 @req NET-3
 *
 *     cd panel/test && cc -Wall -Wextra -Werror -pthread -o test_control_lapse test_control_lapse.c ../main/control_lapse.c -I../main && ./test_control_lapse
 *
 * With -DLUMILANG_TREE_DUMP=0 it checks an image without the tree dump, which refuses TREE.
 */
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "control_lapse.h"

#define PERIOD_MS 300000u
#if defined(LUMILANG_TREE_DUMP) && !LUMILANG_TREE_DUMP
#define TREE_COUNTS false
#else
#define TREE_COUNTS true
#endif

static int checks, fails;

static void expect(bool got, bool want, const char *what)
{
    checks++;
    if (got != want) {
        fails++;
        printf("  FAIL  %s\n", what);
    } else {
        printf("  ok    %s\n", what);
    }
}

static bool taken_by(const char *line)
{
    control_lapse_t lapse;
    memset(&lapse, 0, sizeof lapse);
    control_lapse_see(&lapse, line, 1000);
    return lapse.taken;
}

static void which_lines(void)
{
    const char *const control[] = { "TAP 10 20", "DOWN 1 2", "MOVE 1 2", "UP", "SWIPE 1 2 3 4 200", "NEXTAPP",
                                    "SCROLLTO list", "SCROLL list 40", "PLUGSTART clock", "PLUGSTOP clock",
                                    "FOLLOW HOLD", "FOLLOW  hold", "OTA" };
    const char *const other[] = { "ALIVE", "INFO", "HEALTH", "MEM", "PLUGLIST", "FOLLOW", "FOLLOW RELEASE", "FOLLOW HOLDING", "FOLLOW STABLE",
                                  "FOLLOW stable", "FOLLOW DEV",
                                  "DEBUG info", "RESTART", "UPLOAD", "TAPE", "", "TV KEY power" };
    for (size_t index = 0; index < sizeof control / sizeof control[0]; index++) {
        char what[80];
        snprintf(what, sizeof what, "'%s' takes control", control[index]);
        expect(taken_by(control[index]), true, what);
    }
    for (size_t index = 0; index < sizeof other / sizeof other[0]; index++) {
        char what[80];
        snprintf(what, sizeof what, "'%s' does not", other[index]);
        expect(taken_by(other[index]), false, what);
    }
    expect(taken_by("TREE"), TREE_COUNTS, "'TREE' takes control only where the image answers it");
}

/* NET-3: which lines from a transport owe the console strip a line. */
static void which_lines_read(void)
{
    const char *const reads[] = { "ALIVE", "INFO", "HEALTH", "MEM", "TREE", "PLUGLIST", "HEAPTASKS", "FOLLOW", "ROTATE",
                                  "CHAIN", "EPDVARIANT", "POWER", "PPADEV", "#pc24322-1 HEALTH", "!MEM", "#t1 !ALIVE",
<<<<<<< ours
                                  "WAKE", "#ha1 WAKE", "ROTATE 90", "#ha2 ROTATE 180 auto" };
=======
                                  "WAKE", "#ha1 WAKE", "ROTATE 90", "#ha2 ROTATE 180 auto",
                                  "DISPLAY", "#ha3 DISPLAY ON 90", "DISPLAY OFF" };
>>>>>>> theirs
    const char *const acts[] = { "TAP 10 20", "SWIPE 1 2 3 4 200", "NEXTAPP", "SCROLL list 40", "PLUGSTART clock",
                                 "PLUGRM clock", "FOLLOW HOLD", "FOLLOW STABLE", "CHAIN src=url",
                                 "EPDVARIANT tricolour", "POWER {}", "PPADEV guard=0", "HOLD", "WAKEUP", "DEBUG info",
                                 "RESTART", "LOADER src=url", "MADCTL 60", "HEAPTRACE start", "TV STATUS", "HEALTHY",
                                 "#t2 TAP 1 1", "", "#tag", "DISPLAY TIMEOUT 60 300",
                                 "#ha4 display timeout 0 0" };
    for (size_t index = 0; index < sizeof reads / sizeof reads[0]; index++) {
        char what[80];
        snprintf(what, sizeof what, "'%s' only reads", reads[index]);
        expect(cap_control_reads_only(reads[index]), true, what);
    }
    for (size_t index = 0; index < sizeof acts / sizeof acts[0]; index++) {
        char what[80];
        snprintf(what, sizeof what, "'%s' is noted", acts[index]);
        expect(cap_control_reads_only(acts[index]), false, what);
    }
}

static void the_period(void)
{
    control_lapse_t lapse;
    memset(&lapse, 0, sizeof lapse);
    expect(control_lapse_due(&lapse, 10 * PERIOD_MS, PERIOD_MS), false, "no control taken: never due, however late");
    control_lapse_see(&lapse, "ALIVE", 1000);
    control_lapse_see(&lapse, "HEALTH", 2000);
    expect(control_lapse_due(&lapse, 10 * PERIOD_MS, PERIOD_MS), false, "queries alone never start the period");
    control_lapse_see(&lapse, "TAP 1 1", 5000);
    expect(control_lapse_due(&lapse, 5000 + PERIOD_MS - 1, PERIOD_MS), false, "one millisecond before the period");
    expect(control_lapse_due(&lapse, 5000 + PERIOD_MS, PERIOD_MS), true, "at the period");
    control_lapse_see(&lapse, "INFO", 5000 + PERIOD_MS - 1);
    expect(control_lapse_due(&lapse, 5000 + PERIOD_MS, PERIOD_MS), true, "a query does not extend it");
    control_lapse_see(&lapse, "NEXTAPP", 5000 + PERIOD_MS - 1);
    expect(control_lapse_due(&lapse, 5000 + PERIOD_MS, PERIOD_MS), false, "a control verb restarts it");
    expect(control_lapse_due(&lapse, 5000 + 2 * PERIOD_MS - 1, PERIOD_MS), true, "...for a whole period from that verb");
    control_lapse_see(&lapse, "TREE", 5000 + 2 * PERIOD_MS - 1);
    expect(control_lapse_due(&lapse, 5000 + 2 * PERIOD_MS - 1, PERIOD_MS), !TREE_COUNTS, "TREE extends it only where the image answers it");
}

static void letting_go(void)
{
    control_lapse_t lapse;
    memset(&lapse, 0, sizeof lapse);
    control_lapse_see(&lapse, "FOLLOW HOLD", 100);
    control_lapse_see(&lapse, "FOLLOW RELEASE", 200);
    expect(control_lapse_due(&lapse, 100 + 10 * PERIOD_MS, PERIOD_MS), false, "FOLLOW RELEASE ends control");
    control_lapse_see(&lapse, "TAP 1 1", 300);
    expect(control_lapse_due(&lapse, 300 + PERIOD_MS, PERIOD_MS), true, "control taken again lapses again");
}

static void clock_wrap(void)
{
    control_lapse_t lapse;
    memset(&lapse, 0, sizeof lapse);
    control_lapse_see(&lapse, "TAP 1 1", 0xFFFFFFFFu - 1000);
    expect(control_lapse_due(&lapse, 5000, PERIOD_MS), false, "across the 32-bit clock's wrap, early");
    expect(control_lapse_due(&lapse, PERIOD_MS, PERIOD_MS), true, "across the wrap, due");
}

/* panel_wdog_tick reads its clock, then checks; an OTA chunk on the MQTT task may stamp in between. */
static void stamped_after_the_read(void)
{
    control_lapse_t lapse;
    memset(&lapse, 0, sizeof lapse);
    control_lapse_see(&lapse, "TAP 1 1", 5000);
    uint32_t now = 5000 + PERIOD_MS / 2;
    control_lapse_see(&lapse, "OTA", now + 1);
    expect(control_lapse_due(&lapse, now, PERIOD_MS), false, "a verb stamped after the check read its clock is not a lapse");
    expect(control_lapse_due(&lapse, now + 1 + PERIOD_MS, PERIOD_MS), true, "...and the period still runs from that verb");
    control_lapse_see(&lapse, "OTA", 0);
    expect(control_lapse_due(&lapse, 0xFFFFFFFFu, PERIOD_MS), false, "...also when the stamp is past the clock's wrap");
    control_lapse_see(&lapse, "OTA", 1000);
    expect(control_lapse_due(&lapse, 1000 + 0x7FFFFFFFu, PERIOD_MS), true, "a lapse up to half the clock's range is due");
}

/* The race itself, on two threads. The clock moves only when the stamping thread stamps, so the checker never sees a
 * real lapse: any due it reports is the false positive. */
#define RACE_STAMPS 2000000u
static control_lapse_t s_race;
static _Atomic uint32_t s_clock;
static atomic_bool s_stamping;

static void *stamper(void *unused)
{
    (void) unused;
    for (uint32_t index = 0; index < RACE_STAMPS; index++) {
        control_lapse_see(&s_race, "OTA", atomic_fetch_add(&s_clock, 1) + 1);
    }
    atomic_store(&s_stamping, false);
    return NULL;
}

static void two_tasks_race(void)
{
    memset(&s_race, 0, sizeof s_race);
    atomic_store(&s_clock, 0xFFFFFFFFu - RACE_STAMPS / 2);   /* crosses the wrap half way */
    control_lapse_see(&s_race, "TAP 1 1", atomic_load(&s_clock));
    atomic_store(&s_stamping, true);
    pthread_t thread;
    if (pthread_create(&thread, NULL, stamper, NULL)) {
        expect(false, true, "the stamping thread starts");
        return;
    }
    unsigned long checks_run = 0, false_lapses = 0;
    while (atomic_load(&s_stamping)) {
        false_lapses += control_lapse_due(&s_race, atomic_load(&s_clock), PERIOD_MS);
        checks_run++;
    }
    pthread_join(thread, NULL);
    printf("        %lu checks raced %u stamps, %lu read as lapsed\n", checks_run, RACE_STAMPS, false_lapses);
    expect(false_lapses == 0, true, "a check racing a stamping task never reads a fresh stamp as lapsed");
    uint32_t last = atomic_load(&s_clock);
    expect(control_lapse_due(&s_race, last + PERIOD_MS - 1, PERIOD_MS), false, "after the race: not due before the period");
    expect(control_lapse_due(&s_race, last + PERIOD_MS, PERIOD_MS), true, "after the race: due at the period");
}

int main(void)
{
    which_lines();
    which_lines_read();
    the_period();
    letting_go();
    clock_wrap();
    stamped_after_the_read();
    two_tasks_race();
    printf("%d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
