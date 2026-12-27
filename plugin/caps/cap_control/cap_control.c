/*
 * A verb registry, and a pass-through to the panel's console.
 *
 * Small on purpose. The registry is a fixed table because the alternative is
 * a heap allocation on a path that runs once per plugin at boot, and a device
 * that can run out of memory registering its own verbs is a worse trade than
 * a limit somebody can read.
 */
/* @req PLG-13 */
/* fopencookie(), which is how a task's replies are teed without the code that
 * produces them being told. Set before stdio.h or the declaration is hidden. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "cap_control.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

#include "freertos/FreeRTOS.h"

/* Room for the verbs a real agent claims, with headroom for a second plugin
 * that wants a few. A fixed table because the alternative is a heap
 * allocation on a path that runs once per plugin at boot, and a device that
 * can run out of memory registering its own verbs is a worse trade than a
 * limit somebody can read. */
#define MAX_VERBS 24

/* One reply line, reassembled. The same figure the core's reader uses for a
 * command, and for the same reason: a base64 payload that does not fit is a
 * shorter payload, and this is the size at which a test stops looking. */
#ifndef CAP_CONTROL_LINE_MAX
#define CAP_CONTROL_LINE_MAX 6144
#endif

typedef struct {
    const char *prefix;
    size_t len;
    cap_control_fn fn;
} entry_t;

static entry_t s_verbs[MAX_VERBS];
static int s_count;

/* Provided by the core when it carries a console; weak so a set without one
 * still links, and so this capability does not drag the display in. */
__attribute__((weak)) void net_console_log(const char *fmt, ...) { (void) fmt; }

bool cap_control_register(const char *prefix, cap_control_fn fn)
{
    if (!prefix || !fn) {
        /* Said as what it is. This used to report a full registry for a
         * caller that passed a null prefix, which sends whoever reads it
         * looking for a plugin that registered twenty-four verbs. Found by
         * plugin/host/contract/cap_contract.c, which asks a capability every
         * question its header implies and reads the answers. */
        printf("@@ERR control register needs a prefix and a handler\n");
        return false;
    }
    if (s_count >= MAX_VERBS) {
        printf("@@ERR control registry full at %d verbs\n", MAX_VERBS);
        return false;
    }
    for (int i = 0; i < s_count; i++) {
        if (!strcmp(s_verbs[i].prefix, prefix)) {
            /* Reported, not resolved. Two plugins claiming one verb is a
             * composition someone chose; picking a winner here would make the
             * behaviour depend on link order. */
            printf("@@ERR control verb %s claimed twice\n", prefix);
            return false;
        }
    }
    s_verbs[s_count].prefix = prefix;
    s_verbs[s_count].len = strlen(prefix);
    s_verbs[s_count].fn = fn;
    s_count++;
    return true;
}

bool cap_control_dispatch(const char *line)
{
    for (int i = 0; i < s_count; i++) {
        const entry_t *e = &s_verbs[i];
        if (!strncmp(line, e->prefix, e->len)
            && (line[e->len] == '\0' || line[e->len] == ' ')) {
            return e->fn(line);
        }
    }
    return false;
}

/* -------------------------------------------------- feeding, and the tee */

/* Provided by the core when it carries the control channel. Weak for the same
 * reason net_console_log is: a capability must not drag in the thing it
 * cooperates with, and an image whose core has no channel should link and do
 * nothing rather than fail to build.
 *
 * When the spike wrote this the weak default was what a board actually got:
 * the channel was compiled under PANEL_SIM only, so on hardware a transport
 * plugin had nothing to feed and every command came back with the refusal
 * below. That is fixed - panel/main/ctrl_channel.c defines this on every
 * backend now (@req LAB-13) - and the weak default stays for the case it was
 * always meant for: an application that is not the panel, composing this
 * capability for the registry and the console strip alone. A refusal, never
 * silence, is LAB-13's fourth acceptance line. */
__attribute__((weak)) void sim_control_feed(const char *line)
{
    (void) line;
    printf("@@ERR this image has no control channel to feed\n");
    fflush(stdout);
}

