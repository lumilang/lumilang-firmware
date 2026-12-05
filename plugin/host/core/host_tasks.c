/* @req PLG-21
 *
 * A scheduler with one runnable thread and no preemption.
 *
 * Real threads, because a task has a stack and a program counter and pretending
 * otherwise would mean rewriting every plugin that has one. A baton, because
 * two threads running at once is exactly the property that makes a test
 * flaky - and a harness whose failures are not reproducible is a harness
 * people learn to re-run instead of read.
 *
 * The rule: at most one thread is inside plugin code at any moment. Control
 * changes hands only at
 *
 *     host_task_pump()   the test hands the baton to each task in turn
 *     vTaskDelay()       a task hands it back and asks to be resumed later
 *     the end of a task  it hands it back for good
 *
 * so the order of everything is a function of the test, not of the machine.
 */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_timer.h"
#include "freertos/task.h"

/* Eight is more than any set in this tree starts, and a fixed table keeps the
 * harness's own allocation out of the picture when a test is measuring a
 * plugin's. */
#ifndef HOST_MAX_TASKS
#define HOST_MAX_TASKS 8
#endif

/* SLOT_BLOCKED is a task waiting for a send - xQueueReceive() with
 * portMAX_DELAY, which is how the plugin runtime's worker parks between jobs
 * (PLG-31). With no deadline (wake_us 0) it is deliberately not runnable and
 * deliberately not pending: the pump has nothing to hand it until somebody
 * sends, and a test that settles must not be held open forever by a pool that
 * is doing nothing. A timed wait also has a deadline, and counts as pending
 * the way a delay does. Waking it is host_task_unpark_all(), which
 * xQueueSend() calls. */
typedef enum { SLOT_FREE, SLOT_NEW, SLOT_READY, SLOT_DELAYED, SLOT_BLOCKED,
               SLOT_DONE } state_t;

typedef struct {
    state_t         state;
    pthread_t       thread;
    TaskFunction_t  fn;
    void           *arg;
    char            name[24];
    uint32_t        stack;
    int64_t         wake_us;        /* SLOT_DELAYED: when it may run again */
    bool            running;        /* holds the baton right now */
    uint32_t        notified;       /* xTaskNotifyGive count not yet taken */
    bool            notify_wait;    /* in ulTaskNotifyTake: a give wakes it */
    pthread_cond_t  go;
} slot_t;

static slot_t s_slot[HOST_MAX_TASKS];
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  s_back = PTHREAD_COND_INITIALIZER;
static __thread slot_t *s_self;      /* which task this thread is, if any */

/* @req APP-11 Set by a send, a give or host_task_wake() from any thread: ends host_task_idle() early. */
static pthread_cond_t s_wake;
static pthread_once_t s_wake_once = PTHREAD_ONCE_INIT;
static bool s_woken;

static uint32_t s_max_stack;
static char     s_last_name[24];
static int      s_refuse;

/* What this run spent on task stacks. @req PLG-31
 *
 * PLG-31's last acceptance line asks for this to be measured on a composed set
 * rather than asserted from the declared numbers, and the arithmetic is
 * exactly what it warns against: what a set pays depends on which plugins it
 * carries and on *when* each task is created, and a task nobody ever creates
 * costs nothing. So this counts the ones that were actually created, with the
 * stack each actually asked for, and prints the total once at exit - which
 * makes every harness run its own measurement instead of a separate exercise.
 *
 * It is what the run requested, not what it touched: a high-water mark needs a
 * painted stack and the target's frame sizes, and this harness has neither.
 * Requested is the number a device allocates, which is the number PLG-15's
 * budget is spent in. */
static int      s_created;
static uint64_t s_total_stack;

static void stacks_report(void)
{
    printf("@@STACKS {\"tasks\":%d,\"bytes\":%llu,\"largest\":%u}\n",
           s_created, (unsigned long long) s_total_stack,
           (unsigned) s_max_stack);
    fflush(stdout);
}

/* ------------------------------------------------------------ the baton */

/* Called with the lock held, from the pump: wake `s` and wait until it gives
 * the baton back. */
static void hand_over(slot_t *s)
{
    s->running = true;
    pthread_cond_signal(&s->go);
    while (s->running) {
        pthread_cond_wait(&s_back, &s_lock);
    }
}

/* Called with the lock held, from a task: give the baton back and (unless the
 * task is finished) wait to be handed it again. */
static void give_back(slot_t *s, bool forever)
{
    s->running = false;
    pthread_cond_broadcast(&s_back);
    if (forever) {
        return;
    }
    while (!s->running) {
        pthread_cond_wait(&s->go, &s_lock);
    }
}

