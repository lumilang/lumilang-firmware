/* The dev session's protocol half: the PY* lines, the `up/py` events in seq order, the source buffer, the stdin
 * ring and its window, the output ring whose PYACKs free it, the arming, the worker task that runs the
 * interpreter, and the queue a script's lumilang.set/get/emit wait in for the UI task. Compiled only under
 * PANEL_DEV_PYTHON=1 (CMakeLists.txt, test_cap_python_dev.py). Contract: docs/architecture/dev-python-session.md.
 * @req DEV-49 */
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_i2c.h"
#include "cap_i2c_python.h"
#include "python_dev.h"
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
#else
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#define DEV_HTTP_STACK (256u * 1024u)
#define DEV_SAY(format, ...) fprintf(stderr, "devpy: " format "\n", ##__VA_ARGS__)
#endif

#if !defined(PYTHON_DEV_TEST_BOUNDS)
_Static_assert(PYTHON_DEV_STALL_NOTE_MS == 2000u && PYTHON_DEV_STALL_END_MS == 60000u && PYTHON_DEV_CALL_MS == 15000u &&
               PYTHON_DEV_CPU_MS == 60000u, "an image carries the contract's bounds; only a host test scales them");
#else
uint32_t python_dev_cpu_limit = PYTHON_DEV_CPU_MS;
#endif
_Static_assert(CAP_PYTHON_DEV_STDIN_RING >= CAP_PYTHON_DEV_WINDOW * CAP_PYTHON_DEV_CHUNK_BYTES,
               "the stdin ring holds a whole window");

#define OUT_EVENTS_MAX (2u * (CAP_PYTHON_DEV_OUT_RING / CAP_PYTHON_DEV_CHUNK_BYTES + 2u))   /* `out` events un-acked: a full ring of whole ones, twice */
#define CONTROL_MAX 12u      /* events other than `out` waiting to be sent */
#define CONTROL_TAIL 160u

/* ------------------------------------------------------------------------------------------- platform -- */

#ifdef ESP_PLATFORM
static SemaphoreHandle_t s_mutex, s_pump_mutex, s_wake, s_http_wake;
static void lock_make(void)
{
    s_mutex = xSemaphoreCreateMutex();
    s_pump_mutex = xSemaphoreCreateMutex();
    s_wake = xSemaphoreCreateBinary();
    s_http_wake = xSemaphoreCreateBinary();
}
void python_dev_lock(void) { xSemaphoreTake(s_mutex, portMAX_DELAY); }
void python_dev_unlock(void) { xSemaphoreGive(s_mutex); }
static bool pump_try_lock(void) { return xSemaphoreTake(s_pump_mutex, 0) == pdTRUE; }
static void pump_unlock(void) { xSemaphoreGive(s_pump_mutex); }
uint32_t python_dev_now_ms(void) { return (uint32_t) (esp_timer_get_time() / 1000); }
void python_dev_sleep_ms(uint32_t milliseconds) { vTaskDelay(milliseconds < portTICK_PERIOD_MS ? 1 : pdMS_TO_TICKS(milliseconds)); }
static void wake(SemaphoreHandle_t which) { xSemaphoreGive(which); }
static void sleep_until_woken(SemaphoreHandle_t which) { xSemaphoreTake(which, portMAX_DELAY); }
void *python_dev_alloc(size_t bytes)
{
    void *memory = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return memory ? memory : NULL;   /* never internal RAM: a session is a PSRAM target's (PLG-102) */
}
void python_dev_free(void *memory) { heap_caps_free(memory); }
static bool task_make(void (*body)(void *), const char *name, uint32_t stack)
{
    TaskHandle_t task;
    /* Below the UI task's priority, so a script never holds it; PSRAM stack. */
    return xTaskCreatePinnedToCoreWithCaps(body, name, stack, NULL, 2, &task, tskNO_AFFINITY,
                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS;
}
#define WAKE_T SemaphoreHandle_t
#else
static pthread_mutex_t s_mutex_host = PTHREAD_MUTEX_INITIALIZER, s_pump_host = PTHREAD_MUTEX_INITIALIZER;
typedef struct { pthread_mutex_t mutex; pthread_cond_t cond; bool given; } host_wake_t;
static host_wake_t s_wake_host = {PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, false};
static host_wake_t s_http_host = {PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, false};
static host_wake_t *const s_wake = &s_wake_host, *const s_http_wake = &s_http_host;
static void lock_make(void) {}
void python_dev_lock(void) { pthread_mutex_lock(&s_mutex_host); }
void python_dev_unlock(void) { pthread_mutex_unlock(&s_mutex_host); }
static bool pump_try_lock(void) { return !pthread_mutex_trylock(&s_pump_host); }
static void pump_unlock(void) { pthread_mutex_unlock(&s_pump_host); }
uint32_t python_dev_now_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint32_t) ((uint64_t) now.tv_sec * 1000u + (uint64_t) now.tv_nsec / 1000000u);
}
void python_dev_sleep_ms(uint32_t milliseconds) { usleep(milliseconds * 1000u); }
static void wake(host_wake_t *which)
{
    pthread_mutex_lock(&which->mutex);
    which->given = true;
    pthread_cond_signal(&which->cond);
    pthread_mutex_unlock(&which->mutex);
}
static void sleep_until_woken(host_wake_t *which)
{
    pthread_mutex_lock(&which->mutex);
    while (!which->given) pthread_cond_wait(&which->cond, &which->mutex);
    which->given = false;
    pthread_mutex_unlock(&which->mutex);
}
void *python_dev_alloc(size_t bytes) { return malloc(bytes); }
void python_dev_free(void *memory) { free(memory); }
static void *thread_body(void *body)
{
    ((void (*)(void *)) body)(NULL);
    return NULL;
}
static bool task_make(void (*body)(void *), const char *name, uint32_t stack)
{
    (void) name;
    pthread_attr_t attributes;
    pthread_t thread;
    bool made = !pthread_attr_init(&attributes) && !pthread_attr_setstacksize(&attributes, stack) &&
                !pthread_create(&thread, &attributes, thread_body, (void *) body);
    if (made) pthread_detach(thread);
    return made;
}
#endif

