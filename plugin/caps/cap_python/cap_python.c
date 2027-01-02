/* The `python` capability's platform half: the fixed heap, the interpreter's own stack, the budget's
 * clock, and the queue a handler's writes and emits wait in until the renderer applies them on its
 * own task. python_vm.c is the interpreter. Experimental. @req PLG-102 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "py/gc.h"
#include "py/runtime.h"
#include "py/stackctrl.h"
#include "shared/runtime/gchelper.h"

#include "cap_python.h"
#include "python_vm.h"
#if CAP_PYTHON_SESSION

/* A session (python_dev_session.c: a network-granted app, PLG-124, or a dev session, DEV-49) borrows the one
 * interpreter: the entries below are renamed here and wrapped at the end of this file, so a build without the session
 * (a host test, render.wasm) compiles exactly what it did. */
#include "python_dev.h"
#define cap_python_start doc_python_start
#define cap_python_stop doc_python_stop
#define cap_python_running doc_python_running
#define cap_python_verb doc_python_verb
#define cap_python_tick doc_python_tick
#define cap_python_due doc_python_due
#define cap_python_frame doc_python_frame
#define python_budget_poll doc_python_budget_poll
#define cap_python_report doc_python_report
#define cap_python_over doc_python_over
const char *doc_python_report(void);
const char *doc_python_over(void);
bool doc_python_start(const char *source, size_t length);
void doc_python_stop(void);
bool doc_python_running(void);
bool doc_python_verb(const char *verb);
bool doc_python_tick(uint32_t now_ms);
bool doc_python_due(uint32_t now_ms, uint32_t *wait_ms, bool *frame);
bool doc_python_frame(uint32_t now_ms);
void doc_python_budget_poll(void);
#endif

#ifdef ESP_PLATFORM
#include <assert.h>
#include "esp_attr.h"
#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_private/cache_utils.h"
#include "esp_private/system_internal.h"   /* esp_system_abort, for the silent assert's report */
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#if defined(__xtensa__)
#include "xtensa/hal.h"
#endif
#define PYTHON_STACK_BYTES 16384u
#define PYTHON_STACK_MARGIN 2048u   /* below the stack check, for the C frames a raise still runs */
#else
#include <time.h>
#if !defined(__wasm__)
#include <pthread.h>
#endif
#define PYTHON_STACK_BYTES (256u * 1024u)
#define PYTHON_STACK_MARGIN (32u * 1024u)   /* guard page, TLS and a sanitizer's larger frames below the check */
#define DISPATCH_SLICE_MS 10L
#define DISPATCH_WALL_FACTOR 10
#endif
/* A script's top level compiles with at most 2 KB of the stack in use, so it gets the whole nesting bound. */
_Static_assert(2048u + PYTHON_COMPILE_BASE_BYTES + CAP_PYTHON_NESTING_MAX * PYTHON_COMPILE_NODE_BYTES
               <= PYTHON_STACK_BYTES - PYTHON_STACK_MARGIN, "the nesting bound fits the interpreter's stack");

/* The heap and one handler's effects, applied after it returned; in PSRAM. */
typedef struct {
    python_queue_t queue;
    char literals[CAP_PYTHON_WRITES_MAX][PYTHON_LITERAL_ROOM];
    uint32_t timed_calls, longest_us;   /* the running script's handler calls and what they cost */
    uint64_t interpreter_us, renderer_us;
    char report[CAP_PYTHON_REPORT_BYTES];
    size_t error;   /* how much of `report`'s end is the error a traceback names; 0: no traceback */
    bool closed;   /* the script was stopped with its document: `report` is then its figures, no fault */
    uint8_t heap[CAP_PYTHON_HEAP_BYTES];
} python_room_t;

static const cap_python_host_t *s_host;
static python_room_t *s_room;
static int64_t s_deadline_us;
/* The panel's restart-loop guard (doc_guard.c); a build without one lets every script run and counts nothing. */
__attribute__((weak)) bool doc_guard_script_allowed(void) { return true; }
__attribute__((weak)) void doc_guard_script_stalled(void) {}
static bool s_stalled;   /* a job outlived its budget inside C: its task is suspended, so no script runs again */

#ifndef ESP_PLATFORM
static int64_t clock_microseconds(clockid_t clock)
{
    struct timespec now;
    clock_gettime(clock, &now);
    return (int64_t) now.tv_sec * 1000000 + now.tv_nsec / 1000;
}
#endif

static int64_t clock_us(void)
{
#ifdef ESP_PLATFORM
    return esp_timer_get_time();
#else
    return clock_microseconds(CLOCK_MONOTONIC);
#endif
}

/* A native host times the budget in thread CPU time: a busy CI machine's preemption must not stop a script. */
static int64_t budget_clock_us(void)
{
#if defined(ESP_PLATFORM) || defined(__wasm__)
    return clock_us();
#else
    return clock_microseconds(CLOCK_THREAD_CPUTIME_ID);
#endif
}

