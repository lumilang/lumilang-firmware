/* The session's platform half: the worker task that runs the interpreter, and the queue a script's
 * lumilang.set/get/emit wait in for the UI task, for a network-granted app (PLG-124) where the image class names
 * CAP_PYTHON_SESSION (PLG-134); and under PANEL_DEV_PYTHON=1 only, the dev session's protocol: the PY* lines, the
 * arming, the `up/py` events in seq order, the source buffer, the stdin ring and its window, the output ring whose
 * PYACKs free it. Contract: docs/architecture/dev-python-session.md. @req DEV-49 @req PLG-124 */
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if PANEL_DEV_PYTHON
#include "cap_i2c.h"
#include "cap_i2c_python.h"
#endif
#include "cap_keep_app.h"
#include "cap_secret.h"
#include "python_dev.h"
#include "python_vm.h"
#ifdef ESP_PLATFORM
#define HAS_SECRETS true
#define HAS_STORE true
#else
#pragma weak cap_secret_row
#pragma weak cap_secret_use   /* the Android app and the browser panel compose no `secret`: an app there has none */
#define HAS_SECRETS (cap_secret_use != NULL)
#pragma weak cap_keep_app_get
#pragma weak cap_keep_app_set
#define HAS_STORE (cap_keep_app_set != NULL)
#endif
#ifndef CAP_PYTHON_BLE
#define CAP_PYTHON_BLE 0   /* CMakeLists.txt sets it to 1 in a set that composes cap_ble */
#endif
#if CAP_PYTHON_BLE
#include "cap_ble.h"
#include "cap_ble_python.h"
#endif

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#define DEV_HTTP_STACK (12u * 1024u)
#define DEV_SAY(...) ESP_LOGW("devpy", __VA_ARGS__)
#define APP_SAY(...) ESP_LOGI("pyapp", __VA_ARGS__)
#else
#include <errno.h>
#include <malloc.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#define DEV_HTTP_STACK (256u * 1024u)
#define DEV_SAY(format, ...) fprintf(stderr, "devpy: " format "\n", ##__VA_ARGS__)
#define APP_SAY(format, ...) fprintf(stderr, "pyapp: " format "\n", ##__VA_ARGS__)
#endif

#if !defined(PYTHON_DEV_TEST_BOUNDS)
_Static_assert(PYTHON_DEV_STALL_NOTE_MS == 2000u && PYTHON_DEV_STALL_END_MS == 60000u && PYTHON_DEV_CALL_MS == 15000u &&
               PYTHON_DEV_CPU_MS == 60000u && PYTHON_APP_CALL_CPU_MS == 10000u,
               "an image carries the contract's bounds; only a host test scales them");
#else
uint32_t python_dev_cpu_limit = PYTHON_DEV_CPU_MS;
uint32_t python_dev_minute_ms = 60000u;
uint32_t python_dev_watch_ms = 1000u;
size_t python_app_heap_limit = PYTHON_APP_HEAP_BYTES;
#endif
_Static_assert(CAP_PYTHON_DEV_STDIN_RING >= CAP_PYTHON_DEV_WINDOW * CAP_PYTHON_DEV_CHUNK_BYTES,
               "the stdin ring holds a whole window");

#define OUT_EVENTS_MAX (2u * (CAP_PYTHON_DEV_OUT_RING / CAP_PYTHON_DEV_CHUNK_BYTES + 2u))   /* `out` events un-acked: a full ring of whole ones, twice */
#define CONTROL_MAX 12u      /* events other than `out` waiting to be sent */
#define CONTROL_TAIL 160u

/* ------------------------------------------------------------------------------------------- platform -- */

#ifdef ESP_PLATFORM
typedef TaskHandle_t session_task_t;
typedef SemaphoreHandle_t session_lock_t;
#if PANEL_DEV_PYTHON
static SemaphoreHandle_t s_pump_mutex;
#endif
static bool lock_make(session_lock_t *lock)
{
#if PANEL_DEV_PYTHON
    if (!s_pump_mutex) s_pump_mutex = xSemaphoreCreateMutex();
#endif
    *lock = xSemaphoreCreateMutex();
    return *lock != NULL;
}
static void lock_end(session_lock_t *lock) { vSemaphoreDelete(*lock); }
static void lock_take(session_lock_t *lock) { xSemaphoreTake(*lock, portMAX_DELAY); }
static void lock_give(session_lock_t *lock) { xSemaphoreGive(*lock); }
#if PANEL_DEV_PYTHON
static bool pump_try_lock(void) { return xSemaphoreTake(s_pump_mutex, 0) == pdTRUE; }
static void pump_unlock(void) { xSemaphoreGive(s_pump_mutex); }
#endif
uint32_t python_dev_now_ms(void) { return (uint32_t) (esp_timer_get_time() / 1000); }
static int64_t now_us(void) { return esp_timer_get_time(); }
void python_dev_sleep_ms(uint32_t milliseconds) { vTaskDelay(milliseconds < portTICK_PERIOD_MS ? 1 : pdMS_TO_TICKS(milliseconds)); }
/* A spurious notification (a stream buffer's) only makes the waiter look again. */
static void wake(session_task_t task) { xTaskNotifyGive(task); }
static bool sleep_until_woken(session_task_t self)
{
    (void) self;
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    return true;
}
/* Never internal RAM: a session is a PSRAM target's (PLG-102). */
void *python_dev_alloc(size_t bytes) { return heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }   // namecheck: ok python_dev.h's name, used by every session file
void python_dev_free(void *memory) { heap_caps_free(memory); }
static bool task_make(void (*body)(void *), const char *name, uint32_t stack, session_task_t *task)
{
    /* Below the UI task's priority, so a script never holds it; PSRAM stack. */
    return xTaskCreatePinnedToCoreWithCaps(body, name, stack, NULL, 2, task, tskNO_AFFINITY, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS;
}
/* Only a task asleep in sleep_until_woken(): one deleted holding the lock would hold it for good. */
static void task_end(session_task_t task) { vTaskDeleteWithCaps(task); }
/* IDF frees a task's own stack from a short task it makes in internal RAM, and aborts when it cannot. */
static bool task_end_affordable(void)
{
    return heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) > configMINIMAL_STACK_SIZE + sizeof(StaticTask_t);
}
static void task_end_self(session_task_t self)
{
    (void) self;
    vTaskDeleteWithCaps(NULL);
}
static unsigned stack_least(session_task_t task) { return task ? (unsigned) uxTaskGetStackHighWaterMark(task) : 0; }
/* A look at the worker once a second, from esp_timer's task: it goes on whatever holds the UI task or the worker. */
typedef esp_timer_handle_t session_watch_t;
static bool watch_make(void (*look)(void *), session_watch_t *watch)
{
    const esp_timer_create_args_t every = { .callback = look, .name = "devpy-watch", .skip_unhandled_events = true };
    if (esp_timer_create(&every, watch) != ESP_OK) return false;
    if (esp_timer_start_periodic(*watch, WATCH_MS * 1000u) == ESP_OK) return true;
    esp_timer_delete(*watch);
    return false;
}
static void watch_end(session_watch_t watch)
{
    esp_timer_stop(watch);
    esp_timer_delete(watch);
}
static void task_stop_for_good(session_task_t task) { vTaskSuspend(task); }
#else
typedef struct { pthread_t thread; pthread_mutex_t mutex; pthread_cond_t cond; bool given, quit; void (*body)(void *); } host_task_t;
typedef host_task_t *session_task_t;
typedef pthread_mutex_t session_lock_t;
static bool lock_make(session_lock_t *lock) { return !pthread_mutex_init(lock, NULL); }
static void lock_end(session_lock_t *lock) { pthread_mutex_destroy(lock); }
static void lock_take(session_lock_t *lock) { pthread_mutex_lock(lock); }
static void lock_give(session_lock_t *lock) { pthread_mutex_unlock(lock); }
#if PANEL_DEV_PYTHON
static pthread_mutex_t s_pump_host = PTHREAD_MUTEX_INITIALIZER;
static bool pump_try_lock(void) { return !pthread_mutex_trylock(&s_pump_host); }
static void pump_unlock(void) { pthread_mutex_unlock(&s_pump_host); }
#endif
uint32_t python_dev_now_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint32_t) ((uint64_t) now.tv_sec * 1000u + (uint64_t) now.tv_nsec / 1000000u);
}
void python_dev_sleep_ms(uint32_t milliseconds) { usleep(milliseconds * 1000u); }
static int64_t now_us(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t) now.tv_sec * 1000000 + now.tv_nsec / 1000;
}
static __thread host_task_t *s_self;   /* a task is handed NULL, as on a chip: one that uses its argument as its handle fails here too */
static void wake(session_task_t task)
{
    pthread_mutex_lock(&task->mutex);
    task->given = true;
    pthread_cond_signal(&task->cond);
    pthread_mutex_unlock(&task->mutex);
}
/* False once task_end() asked the thread to return. */
static bool sleep_until_woken(session_task_t unused)
{
    (void) unused;
    host_task_t *self = s_self;
    pthread_mutex_lock(&self->mutex);
    while (!self->given && !self->quit) pthread_cond_wait(&self->cond, &self->mutex);
    self->given = false;
    bool woken = !self->quit;
    pthread_mutex_unlock(&self->mutex);
    return woken;
}
static size_t s_held_bytes;   /* python_dev_alloc's, for python_dev_held() */
static unsigned s_held_blocks, s_host_tasks;
void *python_dev_alloc(size_t bytes)
{
    void *memory = malloc(bytes);
    if (memory) __atomic_add_fetch(&s_held_bytes, malloc_usable_size(memory), __ATOMIC_RELAXED);
    if (memory) __atomic_add_fetch(&s_held_blocks, 1, __ATOMIC_RELAXED);
    return memory;
}
void python_dev_free(void *memory)
{
    if (memory) __atomic_sub_fetch(&s_held_bytes, malloc_usable_size(memory), __ATOMIC_RELAXED);
    if (memory) __atomic_sub_fetch(&s_held_blocks, 1, __ATOMIC_RELAXED);
    free(memory);
}
static void *thread_body(void *task)
{
    s_self = task;
    s_self->body(NULL);   /* the worker frees its task before it returns (task_end_self) */
    return NULL;
}
static unsigned stack_least(session_task_t task) { (void) task; return 0; }   /* a host thread's is not asked */
static void task_gone(session_task_t task)
{
    pthread_cond_destroy(&task->cond);
    pthread_mutex_destroy(&task->mutex);
    free(task);
    __atomic_sub_fetch(&s_host_tasks, 1, __ATOMIC_RELAXED);
}
static bool task_make(void (*body)(void *), const char *name, uint32_t stack, session_task_t *task)
{
    (void) name;
    host_task_t *made = calloc(1, sizeof *made);
    if (!made) return false;
    pthread_mutex_init(&made->mutex, NULL);
    pthread_cond_init(&made->cond, NULL);
    made->body = body;
    __atomic_add_fetch(&s_host_tasks, 1, __ATOMIC_RELAXED);
    pthread_attr_t attributes;
    bool started = !pthread_attr_init(&attributes);
    started = started && !pthread_attr_setstacksize(&attributes, stack) && !pthread_create(&made->thread, &attributes, thread_body, made);
    pthread_attr_destroy(&attributes);
    if (started) *task = made;
    else task_gone(made);
    return started;
}
static void task_end(session_task_t task)
{
    pthread_mutex_lock(&task->mutex);
    task->quit = true;
    pthread_cond_signal(&task->cond);
    pthread_mutex_unlock(&task->mutex);
    pthread_join(task->thread, NULL);
    task_gone(task);
}
typedef session_task_t session_watch_t;
static void (*s_look)(void *);
static void watch_body(void *unused)
{
    (void) unused;
    host_task_t *self = s_self;
    pthread_mutex_lock(&self->mutex);
    while (!self->quit) {
        struct timespec next;
        clock_gettime(CLOCK_REALTIME, &next);
        next.tv_nsec += (long) (WATCH_MS % 1000u) * 1000000L;
        next.tv_sec += (time_t) (WATCH_MS / 1000u) + next.tv_nsec / 1000000000L;
        next.tv_nsec %= 1000000000L;
        if (pthread_cond_timedwait(&self->cond, &self->mutex, &next) != ETIMEDOUT) continue;
        pthread_mutex_unlock(&self->mutex);
        s_look(NULL);
        pthread_mutex_lock(&self->mutex);
    }
    pthread_mutex_unlock(&self->mutex);
}
static bool watch_make(void (*look)(void *), session_watch_t *watch)
{
    s_look = look;
    return task_make(watch_body, "devpy-watch", 256u * 1024u, watch);
}
static void watch_end(session_watch_t watch) { task_end(watch); }
static void task_stop_for_good(session_task_t task) { (void) task; }   /* a thread cannot be suspended: beat() keeps it */
static bool task_end_affordable(void) { return true; }
static void task_end_self(session_task_t unused)
{
    (void) unused;
    pthread_detach(pthread_self());
    task_gone(s_self);
}
#endif