/* Called with the lock held, from a task: wait in `st` (until `wake_us` when
 * SLOT_DELAYED) and come back ready. */
static void wait_as(slot_t *s, state_t st, int64_t wake_us)
{
    s->state = st;
    s->wake_us = wake_us;
    give_back(s, false);
    s->state = SLOT_READY;
}

static void *trampoline(void *arg)
{
    slot_t *s = arg;
    s_self = s;
    pthread_mutex_lock(&s_lock);
    while (!s->running) {                     /* created, not yet pumped */
        pthread_cond_wait(&s->go, &s_lock);
    }
    pthread_mutex_unlock(&s_lock);

    s->fn(s->arg);                            /* may end via vTaskDelete */

    pthread_mutex_lock(&s_lock);
    s->state = SLOT_DONE;
    give_back(s, true);
    pthread_mutex_unlock(&s_lock);
    return NULL;
}

/* --------------------------------------------------------- the FreeRTOS API */

BaseType_t xTaskCreate(TaskFunction_t fn, const char *name, uint32_t stack,
                       void *arg, UBaseType_t prio, TaskHandle_t *out)
{
    (void) prio;                              /* recorded nowhere: see the header */
    if (out) {
        *out = NULL;
    }
    if (!fn) {
        return pdFAIL;
    }
    pthread_mutex_lock(&s_lock);
    if (s_refuse > 0) {
        s_refuse--;
        pthread_mutex_unlock(&s_lock);
        return pdFAIL;
    }
    slot_t *s = NULL;
    for (int i = 0; i < HOST_MAX_TASKS; i++) {
        if (s_slot[i].state == SLOT_FREE) {
            s = &s_slot[i];
            break;
        }
    }
    if (!s) {
        pthread_mutex_unlock(&s_lock);
        return pdFAIL;
    }
    memset(s, 0, sizeof(*s));
    pthread_cond_init(&s->go, NULL);
    s->state = SLOT_NEW;
    s->fn = fn;
    s->arg = arg;
    s->stack = stack;
    snprintf(s->name, sizeof(s->name), "%s", name ? name : "");
    if (stack > s_max_stack) {
        s_max_stack = stack;
    }
    if (s_created++ == 0) {
        atexit(stacks_report);
    }
    s_total_stack += stack;
    /* One line per task as it is created, so the total at exit can be read
     * back to the things that asked for it rather than taken on trust. Which
     * tasks a set creates, and when, is the whole of PLG-31's RAM argument. */
    printf("@@TASK {\"name\":\"%s\",\"stack\":%u}\n",
           s->name, (unsigned) stack);
    fflush(stdout);
    snprintf(s_last_name, sizeof(s_last_name), "%s", name ? name : "");

    /* A host thread with the stack the plugin asked for, floored at what glibc
     * needs. Not enforcement - a host frame is wider than an Xtensa one and a
     * task that fits 5120 bytes there may not here - but it keeps a plugin
     * that asks for something absurd from being silently given 8 MB. */
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    size_t want = stack < 65536 ? 65536 : stack;
    pthread_attr_setstacksize(&attr, want);
    int err = pthread_create(&s->thread, &attr, trampoline, s);
    pthread_attr_destroy(&attr);
    if (err != 0) {
        s->state = SLOT_FREE;
        pthread_mutex_unlock(&s_lock);
        return pdFAIL;
    }
    pthread_detach(s->thread);
    s->state = SLOT_READY;
    pthread_mutex_unlock(&s_lock);
    if (out) {
        *out = s;
    }
    return pdPASS;
}

/* @req PLG-30
 *
 * The same thing with a core number. main.c pins the LVGL task to core 0 -
 * not to keep it off the radio's core, since Wi-Fi, esp_timer and the
 * system event loop are pinned to core 0 too by IDF default; the draw loop
 * shares a core with the radio. What keeps a touch sample safe from a
 * redraw is priority, not the core pin. On this harness there is one baton
 * and no second core, so the number is recorded nowhere and ignored,
 * exactly as priority is. A harness that pretended to honour it would be
 * claiming to test the one property it cannot have. */
BaseType_t xTaskCreatePinnedToCore(TaskFunction_t fn, const char *name,
                                   uint32_t stack, void *arg, UBaseType_t prio,
                                   TaskHandle_t *out, BaseType_t core)
{
    (void) core;
    return xTaskCreate(fn, name, stack, arg, prio, out);
}

void vTaskDelay(TickType_t ticks)
{
    slot_t *s = s_self;
    if (!s) {
        /* Called from the test's own thread, where there is nothing to yield
         * to. Advancing the clock is the closest true statement. */
        host_clock_advance_us((int64_t) ticks * 1000);
        return;
    }
    pthread_mutex_lock(&s_lock);
    wait_as(s, SLOT_DELAYED, esp_timer_get_time() + (int64_t) ticks * 1000);
    pthread_mutex_unlock(&s_lock);
}