void cap_control_feed(const char *line)
{
    sim_control_feed(line);
}

/* The core's facts; weak so an image without the panel links and says nothing. @req DEV-12 @req DEV-18 */
__attribute__((weak)) bool ctrl_health(char *out, size_t n)
{
    (void) out;
    (void) n;
    return false;
}

bool cap_control_health(char *out, size_t n)
{
    return out && n && ctrl_health(out, n);
}

/* Weak like ctrl_health(); a core without its own published line gives the same one. @req DEV-56 */
__attribute__((weak)) bool ctrl_health_published(char *out, size_t size)   // namecheck: ok the core's function this default stands in for
{
    return ctrl_health(out, size);
}

bool cap_control_health_published(char *out, size_t size)
{
    return out && size && ctrl_health_published(out, size);
}

/* The display's presence changes, for a transport to say at once; weak like ctrl_health(). @req DEV-18 */
__attribute__((weak)) void presence_watcher_set(void (*watcher)(void))
{
    (void) watcher;
}

void cap_control_watch_present(void (*watcher)(void))
{
    presence_watcher_set(watcher);
}

/* The panel's touch figures; weak for the same reason as ctrl_health(). @req UI-90 */
__attribute__((weak)) bool ctrl_input(char *out, size_t n)
{
    (void) out;
    (void) n;
    return false;
}

bool cap_control_input(char *out, size_t n)
{
    return out && n && ctrl_input(out, n);
}

/* The board's temperature and humidity; weak like ctrl_input(). @req DEV-32 */
__attribute__((weak)) bool ctrl_env(char *out, size_t n)
{
    (void) out;
    (void) n;
    return false;
}

bool cap_control_env(char *out, size_t n)
{
    return out && n && ctrl_env(out, n);
}

/* The backlight level; weak like ctrl_env(), and -1 is a board that cannot dim. @req DEV-47 */
__attribute__((weak)) int ctrl_backlight(void)   // namecheck: ok the ctrl_ seam names every core answer a capability asks for (ctrl_env, ctrl_input)
{
    return -1;
}

__attribute__((weak)) bool ctrl_backlight_set(int level)   // namecheck: ok the ctrl_ seam names every core answer a capability asks for (ctrl_env, ctrl_input)
{
    (void) level;
    return false;
}

int cap_control_backlight(void)
{
    return ctrl_backlight();
}

bool cap_control_backlight_set(int level)
{
    return ctrl_backlight_set(level);
}

__attribute__((weak)) bool ctrl_confirm_image(char *reply, size_t size)   // namecheck: ok the ctrl_ seam names every core answer a capability asks for (ctrl_env, ctrl_input)
{
    (void) reply;
    (void) size;
    return false;
}

bool cap_control_confirm(char *reply, size_t size)
{
    return ctrl_confirm_image(reply, size);
}

__attribute__((weak)) const char *ctrl_update_offer(const char *url, void (*progress)(int percent, const char *state))   // namecheck: ok the ctrl_ seam names every core answer a capability asks for
{
    (void) url;
    (void) progress;
    return "this image takes no update from its server";
}

const char *cap_control_update(const char *url, void (*progress)(int percent, const char *state))
{
    return ctrl_update_offer(url, progress);
}

/* The board's relays and RGB LED; weak like ctrl_env(). @req DEV-42 */
__attribute__((weak)) bool control_outputs_document(char *out, size_t size)
{
    (void) out;
    (void) size;
    return false;
}

__attribute__((weak)) void outputs_watcher_set(void (*watcher)(void))
{
    (void) watcher;
}

__attribute__((weak)) bool control_output_command(const char *name, const char *json, bool retained)
{
    (void) name;
    (void) json;
    (void) retained;
    return false;
}

bool cap_control_outputs(char *out, size_t size)
{
    return out && size && control_outputs_document(out, size);
}

void cap_control_watch_outputs(void (*watcher)(void))
{
    outputs_watcher_set(watcher);
}

