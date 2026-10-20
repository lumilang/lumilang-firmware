/* When an agent has taken control and when it has let go: which lines count, what extends it, when it lapses,
 * and the clock wrapping. @req DEV-41
 *
 *     cd panel/test && cc -Wall -Wextra -Werror -o test_control_lapse test_control_lapse.c ../main/control_lapse.c -I../main && ./test_control_lapse
 */
#include <stdio.h>
#include <string.h>

#include "control_lapse.h"

#define PERIOD_MS 300000u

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
    const char *const control[] = { "TAP 10 20", "DOWN 1 2", "MOVE 1 2", "UP", "SWIPE 1 2 3 4 200", "NEXTAPP", "RECYCLER",
                                    "TREE", "SCROLLTO list", "SCROLL list 40", "PLUGSTART clock", "PLUGSTOP clock",
                                    "FOLLOW HOLD", "FOLLOW  hold", "OTA" };
    const char *const other[] = { "ALIVE", "INFO", "HEALTH", "MEM", "PLUGLIST", "FOLLOW", "FOLLOW RELEASE", "FOLLOW HOLDING",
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
    control_lapse_see(&lapse, "TREE", 5000 + PERIOD_MS - 1);
    expect(control_lapse_due(&lapse, 5000 + PERIOD_MS, PERIOD_MS), false, "a control verb restarts it");
    expect(control_lapse_due(&lapse, 5000 + 2 * PERIOD_MS - 1, PERIOD_MS), true, "...for a whole period from that verb");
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

int main(void)
{
    which_lines();
    the_period();
    letting_go();
    clock_wrap();
    printf("%d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