/* ------------------------------------------------------------------------------------------- state -- */

typedef enum { PHASE_IDLE, PHASE_UPLOAD, PHASE_RUNNING, PHASE_ENDED } phase_t;
typedef struct { char ev[12]; char tail[CONTROL_TAIL]; uint64_t mark; bool used; uint32_t order, version; } control_t;
typedef struct { uint32_t seq; uint64_t end; } sent_t;
typedef struct { char key[CAP_PYTHON_KEY_BYTES], literal[CAP_PYTHON_LITERAL_BYTES]; } write_t;
typedef struct { char verb[CAP_PYTHON_VERB_BYTES]; double value; bool valued; } emit_t;

static struct {
    const cap_python_dev_host_t *host;
    bool up, workers;
    bool armed;
    uint32_t armed_until;
    /* the session */
    phase_t phase;
    char sid[9];
    uint32_t source_bytes, source_got;
    uint8_t sha[32];
    cap_i2c_grant_t grant;
    bool granted;
#if CAP_PYTHON_BLE
    char ble_grant[CAP_BLE_GRANT_TEXT_MAX + 1];   /* PYRUN's ble=, "" for none */
#endif
    uint8_t *source, *in, *out;   /* PSRAM, taken at the first PYRUN, kept until reboot (~276 KB) */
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
    dev_wait_t end_why;
    char end_detail[120];
    uint32_t run_start_ms, waited_ms, yielded_ms;
    size_t heap_free;
    /* the UI task's work */
    write_t writes[PYTHON_DEV_WRITES_MAX];
    emit_t emits[PYTHON_DEV_EMITS_MAX];
    unsigned write_count, emit_count;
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
    /* the one cap_https job */
    void (*http_body)(void *);
    void *http_context;
    bool http_busy;
} s;
/* Read on every 64th branch of any script (cap_python.c's python_budget_poll): a word, no lock. */
static volatile bool s_owns;

/* ------------------------------------------------------------------------------------------- events -- */

/* The queued event `ev` (an ack of the same `what`) when it coalesces, else a free slot; NULL when the queue is full. */
static control_t *control_slot_locked(const char *ev, const char *tail, bool coalesce)
{
    bool ack = !strcmp(ev, "ack");
    for (unsigned index = 0; index < CONTROL_MAX && coalesce; index++) {
        control_t *row = &s.control[index];
        if (row->used && !strcmp(row->ev, ev) && (!ack || !strcmp(strstr(row->tail, "\"what\""), strstr(tail, "\"what\""))))
            return row;
    }
    for (unsigned index = 0; index < CONTROL_MAX; index++)
        if (!s.control[index].used) return &s.control[index];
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
        s.unsent_lost++;   /* said in the next `gap`, and here */
        DEV_SAY("event queue full: %s not sent", ev);
        return;
    }
    snprintf(slot->ev, sizeof slot->ev, "%s", ev);
    memcpy(slot->tail, tail, sizeof tail);
    /* Said after the output it follows; an ack, a state or a stall is about now and waits for no output. */
    slot->mark = coalesce || !strcmp(ev, "stalled") ? s.out_s : s.out_w;
    if (!slot->used) slot->order = s.control_order++;
    slot->version++;   /* a coalesced rewrite while its older text is being published is still sent */
    slot->used = true;
}

/* An event outside a session's stream (unarmed, no such session): seq 0, sent now or logged. */
static void say_outside(const char *sid, const char *ev, const char *tail)
{
    char json[256];
    int length = snprintf(json, sizeof json, "{\"sid\":\"%s\",\"seq\":0,\"ev\":\"%s\"%s}", sid, ev, tail);
    if (!s.host || !s.host->publish(json, (size_t) length)) DEV_SAY("up/py offline: %s not sent", ev);
}

static control_t *next_control_locked(void)
{
    /* The oldest one its output has gone ahead of; else the one whose output is next. */
    control_t *ready = NULL, *next = NULL;
    for (unsigned index = 0; index < CONTROL_MAX; index++) {
        control_t *row = &s.control[index];
        if (!row->used) continue;
        if (row->mark <= s.out_s && (!ready || (int32_t) (row->order - ready->order) < 0)) ready = row;
        if (!next || row->mark < next->mark || (row->mark == next->mark && (int32_t) (row->order - next->order) < 0)) next = row;
    }
    return ready ? ready : next;
}

/* Whether an `out` event is due ahead of `control` (the next control event, or NULL). A part chunk only while half the
 * record is free, or ahead of a control event: a full ring always has room for whole ones. */
static bool out_due_locked(const control_t *control)
{
    if (s.out_s >= s.out_w || s.sent_count >= OUT_EVENTS_MAX) return false;
    return s.out_w - s.out_s >= CAP_PYTHON_DEV_CHUNK_BYTES || s.sent_count < OUT_EVENTS_MAX / 2u || control;
}

/* The next `out` event into `json`, up to `control`'s mark; its bytes are counted sent and recorded, provisionally:
 * out_refused_locked() puts them back if the publish is refused. Its length. */
