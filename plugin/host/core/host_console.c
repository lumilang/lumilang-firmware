/* @req PLG-21
 *
 * The panel's console strip, recorded instead of drawn.
 *
 * This is the leaf under cap_control. The real cap_control.c calls
 * net_console_log() - declared weak there so a set without a console still
 * links - and does everything else itself: the fixed table, the duplicate
 * refusal, the 64-byte line. So the harness compiles that file unchanged and
 * supplies only this, which means cap_control's behaviour under test is not a
 * model of the capability, it *is* the capability.
 *
 * The 64 bytes are the real thing's, not this file's: cap_control_note()
 * formats into `char line[64]` before it ever gets here. A note longer than
 * that arrives truncated, on the host exactly as on the panel, and a test
 * asserting on a long note fails in the same place in both.
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define MAX_NOTES 64
#define NOTE_MAX  128            /* wider than cap_control's own line[64], so
                                  * a truncation seen here is the capability's
                                  * and never this recorder's */

static char s_notes[MAX_NOTES][NOTE_MAX];
static int  s_n;

void net_console_log(const char *fmt, ...)
{
    if (s_n >= MAX_NOTES) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s_notes[s_n], NOTE_MAX, fmt, ap);
    va_end(ap);
    s_n++;
}

int fake_control_note_count(void) { return s_n; }

const char *fake_control_note_at(int i)
{
    return (i >= 0 && i < s_n) ? s_notes[i] : NULL;
}

const char *fake_control_last_note(void)
{
    return s_n ? s_notes[s_n - 1] : NULL;
}

void fake_control_forget_notes(void) { s_n = 0; }