void python_budget_begin(uint32_t milliseconds) { s_deadline_us = budget_clock_us() + (int64_t) milliseconds * 1000; }

void python_budget_poll(void)
{
    if (budget_clock_us() > s_deadline_us) mp_sched_vm_abort();
}

/* The report as one log line: a warning for a refusal, a stop or a bound; information otherwise. */
static void log_report(bool warning)
{
#ifdef ESP_PLATFORM
    if (warning) ESP_LOGW("python", "%s", s_room->report);
    else ESP_LOGI("python", "%s", s_room->report);
#else
    fprintf(stderr, "python: %s%s\n", warning ? "" : "(note) ", s_room->report);
#endif
}

void python_say(const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(s_room->report, sizeof s_room->report, format, arguments);
    va_end(arguments);
    s_room->error = 0;
    log_report(true);
}

void python_say_error(size_t length) { s_room->error = length; }

uint32_t python_now_ms(void) { return s_host->now_ms(); }

/* ------------------------------------------------------- the queue both interpreters write into -- */

_Static_assert(CAP_PYTHON_WRITES_MAX == 64u, "the refusal below names the bound");
const char PYTHON_QUEUE_FULL[] = "64 distinct keys per handler is the bound";

const char *python_queue_literal(const python_queue_t *queue, unsigned slot) { return queue->literals + slot * PYTHON_LITERAL_ROOM; }

const char *python_queue_write(python_queue_t *queue, const char *key, const char *literal)
{
    static char refused[CAP_PYTHON_KEY_BYTES + 48];   /* one interpreter writes at a time */
    if (queue->no_memory[0]) {
        snprintf(refused, sizeof refused, PYTHON_NO_MEMORY " in the document for '%s'", queue->no_memory);
        queue->no_memory[0] = '\0';
        return refused;
    }
    unsigned write = 0;
    while (write < queue->write_count && strcmp(queue->writes[write].key, key)) write++;
    if (write == CAP_PYTHON_WRITES_MAX) return PYTHON_QUEUE_FULL;
    snprintf(queue->writes[write].key, CAP_PYTHON_KEY_BYTES, "%s", key);
    memcpy(queue->literals + write * PYTHON_LITERAL_ROOM, literal, strlen(literal) + 1);
    if (write == queue->write_count) queue->write_count++;
    return NULL;
}

const char *python_queue_emit(python_queue_t *queue, const char *verb, const double *value)
{
    if (queue->emit_count == CAP_PYTHON_EMITS_MAX) return PYTHON_QUEUE_FULL;
    python_emit_t *emit = &queue->emits[queue->emit_count++];
    snprintf(emit->verb, sizeof emit->verb, "%s", verb);
    emit->valued = value != NULL;
    emit->value = value ? *value : 0.0;
    return NULL;
}

void python_queue_apply(python_queue_t *queue, const cap_python_host_t *host)
{
    unsigned writes = host ? queue->write_count : 0, emits = host ? queue->emit_count : 0;
    queue->write_count = queue->emit_count = 0;   /* before the host runs: what it sets off queues afresh */
    for (unsigned write = 0; write < writes; write++) host->set(queue->writes[write].key, python_queue_literal(queue, write));
    python_no_memory_take(queue->no_memory);
    if (writes) host->redraw();
    for (unsigned emit = 0; emit < emits; emit++)
        host->emit(queue->emits[emit].verb, queue->emits[emit].valued ? &queue->emits[emit].value : NULL);
}

/* ------------------------------------------------------- the document's route -- */

size_t python_decode_literal(const char *literal, char *out, size_t room)
{
    size_t length = 0;
    for (const char *at = literal + 1; *at && *at != '"'; at++) {   /* the writer escapes every quote inside */
        char byte = *at;
        if (byte == '\\' && *++at == 'u') {   /* the writer's \u00XX, for a control character */
            char digits[3] = { at[3], at[4], '\0' };
            byte = (char) strtoul(digits, NULL, 16);
            at += 4;
        } else if (byte == '\\') {
            byte = *at == 'n' ? '\n' : *at == 'r' ? '\r' : *at == 't' ? '\t' : *at;
        }
        if (length + 1 < room) out[length] = byte;
        length++;
    }
    if (length < room) out[length] = '\0';
    return length;
}

/* The literal this handler last set for `key`, NULL for none. */
static const char *queued_literal(const char *key)
{
    const python_queue_t *queue = &s_room->queue;
    for (unsigned write = queue->write_count; write-- > 0;)
        if (!strcmp(queue->writes[write].key, key)) return python_queue_literal(queue, write);
    return NULL;
}