static size_t out_event_locked(char *json, size_t room, const control_t *control, uint32_t seq)
{
    static uint8_t bytes[CAP_PYTHON_DEV_CHUNK_BYTES];
    uint64_t until = control && control->mark < s.out_w ? control->mark : s.out_w;
    size_t take = (size_t) (until - s.out_s);
    if (take > CAP_PYTHON_DEV_CHUNK_BYTES) take = CAP_PYTHON_DEV_CHUNK_BYTES;
    for (size_t index = 0; index < take; index++) bytes[index] = s.out[(s.out_s + index) % CAP_PYTHON_DEV_OUT_RING];
    int head = snprintf(json, room, "{\"sid\":\"%s\",\"seq\":%" PRIu32 ",\"ev\":\"out\",\"b64\":\"", s.sid, seq);
    size_t chars = python_dev_base64_encode(bytes, take, json + head, room - (size_t) head - 2);
    memcpy(json + head + chars, "\"}", 3);
    s.out_s += take;
    s.sent[s.sent_count].seq = seq;
    s.sent[s.sent_count].end = s.out_s;
    s.sent_count++;
    return (size_t) head + chars + 2;
}

static void out_refused_locked(void)
{
    s.sent_count--;
    s.out_s = s.sent_count ? s.sent[s.sent_count - 1].end : s.out_a;
}

/* What pump() publishes, captured under the lock, and accounted after the publish only if no PYRUN came between. */
typedef struct { control_t *control; uint32_t version, generation, lost; bool out, gap; } publish_t;