/* ------------------------------------------------------------------------------------------- state -- */

typedef enum { PHASE_IDLE, PHASE_UPLOAD, PHASE_RUNNING, PHASE_ENDED } phase_t;
typedef struct { char ev[12]; char tail[CONTROL_TAIL]; uint64_t mark; bool used; uint32_t order, version; } control_t;
typedef struct { uint32_t seq; uint64_t end; } sent_t;

/* PSRAM, taken by an app or the dev transport (session_make_locked) and freed with the last run's worker unless the
 * dev transport holds it (workers_end): an image whose panel never runs one spends only two words of internal RAM. */
typedef struct {
    session_lock_t lock;
    const cap_python_dev_host_t *host;
    session_task_t worker, http;   /* while a run waits or runs: made by workers_make, ended by workers_end */
    session_watch_t watch;         /* theirs too */
    bool armed;
    uint32_t armed_until;
    /* the session */
    phase_t phase;
    char sid[9];
    uint32_t source_bytes, source_got;
    uint8_t sha[32];
#if PANEL_DEV_PYTHON
    cap_i2c_grant_t grant;   /* PYRUN's i2c= */
    bool granted;
#endif
#if CAP_PYTHON_BLE
    char ble_grant[CAP_BLE_GRANT_TEXT_MAX + 1];   /* PYRUN's ble=, "" for none */
#endif
    uint8_t *source, *in, *out;   /* PSRAM, taken by PYRUN, freed once its run ended and every byte is acked (~276 KB) */
    /* stdin: in_got taken, in_used read, in_said the last `ack` next */
    uint64_t in_got, in_used, in_said;
    bool in_eof;
    /* output: written, sent, acked positions; what each `out` event ended at */
    uint64_t out_w, out_s, out_a;
    sent_t *sent;   /* OUT_EVENTS_MAX, PSRAM with the rings */
    unsigned sent_count;
    uint32_t seq_next, seq_acked, last_ack_ms;
    control_t control[CONTROL_MAX];
    uint32_t control_order;
    uint32_t generation;   /* bumped by each PYRUN: a publish in flight across it accounts nothing */
    unsigned unsent_lost;   /* events that could not even be queued; said in the next `gap` */
    bool link_down;
    /* the run */
    bool go, worker_busy, stop, ended, claim, doc_busy;
    bool closed;   /* the app's document went, so no screen is left to say why its run ended */
    dev_wait_t end_why;
    char end_detail[120];
    uint32_t run_start_ms, waited_ms, yielded_ms;
    size_t heap_bytes, heap_free, heap_least;   /* the run's Python heap, sampled as it yields; the least since it started */
    uint32_t said_ms;               /* an app's last heap line */
    uint32_t tick_longest_us;       /* the longest UI-task pass for an app since its last heap line */
    /* the UI task's work */
    python_queue_t queue;   /* its literals PSRAM, taken at the first write, never freed while the UI task may read them @req PLG-120 */
    bool applying;          /* the UI task reads the queue in place: a new write or emit waits */
    bool batch;             /* a lumilang.set call is mid-way: its keys wait for its end (released if they fill the queue) */
    char get_key[CAP_PYTHON_KEY_BYTES];
    cap_python_value_t get_value;
    bool get_pending, get_done, get_found;
    char verbs[PYTHON_DEV_VERBS_MAX][CAP_PYTHON_VERB_BYTES];
    unsigned verb_count;
    /* lumilang.render() and lumilang.document(), for the UI task */
    const char *render_document, *render_state;
    char *render_why;
    size_t render_room;
    bool render_pending, render_taken, render_done, render_loaded;
    char *document_out;
    size_t document_room;
    long document_length;
    bool document_pending, document_taken, document_done;
    /* a network-granted app (PLG-124): its source waiting for the worker, and the run being an app's */
    char *app_source;   /* PSRAM, the worker's once taken */
    size_t app_bytes;
    bool app_go, app;
    uint32_t call_start_ms, call_waited_ms;   /* the handler or the task's step running, for an app's per-call bound */
    bool step, overran;   /* it is a task's step; the task was told that it ran too long */
    char app_line[160];
    size_t app_line_used;
    /* the one cap_https job */
    void (*http_body)(void *);
    void *http_context;
    bool http_busy;
    /* the app it runs for, whose secrets and stored values these are (SEC-67, PLG-206) */
    char owner[CAP_SECRET_ID_BYTES], app_owner[CAP_SECRET_ID_BYTES];   /* the run's; the waiting app's */
#if PANEL_DEV_PYTHON
    char dev_owner[CAP_SECRET_ID_BYTES];   /* PYRUN's app= */
#endif
    void (*call)(void *context);   /* python_dev_on_ui()'s */
    void *call_context;
    bool call_pending, call_taken, call_done;
    char pump_json[CAP_PYTHON_DEV_CHUNK_B64 + 128];   /* one event as pump() publishes it */
    uint8_t out_bytes[CAP_PYTHON_DEV_CHUNK_BYTES];     /* one `out` event's bytes before base64 */
} session_t;
static session_t *s_session;
#define session (*s_session)
static unsigned s_seams;   /* UI-task callers holding s_session (session_locked): workers_end frees it only at none */
void python_dev_lock(void) { lock_take(&session.lock); }
void python_dev_unlock(void) { lock_give(&session.lock); }
/* Read on every 64th branch of any script (cap_python.c's python_budget_poll): a word, no lock. */
static volatile bool s_owns;

static bool session_locked(void);
static void session_unlocked(void);

/* ------------------------------------------------------------- the worker's sign of life -- @req PLG-140 */

/* Given at every look of the VM at its bounds and in every wait. */
static volatile uint32_t s_beats;
#if PANEL_DEV_PYTHON
static volatile bool s_publishing;   /* in the broker's client, which may wait for a dead link longer than the rounds last */
#endif
static bool s_stuck;   /* the worker was stopped for good: the interpreter is its own until a restart */

static __attribute__((noinline)) void beat(void)   /* one copy: it is called from every wait */
{
#ifdef ESP_PLATFORM
    while (__atomic_load_n(&s_stuck, __ATOMIC_ACQUIRE)) vTaskDelay(portMAX_DELAY);   /* on two cores it may run a moment past its stop */
#else
    while (__atomic_load_n(&s_stuck, __ATOMIC_ACQUIRE)) pause();
#endif
    s_beats++;
}

void python_dev_nap(uint32_t milliseconds)
{
    beat();
    python_dev_sleep_ms(milliseconds);
}

#define STUCK_WHY "the script no longer answered and was ended: no script runs until the panel restarts"
const char *python_dev_stuck(void)
{
    return __atomic_load_n(&s_stuck, __ATOMIC_ACQUIRE) ? STUCK_WHY : NULL;
}

/* ------------------------------------------------------------------------------------------- events -- */

#if PANEL_DEV_PYTHON
/* The queued event `ev` (an ack of the same `what`) when it coalesces, else a free slot; NULL when the queue is full. */
static control_t *control_slot_locked(const char *ev, const char *tail, bool coalesce)
{
    bool ack = !strcmp(ev, "ack");
    for (unsigned index = 0; index < CONTROL_MAX && coalesce; index++) {
        control_t *row = &session.control[index];
        if (row->used && !strcmp(row->ev, ev) && (!ack || !strcmp(strstr(row->tail, "\"what\""), strstr(tail, "\"what\""))))
            return row;
    }
    for (unsigned index = 0; index < CONTROL_MAX; index++)
        if (!session.control[index].used) return &session.control[index];
    return NULL;
}

/* An event to send once every output byte before it is sent; one per kind and `what`, the newest kept. */
static void control_locked(const char *ev, const char *format, ...) __attribute__((format(printf, 2, 3)));
static void control_locked(const char *ev, const char *format, ...)
{
    bool coalesce = !strcmp(ev, "ack") || !strcmp(ev, "state");
    char tail[CONTROL_TAIL];
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(tail, sizeof tail, format, arguments);
    va_end(arguments);
    control_t *slot = control_slot_locked(ev, tail, coalesce);
    if (!slot) {
        session.unsent_lost++;   /* said in the next `gap`, and here */
        DEV_SAY("event queue full: %s not sent", ev);
        return;
    }
    snprintf(slot->ev, sizeof slot->ev, "%s", ev);
    memcpy(slot->tail, tail, sizeof tail);
    /* Said after the output it follows; an ack, a state or a stall is about now and waits for no output. */
    slot->mark = coalesce || !strcmp(ev, "stalled") ? session.out_s : session.out_w;
    if (!slot->used) slot->order = session.control_order++;
    slot->version++;   /* a coalesced rewrite while its older text is being published is still sent */
    slot->used = true;
}

/* An event outside a session's stream (unarmed, no such session): seq 0, sent now or logged. */
static void say_outside(const char *sid, const char *ev, const char *tail)
{
    char json[256];
    int length = snprintf(json, sizeof json, "{\"sid\":\"%s\",\"seq\":0,\"ev\":\"%s\"%s}", sid, ev, tail);
    if (!session.host || !session.host->publish(json, (size_t) length)) DEV_SAY("up/py offline: %s not sent", ev);
}

static control_t *next_control_locked(void)
{
    /* The oldest one its output has gone ahead of; else the one whose output is next. */
    control_t *ready = NULL, *next = NULL;
    for (unsigned index = 0; index < CONTROL_MAX; index++) {
        control_t *row = &session.control[index];
        if (!row->used) continue;
        if (row->mark <= session.out_s && (!ready || (int32_t) (row->order - ready->order) < 0)) ready = row;
        if (!next || row->mark < next->mark || (row->mark == next->mark && (int32_t) (row->order - next->order) < 0)) next = row;
    }
    return ready ? ready : next;
}

/* Whether an `out` event is due ahead of `control` (the next control event, or NULL). A part chunk only while half the
 * record is free, or ahead of a control event: a full ring always has room for whole ones. */
