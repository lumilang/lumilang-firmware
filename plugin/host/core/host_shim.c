/* @req PLG-21
 *
 * The pieces of ESP-IDF a plugin's logic touches that are not capabilities:
 * an error-name table, a log level, a clock and a random source. Each one is
 * a place the host differs from the board, and each is small enough that the
 * difference is visible in a page rather than buried in a port layer.
 *
 * Tasks used to be here too. They are now host_tasks.c, because modelling
 * them properly took a scheduler.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_app_desc.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"

#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"        /* host_task_park(): a queue wait parks, a send unparks */

/* Not hostplug.h. The merge that brought the queues in reached for it to get
 * host_clock_advance_us() for a binary take, and that function is declared in
 * esp_timer.h above - hostplug.h is the *test* harness s seam and drags in
 * plug.h behind it. This file is linked into harness.py contract, which is
 * built against the capability headers only and carries no plugin runtime at
 * all, so the include did not merely add nothing: it stopped that build
 * compiling. The clock lives with the clock. */

/* --------------------------------------------------------------- app desc */

/* What this image says it is, on the tiers that carry no OTA double.
 *
 * `weak`, and that is the whole design: the OS tier links
 * plugin/host/platform/fake_ota.c, which is where a *scenario* decides the
 * version and project name an image reports, and a strong definition there
 * takes precedence over this one at link time. The tiers below it - a
 * plugin's own logic, and tier 2's headless render - have no scenario and no
 * OTA, and until something read this they had no reason to link one either.
 *
 * The launcher's title is what reads it. `date` and `time` are the build's
 * `__DATE__` and `__TIME__` on a device, and this harness's here, which is
 * the same statement about the same thing. `version` is deliberately left
 * empty rather than invented: nothing may conclude from this tier which set
 * an image is, and a made-up version string is exactly how something would.
 */
const esp_app_desc_t *__attribute__((weak)) esp_app_get_description(void)
{
    static esp_app_desc_t d;
    if (!d.magic_word) {
        d.magic_word = ESP_APP_DESC_MAGIC_WORD;
        snprintf(d.date, sizeof(d.date), "%s", __DATE__);
        snprintf(d.time, sizeof(d.time), "%s", __TIME__);
    }
    return &d;
}

/* ------------------------------------------------------------------ errors */

const char *esp_err_to_name(esp_err_t code)
{
    switch (code) {
    case ESP_OK:                     return "ESP_OK";
    case ESP_FAIL:                   return "ESP_FAIL";
    case ESP_ERR_NO_MEM:             return "ESP_ERR_NO_MEM";
    case ESP_ERR_INVALID_ARG:        return "ESP_ERR_INVALID_ARG";
    case ESP_ERR_INVALID_STATE:      return "ESP_ERR_INVALID_STATE";
    case ESP_ERR_INVALID_SIZE:       return "ESP_ERR_INVALID_SIZE";
    case ESP_ERR_NOT_FOUND:          return "ESP_ERR_NOT_FOUND";
    case ESP_ERR_NOT_SUPPORTED:      return "ESP_ERR_NOT_SUPPORTED";
    case ESP_ERR_TIMEOUT:            return "ESP_ERR_TIMEOUT";
    case ESP_ERR_INVALID_RESPONSE:   return "ESP_ERR_INVALID_RESPONSE";
    case ESP_ERR_INVALID_CRC:        return "ESP_ERR_INVALID_CRC";
    case ESP_ERR_INVALID_VERSION:    return "ESP_ERR_INVALID_VERSION";
    case ESP_ERR_INVALID_MAC:        return "ESP_ERR_INVALID_MAC";
    case ESP_ERR_NOT_FINISHED:       return "ESP_ERR_NOT_FINISHED";
    case ESP_ERR_NOT_ALLOWED:        return "ESP_ERR_NOT_ALLOWED";
    /* esp_http_client's base. A plugin that distinguishes "could not connect"
     * from "the store sent nonsense" is reading these, so a double that can
     * inject one has to be able to name it. */
    case 0x7000:                     return "ESP_ERR_HTTP_BASE";
    case 0x7001:                     return "ESP_ERR_HTTP_MAX_REDIRECT";
    case 0x7002:                     return "ESP_ERR_HTTP_CONNECT";
    case 0x7003:                     return "ESP_ERR_HTTP_WRITE_DATA";
    case 0x7004:                     return "ESP_ERR_HTTP_FETCH_HEADER";
    case 0x7005:                     return "ESP_ERR_HTTP_INVALID_TRANSPORT";
    case 0x7006:                     return "ESP_ERR_HTTP_CONNECTING";
    case 0x7007:                     return "ESP_ERR_HTTP_EAGAIN";
    default:                         break;
    }
    return "UNKNOWN ERROR";
}