bool cap_control_output_command(const char *name, const char *json, bool retained)
{
    return name && json && control_output_command(name, json, retained);
}

__attribute__((weak)) bool ctrl_display(char *out, size_t n)
{
    (void) out;
    (void) n;
    return false;
}

bool cap_control_display(char *out, size_t n)
{
    return out && n && ctrl_display(out, n);
}

__attribute__((weak)) bool ctrl_board(char *out, size_t n)
{
    (void) out;
    (void) n;
    return false;
}

bool cap_control_board(char *out, size_t n)
{
    return out && n && ctrl_board(out, n);
}

__attribute__((weak)) bool ctrl_device(char *out, size_t n)
{
    (void) out;
    (void) n;
    return false;
}

bool cap_control_device(char *out, size_t n)
{
    return out && n && ctrl_device(out, n);
}

__attribute__((weak)) const char *ctrl_caps(void)
{
    return NULL;
}

const char *cap_control_caps(void)
{
    return ctrl_caps();
}

/* The panel's fingerprint record; weak like ctrl_health(). @req HW-37 */
__attribute__((weak)) const char *ctrl_fingerprint(void)
{
    return NULL;
}

const char *cap_control_fingerprint(void)
{
    return ctrl_fingerprint();
}

/* The core's sleep, when it has one. Weak like the rest: an image that never sleeps answers as below. @req PWR-2 */
__attribute__((weak)) void core_link_event(int event)
{
    (void) event;
}

void cap_control_link_event(cap_control_link_event_t event)
{
    core_link_event((int) event);
}

__attribute__((weak)) int core_sleep_kind(void)
{
    return CAP_CONTROL_SLEEP_NONE;
}

cap_control_sleep_t cap_control_sleep_kind(void)
{
    return (cap_control_sleep_t) core_sleep_kind();
}

__attribute__((weak)) bool core_power_config(const char *json, size_t length)
{
    (void) json;
    (void) length;
    return false;
}

bool cap_control_power_config(const char *json, size_t length)
{
    return json && core_power_config(json, length);
}

__attribute__((weak)) bool core_rev_known(uint64_t *document, uint64_t *state)
{
    (void) document;
    (void) state;
    return false;
}

__attribute__((weak)) void core_rev_note(uint32_t revision, uint64_t document, uint64_t state)
{
    (void) revision;
    (void) document;
    (void) state;
}

__attribute__((weak)) void core_rev_skip(void) {}

bool cap_control_rev_known(uint64_t *document, uint64_t *state)
{
    return document && state && core_rev_known(document, state);
}

void cap_control_rev_note(uint32_t revision, uint64_t document, uint64_t state)
{
    core_rev_note(revision, document, state);
}

void cap_control_rev_skip(void)
{
    core_rev_skip();
}

static cap_control_goodbye_function s_goodbye;

void cap_control_goodbye_set(cap_control_goodbye_function function)
{
    s_goodbye = function;
}

bool cap_control_goodbye(const char *power_json, size_t length)
{
    if (!s_goodbye || !power_json) return false;
    s_goodbye(power_json, length);
    return true;
}

static cap_control_power_reporter s_power_report;   /* @req PWR-8 */

void cap_control_power_report_set(cap_control_power_reporter function)
{
    s_power_report = function;
}

bool cap_control_power_report(const char *power_json, size_t length)
{
    return s_power_report && power_json && s_power_report(power_json, length);
}

/* Replies, to the console and to the transport. @req LAB-13
 *
 * picolibc has one stdout for all tasks, so stdout becomes a router: all to
 * the console, a line to a sink only from a task bound to or borrowing it.
 * fn runs inside a printf only on the bound task, between replies_to() and
 * replies_release(), where it holds every lock fn takes. A borrower's lines
 * queue, handed over outside any stdio lock: else it waits on esp-mqtt's API
 * lock holding stdout's, and esp-mqtt's task the reverse (display-fleet#3330). */