static bool out_due_locked(const control_t *control)
{
    if (session.out_s >= session.out_w || session.sent_count >= OUT_EVENTS_MAX) return false;
    return session.out_w - session.out_s >= CAP_PYTHON_DEV_CHUNK_BYTES || session.sent_count < OUT_EVENTS_MAX / 2u || control;
}

/* The next `out` event into `json`, up to `control`'s mark; its bytes are counted sent and recorded, provisionally:
 * out_refused_locked() puts them back if the publish is refused. Its length. */
static size_t out_event_locked(char *json, size_t room, const control_t *control, uint32_t seq)
{
    uint8_t *bytes = session.out_bytes;
    uint64_t until = control && control->mark < session.out_w ? control->mark : session.out_w;
    size_t take = (size_t) (until - session.out_s);
    if (take > CAP_PYTHON_DEV_CHUNK_BYTES) take = CAP_PYTHON_DEV_CHUNK_BYTES;
    for (size_t index = 0; index < take; index++) bytes[index] = session.out[(session.out_s + index) % CAP_PYTHON_DEV_OUT_RING];
    int head = snprintf(json, room, "{\"sid\":\"%s\",\"seq\":%" PRIu32 ",\"ev\":\"out\",\"b64\":\"", session.sid, seq);
    size_t chars = python_dev_base64_encode(bytes, take, json + head, room - (size_t) head - 2);
    memcpy(json + head + chars, "\"}", 3);
    session.out_s += take;
    session.sent[session.sent_count].seq = seq;
    session.sent[session.sent_count].end = session.out_s;
    session.sent_count++;
    return (size_t) head + chars + 2;
}

static void out_refused_locked(void)
{
    session.sent_count--;
    session.out_s = session.sent_count ? session.sent[session.sent_count - 1].end : session.out_a;
}

/* What pump() publishes, captured under the lock, and accounted after the publish only if no PYRUN came between. */
typedef struct { control_t *control; uint32_t version, generation, lost; bool out, gap; } publish_t;

static void published_locked(const publish_t *what, bool sent)
{
    if (what->generation != session.generation) return;   /* a new session began: nothing of this one to account */
    if (sent) {
        session.seq_next++;
        if (what->control && what->control->version == what->version) what->control->used = false;
        if (what->gap) session.unsent_lost -= what->lost;
    } else if (what->out) {
        out_refused_locked();
    }
}

/* Everything due, in seq order: `out` up to the next control event's mark, then it. Any task; never waits on a
 * reader: a full set of un-acked `out` events stops it until PYACK. Never waits on another pump either: a PY* line
 * arrives on the MQTT task, which may hold the client's lock that a pump's publish is waiting for, so a pump already
 * running sends what is due and the UI tick (20 ms) the rest. @cost O(events sent) */
static void pump(void)
{
    if (!session.host) return;   /* with no ring, nothing is due but control events */
    char *json = session.pump_json;
    if (!pump_try_lock()) return;
    for (;;) {
        python_dev_lock();
        publish_t what = { .control = next_control_locked(), .generation = session.generation };
        size_t length = 0;
        uint32_t seq = session.seq_next;   // namecheck: ok the wire field `seq` it fills
        if (session.unsent_lost && !session.link_down) {
            what.gap = true;
            what.lost = session.unsent_lost;
            what.control = NULL;
            length = (size_t) snprintf(json, sizeof session.pump_json, "{\"sid\":\"%s\",\"seq\":%" PRIu32 ",\"ev\":\"gap\",\"lost_events\":%u}",
                                       session.sid, seq, session.unsent_lost);
        } else if (what.control && what.control->mark <= session.out_s) {
            what.version = what.control->version;
            length = (size_t) snprintf(json, sizeof session.pump_json, "{\"sid\":\"%s\",\"seq\":%" PRIu32 ",\"ev\":\"%s\"%s}", session.sid, seq,
                                       what.control->ev, what.control->tail);
        } else if (out_due_locked(what.control)) {
            length = out_event_locked(json, sizeof session.pump_json, what.control, seq);
            what.out = true;
            what.control = NULL;
        } else {
            python_dev_unlock();
            break;
        }
        python_dev_unlock();
        s_publishing = true;
        bool sent = session.host->publish(json, length);
        s_publishing = false;
        python_dev_lock();
        published_locked(&what, sent);
        python_dev_unlock();
        if (!sent) break;
    }
    pump_unlock();
}
#else
/* No dev host links here (DEV-49's events are a dev image's), so nothing is queued or published. @req PLG-134 */
static void control_locked(const char *event, const char *format, ...) { (void) event, (void) format; }
static void pump(void) {}
#endif

/* ------------------------------------------------------------------------------------------- the VM half's calls -- */

static void wait_note(uint32_t began, uint32_t now) { session.waited_ms += now - began; }

/* An app's print(): to the log, a line at a time, a line past 159 bytes cut. */
static void app_write_locked(const char *data, size_t length)
{
    for (size_t index = 0; index < length; index++) {
        bool end = data[index] == '\n';
        if (!end && session.app_line_used + 1 < sizeof session.app_line) session.app_line[session.app_line_used++] = data[index];
        if (!end) continue;
        session.app_line[session.app_line_used] = '\0';
        APP_SAY("%s", session.app_line);
        session.app_line_used = 0;
    }
}

#if PANEL_DEV_PYTHON
static dev_wait_t ring_write(const char *data, size_t length);
#endif

dev_wait_t python_dev_write(const char *data, size_t length)
{
    python_dev_lock();
    bool app = session.app, stop = session.stop || session.ended;
    if (app && !stop) app_write_locked(data, length);
    python_dev_unlock();
#if PANEL_DEV_PYTHON
    if (!app) return ring_write(data, length);
#endif
    return stop ? DEV_STOP : DEV_OK;
}

#if PANEL_DEV_PYTHON
/* The dev session's print(): into the output ring, waiting while it is full. */
static dev_wait_t ring_write(const char *data, size_t length)
{
    uint32_t began = python_dev_now_ms(), blocked_since = began;
    bool said = false;
    while (length) {
        python_dev_lock();
        if (session.stop || session.ended) {
            python_dev_unlock();
            wait_note(began, python_dev_now_ms());
            return DEV_STOP;
        }
        size_t room = CAP_PYTHON_DEV_OUT_RING - (size_t) (session.out_w - session.out_a);
        size_t take = room < length ? room : length;
        for (size_t index = 0; index < take; index++) session.out[(session.out_w + index) % CAP_PYTHON_DEV_OUT_RING] = (uint8_t) data[index];
        session.out_w += take;
        bool due = session.out_w - session.out_s >= CAP_PYTHON_DEV_CHUNK_BYTES || take < length;
        uint32_t last_acknowledged = session.last_ack_ms;
        python_dev_unlock();
        data += take;
        length -= take;
        if (due) pump();
        if (!length) break;
        if (take) blocked_since = python_dev_now_ms();
        /* Full: the script waits for the consumer's PYACK. Not interpreter time; bounded by the stall rule. */
        uint32_t now = python_dev_now_ms();
        if (!said && now - blocked_since >= PYTHON_DEV_STALL_NOTE_MS) {
            python_dev_lock();
            control_locked("stalled", ",\"waited_ms\":%" PRIu32, now - blocked_since);
            python_dev_unlock();
            said = true;
            pump();
        }
        uint32_t quiet_since = (int32_t) (last_acknowledged - blocked_since) > 0 ? last_acknowledged : blocked_since;
        if (now - quiet_since >= PYTHON_DEV_STALL_END_MS) {
            char detail[96];
            snprintf(detail, sizeof detail, "no PYACK for %u s while print() waited on a full %u-byte ring",
                     (unsigned) (PYTHON_DEV_STALL_END_MS / 1000u), CAP_PYTHON_DEV_OUT_RING);
            wait_note(began, now);
            python_dev_end(DEV_STALLED, detail);
            return DEV_STALLED;
        }
        python_dev_nap(2);
    }
    wait_note(began, python_dev_now_ms());
    return DEV_OK;
}

/* Says how far stdin is read when the sender's window opened by a chunk, or stdin ran dry. */
static void stdin_ack_locked(bool force)
{
    if (session.in_used > session.in_said && (force || session.in_used - session.in_said >= CAP_PYTHON_DEV_CHUNK_BYTES || session.in_used == session.in_got)) {
        session.in_said = session.in_used;
        control_locked("ack", ",\"next\":%" PRIu64 ",\"what\":\"in\"", session.in_said);
    }
}

#endif

dev_wait_t python_dev_stdin_read(uint8_t *out, size_t room, size_t *got)
{
    uint32_t began = python_dev_now_ms();
    *got = 0;
    python_dev_lock();
    bool app = session.app;
    python_dev_unlock();
    if (app) return DEV_OK;   /* an app has no stdin: EOF */
#if PANEL_DEV_PYTHON
    for (;;) {
        python_dev_lock();
        if (session.stop || session.ended) {
            python_dev_unlock();
            wait_note(began, python_dev_now_ms());
            return DEV_STOP;
        }
        size_t have = (size_t) (session.in_got - session.in_used);
        if (have || session.in_eof) {
            size_t take = have < room ? have : room;
            for (size_t index = 0; index < take; index++) out[index] = session.in[(session.in_used + index) % CAP_PYTHON_DEV_STDIN_RING];
            session.in_used += take;
            *got = take;
            stdin_ack_locked(false);
            python_dev_unlock();
            pump();
            wait_note(began, python_dev_now_ms());
            return DEV_OK;
        }
        python_dev_unlock();
        uint32_t now = python_dev_now_ms();
        if (now - began >= PYTHON_DEV_CALL_MS) {
            wait_note(began, now);
            char detail[80];
            snprintf(detail, sizeof detail, "stdin.read() waited past the %u ms bound on one blocking call", PYTHON_DEV_CALL_MS);
            python_dev_end(DEV_BUDGET, detail);
            return DEV_BUDGET;
        }
        python_dev_nap(2);
    }
#else
    (void) began, (void) out, (void) room;
    return DEV_OK;
#endif
}

dev_wait_t python_dev_wait(bool (*ready)(void *context), void *context, uint32_t bound_ms)
{
    uint32_t began = python_dev_now_ms();
    if (bound_ms > PYTHON_DEV_CALL_MS) bound_ms = PYTHON_DEV_CALL_MS;
    for (;;) {
        python_dev_lock();
        bool stop = session.stop || session.ended;
        python_dev_unlock();
        if (stop) {
            wait_note(began, python_dev_now_ms());
            return DEV_STOP;
        }
        if (ready(context)) break;
        uint32_t now = python_dev_now_ms();
        if (now - began >= bound_ms) {
            wait_note(began, now);
            return DEV_BUDGET;   /* the caller says which bound; under PYTHON_DEV_CALL_MS it is the script's own timeout */
        }
        python_dev_nap(2);
    }
    wait_note(began, python_dev_now_ms());
    return DEV_OK;
}

void python_dev_end(dev_wait_t why, const char *detail)
{
    python_dev_lock();
    if (!session.ended) {
        session.ended = true;
        session.end_why = why;
        snprintf(session.end_detail, sizeof session.end_detail, "%s", detail ? detail : "");
    }
    python_dev_unlock();
}