/* A key this handler set reads as set. */
bool python_read(const char *key, cap_python_value_t *out)
{
    const char *literal = queued_literal(key);
    if (literal) {
        memset(out, 0, sizeof *out);
        if (literal[0] == '"') {
            out->kind = python_decode_literal(literal, out->text, sizeof out->text) < sizeof out->text ? CAP_PYTHON_TEXT : CAP_PYTHON_UNREADABLE;
        } else if (literal[0] == '[') {
            out->kind = CAP_PYTHON_UNREADABLE;
        } else if (!strcmp(literal, "true") || !strcmp(literal, "false")) {
            out->kind = CAP_PYTHON_TRUTH;
            out->truth = literal[0] == 't';
        } else {
            out->kind = CAP_PYTHON_NUMBER;
            out->number = strtod(literal, NULL);
        }
        return true;
    }
    return s_host->get(key, out);
}

size_t python_read_text(const char *key, char *out, size_t room)
{
    const char *literal = queued_literal(key);
    if (literal) return literal[0] == '"' ? python_decode_literal(literal, out, room) : (size_t) -1;
    return s_host->get_text ? s_host->get_text(key, out, room) : (size_t) -1;
}

static char s_no_memory[CAP_PYTHON_KEY_BYTES];   /* the renderer's task only */

void cap_python_no_memory(const char *key) { snprintf(s_no_memory, sizeof s_no_memory, "%s", key); }

bool python_no_memory_take(char key[CAP_PYTHON_KEY_BYTES])
{
    if (!s_no_memory[0]) return false;
    memcpy(key, s_no_memory, CAP_PYTHON_KEY_BYTES);
    s_no_memory[0] = '\0';
    return true;
}

const char *python_write(const char *key, const char *literal) { return python_queue_write(&s_room->queue, key, literal); }

const char *python_document_emit(const char *verb, const double *value)
{
    return python_queue_emit(&s_room->queue, verb, value) ? "8 emits per handler is the bound" : NULL;
}

/* ------------------------------------------------------- the interpreter's stack -- */

typedef enum { JOB_START, JOB_STOP, JOB_VERB, JOB_TICK, JOB_FRAME } job_kind_t;
static struct {
    job_kind_t kind;
    const char *text;
    size_t length;
    uint32_t now_ms;
    bool result;
} s_job;

/* A failed MicroPython check, a budget or a raise outside every handler lands at `outer`: the script stops, not the panel. @req PLG-136 */
static void run_job(void)
{
    nlr_buf_t outer;
    if (nlr_push(&outer) == 0) {
        python_run_enter(&outer);
        switch (s_job.kind) {
        case JOB_START: s_job.result = python_vm_start(s_room->heap, sizeof s_room->heap, s_job.text, s_job.length, &PYTHON_DOCUMENT_ROUTE, NULL); break;
        case JOB_STOP:  python_vm_stop(); break;
        case JOB_VERB:  s_job.result = python_vm_verb(s_job.text); break;
        case JOB_TICK:  s_job.result = python_vm_tick(s_job.now_ms); break;
        case JOB_FRAME: s_job.result = python_vm_frame(s_job.now_ms); break;
        }
        python_run_leave();
        nlr_pop();
        return;
    }
    python_run_leave();
    char check[64];
    if (python_run_failed_check(check, sizeof check)) python_say("%s: script stopped", check);
    else if (outer.ret_val) python_say("%s raised outside a handler: script stopped", mp_obj_get_type_str(MP_OBJ_FROM_PTR(outer.ret_val)));
    else python_say("the script ran past its budget outside a handler: script stopped");
    python_vm_stop();
    s_job.result = false;
}

#ifdef ESP_PLATFORM
static TaskHandle_t s_task;
static SemaphoreHandle_t s_done;

static void python_task(void *unused)
{
    (void) unused;
    mp_stack_ctrl_init();
    mp_stack_set_limit(PYTHON_STACK_BYTES - PYTHON_STACK_MARGIN);
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        run_job();
        xSemaphoreGive(s_done);
    }
}

/* Runs the job and waits for it: a script ends at its budget (PLG-197), and a task still at work after `wait_ms` is suspended. */
static bool dispatch(uint32_t wait_ms)
{
    UBaseType_t priority = uxTaskPriorityGet(NULL);
    if (uxTaskPriorityGet(s_task) != priority) vTaskPrioritySet(s_task, priority);   /* the waiting caller's */
    xTaskNotifyGive(s_task);
    if (xSemaphoreTake(s_done, pdMS_TO_TICKS(wait_ms)) == pdTRUE) return true;
    vTaskSuspend(s_task);
    return false;
}