typedef struct binding {
    struct sink    *sink;
    bool            borrowed;   /* its lines queue; give_back() pops only these */
    struct binding *previous;   /* what replies_give_back() restores */
    size_t          at, room;
    char           *line;       /* grows to CAP_CONTROL_LINE_MAX */
} binding_t;

typedef struct queued {
    struct queued *next;
    char           text[];
} queued_t;

typedef struct sink {
#if defined(__PICOLIBC__)
    FILE                 stream;   /* first: sink_put() is handed this and finds the sink */
#endif
    cap_control_reply_fn fn;
    void                *ctx;
    FILE                *file;     /* cap_control_sink()'s answer; written to directly, its lines queue too */
    binding_t            bound, direct;
    queued_t            *head, *tail;
    size_t               queued_bytes;
    unsigned             dropped;
    bool                 flushing;
    bool                 held;      /* cap_control_replies_hold(): every line queues, a flush hands over none */
} sink_t;

/* Lines other tasks printed wait here for a transport that has fallen behind:
 * room for a TREE of a dense screen and http-relay's whole window. */
#define CAP_CONTROL_QUEUE_MAX (64 * 1024)

/* Four, because a panel with more than a couple of transports driving it at
 * once is a composition somebody should have to argue for, and a fixed table
 * is the same trade the verb registry above makes. */
static sink_t      *s_sinks[4];
static int          s_sink_count;
static FILE        *s_router;
static portMUX_TYPE s_queue_lock = portMUX_INITIALIZER_UNLOCKED;
static __thread binding_t *s_task_binding;

static void queue_line(sink_t *target, const char *text, size_t length)
{
    queued_t *line = malloc(sizeof(*line) + length + 1);
    if (line) {
        memcpy(line->text, text, length);
        line->text[length] = '\0';
        line->next = NULL;
    }
    portENTER_CRITICAL(&s_queue_lock);
    if (line && target->queued_bytes + length <= CAP_CONTROL_QUEUE_MAX) {
        if (target->tail) {
            target->tail->next = line;
        } else {
            target->head = line;
        }
        target->tail = line;
        target->queued_bytes += length;
        line = NULL;
    } else {
        target->dropped++;
    }
    portEXIT_CRITICAL(&s_queue_lock);
    free(line);
}

static bool held(sink_t *target)
{
    portENTER_CRITICAL(&s_queue_lock);
    bool holding = target->held;
    portEXIT_CRITICAL(&s_queue_lock);
    return holding;
}

static void end_line(binding_t *binding)
{
    if (binding->at) {
        binding->line[binding->at] = '\0';
        if (binding->borrowed || held(binding->sink)) {
            queue_line(binding->sink, binding->line, binding->at);
        } else {
            binding->sink->fn(binding->line, binding->sink->ctx);
        }
    }
    binding->at = 0;
}

static void route(binding_t *binding, const char *data, size_t length)
{
    for (size_t offset = 0; offset < length; offset++) {
        char character = data[offset];
        if (character == '\n') {
            end_line(binding);
        } else if (character == '\r') {
            continue;
        } else if (binding->at + 1 < binding->room) {
            binding->line[binding->at++] = character;
        } else if (binding->room < CAP_CONTROL_LINE_MAX) {
            size_t room = binding->room ? binding->room * 2 : 128;
            room = room < CAP_CONTROL_LINE_MAX ? room : CAP_CONTROL_LINE_MAX;
            char *line = realloc(binding->line, room);
            if (line) {
                binding->line = line;
                binding->room = room;
                binding->line[binding->at++] = character;
            }
        }
        /* Over length: kept, not wrapped. Splitting an over-long line would
         * hand the far end two well-formed lines that are each a lie, which
         * is worse than one line that is visibly truncated. */
    }
}

/* The console first, unconditionally, because it is the one that must not
 * depend on anything working; fd 1 is still the UART under the FILE*s. */
static ssize_t router_write(void *cookie, const char *data, size_t length)
{
    (void) cookie;
    ssize_t ignored = write(1, data, length);
    (void) ignored;
    if (s_task_binding) {
        route(s_task_binding, data, length);
    }
    return (ssize_t) length;
}

