/* @req PLG-21
 *
 * The harness's model of a task, checked.
 *
 * This exists because of a specific failure. The first version of the shim
 * ran a task body inline inside xTaskCreate(), which is fine for a task that
 * finishes - plugin-manager's fetch does - and a deadlock for the shape every
 * other worker in this tree has:
 *
 *     static void worker(void *arg) { for (;;) { ... vTaskDelay(...); } }
 *
 * The Samsung TV plugin starts one on its first tick, so rendering it with
 * the default two ticks hung; it had to be rendered with --ticks 0, which is
 * a workaround for the harness rather than a property of the plugin. Sonos
 * has the same shape. So the model changed - a task is created and runs
 * nothing until the test pumps it, and hands control back at vTaskDelay -
 * and these are the cases that keep it changed.
 */
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "cap_contract.h"
#include "esp_timer.h"
#include "freertos/task.h"

static int  s_loops;
static int  s_seen_at_ms[8];
static bool s_finished;

/* The shape that used to hang: a worker that never returns. */
static void forever_worker(void *arg)
{
    (void) arg;
    for (;;) {
        if (s_loops < 8) {
            s_seen_at_ms[s_loops] = (int) (esp_timer_get_time() / 1000);
        }
        s_loops++;
        vTaskDelay(100);
    }
}

/* And the shape that ends, which is plugin-manager's fetch. */
static void finishing_worker(void *arg)
{
    (void) arg;
    s_finished = true;
    vTaskDelete(NULL);
}

/* What host_task_idle() slept, in real microseconds; `woken` gets whether a wake ended it. */
static int64_t idle_measured_us(int64_t most_us, bool deadlines, bool *woken)
{
    struct timespec before, after;
    clock_gettime(CLOCK_MONOTONIC, &before);
    *woken = host_task_idle(most_us, deadlines);
    clock_gettime(CLOCK_MONOTONIC, &after);
    return (after.tv_sec - before.tv_sec) * 1000000 + (after.tv_nsec - before.tv_nsec) / 1000;
}

int host_selftest_run(cap_contract_report_t report)
{
    int fails = 0;

    #define OK(what, cond) do {                       \
        bool _c = (cond);                             \
        if (!_c) { fails++; }                         \
        if (report) { report(_c, "harness", what); }  \
    } while (0)

    host_task_reset();
    host_clock_set_us(0);
    s_loops = 0;
    s_finished = false;

    OK("a task that never returns can be created without hanging",
       xTaskCreate(forever_worker, "forever", 4096, NULL, 4, NULL) == pdPASS);
    OK("and it has run nothing yet - creating a task is not running it",
       s_loops == 0);

    OK("one pump gives it one turn", host_task_pump() >= 1 && s_loops == 1);
    OK("and it is still there, blocked in its delay rather than finished",
       host_task_pending() == 1);

    /* A pump with no time passed must not run a task that is waiting: a
     * plugin polling every 100 ms would otherwise spin as fast as the test
     * pumps, which is how a fake clock quietly stops being a clock. */
    host_task_pump();
    OK("pumping again without letting time pass does not run it - its delay "
       "has not expired", s_loops == 1);

    host_clock_advance_us(100 * 1000);
    host_task_pump();
    OK("advancing past the delay does", s_loops == 2);
    OK("and it woke at the time it asked for, not before",
       s_seen_at_ms[1] == 100);

    for (int i = 0; i < 5; i++) {
        host_clock_advance_us(100 * 1000);
        host_task_pump();
    }
    OK("a worker that never returns can be driven as long as a test likes",
       s_loops == 7);
    OK("without the harness ever losing control of it",
       host_task_pending() == 1);

    /* @req APP-11 The phone's hidden pump sleeps in host_task_idle(); it must neither oversleep a deadline nor miss a wake. */
    bool woken = true;
    int64_t measured_us = idle_measured_us(1000 * 1000, true, &woken);
    OK("an idle pump thread sleeps until the task's delay ends, not its longest sleep",
       measured_us >= 90 * 1000 && measured_us < 900 * 1000 && !woken);
    host_task_wake();
    OK("and a wake that came before the sleep ends the next one at once",
       idle_measured_us(1000 * 1000, true, &woken) < 50 * 1000 && woken);
    OK("resting, it sleeps past the task's delay to its longest sleep",
       idle_measured_us(200 * 1000, false, &woken) >= 190 * 1000 && !woken);
    host_task_wake();
    OK("and a wake ends a rest at once", idle_measured_us(1000 * 1000, false, &woken) < 50 * 1000 && woken);

    OK("a second task can be started alongside it",
       xTaskCreate(finishing_worker, "once", 2048, NULL, 4, NULL) == pdPASS);
    host_task_pump();
    OK("and it runs to its end", s_finished);
    OK("leaving only the one that never returns",
       host_task_pending() == 1);

    OK("a refused create is refused, so a plugin's out-of-memory path is "
       "reachable",
       (host_task_refuse(1),
        xTaskCreate(finishing_worker, "no", 2048, NULL, 4, NULL) == pdFAIL));

    /* Deliberately left running. There is no way to kill a FreeRTOS task from
     * outside on the device either, and a harness that pretended otherwise
     * would let a test assert a cleanup that cannot happen. */
    OK("and the endless one is still there at the end, because nothing on a "
       "device can kill another task either",
       host_task_pending() == 1);
    #undef OK
    return fails;
}
