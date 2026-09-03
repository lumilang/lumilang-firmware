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

/* What the device has left, from the core that knows. Weak for the same reason
 * as everything else here: an application that is not the panel composes this
 * capability for the registry alone and has no such numbers to give.
 *
 * A pass-through rather than an implementation, and that is the point. The
 * heap and the LVGL pool are the core's, and a plugin that
 * read them itself would need lvgl.h and esp_heap_caps.h and would be keeping
 * a second idea of what "free" means. @req DEV-12 */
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

    cookie_io_functions_t io = { .read = NULL, .write = sink_write,
                                 .seek = NULL, .close = NULL };
    FILE *f = fopencookie(s, "w", io);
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
     * other task too, so it is dropped rather than closed. */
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