static ssize_t sink_write(void *cookie, const char *data, size_t length)
{
    sink_t *target = cookie;
    ssize_t ignored = write(1, data, length);
    (void) ignored;
    route(&target->direct, data, length);
    return (ssize_t) length;
}

#if defined(__ANDROID__)
static int router_write_android(void *cookie, const char *data, int length)
{
    return (int) router_write(cookie, data, (size_t) length);
}

static int sink_write_android(void *cookie, const char *data, int length)
{
    return (int) sink_write(cookie, data, (size_t) length);
}
#endif

#if defined(__PICOLIBC__)
/* A put() stream, not funopen(): picolibc buffered a funopen() stream setvbuf() asked to leave unbuffered, so one
 * task's half line was flushed by the next task to print, into that task's sink. A put() is the printing task's. */
static int router_put(char character, FILE *file)
{
    router_write(file, &character, 1);
    return 0;
}

static int sink_put(char character, FILE *file)
{
    sink_write(file, &character, 1);
    return 0;
}

static FILE s_router_stream = FDEV_SETUP_STREAM(router_put, NULL, NULL, _FDEV_SETUP_WRITE);
#endif

/* Unbuffered, so a write is attributed to the task that made it and a reply is
 * on the wire when the verb printed it rather than when something else flushes. */
static FILE *open_writer(void *cookie, bool router)
{
#if defined(__PICOLIBC__)
    FILE *file = &s_router_stream;
    if (!router) {
        sink_t *target = cookie;
        target->stream = (FILE) FDEV_SETUP_STREAM(sink_put, NULL, NULL, _FDEV_SETUP_WRITE);
        file = &target->stream;
    }
    flockfile(file);   /* picolibc makes a FILE's lock on first use, unguarded: make it before another task can */
    funlockfile(file);
    return file;
#else
#if defined(__ANDROID__)
    /* bionic has no fopencookie() but has BSD funopen(); same writer. DEV-17 */
    FILE *file = funopen(cookie, NULL, router ? router_write_android : sink_write_android, NULL, NULL);
#else
    cookie_io_functions_t io = { .read = NULL, .write = router ? router_write : sink_write,
                                 .seek = NULL, .close = NULL };
    FILE *file = fopencookie(cookie, "w", io);
#endif
    if (file) {
        setvbuf(file, NULL, _IONBF, 0);
    }
    return file;
#endif
}

static sink_t *sink_of(FILE *file)
{
    for (int sink_index = 0; file && sink_index < s_sink_count; sink_index++) {
        if (s_sinks[sink_index]->file == file) {
            return s_sinks[sink_index];
        }
    }
    return NULL;
}

bool cap_control_replies_to(cap_control_reply_fn fn, void *ctx)
{
    if (!fn) {
        return false;
    }
    if (!s_router) {
        fflush(stdout);
        s_router = open_writer(NULL, true);
        if (!s_router) {
            return false;
        }
        /* The console's FILE* is dropped, not closed: fd 1 under it is the UART every write still reaches. */
        stdout = s_router;
    }
    /* A transport that restarts binds again with the same fn: the same sink, not a fifth. */
    sink_t *target = NULL;
    for (int sink_index = 0; sink_index < s_sink_count; sink_index++) {
        if (s_sinks[sink_index]->fn == fn && s_sinks[sink_index]->ctx == ctx) {
            target = s_sinks[sink_index];
        }
    }
    if (!target) {
        if (s_sink_count == (int) (sizeof(s_sinks) / sizeof(s_sinks[0])) || !(target = calloc(1, sizeof(*target)))) {
            return false;
        }
        target->fn = fn;
        target->ctx = ctx;
        target->bound.sink = target->direct.sink = target;
        target->direct.borrowed = true;
        target->file = open_writer(target, false);
        if (!target->file) {
            free(target);
            return false;
        }
        s_sinks[s_sink_count++] = target;
    }
    s_task_binding = &target->bound;
    return true;
}

void cap_control_replies_release(void)
{
    if (s_task_binding && !s_task_binding->borrowed) {
        s_task_binding = NULL;
    }
}