/* A busy script would starve the idle task on its core: one tick back, counted as a wait. */
static void idle_yield(void)
{
    size_t heap_free = python_dev_vm_heap_free();
    uint32_t began = python_dev_now_ms();
    python_dev_sleep_ms(1);
    python_dev_lock();
    session.yielded_ms = python_dev_now_ms();
    session.waited_ms += session.yielded_ms - began;
    session.heap_free = heap_free;
    if (heap_free < session.heap_least) session.heap_least = heap_free;
    python_dev_unlock();
}

static void budget_spent(bool app)
{
    char detail[64];
    if (app) snprintf(detail, sizeof detail, "one handler ran past %u ms of interpreter time", PYTHON_APP_CALL_CPU_MS);
    else snprintf(detail, sizeof detail, "the %u s CPU budget of one PYRUN ran out", PYTHON_DEV_CPU_BOUND / 1000u);
    python_dev_end(DEV_BUDGET, detail);
}

/* CPU time is the run's wall time less what it spent waiting. Every 64th branch (the VM hook). */
void python_dev_poll(void)
{
    uint32_t now = python_dev_now_ms();
    beat();
    python_dev_lock();
    bool stop = session.stop || session.ended;
    bool app = session.app;
    uint32_t cpu = app ? now - session.call_start_ms - (session.waited_ms - session.call_waited_ms) : now - session.run_start_ms - session.waited_ms;
    bool yield = now - session.yielded_ms >= 100;
    bool tell = app && session.step && !session.overran && cpu > PYTHON_APP_CALL_CPU_MS;
    if (session.overran) cpu = cpu > PYTHON_APP_STEP_GRACE_MS ? cpu - PYTHON_APP_STEP_GRACE_MS : 0;
    session.overran |= tell;
    python_dev_unlock();
    if (tell && !stop) {   /* the task alone ends, unless it goes on all the same */
        python_dev_step_overran();
        return;
    }
    if (!stop && cpu > (app ? PYTHON_APP_CALL_CPU_MS : PYTHON_DEV_CPU_BOUND)) {
        budget_spent(app);
        stop = true;
    }
    if (stop) {
        python_dev_vm_abort();
        return;
    }
    if (yield) idle_yield();
}

void python_dev_call_begin(bool step)
{
    python_dev_lock();
    session.step = step;
    session.overran = false;
    session.call_start_ms = python_dev_now_ms();
    session.call_waited_ms = session.waited_ms;
    python_dev_unlock();
}

void python_dev_started(void)
{
    python_dev_lock();
    if (session.app) {
        python_dev_unlock();
        return;
    }
    control_locked("started", "%s", "");
    python_dev_unlock();
    pump();
}

/* `detail` is the interpreter's text: quotes and control bytes become safe JSON. */
static void json_text(char *out, size_t room, const char *in)
{
    size_t at = 0;
    for (; *in && at + 2 < room; in++) {
        unsigned char c = (unsigned char) *in;
        out[at++] = c < 0x20 || c == '"' || c == '\\' || c >= 0x7f ? '?' : (char) c;
    }
    out[at] = '\0';
}

void python_dev_error(const char *phase, const char *detail)
{
    char safe[160];
    json_text(safe, sizeof safe, detail);
    python_dev_lock();
    if (session.app) {
        python_dev_unlock();
        APP_SAY("the app's %s raised: %s", phase, safe);
        return;
    }
    control_locked("error", ",\"phase\":\"%s\",\"detail\":\"%s\"", phase, safe);
    python_dev_unlock();
    pump();
}

void python_dev_task_failed(const char *text, bool alone)
{
    char safe[160];
    json_text(safe, sizeof safe, text);
    python_dev_lock();
    bool app = session.app;
    if (app) APP_SAY("%s: %s%s", session.owner[0] ? session.owner : "the app", text, alone ? "; that task ended, the app goes on" : "");
    else control_locked("error", ",\"phase\":\"run\",\"detail\":\"%s\"", safe);
    python_dev_unlock();
    if (!app) pump();
}

typedef struct { const char *key, *literal, *verb; const double *value; } queued_t;

void python_dev_batch(bool open)
{
    python_dev_lock();
    session.batch = open;
    python_dev_unlock();
}

/* `item` into the queue while the UI task is not applying it (called holding the session's lock). A call of more keys than the queue
 * holds lets go of its hold at the first full queue, and goes on in pieces as it always did. */
static const char *write_put(const queued_t *item)
{
    if (session.applying) return PYTHON_QUEUE_FULL;
    if (!session.queue.literals) session.queue.literals = python_dev_alloc(CAP_PYTHON_WRITES_MAX * PYTHON_LITERAL_ROOM);
    if (!session.queue.literals) return PYTHON_QUEUE_FULL;   /* no PSRAM block: the wait ends in its "did not take them" error */
    const char *refused = python_queue_write(&session.queue, item->key, item->literal);
    if (refused == PYTHON_QUEUE_FULL) session.batch = false;
    return refused;
}

static const char *emit_put(const queued_t *item)
{
    return session.applying ? PYTHON_QUEUE_FULL : python_queue_emit(&session.queue, item->verb, item->value);
}

/* A blocking call's wait for room: NULL once `put` took the item, `full` after a stop or PYTHON_DEV_CALL_MS. */
static const char *queue_until(const char *(*put)(const queued_t *), const queued_t *item, const char *full)
{
    uint32_t began = python_dev_now_ms();
    for (;;) {
        python_dev_lock();
        const char *refused = session.stop || session.ended ? full : put(item);
        python_dev_unlock();
        if (refused != PYTHON_QUEUE_FULL || python_dev_now_ms() - began >= PYTHON_DEV_CALL_MS) {
            wait_note(began, python_dev_now_ms());
            return refused == PYTHON_QUEUE_FULL ? full : refused;
        }
        python_dev_nap(5);
    }
}

const char *python_dev_queue_write(const char *key, const char *literal)
{
    queued_t item = { .key = key, .literal = literal };
    return queue_until(write_put, &item, "16 keys wait for the UI task, which did not take them");
}

const char *python_dev_queue_emit(const char *verb, const double *value)
{
    queued_t item = { .verb = verb, .value = value };
    return queue_until(emit_put, &item, "8 emits wait for the UI task, which did not take them");
}

static bool get_answered(void *unused)
{
    (void) unused;
    python_dev_lock();
    bool done = session.get_done;
    python_dev_unlock();
    return done;
}

dev_wait_t python_dev_get(const char *key, cap_python_value_t *out, bool *found)
{
    python_dev_lock();
    snprintf(session.get_key, sizeof session.get_key, "%s", key);
    session.get_done = false;
    session.get_pending = true;
    python_dev_unlock();
    dev_wait_t waited = python_dev_wait(get_answered, NULL, PYTHON_DEV_CALL_MS);
    python_dev_lock();
    session.get_pending = false;
    *found = session.get_done && session.get_found;
    if (*found) *out = session.get_value;
    python_dev_unlock();
    return waited;
}

static bool call_answered(void *unused)
{
    (void) unused;
    python_dev_lock();
    bool done = session.call_done;
    python_dev_unlock();
    return done;
}

dev_wait_t python_dev_on_ui(void (*call)(void *context), void *context, bool *done)
{
    python_dev_lock();
    session.call = call;
    session.call_context = context;
    session.call_done = false;
    session.call_pending = true;
    python_dev_unlock();
    dev_wait_t waited = python_dev_wait(call_answered, NULL, PYTHON_DEV_CALL_MS);
    for (bool taken = true; taken;) {   /* one the UI task took is waited out: it works on the caller's stack */
        python_dev_lock();
        session.call_pending = false;
        taken = session.call_taken;
        *done = session.call_done;
        python_dev_unlock();
        if (taken) python_dev_nap(2);
    }
    return waited;
}

typedef struct { const char *name, *origin; char *out; size_t room; esp_err_t result; } secret_call_t;

static void secret_call(void *context)
{
    secret_call_t *asked = context;
    asked->result = HAS_SECRETS && session.owner[0] ? cap_secret_use(session.owner, asked->name, asked->origin, asked->out, asked->room) : ESP_ERR_NOT_SUPPORTED;
}

dev_wait_t python_dev_secret(const char *name, const char *origin, char *out, size_t room, esp_err_t *result)
{
    secret_call_t asked = { name, origin, out, room, ESP_ERR_TIMEOUT };
    bool done = false;
    dev_wait_t waited = python_dev_on_ui(secret_call, &asked, &done);
    *result = done ? asked.result : ESP_ERR_TIMEOUT;
    return waited;
}

static void store_call(void *context)
{
    python_store_t *asked = context;
    if (!HAS_STORE || !session.owner[0]) asked->result = ESP_ERR_NOT_SUPPORTED;
    else if (asked->write) asked->result = cap_keep_app_set(session.owner, asked->name, asked->bytes, asked->length);
    else asked->result = cap_keep_app_get(session.owner, asked->name, asked->bytes, &asked->length);
}

dev_wait_t python_dev_store(python_store_t *asked)
{
    bool done = false;
    dev_wait_t waited = python_dev_on_ui(store_call, asked, &done);
    if (!done) asked->result = ESP_ERR_TIMEOUT;
    return waited;
}

bool python_dev_take_verb(char *out, size_t room)
{
    python_dev_lock();
    bool have = session.verb_count > 0;
    if (have) {
        snprintf(out, room, "%s", session.verbs[0]);
        memmove(session.verbs[0], session.verbs[1], (size_t) (--session.verb_count) * sizeof session.verbs[0]);
    }
    python_dev_unlock();
    return have;
}

/* ------------------------------------------------------------------------------------------- tasks -- */

static void http_task(void *self)
{
    while (sleep_until_woken(self)) {
        python_dev_lock();
        void (*body)(void *) = session.http_body;
        void *context = session.http_context;
        python_dev_unlock();
        if (body) body(context);
        python_dev_lock();
        session.http_body = NULL;
        session.http_busy = false;
        python_dev_unlock();
    }
}

bool python_dev_spawn(void (*body)(void *context), void *context)
{
    python_dev_lock();
    bool free_task = !session.http_busy;
    if (free_task) {
        session.http_busy = true;
        session.http_body = body;
        session.http_context = context;
    }
    if (free_task) wake(session.http);
    python_dev_unlock();
    return free_task;
}

bool python_dev_transferring(void)
{
    python_dev_lock();
    bool taken = session.http_busy;
    python_dev_unlock();
    return taken;
}

static const cap_python_dev_renderer_t *s_renderer;

void cap_python_dev_renderer(const cap_python_dev_renderer_t *renderer) { s_renderer = renderer; }

static bool render_answered(void *unused)
{
    (void) unused;
    python_dev_lock();
    bool done = session.render_done;
    python_dev_unlock();
    return done;
}

dev_wait_t python_dev_render(const char *document, const char *state, bool *loaded, char *why, size_t room)
{
    python_dev_lock();
    session.render_document = document;
    session.render_state = state;
    session.render_why = why;
    session.render_room = room;
    session.render_done = session.render_loaded = false;
    session.render_pending = true;
    python_dev_unlock();
    dev_wait_t waited = python_dev_wait(render_answered, NULL, PYTHON_DEV_CALL_MS);
    for (bool taken = true; taken;) {   /* a load the UI task took is waited out: it reads the caller's text */
        python_dev_lock();
        session.render_pending = false;
        taken = session.render_taken;
        python_dev_unlock();
        if (taken) python_dev_nap(2);
    }
    python_dev_lock();
    *loaded = session.render_done && session.render_loaded;
    python_dev_unlock();
    return waited;
}