static bool make_room(void)
{
    s_room = heap_caps_calloc(1, sizeof *s_room, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_done = s_room ? xSemaphoreCreateBinary() : NULL;
    if (s_done && xTaskCreatePinnedToCoreWithCaps(python_task, "python", PYTHON_STACK_BYTES, NULL,
                                                  uxTaskPriorityGet(NULL), &s_task, xPortGetCoreID(),
                                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS) {
        ESP_LOGI("python", "up: %u bytes of heap and queues and a %u-byte stack in PSRAM",
                 (unsigned) sizeof *s_room, PYTHON_STACK_BYTES);
        return true;
    }
    ESP_LOGW("python", "no %u bytes of PSRAM for the heap and a %u-byte stack: `python` is not announced",
             (unsigned) sizeof *s_room, PYTHON_STACK_BYTES);
    if (s_done) vSemaphoreDelete(s_done);
    heap_caps_free(s_room);
    s_room = NULL;
    s_done = NULL;
    return false;
}

void gc_collect(void)
{
    gc_collect_start();
#if defined(__xtensa__)
    xthal_window_spill();
#endif
    gc_helper_collect_regs_and_stack();
    gc_collect_end();
}
#elif defined(__wasm__)
/* No threads: the caller's stack, whose C locals the collector cannot see; it collects only between handlers. */
#define WASM_STACK_LIMIT (32u * 1024u)
static bool dispatch(uint32_t wait_ms)
{
    (void) wait_ms;   /* one thread: a call no budget reaches is the page's to stop */
    mp_stack_ctrl_init();
    mp_stack_set_limit(WASM_STACK_LIMIT);
    run_job();
    return true;
}

static bool make_room(void)
{
    s_room = calloc(1, sizeof *s_room);
    return s_room != NULL;
}

void gc_collect(void)
{
    if (!python_vm_between_calls()) return;   /* a value only a wasm local holds would be freed */
    gc_collect_start();
    gc_collect_end();
}
#else
/* A thread of the interpreter's own, its stack a known size whatever thread the caller runs on. */
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_wake = PTHREAD_COND_INITIALIZER;
static bool s_job_pending, s_job_done;
static pthread_t s_thread;

static void *python_thread(void *unused)
{
    (void) unused;
    mp_stack_ctrl_init();
    mp_stack_set_limit(PYTHON_STACK_BYTES - PYTHON_STACK_MARGIN);
    pthread_mutex_lock(&s_lock);
    for (;;) {
        while (!s_job_pending) pthread_cond_wait(&s_wake, &s_lock);
        s_job_pending = false;
        pthread_mutex_unlock(&s_lock);
        run_job();
        pthread_mutex_lock(&s_lock);
        s_job_done = true;
        pthread_cond_broadcast(&s_wake);
    }
    return NULL;
}

/* A stalled thread is left inside its call; the wait is its CPU time, as its budget is, so load cannot stall a script. */
static bool dispatch(uint32_t wait_ms)
{
    clockid_t interpreter_clock;
    if (pthread_getcpuclockid(s_thread, &interpreter_clock)) interpreter_clock = CLOCK_MONOTONIC;
    int64_t limit_us = (int64_t) wait_ms * 1000, began_us = clock_microseconds(interpreter_clock), wall_began_us = clock_us();
    pthread_mutex_lock(&s_lock);
    s_job_done = false;
    s_job_pending = true;
    pthread_cond_broadcast(&s_wake);
    while (!s_job_done) {
        struct timespec slice;
        clock_gettime(CLOCK_REALTIME, &slice);
        slice.tv_nsec += DISPATCH_SLICE_MS * 1000000L;
        if (slice.tv_nsec >= 1000000000L) {
            slice.tv_sec++;
            slice.tv_nsec -= 1000000000L;
        }
        pthread_cond_timedwait(&s_wake, &s_lock, &slice);
        if (s_job_done) break;
        /* a call blocked off the CPU still ends the wait, after a wall time no busy machine reaches */
        if (clock_microseconds(interpreter_clock) - began_us >= limit_us || clock_us() - wall_began_us >= limit_us * DISPATCH_WALL_FACTOR) break;
    }
    bool answered = s_job_done;
    pthread_mutex_unlock(&s_lock);
    return answered;
}

static bool make_room(void)
{
    pthread_attr_t attributes;
    s_room = calloc(1, sizeof *s_room);
    bool started = s_room && !pthread_attr_init(&attributes) &&
                   !pthread_attr_setstacksize(&attributes, PYTHON_STACK_BYTES) &&
                   !pthread_create(&s_thread, &attributes, python_thread, NULL);
    if (started) pthread_detach(s_thread);
    else fprintf(stderr, "python: no %u-byte heap or %u-byte thread: `python` is not announced\n",
                 (unsigned) sizeof *s_room, PYTHON_STACK_BYTES);
    if (!started) {
        free(s_room);
        s_room = NULL;
    }
    return started;
}

void gc_collect(void)
{
    gc_collect_start();
    gc_helper_collect_regs_and_stack();
    gc_collect_end();
}
#endif

void nlr_jump_fail(void *value)
{
    (void) value;
    abort();
}

/* ------------------------------------------------------- a failed MicroPython check -- @req PLG-136 */

/* CMakeLists.txt's -fmacro-prefix-map names MicroPython's py/ files so in __FILE__: IDF's assert passes only a base name. */
#define MICROPYTHON_FILE_MARK "micropython-py-"

static struct {
    nlr_buf_t *outer;   /* the run's last abort point; NULL between runs */
    void *task;         /* the task running it */
    const char *file;   /* the failed check that ended this run, the mark cut off */
    int line;
    uint8_t holds;      /* C code holds what a jump past it would leak */
    bool stopped;       /* this boot's one stop: a second failed check reboots */
} s_run;

static void *running_task(void)
{
#ifdef ESP_PLATFORM
    return xTaskGetCurrentTaskHandle();
#elif defined(__wasm__)
    return NULL;
#else
    return (void *) (uintptr_t) pthread_self();
#endif
}

void python_run_enter(nlr_buf_t *outer)
{
#ifdef ESP_PLATFORM
    assert(esp_ptr_external_ram(esp_cpu_get_sp()));   /* the assert wrap stops a run only on a PSRAM stack */
#endif
    s_run.outer = outer;
    s_run.task = running_task();
    s_run.file = NULL;
    nlr_set_abort(outer);
    MP_STATE_VM(vm_abort) = false;   /* a budget hit at the last run's final return would stop this one at once */
}

void python_run_leave(void)
{
    nlr_set_abort(NULL);   /* the dev worker shares the abort point: never leave it naming a dead frame */
    s_run.outer = NULL;
    s_run.task = NULL;
}

void python_run_hold(bool holding)
{
    if (holding) s_run.holds++;
    else s_run.holds--;
}

bool python_run_failed_check(char *text, size_t room)
{
    if (s_run.file) snprintf(text, room, "MicroPython failed its check at py/%s:%d", s_run.file, s_run.line);
    return s_run.file != NULL;
}

/* Returns unless `file` is MicroPython's and this task runs the interpreter with nothing held; else ends the run.
 * Never inlined: the IRAM wrapper below must not carry it. */
static __attribute__((noinline)) void stop_at_failed_check(const char *file, int line)
{
    const char *slash = file ? strrchr(file, '/') : NULL;
    const char *name = slash ? slash + 1 : file;
    if (!name || strncmp(name, MICROPYTHON_FILE_MARK, strlen(MICROPYTHON_FILE_MARK)) || !s_run.outer || s_run.holds ||
        s_run.stopped || s_run.task != running_task())
        return;
    s_run.stopped = true;
    s_run.file = name + strlen(MICROPYTHON_FILE_MARK);
    s_run.line = line;
    nlr_set_abort(s_run.outer);
    nlr_jump_abort();
}

/* The C library's assert entry, wrapped at link time (CMakeLists.txt, test_cap_python.py): nothing in MicroPython changes. */
#ifdef ESP_PLATFORM
#ifdef __XTENSA__
#define ASSERT_CALL_BYTES 3   /* what IDF's assert.c takes off a return address */
#else
#define ASSERT_CALL_BYTES 4
#endif
__attribute__((noreturn)) void __real___assert_func(const char *file, int line, const char *function, const char *expression);   // namecheck: ok the linker's --wrap names it
__attribute__((noreturn)) void __wrap___assert_func(const char *file, int line, const char *function, const char *expression);
#if CONFIG_COMPILER_OPTIMIZATION_ASSERTIONS_SILENT
/* `text` from `at` on, but not past `end`; the place behind it. In IRAM with its caller, the wrapper. */
static char *IRAM_ATTR put_text(char *at, const char *text, const char *end)
{
    while (*text && at < end) *at++ = *text++;
    return at;
}

/* `value` in `base` with `least` digits or more, ten at most; the place behind it. */
static char *IRAM_ATTR put_number(char *at, uint32_t value, uint32_t base, int least)
{
    char digits[10];
    int count = 0;
    for (; value || count < least; value /= base) {
        uint32_t digit = value % base;
        digits[count++] = (char) (digit < 10 ? '0' + digit : 'a' + digit - 10);
    }
    while (count) *at++ = digits[--count];
    return at;
}
#endif

/* IRAM code asserts with the flash cache off: nothing in flash may run or be read on that path. */
void IRAM_ATTR __wrap___assert_func(const char *file, int line, const char *function, const char *expression)
{
    /* The interpreter's stacks are in PSRAM, which code with the cache off never runs on. */
    if (esp_ptr_external_ram(esp_cpu_get_sp())) stop_at_failed_check(file, line);
#if CONFIG_COMPILER_OPTIMIZATION_ASSERTIONS_SILENT
    /* IDF's silent report names its caller, which is this wrapper: the check's own address is written here, then the
     * file and line a MicroPython check still carries (port/python_check.h). No text of flash is read with the cache off. */
    char report[80], *at = put_text(report, DRAM_STR("assert failed: 0x"), report + sizeof report);
    at = put_number(at, (uint32_t) (__builtin_return_address(0) - ASSERT_CALL_BYTES), 16, 8);
    if (line > 0) {
        *at++ = ' ';
        if (file && spi_flash_cache_enabled()) at = put_text(at, file, report + sizeof report - 14);   /* ':', ten digits, ' ' and the end after it */
        *at++ = ':';
        at = put_number(at, (uint32_t) line, 10, 1);
        *at++ = ' ';
    }
    *at = '\0';
    (void) function;
    (void) expression;
    esp_system_abort(report);
#else
    if (!spi_flash_cache_enabled() && esp_ptr_in_drom(function)) {   /* IDF would print its caller, which is this wrapper */
        _Static_assert(sizeof s_run >= sizeof "0x00000000", "the caller's address is written over s_run");
        char *caller = (char *) &s_run;   /* nothing reads it again; a string on a PSRAM stack would pass for flash */
        caller[0] = '0';
        caller[1] = 'x';
        itoa((int) (__builtin_return_address(0) - ASSERT_CALL_BYTES), caller + 2, 16);
        function = caller;
    }
    __real___assert_func(file, line, function, expression);
#endif
}
#elif defined(__GLIBC__) || defined(__wasm__)   /* the browser's renderer links the wrap too (harness.python_real_parts) */
__attribute__((noreturn)) void __real___assert_fail(const char *expression, const char *file, unsigned int line, const char *function);
__attribute__((noreturn)) void __wrap___assert_fail(const char *expression, const char *file, unsigned int line, const char *function);
void __wrap___assert_fail(const char *expression, const char *file, unsigned int line, const char *function)
{
    stop_at_failed_check(file, (int) line);
    __real___assert_fail(expression, file, line, function);
}
#elif defined(__BIONIC__)   /* android/mkapk.py links the wrap */
__attribute__((noreturn)) void __real___assert2(const char *file, int line, const char *function, const char *expression);   // namecheck: ok the linker's --wrap names it
__attribute__((noreturn)) void __wrap___assert2(const char *file, int line, const char *function, const char *expression);
void __wrap___assert2(const char *file, int line, const char *function, const char *expression)
{
    stop_at_failed_check(file, line);
    __real___assert2(file, line, function, expression);
}
#endif

/* --------------------------------------------------------------- the surface -- */

/* A board takes its PSRAM at boot, so a panel without it never announces `python`; a host's heap grows, so the
 * room is taken by the first script and a page's documents without one cost nothing. */
bool cap_python_up(const cap_python_host_t *host)
{
#ifdef ESP_PLATFORM
    if (!s_room && !make_room()) return false;   /* s_host stays NULL, so `python` is not announced @req PLG-102 */
#endif
    s_host = host;
    return host != NULL;
}

bool cap_python_ready(void) { return s_host != NULL; }

bool cap_python_running(void) { return s_room && python_vm_running(); }

/* dispatch(); when the interpreter never answered, the script is off for good and said so. @req PLG-140 */
static bool dispatch_or_stop(void)
{
    uint32_t budget = s_job.kind == JOB_START ? CAP_PYTHON_START_BUDGET_MS : CAP_PYTHON_CALL_BUDGET_MS;
    if (dispatch(budget + CAP_PYTHON_STALL_MS)) return true;
    s_stalled = true;
    python_vm_abandon();
    doc_guard_script_stalled();
    s_job.result = false;
    python_say("the interpreter stalled in a call: no script runs until the panel restarts");
    return false;
}

const char *cap_python_report(void) { return s_room ? s_room->report : ""; }
/* Why the document's script no longer runs, unless it ended by itself or with its document; NULL then. */
static const char *document_over(void)
{
    if (!s_room || s_room->closed || !s_room->report[0]) return NULL;
    size_t length = strlen(s_room->report);
    return s_room->report + (s_room->error && s_room->error < length ? length - s_room->error : 0);
}
const char *cap_python_over(void) { return cap_python_running() ? NULL : document_over(); }

/* What a document's script printed: a ring allocated by its first reader, so an image nobody reads it on spends no heap;
 * a read racing a print may tear a line. */
static char *s_log;
static size_t s_log_end, s_log_used;

void python_document_print(const char *text, size_t length)
{
    printf("%.*s", (int) length, text);
    if (!s_log) return;
    for (size_t index = 0; index < length; index++) {
        s_log[s_log_end] = text[index];
        s_log_end = (s_log_end + 1) % CAP_PYTHON_LOG_BYTES;
    }
    s_log_used = s_log_used + length < CAP_PYTHON_LOG_BYTES ? s_log_used + length : CAP_PYTHON_LOG_BYTES;
}

size_t cap_python_log(char *out, size_t room)
{
    if (!s_log && !(s_log = malloc(CAP_PYTHON_LOG_BYTES))) room = 1;
    size_t length = s_log_used < room ? s_log_used : room - 1;
    size_t start = (s_log_end + CAP_PYTHON_LOG_BYTES - length) % CAP_PYTHON_LOG_BYTES;
    for (size_t index = 0; index < length; index++) out[index] = s_log[(start + index) % CAP_PYTHON_LOG_BYTES];
    out[length] = '\0';
    return length;
}

/* What the handler just run asked for, on the caller's task; dropped when it failed. */
static void apply(bool ran) { python_queue_apply(&s_room->queue, ran ? s_host : NULL); }

/* dispatch() and apply(), timed when a handler ran: what a frame pays the interpreter, then the renderer. */
static void run_and_apply(bool tick)
{
    uint32_t before = python_vm_handlers_run();
    int64_t began = clock_us();
    dispatch_or_stop();
    int64_t interpreted = clock_us();
    apply(tick ? cap_python_running() : s_job.result);
    if (python_vm_handlers_run() == before) return;
    int64_t ended = clock_us();
    s_room->timed_calls++;
    s_room->interpreter_us += (uint64_t) (interpreted - began);
    s_room->renderer_us += (uint64_t) (ended - interpreted);
    if ((uint32_t) (ended - began) > s_room->longest_us) s_room->longest_us = (uint32_t) (ended - began);
}

bool cap_python_start(const char *source, size_t length)
{
    if (!s_host || s_stalled || (!s_room && !make_room()) || !doc_guard_script_allowed()) return false;
    s_room->report[0] = s_room->queue.no_memory[0] = '\0';
    s_room->error = 0;
    s_room->closed = false;
    s_room->queue.literals = s_room->literals[0];
    if (length > CAP_PYTHON_SOURCE_MAX) {
        cap_python_stop();
        python_say("a script of %u bytes is refused: %u is the bound", (unsigned) length, CAP_PYTHON_SOURCE_MAX);
        return false;
    }
    s_room->timed_calls = s_room->longest_us = 0;
    s_room->interpreter_us = s_room->renderer_us = 0;
    s_job.kind = JOB_START;
    s_job.text = source;
    s_job.length = length;
    dispatch_or_stop();
    apply(s_job.result);
    return s_job.result;
}

void cap_python_stop(void)
{
    if (!cap_python_running()) return;
    s_room->closed = true;
    s_job.kind = JOB_STOP;
    dispatch_or_stop();
    if (!s_room->timed_calls) return;
    snprintf(s_room->report, sizeof s_room->report,
             "stopped after %u handler calls: %u us interpreting and %u us applying each on average, %u us the longest",
             (unsigned) s_room->timed_calls, (unsigned) (s_room->interpreter_us / s_room->timed_calls),
             (unsigned) (s_room->renderer_us / s_room->timed_calls), (unsigned) s_room->longest_us);
    log_report(false);
}

bool cap_python_verb(const char *verb)
{
    if (!cap_python_running()) return false;
    s_job.kind = JOB_VERB;
    s_job.text = verb;
    run_and_apply(false);
    return s_job.result;
}

bool cap_python_tick(uint32_t now_ms)
{
    if (!cap_python_running()) return false;
    s_job.kind = JOB_TICK;
    s_job.now_ms = now_ms;
    run_and_apply(true);
    return s_job.result;
}

/* @req PLG-182 */
bool cap_python_due(uint32_t now_ms, uint32_t *wait_ms, bool *frame)
{
    *frame = false;
    return cap_python_running() && python_vm_due(now_ms, wait_ms, frame);
}

/* Every frame calls it: with no handler it dispatches nothing. @req PLG-182 */
bool cap_python_frame(uint32_t now_ms)
{
    if (!cap_python_running() || !python_vm_frame_handled()) return false;
    s_job.kind = JOB_FRAME;
    s_job.now_ms = now_ms;
    run_and_apply(false);
    return true;
}
#if CAP_PYTHON_SESSION

/* ------------------------------------------------------------- the session's seams -- @req DEV-49 @req PLG-124 */
#undef cap_python_start
#undef cap_python_stop
#undef cap_python_running
#undef cap_python_verb
#undef cap_python_tick
#undef cap_python_due
#undef cap_python_frame
#undef python_budget_poll
#undef cap_python_report
#undef cap_python_over

/* Said by cap_python_report() while it holds: the room is never made under a session (a host makes it lazily, and
 * its thread would take the interpreter's stack while the session's worker has it). */
static const char *s_dev_refusal = "";

const char *cap_python_report(void) { return s_dev_refusal[0] ? s_dev_refusal : doc_python_report(); }

static uint8_t s_network_digest[32];
static bool s_network_lent;

bool cap_python_lend_network(const uint8_t digest[32])
{
    s_network_lent = digest != NULL;
    if (digest) memcpy(s_network_digest, digest, sizeof s_network_digest);
    else python_app_stop();
    return true;
}

void cap_python_lend_secrets(const char *app) { python_app_secrets(app); }

/* The lent grant's script, byte for byte: any other is not it. */
static bool network_granted(const char *source, size_t length)
{
    if (!s_network_lent) return false;
    uint8_t digest[32];
    python_dev_sha256(source, length, digest);
    return !memcmp(digest, s_network_digest, sizeof digest);
}

/* A document's script copied while a stopped app still has the interpreter; the first frame after it lets go starts it. */
static char *s_doc_waiting;
static size_t s_doc_waiting_bytes;

static void doc_waiting_drop(void)
{
    python_dev_free(s_doc_waiting);
    s_doc_waiting = NULL;
}

/* A script not run, said in the log and by cap_python_report(). */
static bool refuse(const char *why)
{
    s_dev_refusal = why;
#ifdef ESP_PLATFORM
    ESP_LOGW("python", "%s", why);
#else
    fprintf(stderr, "python: %s\n", why);
#endif
    return false;
}

static bool doc_wait(const char *source, size_t length)
{
    s_doc_waiting = python_dev_alloc(length + 1);
    if (!s_doc_waiting) return refuse("no PSRAM to hold the document's script until the app ends: it is not run");
    memcpy(s_doc_waiting, source, length);
    s_doc_waiting[length] = '\0';
    s_doc_waiting_bytes = length;
    return true;
}

/* False while the app still holds the interpreter. */
static bool doc_waiting_start(void)
{
    if (python_dev_stuck()) {
        doc_waiting_drop();
        return refuse(python_dev_stuck());
    }
    if (python_app_holds() || !python_dev_doc_enter()) return false;
    doc_python_start(s_doc_waiting, s_doc_waiting_bytes);
    python_dev_doc_leave();
    doc_waiting_drop();
    return true;
}

static bool s_last_app;   /* the last script started was a network app's: the document's report is not about it */

const char *cap_python_over(void)
{
    if (cap_python_running()) return NULL;
    if (s_dev_refusal[0]) return s_dev_refusal;
    return s_last_app ? python_app_over() : document_over();
}

/* The lent grant's script runs on the session's worker; a document's script waits for a stopped app, and while a dev
 * session holds the interpreter it is refused, and said. */
bool cap_python_start(const char *source, size_t length)
{
#if PANEL_PYTHON_SESSION
    if (python_app_rendering()) return refuse("a script of a document loaded by an app's render is not run");   /* @req APP-21 */
#endif
    python_app_stop();
    doc_waiting_drop();
    s_dev_refusal = "";
    s_last_app = length <= CAP_PYTHON_SOURCE_MAX && network_granted(source, length);
    if (s_last_app) {
        const char *why = python_app_start(source, length);
        return !why || refuse(why);
    }
    if (python_app_holds()) return doc_wait(source, length);
    if (!python_dev_doc_enter()) return refuse(python_dev_stuck() ? python_dev_stuck() : "a Python session holds the interpreter: the document's script is not run");
    bool started = doc_python_start(source, length);
    python_dev_doc_leave();
    return started;
}

void cap_python_stop(void)
{
#if PANEL_PYTHON_SESSION
    if (python_app_rendering()) return;   /* the document the app replaces is its own */
#endif
    python_app_stop();
    doc_waiting_drop();
    if (!python_dev_doc_enter()) return;   /* the session stopped it when it took the interpreter */
    doc_python_stop();
    python_dev_doc_leave();
}

/* A tap's verb goes to the session's on() while it holds the interpreter. */
bool cap_python_verb(const char *verb)
{
    if (!python_dev_doc_enter()) return python_dev_forward_verb(verb);
    bool ran = doc_python_verb(verb);
    python_dev_doc_leave();
    return ran;
}

/* The interpreter is one, so the document runs only while no session owns it. */
bool cap_python_running(void) { return python_app_running() || s_doc_waiting || (!python_dev_owns_vm() && doc_python_running()); }

/* The script's timer: an app's sets applied here while it runs. */
bool cap_python_tick(uint32_t now_ms)
{
    if (python_app_running()) {
        python_session_tick();
        return true;
    }
    if (s_doc_waiting && !doc_waiting_start()) return true;
    if (!python_dev_doc_enter()) return false;
    bool timers = doc_python_tick(now_ms);
    python_dev_doc_leave();
    return timers;
}

/* An app's worker sets keys on its own task, which cannot wake the renderer's timer: the renderer asks this often. */
#define APP_POLL_MS 33u

bool cap_python_due(uint32_t now_ms, uint32_t *wait_ms, bool *frame)
{
    *frame = false;
    *wait_ms = APP_POLL_MS;
    if (python_app_running() || s_doc_waiting) return true;
    if (!python_dev_doc_enter()) return false;
    bool timed = doc_python_due(now_ms, wait_ms, frame);
    python_dev_doc_leave();
    return timed;
}

bool cap_python_frame(uint32_t now_ms)
{
    if (!python_dev_doc_enter()) return false;
    bool ran = doc_python_frame(now_ms);
    python_dev_doc_leave();
    return ran;
}

void python_budget_poll(void)
{
    if (python_dev_owns_vm()) python_dev_poll();
    else doc_python_budget_poll();
}

/* On the session worker, with no document call running (python_dev_doc_enter refuses them now). */
void python_doc_interpreter_release(void)
{
    if (!python_vm_running()) return;
    python_vm_stop();
    if (s_room) python_say("the document's script stopped: a Python session took the interpreter");
}

const cap_python_host_t *python_dev_doc_host(void) { return s_host; }
#endif