FILE *cap_control_sink(void)
{
    return s_task_binding ? s_task_binding->sink->file : NULL;
}

bool cap_control_replies_borrow(FILE *sink)
{
    sink_t *target = sink_of(sink);
    binding_t *binding = target ? calloc(1, sizeof(*binding)) : NULL;
    if (!binding) {
        return false;
    }
    binding->sink = target;
    binding->borrowed = true;
    binding->previous = s_task_binding;
    s_task_binding = binding;
    return true;
}

void cap_control_replies_give_back(void)
{
    binding_t *binding = s_task_binding;
    if (!binding || !binding->borrowed) {
        return;
    }
    end_line(binding);   /* a last line with no newline is still what the task said */
    s_task_binding = binding->previous;
    FILE *sink = binding->sink->file;
    free(binding->line);
    free(binding);
    cap_control_replies_flush(sink);
}

void cap_control_replies_flush(FILE *sink)
{
    sink_t *target = sink_of(sink);
    if (!target) {
        return;
    }
    portENTER_CRITICAL(&s_queue_lock);
    bool busy = target->flushing;   /* one drainer at a time keeps the lines in order */
    target->flushing = true;
    portEXIT_CRITICAL(&s_queue_lock);
    if (busy) {
        return;
    }
    for (;;) {
        portENTER_CRITICAL(&s_queue_lock);
        if (target->held) {   /* checked with the flag cleared at once, so a release's own flush is never turned away */
            target->flushing = false;
            portEXIT_CRITICAL(&s_queue_lock);
            return;
        }
        queued_t *line = target->head;
        unsigned dropped = line ? 0 : target->dropped;   /* said after the lines that did fit */
        if (line) {
            target->head = line->next;
            target->tail = target->head ? target->tail : NULL;
            target->queued_bytes -= strlen(line->text);
        } else {
            target->dropped = 0;
            target->flushing = dropped != 0;
        }
        portEXIT_CRITICAL(&s_queue_lock);
        if (dropped) {
            char said[96];
            snprintf(said, sizeof(said), "@@ERR %u reply lines lost: over %u bytes waited for this transport",
                     dropped, (unsigned) CAP_CONTROL_QUEUE_MAX);
            target->fn(said, target->ctx);
            continue;
        }
        if (!line) {
            return;
        }
        target->fn(line->text, target->ctx);
        free(line);
    }
}

void cap_control_replies_hold(FILE *sink, bool hold)
{
    sink_t *target = sink_of(sink);
    if (target) {
        portENTER_CRITICAL(&s_queue_lock);
        target->held = hold;
        portEXIT_CRITICAL(&s_queue_lock);
    }
}

void cap_control_note(const char *fmt, ...)
{
    char line[64];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    net_console_log("%s", line);
}

/* Defined by the core's verb list (control_lapse.c); weak and false so an unclassed line is still noted. @req NET-3 */
__attribute__((weak))
bool cap_control_reads_only(const char *line)
{
    (void) line;
    return false;
}

/* Long enough for the longest thing a transport has to say and short enough
 * to read on the narrowest panel this project ships: "mqtt retrying (5/5):
 * ESP_ERR_INVALID_STATE" is 41 characters, and the composed device id in
 * "mqtt up as <id>" is bounded by what a broker will accept as a topic
 * component. Not the 64 above - that one is a console line and this one is a
 * settings row's value, which shares 320 pixels with its label. @req NET-3 */
#define CAP_CONTROL_LINK_MAX 48

/* Empty rather than a flag: this is the "nothing has been said" state, and
 * cap_control_link_get() answers NULL for it. */
static char s_link[CAP_CONTROL_LINK_MAX];