static bool document_answered(void *unused)
{
    (void) unused;
    python_dev_lock();
    bool done = session.document_done;
    python_dev_unlock();
    return done;
}

dev_wait_t python_dev_document(char *out, size_t room, long *length)
{
    python_dev_lock();
    session.document_out = out;
    session.document_room = room;
    session.document_done = false;
    session.document_pending = true;
    python_dev_unlock();
    dev_wait_t waited = python_dev_wait(document_answered, NULL, PYTHON_DEV_CALL_MS);
    for (bool taken = true; taken;) {
        python_dev_lock();
        session.document_pending = false;
        taken = session.document_taken;
        python_dev_unlock();
        if (taken) python_dev_nap(2);
    }
    python_dev_lock();
    *length = session.document_done ? session.document_length : 0;
    python_dev_unlock();
    return waited;
}

static const char *const RESULTS[] = {"ok", "stopped", "budget", "stalled", "error"};

/* A new run's stop and end cleared, not what the run before it set last (under the session's lock). */
static void run_begin_locked(void)
{
    session.stop = session.ended = session.closed = session.get_pending = session.call_pending = false;
    session.end_detail[0] = '\0';
    session.verb_count = 0;
}

/* The queued work too. */
static void run_reset_locked(void)
{
    run_begin_locked();
    session.queue.no_memory[0] = '\0';
    session.queue.write_count = session.queue.emit_count = 0;
}

/* An app's source taken for the worker, and the run's state reset (under the session's lock); NULL for none. */
static const char *app_take_locked(size_t *bytes)
{
    if (!session.app_go) return NULL;
    const char *source = session.app_source;
    *bytes = session.app_bytes;
    session.app_source = NULL;
    session.app_go = false;
    session.app_line_used = 0;
    run_reset_locked();
    return source;
}

/* Whose secrets the run may use: the opened app's, or the one PYRUN named. @req SEC-67 */
static void owner_take_locked(bool app)
{
#if PANEL_DEV_PYTHON
    memcpy(session.owner, app ? session.app_owner : session.dev_owner, sizeof session.owner);
#else
    (void) app;
    memcpy(session.owner, session.app_owner, sizeof session.owner);
#endif
}

/* One run on the worker's stack: the interpreter claimed from the document's script, the grants lent, given back. */
static void run_claimed(const char *source, size_t source_bytes, bool app)
{
    size_t heap_bytes = app ? PYTHON_APP_HEAP_BOUND : PYTHON_DEV_HEAP_BYTES;
    void *heap = python_dev_alloc(heap_bytes);
    if (!heap) {
        python_dev_error("run", "no PSRAM for the session's heap");
        python_dev_end(DEV_STOP, "no heap");
        return;
    }
    /* The interpreter is one per image: the document's script gives it up while the session runs. */
    python_dev_lock();
    session.claim = true;
    python_dev_unlock();
    for (bool busy = true; busy;) {
        python_dev_lock();
        busy = session.doc_busy;
        python_dev_unlock();
        if (busy) python_dev_sleep_ms(1);
    }
    python_dev_lock();
    beat();
    s_owns = true;
    session.run_start_ms = session.yielded_ms = python_dev_now_ms();
    session.waited_ms = 0;
    owner_take_locked(app);
    session.heap_bytes = session.heap_free = session.heap_least = heap_bytes;
    python_dev_unlock();
#if PANEL_DEV_PYTHON
    if (session.granted && !app) cap_i2c_python_grant(&session.grant);
    else cap_i2c_python_grant(NULL);
#endif
#if CAP_PYTHON_BLE
    cap_ble_python_grant(session.ble_grant[0] && !app ? session.ble_grant : NULL);
#endif
    python_dev_vm_run(heap, heap_bytes, source, source_bytes);
    beat();
    python_dev_http_cancel_all();
#if PANEL_DEV_PYTHON
    size_t closed = cap_i2c_python_release();
    cap_i2c_python_grant(NULL);
    if (closed) DEV_SAY("closed %u I2C handle(s) the script left open", (unsigned) closed);
#endif
#if CAP_PYTHON_BLE
    size_t ended = cap_ble_python_release();
    cap_ble_python_grant(NULL);
    if (ended) DEV_SAY("ended the BLE scan or connection the script left open");
#endif
    python_dev_lock();
    s_owns = false;
    session.claim = false;
    python_dev_unlock();
    python_dev_free(heap);
}

#if PANEL_DEV_PYTHON
static void buffers_free_drained_locked(void);
#endif

/* The worker let go by the run that ended, and with it what a session called off meanwhile held. @req DEV-49 */
static void worker_free_locked(void)
{
    session.worker_busy = false;
#if PANEL_DEV_PYTHON
    buffers_free_drained_locked();
#endif
}

/* The dev run's `done` event, its cpu_ms and why it ended. */
static void done_locked(void)
{
    const char *result = session.ended ? RESULTS[session.end_why] : "ok";
    char detail[100];   /* the tail's other fields take at most 51 of CONTROL_TAIL's 160: cpu_ms is never cut */
    json_text(detail, sizeof detail, session.end_detail);
    uint32_t cpu = python_dev_now_ms() - session.run_start_ms - session.waited_ms;
    control_locked("done", ",\"result\":\"%s\",\"detail\":\"%s\",\"cpu_ms\":%" PRIu32, result, detail, cpu);
    session.phase = PHASE_ENDED;
    session.ended = true;
}

static void dev_done(void)
{
    python_dev_lock();
    done_locked();
    worker_free_locked();
    python_dev_unlock();
    pump();
}

/* A session no longer published: freed once no UI-task caller that took it before still holds it. */
static void session_free(session_t *ending)
{
    while (__atomic_load_n(&s_seams, __ATOMIC_SEQ_CST)) python_dev_sleep_ms(1);
    lock_end(&ending->lock);
    python_dev_free(ending);
}

/* A dev run uploading or told to go keeps the worker. */
#if PANEL_DEV_PYTHON
#define DEV_RUN_QUEUED(own) ((own)->go || (own)->phase == PHASE_UPLOAD)
#else
#define DEV_RUN_QUEUED(own) false
#endif

typedef enum { WORKER_ENDS_NOW, WORKER_ENDS_LATER, WORKER_SHORT_OF_RAM, WORKER_STAYS } worker_end_t;

/* Whether the worker ends now, its lock held: not while a run is queued; later while a transfer runs (it ends by its own
 * timeout), a run's last writes wait for the UI tick or a UI-task caller may read the literals in place; not while
 * internal RAM cannot pay for its end. */
static worker_end_t end_of_locked(const session_t *own)
{
    if (own->app_go || DEV_RUN_QUEUED(own)) return WORKER_STAYS;
    if (own->http_busy || own->queue.write_count || own->queue.emit_count || __atomic_load_n(&s_seams, __ATOMIC_SEQ_CST))
        return WORKER_ENDS_LATER;
    return task_end_affordable() ? WORKER_ENDS_NOW : WORKER_SHORT_OF_RAM;
}

/* What ends with the worker taken out of `own`, its lock held; `own` unpublished and returned unless the dev
 * transport holds it. */
static session_t *end_take_locked(session_t *own, session_task_t *http, session_watch_t *watch, char **literals)
{
    *http = own->http;
    *watch = own->watch;
    *literals = own->queue.literals;
    own->worker = own->http = NULL;
    own->queue.literals = NULL;
    if (own->host) return NULL;
    __atomic_store_n(&s_session, NULL, __ATOMIC_SEQ_CST);
    return own;
}

/* The worker's last act once nothing waits to run: the http task, the literals and, unless the dev transport holds it,
 * the session's state go with it; false (all kept) while a run is queued or internal RAM is too short to end it. */
static bool workers_end(session_task_t self)   /* @req PLG-124 @req DEV-49 */
{
    session_t *own = s_session, *ending = NULL;   /* only its worker unpublishes a session */
    session_task_t http = NULL;
    session_watch_t watch = NULL;
    char *literals = NULL;
    worker_end_t end;
    for (;;) {
        lock_take(&own->lock);
        end = end_of_locked(own);
        if (end == WORKER_ENDS_NOW) ending = end_take_locked(own, &http, &watch, &literals);
        if (own->go || own->app_go) wake(own->worker);   /* asked for during the last run, which may have taken its wake; `self` is NULL on a chip */
        lock_give(&own->lock);
        if (end != WORKER_ENDS_LATER) break;
        python_dev_sleep_ms(5);
    }
    if (end == WORKER_SHORT_OF_RAM) APP_SAY("internal RAM short: the worker stays up");
    if (end != WORKER_ENDS_NOW) return false;
    watch_end(watch);
    task_end(http);
    python_dev_free(literals);
    if (ending) session_free(ending);
    task_end_self(self);
    return true;
}

/* Why the last app ended by no choice of its own, for the screen it left; NULL: it runs, ended by itself or none ran.
 * Outlives the session. Written by the worker, read by the UI task once the app no longer runs. @req PLG-190 */
static char *s_app_over;

static void app_over_locked(void)
{
    const char *why = session.stop ? "another script took its place" : session.ended ? session.end_detail : NULL;
    APP_SAY("the app ended: %s", why ? why : "its handlers are gone");
    if (!why || session.closed || session.app_go) return;   /* app_go: another app is already next */
    size_t length = strlen(why) + 1;
    char *kept = python_dev_alloc(length);
    if (kept) memcpy(kept, why, length);
    python_dev_free(__atomic_exchange_n(&s_app_over, kept, __ATOMIC_ACQ_REL));   /* whole before the UI task can read it */
}

const char *python_app_over(void) { return python_dev_stuck() ? python_dev_stuck() : s_app_over; }

/* The run ends here and its worker never goes on: its heap, its source and what it lent stay as they are, and so does its
 * hold on the interpreter (`claim`, `worker_busy`). */
static void stuck_locked(void)
{
    __atomic_store_n(&s_stuck, true, __ATOMIC_RELEASE);
    task_stop_for_good(session.worker);
    python_dev_http_stuck_locked();
    s_owns = false;
    python_vm_abandon();
#if PANEL_DEV_PYTHON
    if (!session.app) {
        session.ended = true;
        session.end_why = DEV_BUDGET;
        snprintf(session.end_detail, sizeof session.end_detail, "%s", python_dev_stuck());
        done_locked();
    }
#endif
    session.batch = false;
    if (!session.applying) session.queue.write_count = session.queue.emit_count = 0;
    session.app = session.app_go = false;
    python_dev_free(session.app_source);
    session.app_source = NULL;
}

/* Rounds, not a clock: a process or a panel that stood still as a whole is no worker that gave no sign of life. @req PLG-140 */
static void worker_look(void *unused)
{
    static uint32_t seen, quiet;
    (void) unused;
    if (!session_locked()) return;
    bool silent = s_owns && s_beats == seen;
#if PANEL_DEV_PYTHON
    silent = silent && !s_publishing;
#endif
    quiet = silent ? quiet + 1 : 0;
    seen = s_beats;
    bool stuck = quiet >= WATCH_ROUNDS;
    if (stuck) stuck_locked();
    session_unlocked();
    if (stuck) APP_SAY("%s", python_dev_stuck());
}