/* --------------------------------------------------------------- log level */

esp_log_level_t host_log_level = ESP_LOG_WARN;

void esp_log_level_set(const char *tag, esp_log_level_t level)
{
    (void) tag;                       /* per-tag levels are not modelled */
    host_log_level = level;
}

static int to_stderr(const char *format, va_list arguments) { return vfprintf(stderr, format, arguments); }
vprintf_like_t host_log_function = to_stderr;

vprintf_like_t esp_log_set_vprintf(vprintf_like_t function)
{
    vprintf_like_t before = host_log_function;
    host_log_function = function;
    return before;
}

/* ------------------------------------------------------------------- clock */

static int64_t s_now_us;

static bool s_live;

static int64_t machine_us(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec * 1000000LL + now.tv_nsec / 1000;
}

/* A live clock is the machine's own, counted from here: host_clock_advance_us() then moves nothing. */
int64_t esp_timer_get_time(void) { return s_live ? machine_us() + s_now_us : s_now_us; }
void host_clock_live(void) { s_live = true; s_now_us = -machine_us(); }
void host_clock_set_us(int64_t us) { s_now_us = us; }

/* Armed timers, fired in deadline order by host_timers_run(). A callback may
 * re-arm or stop any timer, its own included. */
struct esp_timer {
    esp_timer_create_args_t args;
    int64_t due_us, period_us;
    bool    armed;
};
#define HOST_TIMERS 16
static struct esp_timer *s_timer[HOST_TIMERS];

static struct esp_timer *next_due(int64_t now)
{
    struct esp_timer *best = NULL;
    for (int i = 0; i < HOST_TIMERS; i++) {
        struct esp_timer *t = s_timer[i];
        if (t && t->armed && t->due_us <= now && (!best || t->due_us < best->due_us)) {
            best = t;
        }
    }
    return best;
}

void host_clock_advance_us(int64_t us) { if (!s_live) s_now_us += us; }

/* The soonest armed timer's deadline, INT64_MAX when none is armed: host_task_idle()'s. @req APP-11 */
int64_t host_timers_next_due_us(void)
{
    int64_t due = INT64_MAX;
    for (int slot = 0; slot < HOST_TIMERS; slot++) {
        const struct esp_timer *timer = s_timer[slot];
        if (timer && timer->armed && timer->due_us < due) {
            due = timer->due_us;
        }
    }
    return due;
}

/* Called by host_task_pump(), on the baton's thread with no task running. */
void host_timers_run(void)
{
    for (struct esp_timer *t; (t = next_due(esp_timer_get_time())); ) {
        t->armed = t->period_us > 0;
        t->due_us += t->period_us;
        t->args.callback(t->args.arg);
    }
}

esp_err_t esp_timer_create(const esp_timer_create_args_t *args, esp_timer_handle_t *out)
{
    for (int i = 0; i < HOST_TIMERS; i++) {
        if (!s_timer[i]) {
            s_timer[i] = calloc(1, sizeof(*s_timer[i]));
            if (!s_timer[i]) return ESP_ERR_NO_MEM;
            s_timer[i]->args = *args;
            *out = s_timer[i];
            return ESP_OK;
        }
    }
    return ESP_ERR_NO_MEM;
}

static esp_err_t arm(esp_timer_handle_t t, uint64_t us, bool periodic)
{
    if (!t || t->armed) return ESP_ERR_INVALID_STATE;
    t->due_us = esp_timer_get_time() + (int64_t) us;
    t->period_us = periodic ? (int64_t) us : 0;
    t->armed = true;
    return ESP_OK;
}

esp_err_t esp_timer_start_once(esp_timer_handle_t t, uint64_t us) { return arm(t, us, false); }
esp_err_t esp_timer_start_periodic(esp_timer_handle_t t, uint64_t us) { return arm(t, us, true); }

