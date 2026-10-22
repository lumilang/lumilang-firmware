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

/* The panel's fingerprint record and its screen proof; weak like ctrl_health(). @req HW-37 @req HW-39 */
__attribute__((weak)) const char *ctrl_fingerprint(void)
{
    return NULL;
}

const char *cap_control_fingerprint(void)
{
    return ctrl_fingerprint();
}

__attribute__((weak)) bool ctrl_proof(const char *json)
{
    (void) json;
    return false;
}

bool cap_control_proof(const char *json)
{
    return json && ctrl_proof(json);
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

/* A task's replies, on their way to two places at once.
 *
 * The buffer is a whole line because that is the unit the protocol is written
 * in and the unit the other end parses. printf hands this whatever it happens
 * to have - a fragment, several lines, a line and a half - so reassembly
 * happens here and nowhere else. */
typedef struct {
    cap_control_reply_fn fn;
    void                *ctx;
    size_t               at;
    char                 line[CAP_CONTROL_LINE_MAX];
} sink_t;

/* The FILE*s installed by cap_control_replies_to(), so cap_control_sink() can
 * recognise one. Four, because a panel with more than a couple of transports
 * driving it at once is a composition somebody should have to argue for, and a
 * fixed table is the same trade the verb registry above makes. */
static FILE *s_sinks[4];
static int   s_n_sinks;

static ssize_t sink_write(void *cookie, const char *data, size_t n)
{
    sink_t *s = cookie;

    /* The console first, unconditionally and unbuffered, because it is the
     * one that must not depend on anything working. fd 1 is still the UART:
     * what was replaced is this task's FILE*, not the descriptor under it. */
    ssize_t ignored = write(1, data, n);
    (void) ignored;

    for (size_t i = 0; i < n; i++) {
        char c = data[i];
        if (c == '\n') {
            s->line[s->at] = '\0';
            if (s->at) {
                s->fn(s->line, s->ctx);
            }
            s->at = 0;
        } else if (c == '\r') {
            continue;
        } else if (s->at < sizeof(s->line) - 1) {
            s->line[s->at++] = c;
        }
        /* Over length: kept, not wrapped. Splitting an over-long line would
         * hand the far end two well-formed lines that are each a lie, which
         * is worse than one line that is visibly truncated. The channel
         * already refuses over-long lines in the other direction and says so;
         * this end has no way to say so without inventing a message type. */
    }
    return (ssize_t) n;
}

#if defined(__ANDROID__)
static int sink_write_bsd(void *cookie, const char *data, int n)
{
    return (int) sink_write(cookie, data, (size_t) n);
}
#endif

bool cap_control_replies_to(cap_control_reply_fn fn, void *ctx)
{
    if (!fn) {
        return false;
    }
    sink_t *s = calloc(1, sizeof(*s));
    if (!s) {
        return false;
    }
    s->fn = fn;
    s->ctx = ctx;

#if defined(__ANDROID__)
    /* bionic has no fopencookie() but has BSD funopen(); same sink. DEV-17 */
    FILE *f = funopen(s, NULL, sink_write_bsd, NULL, NULL);
#else
    cookie_io_functions_t io = { .read = NULL, .write = sink_write,
                                 .seek = NULL, .close = NULL };
    FILE *f = fopencookie(s, "w", io);
#endif
    if (!f) {
        free(s);
        return false;
    }
    /* Unbuffered, so a reply is on the wire when the verb printed it rather
     * than when something else happens to flush. The verbs all fflush anyway;
     * the ones that stream would otherwise sit in a buffer waiting for a
     * fourth kilobyte that arrives when the peer next says something. */
    setvbuf(f, NULL, _IONBF, 0);

    /* In newlib every task carries its own stdout pointer, copied from the
     * global one when the task was created. Assigning it here therefore
     * redirects this task and no other - which is the property this is built
     * on, not an accident of it. The FILE* being replaced belongs to every
     * other task too, so it is dropped rather than closed. On glibc and bionic
     * stdout is process-wide: every task's output tees, fine for one transport. */
    stdout = f;
    if (s_n_sinks < (int) (sizeof(s_sinks) / sizeof(s_sinks[0]))) {
        s_sinks[s_n_sinks++] = f;
    }
    return true;
}

/* This task's sink, for the one thing the tee cannot see on its own.
 *
 * A verb that defers its work to another task answers on *that* task, and
 * TREE and SCROLLTO both hand themselves to the LVGL task because nothing else
 * may touch a widget. The spike measured the consequence rather than reasoning
 * about it: over a broker every synchronous verb answered and TREE returned
 * nothing at all - the one verb the whole requirement is about. So the channel
 * asks for the sink of the task that fed the line, borrows it for the length
 * of the deferred work, and hands it back. Per-transport, so two drivers do
 * not see each other's replies; a global tee would have been simpler and would
 * have crossed exactly that traffic.
 *
 * Answered by comparing this task's stdout against the ones this file
 * installed, rather than by thread-local storage: newlib already gives every
 * task its own stdout pointer, which is the property cap_control_replies_to()
 * is built on, so asking a second mechanism which task this is would be a
 * second answer that can disagree with the first. @req LAB-13 */
FILE *cap_control_sink(void)
{
    for (int i = 0; i < s_n_sinks; i++) {
        if (s_sinks[i] == stdout) {
            return s_sinks[i];
        }
    }
    return NULL;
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