static void worker_task(void *self)
{
    while (sleep_until_woken(self)) {
        python_dev_lock();
        size_t source_bytes = session.source_bytes;
        const char *source = session.go ? (const char *) session.source : app_take_locked(&source_bytes);
        bool app = !session.go && source;
        session.go = false;
        session.app = app;
        if (source) {
            session.worker_busy = true;
            run_begin_locked();   /* a stop of the app before is not this run's */
        }
        python_dev_unlock();
        if (source) run_claimed(source, source_bytes, app);
        if (source && !app) dev_done();
        if (source && app) {
            python_dev_free((void *) source);
            python_dev_lock();
            app_over_locked();
            session.app = session.ended = false;
            worker_free_locked();
            python_dev_unlock();
        }
        if (workers_end(self)) return;
    }
}

/* ------------------------------------------------------------------------------------------- the seams -- */

bool python_dev_owns_vm(void) { return s_owns; }

/* The UI task's way in: the lock held and the caller counted in s_seams while a session is up, until
 * session_unlocked(); false, nothing held, while none is. */
static bool session_locked(void)
{
    __atomic_add_fetch(&s_seams, 1, __ATOMIC_SEQ_CST);
    session_t *held = __atomic_load_n(&s_session, __ATOMIC_SEQ_CST);
    if (held) lock_take(&held->lock);
    if (held && held == __atomic_load_n(&s_session, __ATOMIC_SEQ_CST)) return true;   /* workers_end unpublishes under it */
    if (held) lock_give(&held->lock);
    __atomic_sub_fetch(&s_seams, 1, __ATOMIC_SEQ_CST);
    return false;
}

static void session_unlocked(void)
{
    python_dev_unlock();
    __atomic_sub_fetch(&s_seams, 1, __ATOMIC_SEQ_CST);
}

bool python_dev_doc_enter(void)
{
    if (!session_locked()) return true;   /* no session: the document has the interpreter */
    bool interpreter_free = !session.claim;
    if (interpreter_free) session.doc_busy = true;
    session_unlocked();
    return interpreter_free;
}

void python_dev_doc_leave(void)
{
    if (!session_locked()) return;
    session.doc_busy = false;
    session_unlocked();
}

bool python_dev_forward_verb(const char *verb)
{
    if (!session_locked()) return false;
    bool queued = s_owns && session.verb_count < PYTHON_DEV_VERBS_MAX;
    if (queued) snprintf(session.verbs[session.verb_count++], CAP_PYTHON_VERB_BYTES, "%s", verb);
    session_unlocked();
    return queued;
}

#if PANEL_DEV_PYTHON
/* The session asked to end for `why`: before its run it ends here; a running one ends at its next hook or wait. An
 * installed app that holds the worker is not the session's and goes on. @req PLG-190 */
static void stop_locked(const char *why)
{
    session.stop |= !session.app;
    if (session.phase == PHASE_UPLOAD || session.go) {
        control_locked("done", ",\"result\":\"stopped\",\"detail\":\"%s before its run\"", why);
        session.phase = PHASE_ENDED;
        session.go = false;
        session.worker_busy = session.app;
        if (session.worker) wake(session.worker);   /* made for this upload: it ends now */
    } else if (session.phase == PHASE_RUNNING && !session.ended) {
        session.ended = true;
        session.end_why = DEV_STOP;
        snprintf(session.end_detail, sizeof session.end_detail, "%s", why);
    }
}
#endif

/* The worker and cap_https's task for a run into `into`, unless it has them; false, none kept, when PSRAM held no stack. */
static bool workers_make(session_t *into)
{
    if (into->worker) return true;
    if (!task_make(worker_task, "devpy", PYTHON_DEV_WORKER_STACK, &into->worker)) return false;
    if (task_make(http_task, "devpy-http", DEV_HTTP_STACK, &into->http)) {
        if (watch_make(worker_look, &into->watch)) return true;
        task_end(into->http);
        into->http = NULL;
    }
    task_end(into->worker);   /* never woken: asleep in its first wait */
    into->worker = NULL;
    return false;
}

/* A new session published as session_locked() leaves one, its tasks made first for an app; false, nothing kept,
 * when PSRAM is short. */
static bool session_make_locked(bool workers)
{
    session_t *made = python_dev_alloc(sizeof *made);
    if (made) memset(made, 0, sizeof *made);
    bool locked = made && lock_make(&made->lock);
    if (locked && (!workers || workers_make(made))) {
        __atomic_add_fetch(&s_seams, 1, __ATOMIC_SEQ_CST);
        lock_take(&made->lock);
        __atomic_store_n(&s_session, made, __ATOMIC_SEQ_CST);
        return true;
    }
    if (locked) lock_end(&made->lock);
    python_dev_free(made);
    return false;
}

/* ------------------------------------------------------------------------------------------- an app -- @req PLG-124 */

static char s_lent_owner[CAP_SECRET_ID_BYTES];   /* the UI task's: the app python-host opened */

_Static_assert(CAP_SECRET_ROWS < 10, "python_host.c counts them in one digit");
bool cap_python_secret_kept(const char *app, size_t *row, char *out, size_t room)
{
    cap_secret_row_t kept;
    while (HAS_SECRETS && *row < CAP_SECRET_ROWS)
        if (cap_secret_row((*row)++, &kept) && !strcmp(kept.app, app)) {
            snprintf(out, room, "%s to %s", kept.name, kept.origin);
            return true;
        }
    return false;
}

void python_app_secrets(const char *app) { snprintf(s_lent_owner, sizeof s_lent_owner, "%s", app ? app : ""); }

const char *python_app_start(const char *source, size_t length)
{
    static const char NO_MEMORY[] = "no PSRAM for the app: it is not started";
    if (python_dev_stuck()) return python_dev_stuck();
    char *copy = python_dev_alloc(length + 1);
    if (!copy) return NO_MEMORY;
    memcpy(copy, source, length);
    copy[length] = '\0';
    bool up = session_locked() || session_make_locked(true);
    bool made = up && workers_make(s_session);
    bool dev = made && session.worker_busy && !session.app;
    if (made && !dev) {
        if (session.worker_busy) session.stop = true;   /* the app before ends at its next hook; this one runs after it */
        python_dev_free(session.app_source);
        session.app_source = copy;
        session.app_bytes = length;
        memcpy(session.app_owner, s_lent_owner, sizeof session.app_owner);
        session.app_go = true;
        wake(session.worker);
    }
    if (up) session_unlocked();
    if (made && !dev) return NULL;
    python_dev_free(copy);
    return made ? "a Python session holds the interpreter: the app is not started" : NO_MEMORY;
}

void python_app_stop(void)
{
    bool up = session_locked();   /* with no session no worker writes it */
    python_dev_free(s_app_over);
    s_app_over = NULL;
    if (!up) return;
    session.closed = true;
    python_dev_free(session.app_source);
    session.app_source = NULL;
    session.app_go = false;
    if (session.app || !session.worker_busy) {   /* a running dev session keeps its queue */
        session.stop |= session.app;
        session.queue.write_count = session.queue.emit_count = session.verb_count = 0;   /* nothing of it lands on the next document */
#if PANEL_PYTHON_SESSION
        session.render_pending = session.document_pending = false;   /* @req APP-21: nor its render() over the next app */
#endif
    }
    session_unlocked();
}

bool python_app_running(void)
{
    if (!session_locked()) return false;
    bool running = (session.app && !session.stop) || session.app_go || session.queue.write_count || session.queue.emit_count;
    session_unlocked();
    return running;
}

bool python_app_holds(void)
{
    if (!session_locked()) return false;
    bool holds = session.app;
    session_unlocked();
    return holds;
}

#ifndef ESP_PLATFORM
size_t python_dev_held(unsigned *tasks, char *named, size_t room)
{
    bool up = session_locked();
    *tasks = __atomic_load_n(&s_host_tasks, __ATOMIC_RELAXED);
    size_t used = (size_t) snprintf(named, room, "%u tasks", *tasks);
    const struct { const char *name; const void *held; size_t bytes; } PARTS[] = {
        {"session state", up ? s_session : NULL, sizeof *s_session},
        {"literals", up ? session.queue.literals : NULL, CAP_PYTHON_WRITES_MAX * (CAP_PYTHON_LITERAL_MAX + 1)},
        {"app source", up ? session.app_source : NULL, up ? session.app_bytes + 1 : 0},
        {"source", up ? session.source : NULL, CAP_PYTHON_DEV_SOURCE_MAX},
        {"stdin ring", up ? session.in : NULL, CAP_PYTHON_DEV_STDIN_RING},
        {"output ring", up ? session.out : NULL, CAP_PYTHON_DEV_OUT_RING},
        {"sent table", up ? session.sent : NULL, OUT_EVENTS_MAX * sizeof *session.sent},
    };
    for (size_t part = 0; part < sizeof PARTS / sizeof PARTS[0]; part++)
        if (PARTS[part].held && used < room)
            used += (size_t) snprintf(named + used, room - used, ", %s %zu B", PARTS[part].name, PARTS[part].bytes);
    size_t bytes = __atomic_load_n(&s_held_bytes, __ATOMIC_RELAXED);
    if (used < room) snprintf(named + used, room - used, "; %zu B in %u blocks", bytes, __atomic_load_n(&s_held_blocks, __ATOMIC_RELAXED));
    if (up) session_unlocked();
    return bytes;
}
#endif

#if PANEL_DEV_PYTHON
bool cap_python_dev_up(const cap_python_dev_host_t *host)
{
    bool up = session_locked() || session_make_locked(false);
    if (up) session.host = host;
    if (up) session_unlocked();
    else DEV_SAY("no PSRAM for the session: PY* lines are refused");
    return up;
}

bool cap_python_dev_arm(unsigned minutes)
{
    if (minutes > CAP_PYTHON_DEV_ARM_MAX_MIN || !s_session) return false;
    python_dev_lock();
    session.armed = minutes > 0;
    session.armed_until = python_dev_now_ms() + minutes * PYTHON_DEV_MINUTE;
    if (!session.armed) stop_locked("devpy=0 disarmed it");
    python_dev_unlock();
    if (minutes) DEV_SAY("armed for %u min", minutes);
    else DEV_SAY("disarmed");
    return true;
}

bool cap_python_dev_armed(void)
{
    if (!s_session) return false;
    python_dev_lock();
    bool armed = session.armed;
    python_dev_unlock();
    return armed;
}

void cap_python_dev_link(bool up)
{
    if (!s_session) return;
    python_dev_lock();
    if (!up && !session.link_down && session.phase != PHASE_IDLE) {
        /* QoS 1 events between the last PYACK and the drop may never have reached the broker. */
        session.unsent_lost += session.seq_next - 1u - session.seq_acked;
    }
    session.link_down = !up;
    python_dev_unlock();
    if (up) pump();
}

static void expire_locked(void)
{
    if (!session.armed || (int32_t) (python_dev_now_ms() - session.armed_until) < 0) return;
    session.armed = false;
    if (session.phase == PHASE_RUNNING || session.phase == PHASE_UPLOAD) DEV_SAY("devpy expired: the session is stopped");
    stop_locked("devpy expired");
}

#endif

#if PANEL_PYTHON_SESSION
static bool s_app_rendering;   /* the UI task's */

bool python_app_rendering(void) { return s_app_rendering; }
#endif