/* Park until somebody sends. Answers false from the driver's own thread,
 * where there is nothing to yield to and nothing could ever unpark it. */
bool host_task_park(void)
{
    slot_t *s = s_self;
    if (!s) {
        return false;
    }
    pthread_mutex_lock(&s_lock);
    wait_as(s, SLOT_BLOCKED, 0);
    pthread_mutex_unlock(&s_lock);
    return true;
}

/* Park until somebody sends or the harness clock reaches `wake_us`. False off a task, as host_task_park(). */
bool host_task_park_until(int64_t wake_us)
{
    slot_t *task = s_self;
    if (!task) {
        return false;
    }
    pthread_mutex_lock(&s_lock);
    wait_as(task, SLOT_BLOCKED, wake_us);
    pthread_mutex_unlock(&s_lock);
    return true;
}

static void wake_init(void)
{
    pthread_condattr_t attributes;
    pthread_condattr_init(&attributes);
    pthread_condattr_setclock(&attributes, CLOCK_MONOTONIC);
    pthread_cond_init(&s_wake, &attributes);
    pthread_condattr_destroy(&attributes);
}

/* Called with the lock held. */
static void wake_locked(void)
{
    pthread_once(&s_wake_once, wake_init);
    s_woken = true;
    pthread_cond_signal(&s_wake);
}

void host_task_unpark_all(void)
{
    pthread_mutex_lock(&s_lock);
    for (int i = 0; i < HOST_MAX_TASKS; i++) {
        if (s_slot[i].state == SLOT_BLOCKED) {
            s_slot[i].state = SLOT_READY;
            wake_locked();
        }
    }
    pthread_mutex_unlock(&s_lock);
}

bool host_task_yield(void)
{
    slot_t *s = s_self;
    if (!s) {
        return false;
    }
    pthread_mutex_lock(&s_lock);
    /* Ready rather than delayed: the task wants to run again as soon as the
     * test lets anything run, not after a span of harness time. */
    give_back(s, false);
    pthread_mutex_unlock(&s_lock);
    return true;
}

void vTaskDelete(TaskHandle_t t)
{
    if (t && t != s_self) {
        fprintf(stderr, "host harness: vTaskDelete of another task is not "
                        "modelled; only vTaskDelete(NULL) is\n");
        return;
    }
    slot_t *s = s_self;
    if (!s) {
        return;
    }
    pthread_mutex_lock(&s_lock);
    s->state = SLOT_DONE;
    give_back(s, true);
    pthread_mutex_unlock(&s_lock);
    pthread_exit(NULL);
}

/* Ticks are milliseconds (pdMS_TO_TICKS), on the harness clock. */
TickType_t xTaskGetTickCount(void)
{
    return (TickType_t) (esp_timer_get_time() / 1000);
}

/* Waits like vTaskDelay, but a give ends the wait early; portMAX_DELAY parks. */
uint32_t ulTaskNotifyTake(BaseType_t clear, TickType_t ticks)
{
    slot_t *me = s_self;
    uint32_t got = 0;
    pthread_mutex_lock(&s_lock);
    if (me && !me->notified && ticks) {
        me->notify_wait = true;
        bool forever = ticks == portMAX_DELAY;
        wait_as(me, forever ? SLOT_BLOCKED : SLOT_DELAYED, forever ? 0 : esp_timer_get_time() + (int64_t) ticks * 1000);
        me->notify_wait = false;
    }
    if (me) {
        got = me->notified;
        me->notified = clear || !got ? 0 : got - 1;
    }
    pthread_mutex_unlock(&s_lock);
    return got;
}

BaseType_t xTaskNotifyGive(TaskHandle_t t)
{
    slot_t *to = t;
    pthread_mutex_lock(&s_lock);
    to->notified++;
    if (to->notify_wait && to->state != SLOT_READY) {
        to->state = SLOT_READY;
        wake_locked();
    }
    pthread_mutex_unlock(&s_lock);
    return pdPASS;
}

/* No painted stack on this tier: reports the whole requested stack unused. */
UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t t)
{
    const slot_t *of = t ? (const slot_t *) t : s_self;
    return of ? of->stack : 0;
}

/* The name the task was created with; "main" for the thread that is no task. */
TaskHandle_t xTaskGetCurrentTaskHandle(void)
{
    return (TaskHandle_t) s_self;
}

const char *pcTaskGetName(TaskHandle_t t)
{
    const slot_t *of = t ? (const slot_t *) t : s_self;
    return of ? of->name : "main";
}