esp_err_t esp_timer_stop(esp_timer_handle_t t)
{
    if (!t || !t->armed) return ESP_ERR_INVALID_STATE;
    t->armed = false;
    return ESP_OK;
}

esp_err_t esp_timer_delete(esp_timer_handle_t t)
{
    for (int i = 0; i < HOST_TIMERS; i++) {
        if (s_timer[i] == t) {
            free(t);
            s_timer[i] = NULL;
            return ESP_OK;
        }
    }
    return ESP_ERR_INVALID_ARG;
}

/* -------------------------------------------------------------------- heap */

/* A constant, not a model: the host has no internal-RAM budget to spend from,
 * so there is nothing honest to subtract. First needed by PLG-60's
 * before/after log line (samsung_tv_wasm.c, clock_face_wasm.c) once either
 * plugin got a host test - a diagnostic read, changing nothing, so a fixed
 * answer is exactly as truthful here as a moving one; the real figure is
 * `plugc.py ram`'s job (RAM-MEASURING.md), on the target it is about.
 *
 * Weak: bindings.json's declared home for esp_system.h is
 * plugin/host/platform/fake_platform_reset.c, which carries the same
 * answer for tier 2b - and unlike every other file this tier and tier 1/2
 * each pull from their own directory, host_shim.c and platform's doubles
 * end up linked together, by compose_os() and by android/mkapk.py alike
 * (found by CI, not by inspection - both build a duplicate-symbol link
 * error the first time this file's copy was non-weak). Weak here means
 * either tier alone still gets an answer, and a build that links both
 * takes fake_platform_reset.c's - the same reason fake_reset.c in
 * plugin/host/fakes/ marks its own resets weak. */
__attribute__((weak))
size_t esp_get_free_heap_size(void) { return 200000u; }

/* ------------------------------------------------------------------ random */

/* xorshift32. Not entropy, and nothing here pretends otherwise; what it buys
 * is a run id that is the same on every run so a test can assert on it. */
static uint32_t s_rng = 0x2545f491u;

void host_random_seed(uint32_t seed) { s_rng = seed ? seed : 1u; }

uint32_t esp_random(void)
{
    s_rng ^= s_rng << 13;
    s_rng ^= s_rng >> 17;
    s_rng ^= s_rng << 5;
    return s_rng;
}

void esp_fill_random(void *bytes, size_t count)
{
    for (uint8_t *out = bytes; count; count--) {
        *out++ = (uint8_t) (esp_random() >> 11);
    }
}

/* ------------------------------------------------------------------ queues */

struct host_queue {
    unsigned char *buf;
    UBaseType_t    len, item, count, head;
};

QueueHandle_t xQueueCreate(UBaseType_t length, UBaseType_t item_size)
{
    if (!length || !item_size) return NULL;
    struct host_queue *q = calloc(1, sizeof(*q));
    if (!q) return NULL;
    q->buf = calloc(length, item_size);
    if (!q->buf) { free(q); return NULL; }
    q->len = length;
    q->item = item_size;
    return q;
}

void vQueueDelete(QueueHandle_t q)
{
    if (!q) return;
    free(q->buf);
    free(q);
}

/* A blocking wait: park until a send or the deadline, and look again. Returns
 * false once the caller has waited as long as it asked to, or at once when the
 * caller is not a task and so has nothing to yield to. */
static bool queue_wait(TickType_t wait, int64_t *deadline_us)
{
    if (wait == 0) return false;
    if (wait == portMAX_DELAY) {
        /* No deadline at all: park rather than spin. Yielding here would leave
         * the task runnable forever, and one runnable-forever task is a suite
         * that never settles - which is what the plugin runtime's parked
         * worker would have become. See host_tasks.c on SLOT_BLOCKED. */
        return host_task_park();
    }
    if (*deadline_us < 0) {
        *deadline_us = esp_timer_get_time() + (int64_t) wait * 1000;
    } else if (esp_timer_get_time() >= *deadline_us) {
        return false;
    }
    return host_task_park_until(*deadline_us);
}