static void tick_render(void)
{
    bool loaded = false;
#if PANEL_PYTHON_SESSION
    s_app_rendering = session.app;
#endif
    if (s_renderer) loaded = s_renderer->load(session.render_document, session.render_state, session.render_why, session.render_room);
    else snprintf(session.render_why, session.render_room, "this image's renderer lends the session no lumilang.render()");
#if PANEL_PYTHON_SESSION
    s_app_rendering = false;
#endif
#if PANEL_DEV_PYTHON
    /* An app that renders is the app in front itself: only a dev run's document takes the screen from it. */
    if (loaded && !session.app && session.host && session.host->rendered) session.host->rendered();
#endif
    python_dev_lock();
    session.render_loaded = loaded;
    session.render_done = true;
    session.render_taken = false;
    python_dev_unlock();
}

static void tick_document(void)
{
    long length = s_renderer ? s_renderer->document(session.document_out, session.document_room) : 0;
    python_dev_lock();
    session.document_length = length;
    session.document_done = true;
    session.document_taken = false;
    python_dev_unlock();
}

static void tick_get(const cap_python_host_t *renderer, const char *key)
{
    cap_python_value_t value;
    memset(&value, 0, sizeof value);
    bool found = renderer && renderer->get(key, &value);
    python_dev_lock();
    session.get_value = value;
    session.get_found = found;
    session.get_done = true;
    python_dev_unlock();
}

static void tick_call(void)
{
    session.call(session.call_context);
    python_dev_lock();
    session.call_done = true;
    session.call_taken = false;
    python_dev_unlock();
}

static void session_tick(void)
{
    if (!s_session) return;
    const cap_python_host_t *renderer = python_dev_doc_host();
    python_dev_lock();
    if (session.app && session.heap_bytes && python_dev_now_ms() - session.said_ms >= PYTHON_APP_HEAP_SAY_MS) {
        session.said_ms = python_dev_now_ms();
        APP_SAY("heap %u B free, least %u B of %u; worker stack least %u B left; longest UI pass %u us", (unsigned) session.heap_free,
                (unsigned) session.heap_least, (unsigned) session.heap_bytes, stack_least(session.worker), (unsigned) session.tick_longest_us);
        session.tick_longest_us = 0;
    }
    bool applying = session.applying = !session.batch && (session.queue.write_count || session.queue.emit_count);
    bool get = session.get_pending && !session.get_done;
    char key[CAP_PYTHON_KEY_BYTES];
    memcpy(key, session.get_key, sizeof key);
    python_dev_unlock();
    if (applying) {   /* in place, unlocked: write_put and emit_put wait while applying, and only then */
        python_queue_apply(&session.queue, renderer);
        python_dev_lock();
        session.applying = false;
        python_dev_unlock();
    }
    /* lumilang.render()/document(): taken under the lock, run without it (a load stops and starts a document's script,
     * which asks this lock), and the worker waits for a taken one however long its own bound says. */
    python_dev_lock();
    bool render = session.render_pending, document = session.document_pending, call = session.call_pending;
    session.render_pending = session.document_pending = session.call_pending = false;
    session.call_taken = call;
    session.render_taken = render;
    session.document_taken = document;
    python_dev_unlock();
    if (render) tick_render();
    if (document) tick_document();
    if (call) tick_call();
    if (get) tick_get(renderer, key);
}

void python_session_tick(void)
{
    if (!session_locked()) return;
    python_dev_unlock();   /* still counted in s_seams: the session outlives the tick */
    int64_t began = now_us();
    session_tick();
    uint32_t spent = (uint32_t) (now_us() - began);
    python_dev_lock();
    if (session.app && spent > session.tick_longest_us) session.tick_longest_us = spent;
    session_unlocked();
}

#if PANEL_DEV_PYTHON
void cap_python_dev_tick(void)
{
    if (!s_session) return;
    python_dev_lock();
    expire_locked();
    python_dev_unlock();
    python_session_tick();
    pump();
}

/* ------------------------------------------------------------------------------------------- the lines -- */

static bool sid_ok(const char *sid)
{
    size_t length = strlen(sid);
    if (length < 1 || length > 8) return false;
    for (size_t index = 0; index < length; index++)
        if (!((sid[index] >= 'a' && sid[index] <= 'z') || (sid[index] >= '0' && sid[index] <= '9'))) return false;
    return true;
}

static bool hex_digest(const char *text, uint8_t out[32])
{
    if (strlen(text) != 64) return false;
    for (int index = 0; index < 32; index++) {
        unsigned value;
        char pair[3] = {text[index * 2], text[index * 2 + 1], 0};
        char *end;
        value = (unsigned) strtoul(pair, &end, 16);
        if (*end || !((pair[0] >= '0' && pair[0] <= '9') || (pair[0] >= 'a' && pair[0] <= 'f') || (pair[0] >= 'A' && pair[0] <= 'F')))
            return false;
        out[index] = (uint8_t) value;
    }
    return true;
}

/* i2c=<bus>:<addr>,<addr>.. : the bus in decimal, each address hex with or without 0x (`0x38` and `38` are both
 * 0x38), at most CAP_I2C_ADDRESSES_MAX. */
static bool grant_of(const char *text, cap_i2c_grant_t *grant)
{
    memset(grant, 0, sizeof *grant);
    snprintf(grant->owner, sizeof grant->owner, "%s", PYTHON_DEV_I2C_OWNER);
    char *end;
    unsigned long bus = strtoul(text, &end, 10);
    if (end == text || *end != ':' || bus > 255) return false;
    for (const char *at = end + 1; *at;) {
        unsigned long address = strtoul(at, &end, 16);
        if (end == at || address > 0x7f || grant->address_count == CAP_I2C_ADDRESSES_MAX) return false;
        grant->addresses[grant->address_count++] = (uint8_t) address;
        if (*end == ',') end++;
        else if (*end) return false;
        at = end;
    }
    grant->bus = (uint8_t) bus;
    return grant->address_count > 0;
}

static void refuse(const char *sid, const char *why)
{
    char tail[160];
    snprintf(tail, sizeof tail, ",\"why\":\"%s\"", why);
    python_dev_lock();
    bool ours = session.phase != PHASE_IDLE && !strcmp(sid, session.sid);
    if (ours) control_locked("refused", "%s", tail);
    python_dev_unlock();
    if (ours) pump();
    else say_outside(sid_ok(sid) ? sid : "", "refused", tail);
}

static void state_event(void)
{
    python_dev_lock();
    char tail[200];
    snprintf(tail, sizeof tail, ",\"armed\":%s,\"running\":%s,\"heap_free\":%u,\"ring_free\":%u,\"stdin_free\":%u",
             session.armed ? "true" : "false", session.phase == PHASE_RUNNING ? "true" : "false",
             (unsigned) (session.phase == PHASE_RUNNING ? session.heap_free : PYTHON_DEV_HEAP_BYTES),
             (unsigned) (CAP_PYTHON_DEV_OUT_RING - (session.out_w - session.out_a)),
             (unsigned) (CAP_PYTHON_DEV_STDIN_RING - (session.in_got - session.in_used)));
    bool in_session = session.phase != PHASE_IDLE;
    if (in_session) control_locked("state", "%s", tail);
    python_dev_unlock();
    if (in_session) pump();
    else say_outside("", "state", tail);
}

/* Stops what runs and waits (bounded) for the worker; false when it did not let go. */
static bool stop_previous(void)
{
    if (python_dev_stuck()) return false;
    python_dev_lock();
    if (session.worker_busy) stop_locked("a new PYRUN");
    session.stop |= session.app;   /* the interpreter is one: the session takes it from the app */
    python_dev_unlock();
    for (int waited = 0; waited < 2000; waited += 2) {
        python_dev_lock();
        bool busy = session.worker_busy;
        python_dev_unlock();
        if (!busy) return true;
        python_dev_sleep_ms(2);
    }
    return false;
}

/* ble=<target>/<uuid>,..: what cap_ble_grant_parse() takes; false in an image without cap_ble. */
static bool ble_grant_of(const char *text)
{
#if CAP_PYTHON_BLE
    cap_ble_grant_t parsed;
    return cap_ble_grant_parse(text, "python-session", &parsed) == 0;
#else
    (void) text;
    return false;
#endif
}

/* PYRUN's optional grants, split in place from `extras`: i2c= into `grant`, ble= as `*ble`, app= (whose secrets the run may
 * send, SEC-67) as `*app`; false for anything else. */
static bool grants_of(char *extras, cap_i2c_grant_t *grant, bool *granted, const char **ble, const char **app)
{
    char *rest = NULL;
    for (char *word = strtok_r(extras, " ", &rest); word; word = strtok_r(NULL, " ", &rest)) {
        if (!strncmp(word, "i2c=", 4) && !*granted && grant_of(word + 4, grant)) *granted = true;
        else if (!strncmp(word, "ble=", 4) && !*ble && ble_grant_of(word + 4)) *ble = word + 4;
        else if (!strncmp(word, "app=", 4) && !*app && word[4] && strlen(word + 4) < CAP_SECRET_ID_BYTES) *app = word + 4;
        else return false;
    }
    return true;
}

/* What is wrong with PYRUN's size, sha256 and grants, as the `why` of its refusal; NULL when they hold. */
static const char *run_refusal(unsigned long bytes, const char *sha, char *extras, uint8_t digest[32],
                               cap_i2c_grant_t *grant, bool *granted, const char **ble, const char **app)
{
    if (bytes > CAP_PYTHON_DEV_SOURCE_MAX) return ",\"why\":\"source over 131072 bytes\"";
    if (!CAP_PYTHON_BLE && strstr(extras, "ble=")) return ",\"why\":\"ble=: this image composes no cap_ble\"";
    if (!hex_digest(sha, digest) || bytes == 0 || !grants_of(extras, grant, granted, ble, app))
        return ",\"why\":\"PYRUN: a size 1..131072, a sha256 in hex, i2c=<bus>:<addr>,.., ble=<target>/<uuid>,.. and app=<id>\"";
    return NULL;
}

static void buffers_free(void)
{
    python_dev_free(session.source), python_dev_free(session.in), python_dev_free(session.out), python_dev_free(session.sent);
    session.source = session.in = session.out = NULL;
    session.sent = NULL;
}

/* The source and the rings for a PYRUN, kept from the run before when it still holds them; false (none held) when
 * PSRAM is short. */
static bool buffers_take(void)
{
    if (session.source) return true;
    session.source = python_dev_alloc(CAP_PYTHON_DEV_SOURCE_MAX);
    session.in = python_dev_alloc(CAP_PYTHON_DEV_STDIN_RING);
    session.out = python_dev_alloc(CAP_PYTHON_DEV_OUT_RING);
    session.sent = python_dev_alloc(OUT_EVENTS_MAX * sizeof *session.sent);
    if (session.source && session.in && session.out && session.sent) return true;
    buffers_free();
    return false;
}

/* A run that ended, every byte it printed acked, needs them no more; the next PYRUN takes them again. @req DEV-49 */
static void buffers_free_drained_locked(void)
{
    if (session.phase == PHASE_ENDED && !session.worker_busy && session.out_a == session.out_w) buffers_free();
}

