/* @req PLG-21
 * A fake of the `control` capability. Exactly cap_control's exposes list.
 */
#include "cap_control.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "fakes.h"

#define MAX_H 8
#define MAX_N 64

static struct { char prefix[24]; cap_control_fn fn; } s_h[MAX_H];
static int  s_nh;
static char s_notes[MAX_N][192];
static int  s_nn;

void fake_control_reset(void)
{
    s_nh = 0;
    s_nn = 0;
}

/* --- the capability's own surface ------------------------------------- */

bool cap_control_register(const char *prefix, cap_control_fn fn)
{
    if (!prefix || !fn || s_nh >= MAX_H) return false;
    snprintf(s_h[s_nh].prefix, sizeof(s_h[s_nh].prefix), "%s", prefix);
    s_h[s_nh].fn = fn;
    s_nh++;
    return true;
}

bool cap_control_dispatch(const char *line)
{
    if (!line) return false;
    for (int i = 0; i < s_nh; i++) {
        size_t n = strlen(s_h[i].prefix);
        if (!strncmp(line, s_h[i].prefix, n)) {
            return s_h[i].fn(line);
        }
    }
    return false;
}

void cap_control_note(const char *fmt, ...)
{
    if (s_nn >= MAX_N) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s_notes[s_nn], sizeof(s_notes[0]), fmt, ap);
    va_end(ap);
    s_nn++;
}

/* --- what a test may ask it ------------------------------------------- */

int fake_control_note_count(void) { return s_nn; }

const char *fake_control_note_at(int i)
{
    return (i >= 0 && i < s_nn) ? s_notes[i] : NULL;
}

const char *fake_control_last_note(void)
{
    return s_nn ? s_notes[s_nn - 1] : NULL;
}

int fake_control_handler_count(void) { return s_nh; }

const char *fake_control_handler_at(int i)
{
    return (i >= 0 && i < s_nh) ? s_h[i].prefix : NULL;
}

bool fake_control_feed(const char *line) { return cap_control_dispatch(line); }
