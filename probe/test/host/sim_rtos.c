/* FreeRTOS for the host: tasks are fibers (ucontext) on a virtual clock, so
 * a run of blink periods and question timeouts takes milliseconds and always
 * runs the same way. Tasks run when the main flow blocks, in wake-time order;
 * esp_rom_delay_us busy-waits on target, so it moves the clock only. */
#define _XOPEN_SOURCE 700
#include <stdlib.h>
#include <string.h>
#include <ucontext.h>

#include "idf_all.h"
#include "sim.h"

#define MAX_FIBERS 16
#define FIBER_STACK (256 * 1024)

typedef struct fiber {
    ucontext_t ctx;
    TaskFunction_t fn;
    void *arg;
    uint64_t wake_us;
    bool done, started;
    char *stack;
} fiber_t;

static fiber_t *s_fib[MAX_FIBERS];
static fiber_t *s_cur;
static ucontext_t s_main;
static uint64_t s_now_us;

uint64_t sim_now_us(void) { return s_now_us; }
bool sim_in_fiber(void) { return s_cur != NULL; }

static void trampoline(void)
{
    fiber_t *f = s_cur;
    f->fn(f->arg);
    /* A task function that returns without vTaskDelete is a target bug
     * (FreeRTOS asserts); here it simply ends. */
    f->done = true;
    swapcontext(&f->ctx, &s_main);
}

static void run_fiber(fiber_t *f)
{
    s_cur = f;
    if (!f->started) {
        f->started = true;
        getcontext(&f->ctx);
        f->ctx.uc_stack.ss_sp = f->stack;
        f->ctx.uc_stack.ss_size = FIBER_STACK;
        f->ctx.uc_link = &s_main;
        makecontext(&f->ctx, trampoline, 0);
    }
    swapcontext(&s_main, &f->ctx);
    s_cur = NULL;
    if (f->done) {
        for (int i = 0; i < MAX_FIBERS; i++) {
            if (s_fib[i] == f) {
                s_fib[i] = NULL;
            }
        }
        free(f->stack);
        free(f);
    }
}

void sim_advance_us(uint64_t us)
{
    if (s_cur) {                    /* a task waiting: yield to the main flow */
        s_cur->wake_us = s_now_us + us;
        fiber_t *me = s_cur;
        swapcontext(&me->ctx, &s_main);
        return;
    }
    uint64_t target = s_now_us + us;
    for (;;) {
        fiber_t *next = NULL;
        for (int i = 0; i < MAX_FIBERS; i++) {
            fiber_t *f = s_fib[i];
            if (f && !f->done && f->wake_us <= target
                && (!next || f->wake_us < next->wake_us)) {
                next = f;
            }
        }
        if (!next) {
            break;
        }
        if (next->wake_us > s_now_us) {
            s_now_us = next->wake_us;
        }
        run_fiber(next);
        sim_world_tick();
    }
    s_now_us = target;
    sim_world_tick();
}

void vTaskDelay(TickType_t ticks)
{
    sim_advance_us((uint64_t) ticks * 1000u);
}

TickType_t xTaskGetTickCount(void)
{
    return (TickType_t) (s_now_us / 1000u);
}

void esp_rom_delay_us(uint32_t us)
{
    s_now_us += us;
}

int64_t esp_timer_get_time(void) { return (int64_t) s_now_us; }

BaseType_t xTaskCreate(TaskFunction_t fn, const char *name, uint32_t stack,
                       void *arg, UBaseType_t prio, TaskHandle_t *out)
{
    (void) name; (void) stack; (void) prio;
    for (int i = 0; i < MAX_FIBERS; i++) {
        if (!s_fib[i]) {
            fiber_t *f = calloc(1, sizeof(*f));
            f->fn = fn;
            f->arg = arg;
            f->wake_us = s_now_us;
            f->stack = malloc(FIBER_STACK);
            s_fib[i] = f;
            if (out) {
                *out = f;
            }
            return pdPASS;
        }
    }
    sim_note("rtos", "xTaskCreate refused: more than 16 live tasks");
    return pdFAIL;
}