void cap_control_link_set(const char *fmt, ...)
{
    /* Formatted and reduced HERE, in a local, and only then published. The
     * writer is a transport's own task and the reader is the LVGL task
     * building the settings sheet, so the two genuinely race; formatting
     * straight into s_link left a window in which a `"` or a `\` had been
     * written and the loop below had not yet reached it, and ui_settings.c
     * splices this value into a LumiLang document with a bare "%s". A reader
     * landing in that window gets a document that does not parse, which is
     * the failure the paragraph below is about - reintroduced by the timing
     * of the very guard meant to prevent it. Publishing a finished string
     * means a racing reader can only ever see a mixture of two ALREADY
     * reduced values: still torn, never unparseable. Zero-filled so the copy
     * carries no stack bytes into .bss, and copied whole so the last byte
     * written is always the terminator. No lock: the property this needs is
     * that every byte a reader can see is safe, not that it sees one
     * generation, and a mutex in a cap that a plugin's task calls and the
     * host tier compiles unchanged is more machinery than a torn status
     * line justifies. */
    char next[CAP_CONTROL_LINK_MAX] = {0};
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(next, sizeof(next), fmt, ap);
    va_end(ap);

    /* Reduced to printable ASCII, minus the two bytes that end a JSON string.
     * The panel builds its settings sheet as a LumiLang document with snprintf
     * (panel/main/ui_settings.c), and this value crosses that boundary having
     * been formatted by whichever plugin a set composed - so it is the one
     * string on that sheet whose bytes this tree does not choose. A document
     * that does not parse is a settings sheet that does nothing when it is
     * pulled down (DEV-9), which is an expensive failure to trace back to a
     * quote in a device id. Bounded here, once, rather than escaped at each
     * reader: this is a status line and not a name, so a byte that cannot be
     * shown has nothing to preserve. In place: cap_control_json_safe() only
     * ever reads the byte it is about to write. */
    cap_control_json_safe(next, sizeof(next), next);

    memcpy(s_link, next, sizeof(next));
}

const char *cap_control_link_get(void)
{
    return s_link[0] ? s_link : NULL;
}

void cap_control_json_safe(char *out, size_t n, const char *in)
{
    size_t i = 0;
    for (; in && in[i] && i + 1 < n; i++) {
        char c = in[i];
        out[i] = (c < 0x20 || c > 0x7e || c == '"' || c == '\\') ? '.' : c;
    }
    out[i] = '\0';
}

/* One mutex for every caller of the pair below - see cap_control.h's own
 * comment for why one is enough. */
static portMUX_TYPE s_critical_mux = portMUX_INITIALIZER_UNLOCKED;

void cap_control_critical_enter(void)
{
    portENTER_CRITICAL(&s_critical_mux);
}

void cap_control_critical_exit(void)
{
    portEXIT_CRITICAL(&s_critical_mux);
}

/* Weak like ctrl_input(): a core that cannot tell says nobody pressed. @req SEC-29 */
__attribute__((weak)) bool ctrl_hand_press(uint32_t *age_ms)   // namecheck: ok the ctrl_ seam names every core answer a capability asks for (ctrl_env, ctrl_input)
{
    *age_ms = 0;
    return false;
}

bool cap_control_hand_press(uint32_t *age_ms)
{
    return ctrl_hand_press(age_ms);
}

/* A core that knows no guest takes no line of one. @req SEC-29 */
__attribute__((weak)) void ctrl_feed_guest(const char *line)   // namecheck: ok the ctrl_ seam names every core answer a capability asks for (ctrl_env, ctrl_input)
{
    (void) line;
    printf("@@ERR no_screen\n");
    fflush(stdout);
}

__attribute__((weak)) void ctrl_guest_screen(bool up)   // namecheck: ok the ctrl_ seam names every core answer a capability asks for (ctrl_env, ctrl_input)
{
    (void) up;
}

__attribute__((weak)) void ctrl_guest_end(unsigned started)   // namecheck: ok the ctrl_ seam names every core answer a capability asks for (ctrl_env, ctrl_input)
{
    (void) started;
}

void cap_control_feed_guest(const char *line)
{
    ctrl_feed_guest(line);
}

void cap_control_guest_screen(bool up)
{
    ctrl_guest_screen(up);
}

void cap_control_guest_end(unsigned started)
{
    ctrl_guest_end(started);
}