static void published_locked(const publish_t *what, bool sent)
{
    if (what->generation != s.generation) return;   /* a new session began: nothing of this one to account */
    if (sent) {
        s.seq_next++;
        if (what->control && what->control->version == what->version) what->control->used = false;
        if (what->gap) s.unsent_lost -= what->lost;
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
    if (!s.host || !s.out) return;
    static char json[CAP_PYTHON_DEV_CHUNK_B64 + 128];
    if (!pump_try_lock()) return;
    for (;;) {
        python_dev_lock();
        publish_t what = { .control = next_control_locked(), .generation = s.generation };
        size_t length = 0;
        uint32_t seq = s.seq_next;
        if (s.unsent_lost && !s.link_down) {
            what.gap = true;
            what.lost = s.unsent_lost;
            what.control = NULL;
            length = (size_t) snprintf(json, sizeof json, "{\"sid\":\"%s\",\"seq\":%" PRIu32 ",\"ev\":\"gap\",\"lost_events\":%u}",
                                       s.sid, seq, s.unsent_lost);
        } else if (what.control && what.control->mark <= s.out_s) {
            what.version = what.control->version;
            length = (size_t) snprintf(json, sizeof json, "{\"sid\":\"%s\",\"seq\":%" PRIu32 ",\"ev\":\"%s\"%s}", s.sid, seq,
                                       what.control->ev, what.control->tail);
        } else if (out_due_locked(what.control)) {
            length = out_event_locked(json, sizeof json, what.control, seq);
            what.out = true;
            what.control = NULL;
        } else {
            python_dev_unlock();
            break;
        }
        python_dev_unlock();
        bool sent = s.host->publish(json, length);
        python_dev_lock();
        published_locked(&what, sent);
        python_dev_unlock();
        if (!sent) break;
    }
    pump_unlock();
}

/* ------------------------------------------------------------------------------------------- the VM half's calls -- */

static void wait_note(uint32_t began, uint32_t now) { s.waited_ms += now - began; }

dev_wait_t python_dev_write(const char *data, size_t length)
{
    uint32_t began = python_dev_now_ms(), blocked_since = began;
    bool said = false;
    while (length) {
        python_dev_lock();
        if (s.stop || s.ended) {
            python_dev_unlock();
            wait_note(began, python_dev_now_ms());
            return DEV_STOP;
        }
        size_t room = CAP_PYTHON_DEV_OUT_RING - (size_t) (s.out_w - s.out_a);
        size_t take = room < length ? room : length;
        for (size_t index = 0; index < take; index++) s.out[(s.out_w + index) % CAP_PYTHON_DEV_OUT_RING] = (uint8_t) data[index];
        s.out_w += take;
        bool due = s.out_w - s.out_s >= CAP_PYTHON_DEV_CHUNK_BYTES || take < length;
        uint32_t last_ack = s.last_ack_ms;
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
        uint32_t quiet_since = (int32_t) (last_ack - blocked_since) > 0 ? last_ack : blocked_since;
        if (now - quiet_since >= PYTHON_DEV_STALL_END_MS) {
            char detail[96];
            snprintf(detail, sizeof detail, "no PYACK for %u s while print() waited on a full %u-byte ring",
                     (unsigned) (PYTHON_DEV_STALL_END_MS / 1000u), CAP_PYTHON_DEV_OUT_RING);
            wait_note(began, now);
            python_dev_end(DEV_STALLED, detail);
            return DEV_STALLED;
        }
        python_dev_sleep_ms(2);
    }
    wait_note(began, python_dev_now_ms());
    return DEV_OK;
}

/* Says how far stdin is read when the sender's window opened by a chunk, or stdin ran dry. */
static void stdin_ack_locked(bool force)
{
    if (s.in_used > s.in_said && (force || s.in_used - s.in_said >= CAP_PYTHON_DEV_CHUNK_BYTES || s.in_used == s.in_got)) {
        s.in_said = s.in_used;
        control_locked("ack", ",\"next\":%" PRIu64 ",\"what\":\"in\"", s.in_said);
    }
}

dev_wait_t python_dev_stdin_read(uint8_t *out, size_t room, size_t *got)
{
    uint32_t began = python_dev_now_ms();
    *got = 0;
    for (;;) {
        python_dev_lock();
        if (s.stop || s.ended) {
            python_dev_unlock();
            wait_note(began, python_dev_now_ms());
            return DEV_STOP;
        }
        size_t have = (size_t) (s.in_got - s.in_used);
        if (have || s.in_eof) {
            size_t take = have < room ? have : room;
            for (size_t index = 0; index < take; index++) out[index] = s.in[(s.in_used + index) % CAP_PYTHON_DEV_STDIN_RING];
            s.in_used += take;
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
        python_dev_sleep_ms(2);
    }
}

dev_wait_t python_dev_wait(bool (*ready)(void *context), void *context, uint32_t bound_ms)
{
    uint32_t began = python_dev_now_ms();
    if (bound_ms > PYTHON_DEV_CALL_MS) bound_ms = PYTHON_DEV_CALL_MS;
    for (;;) {
        python_dev_lock();
        bool stop = s.stop || s.ended;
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
        python_dev_sleep_ms(2);
    }
    wait_note(began, python_dev_now_ms());
    return DEV_OK;
}

void python_dev_end(dev_wait_t why, const char *detail)
{
    python_dev_lock();
    if (!s.ended) {
        s.ended = true;
        s.end_why = why;
        snprintf(s.end_detail, sizeof s.end_detail, "%s", detail ? detail : "");
    }
    python_dev_unlock();
}

/* CPU time is the run's wall time less what it spent waiting. Every 64th branch (the VM hook). */
void python_dev_poll(void)
{
    uint32_t now = python_dev_now_ms();
    python_dev_lock();
    bool stop = s.stop || s.ended;
    uint32_t cpu = now - s.run_start_ms - s.waited_ms;
    bool yield = now - s.yielded_ms >= 100;
    python_dev_unlock();
    if (!stop && cpu > PYTHON_DEV_CPU_BOUND) {
        char detail[64];
        snprintf(detail, sizeof detail, "the %u s CPU budget of one PYRUN ran out", PYTHON_DEV_CPU_BOUND / 1000u);
        python_dev_end(DEV_BUDGET, detail);
        stop = true;
    }
    if (stop) {
        python_dev_vm_abort();
        return;
    }
    if (yield) {
        size_t heap_free = python_dev_vm_heap_free();
        /* A busy script would starve the idle task on its core: one tick back, counted as a wait. */
        uint32_t began = python_dev_now_ms();
        python_dev_sleep_ms(1);
        python_dev_lock();
        s.yielded_ms = python_dev_now_ms();
        s.waited_ms += s.yielded_ms - began;
        s.heap_free = heap_free;
        python_dev_unlock();
    }
}

void python_dev_started(void)
{
    python_dev_lock();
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
    control_locked("error", ",\"phase\":\"%s\",\"detail\":\"%s\"", phase, safe);
    python_dev_unlock();
    pump();
}

typedef struct { const char *key, *literal, *verb; const double *value; } queued_t;

/* Takes `item` while the UI task has room for it (called holding the session's lock). */
static bool write_put(const queued_t *item)
{
    unsigned slot = 0;
    while (slot < s.write_count && strcmp(s.writes[slot].key, item->key)) slot++;
    if (slot >= PYTHON_DEV_WRITES_MAX) return false;
    snprintf(s.writes[slot].key, sizeof s.writes[slot].key, "%s", item->key);
    snprintf(s.writes[slot].literal, sizeof s.writes[slot].literal, "%s", item->literal);
    if (slot == s.write_count) s.write_count++;
    return true;
}

static bool emit_put(const queued_t *item)
{
    if (s.emit_count >= PYTHON_DEV_EMITS_MAX) return false;
    emit_t *emit = &s.emits[s.emit_count++];
    snprintf(emit->verb, sizeof emit->verb, "%s", item->verb);
    emit->valued = item->value != NULL;
    emit->value = item->value ? *item->value : 0.0;
    return true;
}

/* A blocking call's wait for room: NULL once `put` took the item, `full` after a stop or PYTHON_DEV_CALL_MS. */
static const char *queue_until(bool (*put)(const queued_t *), const queued_t *item, const char *full)
{
    uint32_t began = python_dev_now_ms();
    for (;;) {
        python_dev_lock();
        bool taken = put(item), stop = s.stop || s.ended;
        python_dev_unlock();
        if (taken || stop || python_dev_now_ms() - began >= PYTHON_DEV_CALL_MS) {
            wait_note(began, python_dev_now_ms());
            return taken ? NULL : full;
        }
        python_dev_sleep_ms(5);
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
    bool done = s.get_done;
    python_dev_unlock();
    return done;
}

dev_wait_t python_dev_get(const char *key, cap_python_value_t *out, bool *found)
{
    python_dev_lock();
    snprintf(s.get_key, sizeof s.get_key, "%s", key);
    s.get_done = false;
    s.get_pending = true;
    python_dev_unlock();
    dev_wait_t waited = python_dev_wait(get_answered, NULL, PYTHON_DEV_CALL_MS);
    python_dev_lock();
    s.get_pending = false;
    *found = s.get_done && s.get_found;
    if (*found) *out = s.get_value;
    python_dev_unlock();
    return waited;
}

bool python_dev_take_verb(char *out, size_t room)
{
    python_dev_lock();
    bool have = s.verb_count > 0;
    if (have) {
        snprintf(out, room, "%s", s.verbs[0]);
        memmove(s.verbs[0], s.verbs[1], (size_t) (--s.verb_count) * sizeof s.verbs[0]);
    }
    python_dev_unlock();
    return have;
}

/* ------------------------------------------------------------------------------------------- tasks -- */

static void http_task(void *unused)
{
    (void) unused;
    for (;;) {
        sleep_until_woken(s_http_wake);
        python_dev_lock();
        void (*body)(void *) = s.http_body;
        void *context = s.http_context;
        python_dev_unlock();
        if (body) body(context);
        python_dev_lock();
        s.http_body = NULL;
        s.http_busy = false;
        python_dev_unlock();
    }
}

bool python_dev_spawn(void (*body)(void *context), void *context)
{
    python_dev_lock();
    bool free_task = !s.http_busy;
    if (free_task) {
        s.http_busy = true;
        s.http_body = body;
        s.http_context = context;
    }
    python_dev_unlock();
    if (free_task) wake(s_http_wake);
    return free_task;
}

static const cap_python_dev_renderer_t *s_renderer;

void cap_python_dev_renderer(const cap_python_dev_renderer_t *renderer) { s_renderer = renderer; }

static bool render_answered(void *unused)
{
    (void) unused;
    python_dev_lock();
    bool done = s.render_done;
    python_dev_unlock();
    return done;
}

dev_wait_t python_dev_render(const char *document, const char *state, bool *loaded, char *why, size_t room)
{
    python_dev_lock();
    s.render_document = document;
    s.render_state = state;
    s.render_why = why;
    s.render_room = room;
    s.render_done = s.render_loaded = false;
    s.render_pending = true;
    python_dev_unlock();
    dev_wait_t waited = python_dev_wait(render_answered, NULL, PYTHON_DEV_CALL_MS);
    for (bool taken = true; taken;) {   /* a load the UI task took is waited out: it reads the caller's text */
        python_dev_lock();
        s.render_pending = false;
        taken = s.render_taken;
        python_dev_unlock();
        if (taken) python_dev_sleep_ms(2);
    }
    python_dev_lock();
    *loaded = s.render_done && s.render_loaded;
    python_dev_unlock();
    return waited;
}

static bool document_answered(void *unused)
{
    (void) unused;
    python_dev_lock();
    bool done = s.document_done;
    python_dev_unlock();
    return done;
}

dev_wait_t python_dev_document(char *out, size_t room, long *length)
{
    python_dev_lock();
    s.document_out = out;
    s.document_room = room;
    s.document_done = false;
    s.document_pending = true;
    python_dev_unlock();
    dev_wait_t waited = python_dev_wait(document_answered, NULL, PYTHON_DEV_CALL_MS);
    for (bool taken = true; taken;) {
        python_dev_lock();
        s.document_pending = false;
        taken = s.document_taken;
        python_dev_unlock();
        if (taken) python_dev_sleep_ms(2);
    }
    python_dev_lock();
    *length = s.document_done ? s.document_length : 0;
    python_dev_unlock();
    return waited;
}

static const char *const RESULTS[] = {"ok", "stopped", "budget", "stalled", "error"};

static void worker_task(void *unused)
{
    (void) unused;
    for (;;) {
        sleep_until_woken(s_wake);
        python_dev_lock();
        bool go = s.go;
        s.go = false;
        python_dev_unlock();
        if (!go) continue;
        void *heap = python_dev_alloc(PYTHON_DEV_HEAP_BYTES);
        if (!heap) {
            python_dev_error("run", "no PSRAM for the session's heap");
            python_dev_end(DEV_STOP, "no heap");
        } else {
            /* The interpreter is one per image: the document's script gives it up while the session runs. */
            python_dev_lock();
            s.claim = true;
            python_dev_unlock();
            for (bool busy = true; busy;) {
                python_dev_lock();
                busy = s.doc_busy;
                python_dev_unlock();
                if (busy) python_dev_sleep_ms(1);
            }
            python_dev_lock();
            s_owns = true;
            s.run_start_ms = s.yielded_ms = python_dev_now_ms();
            s.waited_ms = 0;
            s.heap_free = PYTHON_DEV_HEAP_BYTES;
            python_dev_unlock();
            if (s.granted) cap_i2c_python_grant(&s.grant);
            else cap_i2c_python_grant(NULL);
#if CAP_PYTHON_BLE
            cap_ble_python_grant(s.ble_grant[0] ? s.ble_grant : NULL);
#endif
            python_dev_vm_run(heap, PYTHON_DEV_HEAP_BYTES, (const char *) s.source, s.source_bytes);
            python_dev_http_cancel_all();
            size_t closed = cap_i2c_python_release();
            cap_i2c_python_grant(NULL);
            if (closed) DEV_SAY("closed %u I2C handle(s) the script left open", (unsigned) closed);
#if CAP_PYTHON_BLE
            size_t ended = cap_ble_python_release();
            cap_ble_python_grant(NULL);
            if (ended) DEV_SAY("ended the BLE scan or connection the script left open");
#endif
            python_dev_lock();
            s_owns = false;
            s.claim = false;
            python_dev_unlock();
            python_dev_free(heap);
        }
        python_dev_lock();
        const char *result = s.ended ? RESULTS[s.end_why] : "ok";
        char detail[100];   /* the tail's other fields take at most 51 of CONTROL_TAIL's 160: cpu_ms is never cut */
        json_text(detail, sizeof detail, s.end_detail);
        uint32_t cpu = python_dev_now_ms() - s.run_start_ms - s.waited_ms;
        control_locked("done", ",\"result\":\"%s\",\"detail\":\"%s\",\"cpu_ms\":%" PRIu32, result, detail, cpu);
        s.phase = PHASE_ENDED;
        s.ended = true;
        s.worker_busy = false;
        python_dev_unlock();
        pump();
    }
}

/* ------------------------------------------------------------------------------------------- the seams -- */

bool python_dev_owns_vm(void) { return s_owns; }

bool python_dev_doc_enter(void)
{
    python_dev_lock();
    bool free_vm = !s.claim;
    if (free_vm) s.doc_busy = true;
    python_dev_unlock();
    return free_vm;
}

void python_dev_doc_leave(void)
{
    python_dev_lock();
    s.doc_busy = false;
    python_dev_unlock();
}

bool python_dev_forward_verb(const char *verb)
{
    python_dev_lock();
    bool queued = s_owns && s.verb_count < PYTHON_DEV_VERBS_MAX;
    if (queued) snprintf(s.verbs[s.verb_count++], CAP_PYTHON_VERB_BYTES, "%s", verb);
    python_dev_unlock();
    return queued;
}

/* The session asked to end for `why`: before PYGO it ends here; a running one ends at its next hook or wait. */
static void stop_locked(const char *why)
{
    s.stop = true;
    if (s.phase == PHASE_UPLOAD) {
        control_locked("done", ",\"result\":\"stopped\",\"detail\":\"%s before PYGO\"", why);
        s.phase = PHASE_ENDED;
    } else if (s.phase == PHASE_RUNNING && !s.ended) {
        s.ended = true;
        s.end_why = DEV_STOP;
        snprintf(s.end_detail, sizeof s.end_detail, "%s", why);
    }
}

/* ------------------------------------------------------------------------------------------- the surface -- */

bool cap_python_dev_up(const cap_python_dev_host_t *host)
{
    if (s.up) {
        s.host = host;
        return true;
    }
    lock_make();
    s.host = host;
    s.workers = task_make(worker_task, "devpy", PYTHON_DEV_WORKER_STACK) && task_make(http_task, "devpy-http", DEV_HTTP_STACK);
    if (!s.workers) DEV_SAY("no PSRAM for the session's %u-byte worker stack: PY* lines are refused", PYTHON_DEV_WORKER_STACK);
    s.up = true;
    return s.workers;
}

bool cap_python_dev_arm(unsigned minutes)
{
    if (minutes > CAP_PYTHON_DEV_ARM_MAX_MIN || !s.up) return false;
    python_dev_lock();
    s.armed = minutes > 0;
    s.armed_until = python_dev_now_ms() + minutes * 60000u;
    if (!s.armed) stop_locked("devpy=0 disarmed it");
    python_dev_unlock();
    if (minutes) DEV_SAY("armed for %u min", minutes);
    else DEV_SAY("disarmed");
    return true;
}

bool cap_python_dev_armed(void)
{
    if (!s.up) return false;
    python_dev_lock();
    bool armed = s.armed;
    python_dev_unlock();
    return armed;
}

void cap_python_dev_link(bool up)
{
    if (!s.up) return;
    python_dev_lock();
    if (!up && !s.link_down && s.phase != PHASE_IDLE) {
        /* QoS 1 events between the last PYACK and the drop may never have reached the broker. */
        s.unsent_lost += s.seq_next - 1u - s.seq_acked;
    }
    s.link_down = !up;
    python_dev_unlock();
    if (up) pump();
}

static void expire_locked(void)
{
    if (!s.armed || (int32_t) (python_dev_now_ms() - s.armed_until) < 0) return;
    s.armed = false;
    if (s.phase == PHASE_RUNNING || s.phase == PHASE_UPLOAD) DEV_SAY("devpy expired: the session is stopped");
    stop_locked("devpy expired");
}

/* The renderer's own task: what a script set and emitted. */
static void apply_scripted(const cap_python_host_t *renderer, const write_t *writes, unsigned write_count,
                           const emit_t *emits, unsigned emit_count)
{
    if (!renderer) return;
    for (unsigned index = 0; index < write_count; index++) renderer->set(writes[index].key, writes[index].literal);
    if (write_count) renderer->redraw();
    for (unsigned index = 0; index < emit_count; index++)
        renderer->emit(emits[index].verb, emits[index].valued ? &emits[index].value : NULL);
}

static void tick_render(void)
{
    bool loaded = false;
    if (s_renderer) loaded = s_renderer->load(s.render_document, s.render_state, s.render_why, s.render_room);
    else snprintf(s.render_why, s.render_room, "this image's renderer lends the session no lumilang.render()");
    python_dev_lock();
    s.render_loaded = loaded;
    s.render_done = true;
    s.render_taken = false;
    python_dev_unlock();
}

static void tick_document(void)
{
    long length = s_renderer ? s_renderer->document(s.document_out, s.document_room) : 0;
    python_dev_lock();
    s.document_length = length;
    s.document_done = true;
    s.document_taken = false;
    python_dev_unlock();
}

static void tick_get(const cap_python_host_t *renderer, const char *key)
{
    cap_python_value_t value;
    memset(&value, 0, sizeof value);
    bool found = renderer && renderer->get(key, &value);
    python_dev_lock();
    s.get_value = value;
    s.get_found = found;
    s.get_done = true;
    python_dev_unlock();
}

void cap_python_dev_tick(void)
{
    if (!s.up) return;
    const cap_python_host_t *renderer = python_dev_doc_host();
    python_dev_lock();
    expire_locked();
    write_t writes[PYTHON_DEV_WRITES_MAX];
    emit_t emits[PYTHON_DEV_EMITS_MAX];
    unsigned write_count = s.write_count, emit_count = s.emit_count;
    memcpy(writes, s.writes, write_count * sizeof writes[0]);
    memcpy(emits, s.emits, emit_count * sizeof emits[0]);
    s.write_count = s.emit_count = 0;
    bool get = s.get_pending && !s.get_done;
    char key[CAP_PYTHON_KEY_BYTES];
    memcpy(key, s.get_key, sizeof key);
    python_dev_unlock();
    apply_scripted(renderer, writes, write_count, emits, emit_count);
    /* lumilang.render()/document(): taken under the lock, run without it (a load stops and starts a document's script,
     * which asks this lock), and the worker waits for a taken one however long its own bound says. */
    python_dev_lock();
    bool render = s.render_pending, document = s.document_pending;
    s.render_pending = s.document_pending = false;
    s.render_taken = render;
    s.document_taken = document;
    python_dev_unlock();
    if (render) tick_render();
    if (document) tick_document();
    if (get) tick_get(renderer, key);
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
    bool ours = s.phase != PHASE_IDLE && !strcmp(sid, s.sid);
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
             s.armed ? "true" : "false", s.phase == PHASE_RUNNING ? "true" : "false",
             (unsigned) (s.phase == PHASE_RUNNING ? s.heap_free : PYTHON_DEV_HEAP_BYTES),
             (unsigned) (CAP_PYTHON_DEV_OUT_RING - (s.out_w - s.out_a)),
             (unsigned) (CAP_PYTHON_DEV_STDIN_RING - (s.in_got - s.in_used)));
    bool session = s.phase != PHASE_IDLE;
    if (session) control_locked("state", "%s", tail);
    python_dev_unlock();
    if (session) pump();
    else say_outside("", "state", tail);
}

/* Stops what runs and waits (bounded) for the worker; false when it did not let go. */
static bool stop_previous(void)
{
    python_dev_lock();
    if (s.worker_busy) stop_locked("a new PYRUN");
    python_dev_unlock();
    for (int waited = 0; waited < 2000; waited += 2) {
        python_dev_lock();
        bool busy = s.worker_busy;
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

/* PYRUN's optional grants, split in place from `extras`: i2c= into `grant`, ble= as `*ble`; false for anything else. */
static bool grants_of(char *extras, cap_i2c_grant_t *grant, bool *granted, const char **ble)
{
    char *rest = NULL;
    for (char *word = strtok_r(extras, " ", &rest); word; word = strtok_r(NULL, " ", &rest)) {
        if (!strncmp(word, "i2c=", 4) && !*granted && grant_of(word + 4, grant)) *granted = true;
        else if (!strncmp(word, "ble=", 4) && !*ble && ble_grant_of(word + 4)) *ble = word + 4;
        else return false;
    }
    return true;
}

/* What is wrong with PYRUN's size, sha256 and grants, as the `why` of its refusal; NULL when they hold. */
static const char *run_refusal(unsigned long bytes, const char *sha, char *extras, uint8_t digest[32],
                               cap_i2c_grant_t *grant, bool *granted, const char **ble)
{
    if (bytes > CAP_PYTHON_DEV_SOURCE_MAX) return ",\"why\":\"source over 131072 bytes\"";
    if (!CAP_PYTHON_BLE && strstr(extras, "ble=")) return ",\"why\":\"ble=: this image composes no cap_ble\"";
    if (!hex_digest(sha, digest) || bytes == 0 || !grants_of(extras, grant, granted, ble))
        return ",\"why\":\"PYRUN: a size 1..131072, a sha256 in hex, i2c=<bus>:<addr>,.. and ble=<target>/<uuid>,..\"";
    if (!s.workers) return ",\"why\":\"no worker task: no PSRAM for its stack\"";
    return NULL;
}

/* The source and the rings, taken at the first PYRUN and kept; false (none held) when PSRAM is short. */
static bool buffers_take(void)
{
    if (s.source) return true;
    s.source = python_dev_alloc(CAP_PYTHON_DEV_SOURCE_MAX);
    s.in = python_dev_alloc(CAP_PYTHON_DEV_STDIN_RING);
    s.out = python_dev_alloc(CAP_PYTHON_DEV_OUT_RING);
    s.sent = python_dev_alloc(OUT_EVENTS_MAX * sizeof *s.sent);
    if (s.source && s.in && s.out && s.sent) return true;
    python_dev_free(s.source), python_dev_free(s.in), python_dev_free(s.out), python_dev_free(s.sent);
    s.source = s.in = s.out = NULL;
    s.sent = NULL;
    return false;
}

static void session_begin_locked(const char *sid, unsigned long bytes, const uint8_t digest[32], const cap_i2c_grant_t *grant,
                                 bool granted, const char *ble)
{
    memset(s.control, 0, sizeof s.control);
    s.generation++;   /* a publish in flight is the session before's: pump() leaves its accounting */
    snprintf(s.sid, sizeof s.sid, "%.*s", (int) sizeof s.sid - 1, sid);   /* sid_ok() held it to 8; the precision says so to gcc */
    s.phase = PHASE_UPLOAD;
    s.source_bytes = (uint32_t) bytes;
    s.source_got = 0;
    memcpy(s.sha, digest, sizeof s.sha);
    s.grant = granted ? *grant : (cap_i2c_grant_t) {0};
    s.granted = granted;
#if CAP_PYTHON_BLE
    snprintf(s.ble_grant, sizeof s.ble_grant, "%s", ble ? ble : "");
#else
    (void) ble;
#endif
    s.in_got = s.in_used = s.in_said = 0;
    s.in_eof = false;
    s.out_w = s.out_s = s.out_a = 0;
    s.sent_count = 0;
    s.seq_next = 1;
    s.seq_acked = 0;
    s.unsent_lost = 0;
    s.last_ack_ms = python_dev_now_ms();
    s.stop = s.ended = false;
    s.end_detail[0] = '\0';
    s.write_count = s.emit_count = s.verb_count = 0;
    s.get_pending = false;
    control_locked("ack", ",\"next\":0,\"what\":\"src\"");
}

static void on_run(char *arguments, const char *unused)
{
    (void) unused;
    char session_id[16] = "", sha[80] = "";
    unsigned long bytes = 0;
    int used = 0;
    if (sscanf(arguments, "%15s %lu %79s%n", session_id, &bytes, sha, &used) < 3 || !sid_ok(session_id)) {
        refuse(session_id, "PYRUN <sid> <bytes> <sha256> [i2c=<bus>:<addr>,..] [ble=<target>/<uuid>,..]");
        return;
    }
    uint8_t digest[32];
    cap_i2c_grant_t grant;
    bool granted = false;
    const char *ble = NULL;   /* points into `arguments` until session_begin_locked() copies it */
    const char *why = run_refusal(bytes, sha, arguments + used, digest, &grant, &granted, &ble);
    if (!why && !stop_previous()) why = ",\"why\":\"the previous session is still stopping\"";
    if (!why && !buffers_take()) why = ",\"why\":\"no PSRAM for the session's buffers\"";
    if (why) {
        say_outside(session_id, "refused", why);
        return;
    }
    python_dev_lock();
    session_begin_locked(session_id, bytes, digest, &grant, granted, ble);
    python_dev_unlock();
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
    bool ours = !strcmp(sid, s.sid) && (s.phase == a || s.phase == b);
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
    if (offset <= s.source_got && offset + (uint64_t) length > s.source_got) {
        size_t skip = (size_t) (s.source_got - offset), take = (size_t) length - skip;
        if (s.source_got + take > s.source_bytes) {
            python_dev_unlock();
            python_dev_error("upload", "more source than PYRUN announced");
            return;
        }
        memcpy(s.source + s.source_got, bytes + skip, take);
        s.source_got += (uint32_t) take;
    }
    control_locked("ack", ",\"next\":%" PRIu32 ",\"what\":\"src\"", s.source_got);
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
    if (s.in_eof) {
        refused = "stdin after PYEOF";
    } else if (offset >= s.in_said + CAP_PYTHON_DEV_WINDOW * CAP_PYTHON_DEV_CHUNK_BYTES) {
        /* A chunk starting inside 4 chunks of the last ack is in the window: acks follow the script's reads, not
         * chunk edges, so a sender counting chunks from `next` may reach 450 bytes past next + 1800. The ring holds
         * that and more. */
        refused = "stdin past the window: 4 chunks beyond the last ack";
    } else if (offset <= s.in_got && offset + (uint64_t) length > s.in_got) {
        size_t skip = (size_t) (s.in_got - offset), take = (size_t) length - skip;
        for (size_t index = 0; index < take; index++) s.in[(s.in_got + index) % CAP_PYTHON_DEV_STDIN_RING] = bytes[skip + index];
        s.in_got += take;
    } else if (offset > s.in_got) {
        control_locked("ack", ",\"next\":%" PRIu64 ",\"what\":\"in\"", s.in_said);   /* resume from here */
    }
    python_dev_unlock();
    if (refused) python_dev_error("upload", refused);
    pump();
}

static void on_go(char *unused, const char *sid)
{
    (void) unused;
    python_dev_lock();
    bool ours = !strcmp(sid, s.sid) && s.phase == PHASE_UPLOAD;
    bool whole = ours && s.source_got == s.source_bytes;
    uint8_t digest[32] = {0};
    if (whole) {
        python_dev_sha256_t hash;
        python_dev_sha256_begin(&hash);
        python_dev_sha256_add(&hash, s.source, s.source_got);
        python_dev_sha256_end(&hash, digest);
    }
    bool matches = whole && !memcmp(digest, s.sha, sizeof digest);
    if (matches) {
        s.phase = PHASE_RUNNING;
        s.worker_busy = true;
        s.go = true;
    } else if (ours) {
        s.phase = PHASE_ENDED;
    }
    char detail[96];
    snprintf(detail, sizeof detail, whole ? "the source's sha256 is not PYRUN's" : "%u of %u source bytes arrived",
             (unsigned) s.source_got, (unsigned) s.source_bytes);
    python_dev_unlock();
    if (!ours) refuse(sid, "no session waiting for PYGO");
    else if (!matches) python_dev_error("upload", detail);
    else wake(s_wake);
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
    bool ours = !strcmp(sid, s.sid) && s.phase != PHASE_IDLE;
    /* Only an event already sent, and never backwards. */
    if (ours && seq < s.seq_next && seq > s.seq_acked) {
        s.seq_acked = (uint32_t) seq;
        s.last_ack_ms = python_dev_now_ms();
        unsigned freed = 0;
        while (freed < s.sent_count && s.sent[freed].seq <= seq) freed++;
        if (freed) {
            s.out_a = s.sent[freed - 1].end;
            memmove(s.sent, s.sent + freed, (s.sent_count - freed) * sizeof s.sent[0]);
            s.sent_count -= freed;
        }
    }
    python_dev_unlock();
    if (!ours) refuse(sid, "no such session");
    else pump();
}

/* PYARM <0..60>: the owner's arming from dn/ctrl, as devpy= is on the setup line (owner, 2026-10-22). */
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
    if (!strcmp(sid, s.sid) && (s.phase == PHASE_UPLOAD || s.phase == PHASE_RUNNING)) s.in_eof = true;
    python_dev_unlock();
}

static void on_stop(char *unused, const char *sid)
{
    (void) unused;
    python_dev_lock();
    if (!strcmp(sid, s.sid)) stop_locked("PYSTOP");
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