void vTaskDelete(TaskHandle_t t)
{
    fiber_t *f = t ? (fiber_t *) t : s_cur;
    if (!f) {
        return;
    }
    f->done = true;
    if (f == s_cur) {
        swapcontext(&f->ctx, &s_main);     /* never resumed */
    }
}

UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t t)
{
    (void) t;
    return 4096;
}

/* ---- the console's line queue -----------------------------------------
 * Only console.c's s_lines exists. A blocking receive is the probe waiting
 * for a typed line (probe_ask_line), so it is put to the operator; a zero-wait
 * receive is probe_ask draining stale input, which the operator can seed. */
typedef struct { int dummy; } sim_queue_t;
static sim_queue_t s_q;

QueueHandle_t xQueueCreate(UBaseType_t len, UBaseType_t item)
{
    (void) len; (void) item;
    return &s_q;
}

bool (*sim_typed_line)(char *out, size_t size, uint32_t wait_ms);

/* A peeked line is held until the next receive takes it. */
static char s_peeked[96];
static bool s_held;

BaseType_t xQueuePeek(QueueHandle_t q, void *out, TickType_t wait)
{
    if (!s_held && xQueueReceive(q, s_peeked, wait) != pdTRUE) {
        return pdFALSE;
    }
    s_held = true;
    memcpy(out, s_peeked, sizeof s_peeked);
    return pdTRUE;
}

BaseType_t xQueueReceive(QueueHandle_t q, void *out, TickType_t wait)
{
    (void) q;
    if (s_held) {
        s_held = false;
        memcpy(out, s_peeked, sizeof s_peeked);
        return pdTRUE;
    }
    if (sim_in_fiber()) {
        /* console.c's dispatcher task waiting for a command: none come. */
        for (;;) {
            vTaskDelay(3600u * 1000u);
        }
    }
    if (sim_typed_line) {
        return sim_typed_line((char *) out, 96, wait) ? pdTRUE : pdFALSE;
    }
    if (wait == 0) {
        return sim_op_stale_line((char *) out, 96) ? pdTRUE : pdFALSE;
    }
    if (sim_op_line((char *) out, 96)) {
        return pdTRUE;
    }
    if (wait != portMAX_DELAY) {
        vTaskDelay(wait);
    }
    return pdFALSE;
}

BaseType_t xQueueSend(QueueHandle_t q, const void *in, TickType_t wait)
{
    (void) q; (void) in; (void) wait;
    return pdTRUE;
}

typedef struct { int count; } sim_sem_t;

SemaphoreHandle_t xSemaphoreCreateCounting(UBaseType_t max, UBaseType_t init)
{
    (void) max;
    sim_sem_t *s = calloc(1, sizeof(*s));
    s->count = (int) init;
    return s;
}

BaseType_t xSemaphoreTake(SemaphoreHandle_t h, TickType_t wait)
{
    sim_sem_t *s = h;
    if (s && s->count > 0) {
        s->count--;
        return pdTRUE;
    }
    vTaskDelay(wait);
    return pdFALSE;
}

BaseType_t xSemaphoreGiveFromISR(SemaphoreHandle_t h, BaseType_t *woken)
{
    sim_sem_t *s = h;
    if (s) {
        s->count++;
    }
    if (woken) {
        *woken = pdFALSE;
    }
    return pdTRUE;
}

/* calib.c: drop every task between frames (they are suspended, never resumed). */
void sim_kill_tasks(void)
{
    for (int i = 0; i < MAX_FIBERS; i++) {
        if (s_fib[i] && s_fib[i] != s_cur) {
            free(s_fib[i]->stack);
            free(s_fib[i]);
            s_fib[i] = NULL;
        }
    }
}
