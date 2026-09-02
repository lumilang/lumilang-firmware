/*
 * A verb registry, and a pass-through to the panel's console.
 *
 * Small on purpose. The registry is a fixed table because the alternative is
 * a heap allocation on a path that runs once per plugin at boot, and a device
 * that can run out of memory registering its own verbs is a worse trade than
 * a limit somebody can read.
 */
/* @req PLG-13 */
#include "cap_control.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* Room for the verbs a real agent claims, with headroom for a second plugin
 * that wants a few. A fixed table because the alternative is a heap
 * allocation on a path that runs once per plugin at boot, and a device that
 * can run out of memory registering its own verbs is a worse trade than a
 * limit somebody can read. */
#define MAX_VERBS 24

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

void cap_control_note(const char *fmt, ...)
{
    char line[64];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    net_console_log("%s", line);
}