/* ------------------------------------------------------------- the pump */

void host_timers_run(void) __attribute__((weak));   /* host_shim.c */

int host_task_pump(void)
{
    int ran = 0;
    pthread_mutex_lock(&s_lock);
    int64_t now = esp_timer_get_time();
    for (int i = 0; i < HOST_MAX_TASKS; i++) {
        slot_t *s = &s_slot[i];
        if ((s->state == SLOT_DELAYED || (s->state == SLOT_BLOCKED && s->wake_us)) && now >= s->wake_us) {
            s->state = SLOT_READY;
        }
        if (s->state == SLOT_READY) {
            hand_over(s);
            ran++;
        }
        if (s->state == SLOT_DONE) {
            pthread_cond_destroy(&s->go);
            s->state = SLOT_FREE;
        }
    }
    pthread_mutex_unlock(&s_lock);
    /* After the tasks: a press a timer will release is sampled by LVGL at
     * least once, however far this pump's clock step went. */
    if (host_timers_run) {
        host_timers_run();
    }
    return ran;
}

int64_t host_timers_next_due_us(void) __attribute__((weak));   /* host_shim.c */

/* @req APP-11 Called with the lock held. */
static int64_t next_due_locked(int64_t now)
{
    int64_t due = host_timers_next_due_us ? host_timers_next_due_us() : INT64_MAX;
    for (int slot_index = 0; slot_index < HOST_MAX_TASKS; slot_index++) {
        const slot_t *task = &s_slot[slot_index];
        if (task->state == SLOT_READY || task->state == SLOT_NEW) {
            return now;
        }
        bool timed = task->state == SLOT_DELAYED || (task->state == SLOT_BLOCKED && task->wake_us);
        if (timed && task->wake_us < due) {
            due = task->wake_us;
        }
    }
    return due;
}

bool host_task_idle(int64_t most_us, bool deadlines)
{
    pthread_once(&s_wake_once, wake_init);
    pthread_mutex_lock(&s_lock);
    int64_t now = esp_timer_get_time(), due = deadlines ? next_due_locked(now) : INT64_MAX;
    int64_t wait_us = due - now < most_us ? due - now : most_us;
    if (wait_us > 0 && !s_woken) {
        struct timespec until;
        clock_gettime(CLOCK_MONOTONIC, &until);
        int64_t nanoseconds = until.tv_nsec + wait_us % 1000000 * 1000;
        until.tv_sec += (time_t) (wait_us / 1000000 + nanoseconds / 1000000000);
        until.tv_nsec = (long) (nanoseconds % 1000000000);
        while (!s_woken && pthread_cond_timedwait(&s_wake, &s_lock, &until) == 0) {
            continue;   /* a spurious wake: s_woken still false */
        }
    }
    bool woken = s_woken;
    s_woken = false;
    pthread_mutex_unlock(&s_lock);
    return woken;
}

void host_task_wake(void)
{
    pthread_mutex_lock(&s_lock);
    wake_locked();
    pthread_mutex_unlock(&s_lock);
}

int host_task_pending(void)
{
    int n = 0;
    pthread_mutex_lock(&s_lock);
    for (int i = 0; i < HOST_MAX_TASKS; i++) {
        /* SLOT_BLOCKED without a deadline is not counted: see the state_t comment. */
        if (s_slot[i].state == SLOT_READY || s_slot[i].state == SLOT_DELAYED
            || s_slot[i].state == SLOT_NEW || (s_slot[i].state == SLOT_BLOCKED && s_slot[i].wake_us)) {
            n++;
        }
    }
    pthread_mutex_unlock(&s_lock);
    return n;
}

void host_task_refuse(int n)
{
    pthread_mutex_lock(&s_lock);
    s_refuse = n;
    pthread_mutex_unlock(&s_lock);
}

int         host_task_created(void)   { return s_created; }
uint64_t    host_task_stack_bytes(void) { return s_total_stack; }
uint32_t    host_task_max_stack(void) { return s_max_stack; }
const char *host_task_last_name(void) { return s_last_name; }

void host_task_reset(void)
{
    /* Only the bookkeeping. A task still holding the baton cannot be
     * abandoned safely, and a test that resets with one in flight has a bug
     * worth hearing about rather than papering over. */
    if (host_task_pending() > 0) {
        fprintf(stderr, "host harness: %d task(s) still in flight at reset; "
                        "pump them or the test is asserting on a half-done "
                        "world\n", host_task_pending());
    }
    s_max_stack = 0;
    s_last_name[0] = '\0';
    s_refuse = 0;
    /* s_created and s_total_stack are deliberately not reset: they are what
     * this process spent, and a suite that resets between cases is still one
     * run of one composed set. */
}
