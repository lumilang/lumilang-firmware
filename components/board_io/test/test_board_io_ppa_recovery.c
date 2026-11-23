/* @req HW-93. The PPA's retry policy on scripted failures: the wait doubles to its ceiling, a job that ends after a failure clears it,
 * the fifth failure inside ten minutes latches. Exits with the failure count.
 * cc -Wall -Wextra -Werror -o test_board_io_ppa_recovery test_board_io_ppa_recovery.c ../board_io_ppa_recovery.c -I../include */
#include "board_io_ppa_recovery.h"

#include <stdio.h>

static int failures;
#define US(seconds) ((int64_t) (seconds) * 1000000)

static void expect(const char *name, bool ok)
{
    if (!ok) {
        failures++;
        printf("FAIL %s\n", name);
    }
}

static void waits_double_to_the_ceiling(void)
{
    board_io_ppa_recovery_t recovery = {0};
    int64_t now_us = US(100);
    uint32_t want_ms[] = {1000, 2000, 4000, 8000};
    expect("a fresh PPA is not paused", !board_io_ppa_recovery_paused(&recovery, now_us));
    for (int step = 0; step < 4; step++) {
        board_io_ppa_recovery_failed(&recovery, now_us);
        expect("each failure doubles the wait", recovery.backoff_ms == want_ms[step]);
        expect("paused inside the wait", board_io_ppa_recovery_paused(&recovery, now_us + (int64_t) want_ms[step] * 1000 - 1));
        expect("open once the wait is over", !board_io_ppa_recovery_paused(&recovery, now_us + (int64_t) want_ms[step] * 1000));
        now_us += US(want_ms[step] / 1000);
    }
    expect("four failures do not latch", !recovery.dead);

    board_io_ppa_recovery_t slow = {.backoff_ms = 40000};   /* failures an hour apart never fill the window */
    board_io_ppa_recovery_failed(&slow, US(5000));
    expect("the wait stops at the ceiling", slow.backoff_ms == BOARD_IO_PPA_BACKOFF_CEILING_MS);
}

static void a_job_that_ends_clears_the_wait(void)
{
    board_io_ppa_recovery_t recovery = {0};
    board_io_ppa_recovery_ended(&recovery);
    expect("a job ending with no failure is no recovery", recovery.recoveries == 0);
    board_io_ppa_recovery_failed(&recovery, US(10));
    board_io_ppa_recovery_failed(&recovery, US(20));
    board_io_ppa_recovery_ended(&recovery);
    expect("the first end after a failure is a recovery", recovery.recoveries == 1 && recovery.backoff_ms == 0 && !recovery.on_trial);
    board_io_ppa_recovery_ended(&recovery);
    expect("a later end is not another", recovery.recoveries == 1);
    expect("the PPA is open at once", !board_io_ppa_recovery_paused(&recovery, US(21)));
    board_io_ppa_recovery_failed(&recovery, US(30));
    expect("the next failure starts at the first wait again", recovery.backoff_ms == BOARD_IO_PPA_BACKOFF_FIRST_MS);
}

static void the_limit_latches_inside_the_window(void)
{
    board_io_ppa_recovery_t recovery = {0};
    for (int step = 0; step < BOARD_IO_PPA_FAILURES_MAX - 1; step++) {
        board_io_ppa_recovery_failed(&recovery, US(100 + step * 100));
        board_io_ppa_recovery_ended(&recovery);
    }
    expect("one under the limit does not latch", !recovery.dead);
    board_io_ppa_recovery_failed(&recovery, US(100 + (BOARD_IO_PPA_FAILURES_MAX - 1) * 100));
    expect("the limit's failure latches", recovery.dead);
    expect("latched is paused for ever", board_io_ppa_recovery_paused(&recovery, US(1000000)));

    board_io_ppa_recovery_t spread = {0};
    for (int step = 0; step < 3 * BOARD_IO_PPA_FAILURES_MAX; step++) {
        board_io_ppa_recovery_failed(&spread, US(100 + step * 200));   /* one in 200 s: four fit in ten minutes at most */
        board_io_ppa_recovery_ended(&spread);
    }
    expect("failures spread over more than the window never latch", !spread.dead);
}

int main(void)
{
    waits_double_to_the_ceiling();
    a_job_that_ends_clears_the_wait();
    the_limit_latches_inside_the_window();
    printf("%d failures\n", failures);
    return failures;
}