static void session_begin_locked(const char *sid, unsigned long bytes, const uint8_t digest[32], const cap_i2c_grant_t *grant,
                                 bool granted, const char *ble, const char *app)
{
    memset(session.control, 0, sizeof session.control);
    session.generation++;   /* a publish in flight is the session before's: pump() leaves its accounting */
    snprintf(session.sid, sizeof session.sid, "%.*s", (int) sizeof session.sid - 1, sid);   /* sid_ok() held it to 8; the precision says so to gcc */
    session.phase = PHASE_UPLOAD;
    session.source_bytes = (uint32_t) bytes;
    session.source_got = 0;
    memcpy(session.sha, digest, sizeof session.sha);
    session.grant = granted ? *grant : (cap_i2c_grant_t) {0};
    session.granted = granted;
    snprintf(session.dev_owner, sizeof session.dev_owner, "%s", app ? app : "");
#if CAP_PYTHON_BLE
    snprintf(session.ble_grant, sizeof session.ble_grant, "%s", ble ? ble : "");
#else
    (void) ble;
#endif
    session.in_got = session.in_used = session.in_said = 0;
    session.in_eof = false;
    session.out_w = session.out_s = session.out_a = 0;
    session.sent_count = 0;
    session.seq_next = 1;
    session.seq_acked = 0;
    session.unsent_lost = 0;
    session.last_ack_ms = python_dev_now_ms();
    run_reset_locked();
    control_locked("ack", ",\"next\":0,\"what\":\"src\"");
}

static void on_run(char *arguments, const char *unused)
{
    (void) unused;
    char session_id[16] = "", sha[80] = "";
    unsigned long bytes = 0;
    int used = 0;
    if (sscanf(arguments, "%15s %lu %79s%n", session_id, &bytes, sha, &used) < 3 || !sid_ok(session_id)) {
        refuse(session_id, "PYRUN <sid> <bytes> <sha256> [i2c=<bus>:<addr>,..] [ble=<target>/<uuid>,..] [app=<id>]");
        return;
    }
    uint8_t digest[32];
    cap_i2c_grant_t grant;
    bool granted = false;
    const char *app = NULL, *ble = NULL;   /* point into `arguments` until session_begin_locked() copies it */
    const char *why = run_refusal(bytes, sha, arguments + used, digest, &grant, &granted, &ble, &app);
    if (!why && !stop_previous())
        why = python_dev_stuck() ? ",\"why\":\"" STUCK_WHY "\"" : ",\"why\":\"the previous session is still stopping\"";
    python_dev_lock();
    if (!why && !workers_make(s_session)) why = ",\"why\":\"no worker task: no PSRAM for its stack\"";
    if (!why && !buffers_take()) why = ",\"why\":\"no PSRAM for the session's buffers\"";
    if (!why) session_begin_locked(session_id, bytes, digest, &grant, granted, ble, app);   /* its upload keeps the worker */
    else if (session.worker) wake(session.worker);   /* an idle one looks again and ends */
    python_dev_unlock();
    if (why) {
        say_outside(session_id, "refused", why);
        return;
    }
    pump();
}

/* `<sid> <offset> <base64>`: the session's, the bytes decoded; false (refused, said) otherwise. */
static bool chunk_of(char *arguments, phase_t a, phase_t b, uint64_t *offset, uint8_t *bytes, long *length)
{
    char sid[16] = "", payload[CAP_PYTHON_DEV_CHUNK_B64 + 2] = "";
    unsigned long long at = 0;
    if (sscanf(arguments, "%15s %llu %601s", sid, &at, payload) != 3) {
        refuse(sid, "a chunk is <sid> <offset> <base64>");
        return false;
    }
    python_dev_lock();
    bool ours = !strcmp(sid, session.sid) && (session.phase == a || session.phase == b);
    python_dev_unlock();
    if (!ours) {
        refuse(sid, "no such session taking this");
        return false;
    }
    *length = strlen(payload) > CAP_PYTHON_DEV_CHUNK_B64 ? -1 : python_dev_base64_decode(payload, bytes, CAP_PYTHON_DEV_CHUNK_BYTES);
    if (*length < 0) {
        python_dev_error("upload", "a chunk is at most 600 characters of base64");
        return false;
    }
    *offset = at;
    return true;
}

static void on_source(char *arguments, const char *unused)
{
    (void) unused;
    uint8_t bytes[CAP_PYTHON_DEV_CHUNK_BYTES];
    uint64_t offset;
    long length;
    if (!chunk_of(arguments, PHASE_UPLOAD, PHASE_UPLOAD, &offset, bytes, &length)) return;
    python_dev_lock();
    /* In order: a chunk ahead of what is held is not taken (the ack says where to resume); a repeat adds only its
     * new tail. */
    if (offset <= session.source_got && offset + (uint64_t) length > session.source_got) {
        size_t skip = (size_t) (session.source_got - offset), take = (size_t) length - skip;
        if (session.source_got + take > session.source_bytes) {
            python_dev_unlock();
            python_dev_error("upload", "more source than PYRUN announced");
            return;
        }
        memcpy(session.source + session.source_got, bytes + skip, take);
        session.source_got += (uint32_t) take;
    }
    control_locked("ack", ",\"next\":%" PRIu32 ",\"what\":\"src\"", session.source_got);
    python_dev_unlock();
    pump();
}

static void on_input(char *arguments, const char *unused)
{
    (void) unused;
    uint8_t bytes[CAP_PYTHON_DEV_CHUNK_BYTES];
    uint64_t offset;
    long length;
    if (!chunk_of(arguments, PHASE_UPLOAD, PHASE_RUNNING, &offset, bytes, &length)) return;
    python_dev_lock();
    const char *refused = NULL;
    if (!session.in) {   /* the run ended since chunk_of() and gave its ring back */
        python_dev_unlock();
        return;
    }
    if (session.in_eof) {
        refused = "stdin after PYEOF";
    } else if (offset >= session.in_said + CAP_PYTHON_DEV_WINDOW * CAP_PYTHON_DEV_CHUNK_BYTES) {
        /* A chunk starting inside 4 chunks of the last ack is in the window: acks follow the script's reads, not
         * chunk edges, so a sender counting chunks from `next` may reach 450 bytes past next + 1800. The ring holds
         * that and more. */
        refused = "stdin past the window: 4 chunks beyond the last ack";
    } else if (offset <= session.in_got && offset + (uint64_t) length > session.in_got) {
        size_t skip = (size_t) (session.in_got - offset), take = (size_t) length - skip;
        for (size_t index = 0; index < take; index++) session.in[(session.in_got + index) % CAP_PYTHON_DEV_STDIN_RING] = bytes[skip + index];
        session.in_got += take;
    } else if (offset > session.in_got) {
        control_locked("ack", ",\"next\":%" PRIu64 ",\"what\":\"in\"", session.in_said);   /* resume from here */
    }
    python_dev_unlock();
    if (refused) python_dev_error("upload", refused);
    pump();
}

static void on_go(char *unused, const char *sid)
{
    (void) unused;
    python_dev_lock();
    bool ours = !strcmp(sid, session.sid) && session.phase == PHASE_UPLOAD;
    bool whole = ours && session.source_got == session.source_bytes;
    uint8_t digest[32] = {0};
    if (whole) python_dev_sha256(session.source, session.source_got, digest);
    bool matches = whole && !memcmp(digest, session.sha, sizeof digest);
    if (matches) {
        session.phase = PHASE_RUNNING;
        session.worker_busy = true;
        session.go = true;
    } else if (ours) {
        session.phase = PHASE_ENDED;
    }
    char detail[96];
    snprintf(detail, sizeof detail, whole ? "the source's sha256 is not PYRUN's" : "%u of %u source bytes arrived",
             (unsigned) session.source_got, (unsigned) session.source_bytes);
    if (ours) wake(session.worker);   /* a refused run's tasks end too */
    python_dev_unlock();
    if (!ours) refuse(sid, "no session waiting for PYGO");
    else if (!matches) python_dev_error("upload", detail);
}

static void on_ack(char *arguments, const char *unused)
{
    (void) unused;
    char sid[16] = "";
    unsigned long seq = 0;
    if (sscanf(arguments, "%15s %lu", sid, &seq) != 2) {
        refuse(sid, "PYACK <sid> <seq>");
        return;
    }
    python_dev_lock();
    bool ours = !strcmp(sid, session.sid) && session.phase != PHASE_IDLE;
    /* Only an event already sent, and never backwards. */
    if (ours && seq < session.seq_next && seq > session.seq_acked) {
        session.seq_acked = (uint32_t) seq;
        session.last_ack_ms = python_dev_now_ms();
        unsigned freed = 0;
        while (freed < session.sent_count && session.sent[freed].seq <= seq) freed++;
        if (freed) {
            session.out_a = session.sent[freed - 1].end;
            memmove(session.sent, session.sent + freed, (session.sent_count - freed) * sizeof session.sent[0]);
            session.sent_count -= freed;
        }
        buffers_free_drained_locked();
    }
    python_dev_unlock();
    if (!ours) refuse(sid, "no such session");
    else pump();
}

/* PYARM <0..60>: the owner's arming from dn/ctrl, as devpy= is on the setup line (2026-10-22). */
static void on_arm(char *unused, const char *minutes)
{
    (void) unused;
    bool digits = minutes[0] && strspn(minutes, "0123456789") == strlen(minutes) && strlen(minutes) <= 2;
    if (digits && cap_python_dev_arm((unsigned) atoi(minutes))) {
        char tail[32];
        snprintf(tail, sizeof tail, ",\"minutes\":%d", atoi(minutes));
        say_outside("", "armed", tail);
    } else {
        say_outside("", "refused", ",\"why\":\"PYARM takes 0..60 minutes\"");
    }
}

static void on_eof(char *unused, const char *sid)
{
    (void) unused;
    python_dev_lock();
    if (!strcmp(sid, session.sid) && (session.phase == PHASE_UPLOAD || session.phase == PHASE_RUNNING)) session.in_eof = true;
    python_dev_unlock();
}

static void on_stop(char *unused, const char *sid)
{
    (void) unused;
    python_dev_lock();
    if (!strcmp(sid, session.sid)) stop_locked("PYSTOP");
    python_dev_unlock();
    pump();
}

static void on_state(char *unused, const char *sid)
{
    (void) unused, (void) sid;
    state_event();
}

bool cap_python_dev_line(const char *line)
{
    if (!s_session) return strncmp(line, "PY", 2) == 0;   /* no session: cap_python_dev_up() said why */
    /* Each verb's handler takes the arguments and their first word; only PYARM is answered unarmed. */
    static const struct { const char *name; void (*on)(char *arguments, const char *sid); bool unarmed; } VERBS[] = {
        {"PYRUN", on_run, false}, {"PYSRC", on_source, false}, {"PYGO", on_go, false}, {"PYIN", on_input, false},
        {"PYEOF", on_eof, false}, {"PYACK", on_ack, false}, {"PYSTOP", on_stop, false}, {"PYSTATE", on_state, false},
        {"PYARM", on_arm, true},
    };
    size_t verb = 0, length = 0;
    for (; verb < sizeof VERBS / sizeof VERBS[0]; verb++) {
        length = strlen(VERBS[verb].name);
        if (!strncmp(line, VERBS[verb].name, length) && (line[length] == ' ' || line[length] == '\0')) break;
    }
    if (verb == sizeof VERBS / sizeof VERBS[0]) return false;
    char arguments[CAP_PYTHON_DEV_LINE_MAX];
    snprintf(arguments, sizeof arguments, "%s", line[length] ? line + length + 1 : "");
    char sid[16] = "";
    sscanf(arguments, "%15s", sid);
    if (VERBS[verb].unarmed) {
        VERBS[verb].on(arguments, sid);
        return true;
    }
    if (!cap_python_dev_armed()) {   /* @req DEV-49: the second lock, the owner's */
        say_outside(sid_ok(sid) ? sid : "", "refused", ",\"why\":\"not armed\"");
        return true;
    }
    VERBS[verb].on(arguments, sid);
    return true;
}
#endif