BaseType_t xQueueSend(QueueHandle_t q, const void *item, TickType_t wait)
{
    if (!q || !item) return pdFALSE;
    int64_t deadline_us = -1;
    while (q->count == q->len) {
        if (!queue_wait(wait, &deadline_us)) return pdFALSE;
    }
    UBaseType_t slot = (q->head + q->count) % q->len;
    memcpy(q->buf + (size_t) slot * q->item, item, q->item);
    q->count++;
    /* Whatever was parked on an empty queue is runnable again. */
    host_task_unpark_all();
    return pdTRUE;
}

BaseType_t xQueueReceive(QueueHandle_t q, void *out, TickType_t wait)
{
    if (!q || !out) return pdFALSE;
    int64_t deadline_us = -1;
    while (q->count == 0) {
        if (!queue_wait(wait, &deadline_us)) return pdFALSE;
    }
    memcpy(out, q->buf + (size_t) q->head * q->item, q->item);
    q->head = (q->head + 1) % q->len;
    q->count--;
    return pdTRUE;
}

UBaseType_t uxQueueMessagesWaiting(QueueHandle_t q) { return q ? q->count : 0; }

/* -------------------------------------------------------------- semaphores */

enum { SEM_MUTEX, SEM_BINARY };
struct host_sem { int kind; int depth; bool given; };

SemaphoreHandle_t xSemaphoreCreateMutex(void)
{
    return calloc(1, sizeof(struct host_sem));     /* SEM_MUTEX is 0 */
}

SemaphoreHandle_t xSemaphoreCreateBinary(void)
{
    struct host_sem *s = calloc(1, sizeof(struct host_sem));
    if (s) s->kind = SEM_BINARY;
    return s;
}

void vSemaphoreDelete(SemaphoreHandle_t s) { free(s); }

BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t wait)
{
    if (!s) return pdFALSE;
    if (s->kind == SEM_MUTEX) {
        (void) wait;                  /* a take never has to wait: see semphr.h */
        s->depth++;
        return pdTRUE;
    }
    /* A binary semaphore is a wait: parked until a give or the deadline. */
    int64_t deadline = esp_timer_get_time() + (int64_t) wait * 1000;
    for (;;) {
        if (s->given) {
            s->given = false;
            return pdTRUE;
        }
        if (esp_timer_get_time() >= deadline) {
            return pdFALSE;
        }
        if (!host_task_park_until(deadline)) {
            /* The driver's own thread. Nothing else can run, so nothing can
             * give it; spend the wait and say so. */
            host_clock_advance_us((int64_t) wait * 1000);
            return pdFALSE;
        }
    }
}

BaseType_t xSemaphoreGive(SemaphoreHandle_t s)
{
    if (!s) return pdFALSE;
    if (s->kind == SEM_BINARY) {
        s->given = true;
        host_task_unpark_all();
        return pdTRUE;
    }
    if (s->depth == 0) return pdFALSE;
    s->depth--;
    return pdTRUE;
}

int host_sem_depth(SemaphoreHandle_t s)
{
    return (s && s->kind == SEM_MUTEX) ? s->depth : 0;
}
/* ------------------------------------------------- ESP_ERROR_CHECK, failing
 *
 * @req PLG-30
 *
 * On a device this aborts and the board reboots into the last image that
 * worked. Aborting here too is the faithful thing and the useful one: the
 * lines after a failed ESP_ERROR_CHECK are unreachable on hardware, and a
 * harness that logged and carried on would run them and call the result a
 * boot. panel/main uses the macro exactly where it has no answer - the netif
 * stack, the radio, the NVS bring-up - so reaching this is a scenario that
 * refused something the OS cannot proceed without, which is worth a name and
 * a line number rather than a stack trace.
 */
void host_error_check_failed(esp_err_t rc, const char *expr,
                             const char *file, int line)
{
    fflush(stdout);
    fprintf(stderr, "\nESP_ERROR_CHECK failed: %s (%s) at %s:%d\n"
                    "  On a board this aborts and the bootloader rolls back.\n"
                    "  Here it means a platform double refused something the\n"
                    "  OS has no branch for - script it, or expect this.\n",
            expr, esp_err_to_name(rc), file, line);
    abort();
}

/* panel/main/tls_dates.c: the bundle's attach with no date judged; this tier's own attach (fake_ota.c) verifies nothing either. */
esp_err_t tls_dates_undated(void *config)
{
    (void) config;
    return ESP_OK;
}
