/* The longest gap between passes: since boot, in the last full minute and this one, across a quiet stretch and the clock's wrap. @req DEV-27
 *
 *     cd panel/test && cc -Wall -Wextra -Werror -o test_pass_gauge test_pass_gauge.c ../main/pass_gauge.c -I../main && ./test_pass_gauge
 */
#include <stdio.h>
#include <string.h>

#include "pass_gauge.h"

static int fails;

static void expect_equal(unsigned got, unsigned want, const char *what)
{
    if (got != want) {
        fails++;
        printf("  FAIL  %s: got %u, want %u\n", what, got, want);
    } else {
        printf("  ok    %s\n", what);
    }
}

int main(void)
{
    pass_gauge_t gauge;
    memset(&gauge, 0, sizeof gauge);
    pass_gauge_note(&gauge, 1000);
    expect_equal(gauge.boot_max_ms, 0, "the first pass makes no gap");
    pass_gauge_note(&gauge, 1100);
    pass_gauge_note(&gauge, 6100);
    expect_equal(gauge.boot_max_ms, 5000, "a 5 s pass is the maximum");
    expect_equal(pass_gauge_recent_ms(&gauge), 5000, "...and the recent one");
    for (uint32_t now = 6200; now < 61000; now += 100) {
        pass_gauge_note(&gauge, now);
    }
    pass_gauge_note(&gauge, 61100);
    expect_equal(pass_gauge_recent_ms(&gauge), 5000, "a minute on, the slow pass is still in the previous window");
    for (uint32_t now = 61200; now < 125000; now += 100) {
        pass_gauge_note(&gauge, now);
    }
    expect_equal(pass_gauge_recent_ms(&gauge), 100, "two minutes on it has left the recent figure");
    expect_equal(gauge.boot_max_ms, 5000, "...and stays the maximum since boot");
    pass_gauge_note(&gauge, 400000);
    pass_gauge_note(&gauge, 400100);
    expect_equal(pass_gauge_recent_ms(&gauge), 100, "a long quiet stretch rolls both windows out");
    expect_equal(gauge.boot_max_ms, 275100, "...but the quiet stretch itself was a pass of 275.1 s");
    memset(&gauge, 0, sizeof gauge);
    pass_gauge_note(&gauge, 0xFFFFFF00u);
    pass_gauge_note(&gauge, 0x00000100u);
    expect_equal(gauge.boot_max_ms, 0x200, "a gap across the 32-bit clock's wrap");
    printf("%s\n", fails ? "failed" : "all ok");
    return fails ? 1 : 0;
}
