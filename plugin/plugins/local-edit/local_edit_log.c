/* The panel's log and the presses of the design on trial, as a connected program reads them. The last lines stay in a ring that
 * exists only while local editing is on. A line is cut behind the first word that announces a secret, and what stands between
 * the marks of SEC-70 is left out: a program on the LAN is not the cable's. A reader is told of every byte it missed. @req PLG-198 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "cap_control.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "local_edit.h"

#define LOG_SMALL 2048u
#define LOG_LARGE 16384u   /* where the board has PSRAM */
#define LINE_ROOM 160u
#define PRESSES   8u       /* kept apart, so that no flood of lines pushes one out */

typedef struct { uint32_t number; char text[PRESS_ROOM]; } press_t;

static char *s_ring;            /* s_room bytes, and the presses in front of them */
static press_t *s_presses;
static size_t s_room;
static uint32_t s_written;      /* bytes since the ring was made, so a position stays true after it went round */
static uint32_t s_run;          /* which ring: a position in another one is no position in this */
static uint32_t s_pressed;      /* presses ever */
static vprintf_like_t s_before;

static const char HIDDEN[][8] = { "pass", "psk", "secret", "token", "ssid", "key", "pairing", "bearer", "auth" };

/* The length of the word of HIDDEN at `text`, 0 for none. */
static size_t secret_word(const char *text)
{
    for (size_t word = 0; word < sizeof HIDDEN / sizeof HIDDEN[0]; word++)
        if (!strncasecmp(text, HIDDEN[word], strlen(HIDDEN[word]))) return strlen(HIDDEN[word]);
    return 0;
}

void log_mask(char *text)
{
    static const char OPEN[] = "<Redact>", CLOSE[] = "</Redact>";
    char *to = text;
    while (*text) {
        bool marked = !strncmp(text, OPEN, sizeof OPEN - 1);
        size_t word = marked ? 0 : secret_word(text);
        if (!marked && !word) {
            *to++ = *text++;
            continue;
        }
        memmove(to, text, word);
        to += word;
        text += word;
        char *end = text + strcspn(text, "\n"), *close = marked ? strstr(text, CLOSE) : NULL;   /* a mark cut off hides the rest of its line */
        if (close && close < end) end = close + sizeof CLOSE - 1;
        for (int star = 0; star < 3 && text < end; star++, text++) *to++ = '*';
        text = end;
    }
    *to = '\0';
}

static int keep_line(const char *format, va_list arguments)
{
    char line[LINE_ROOM];
    va_list again;
    va_copy(again, arguments);
    int length = vsnprintf(line, sizeof line, format, again);
    va_end(again);
    if (s_ring) {
        log_mask(line);
        if (length >= (int) sizeof line) strcpy(line + strnlen(line, sizeof line - 5), "...\n");   /* says that it was longer */
        cap_control_critical_enter();
        for (const char *at = line; s_ring && *at; at++) s_ring[s_written++ % s_room] = *at;
        cap_control_critical_exit();
    }
    vprintf_like_t before = s_before;   /* NULL until esp_log_set_vprintf() has answered */
    return before ? before(format, arguments) : vprintf(format, arguments);
}

void log_keep(bool on)
{
    if (on == (s_ring != NULL)) return;
    if (!on) {
        cap_control_critical_enter();
        void *made = s_presses;
        s_ring = NULL;
        s_presses = NULL;
        cap_control_critical_exit();
        free(made);
        return;
    }
    s_room = heap_caps_get_total_size(MALLOC_CAP_SPIRAM) ? LOG_LARGE : LOG_SMALL;
    size_t bytes = PRESSES * sizeof(press_t) + s_room;
    press_t *made = heap_caps_malloc(bytes, s_room == LOG_LARGE ? MALLOC_CAP_SPIRAM : MALLOC_CAP_8BIT);
    if (!made) return;   /* no log is kept, which its reader is told; everything else works */
    memset(made, 0, bytes);
    s_written = 0;
    s_run = esp_random();
    s_presses = made;
    s_ring = (char *) (made + PRESSES);
    /* Once, and never taken back: another hook may have been set over this one since, and would go with it. */
    static bool hooked;
    if (!hooked) s_before = esp_log_set_vprintf(keep_line);
    hooked = true;
}

void log_press(const char *text)
{
    if (!s_presses) return;
    press_t *press = &s_presses[s_pressed % PRESSES];
    press->number = ++s_pressed;
    snprintf(press->text, sizeof press->text, "%s", text);
}

const char *log_press_after(uint32_t *number)
{
    const press_t *next = NULL;
    for (size_t slot = 0; s_presses && slot < PRESSES; slot++)
        if (s_presses[slot].number > *number && (!next || s_presses[slot].number < next->number)) next = &s_presses[slot];
    if (!next) return NULL;
    *number = next->number;
    return next->text;
}

/* Up to 128 bytes of the ring into the answer, as this stops interrupts; how many it held no more, which are passed over. */
static uint32_t log_copy(local_edit_call_t *call)
{
    uint32_t lost = 0;
    cap_control_critical_enter();
    if (!s_ring || s_run != call->run) call->broken = true;   /* turned off meanwhile */
    else {
        uint32_t oldest = s_written > s_room ? s_written - (uint32_t) s_room : 0;
        if (call->at < oldest) lost = (oldest < call->until ? oldest : call->until) - call->at;
        for (size_t piece = 0; !lost && piece < 128 && call->at < call->until; piece++) call->out[call->length++] = s_ring[call->at++ % s_room];
    }
    cap_control_critical_exit();
    call->at += lost;
    return lost;
}

/* One piece of the log, on the server's task. */
static void log_more(local_edit_call_t *call)
{
    uint32_t lost = 0;
    while (!call->broken && !lost && call->at < call->until && call->length + 128 < LOCAL_EDIT_ANSWER) lost = log_copy(call);
    if (lost) local_edit_add(call, "\n[%u bytes lost here]\n", (unsigned) lost);   /* since the reader was here last, or as it was slower than the log */
    if (call->at >= call->until) call->more = NULL;
}

/* The reader's position is in a log that is gone: said first. */
static void log_gone(local_edit_call_t *call)
{
    local_edit_add(call, "[the log before this is lost]\n");
    call->more = log_more;
}

/* From `since`, RUN.BYTE as X-Next named it, or from the oldest line, up to now. */
void session_log(local_edit_call_t *call)
{
    if (!s_ring) return local_edit_refuse(call, 507, "too little free memory to keep a log");
    char *dot = NULL;
    uint32_t oldest = s_written > s_room ? s_written - (uint32_t) s_room : 0, run = (uint32_t) strtoul(call->since, &dot, 16);
    bool goes_on = *dot == '.';
    call->run = s_run;
    call->until = s_written;
    call->at = goes_on ? (uint32_t) strtoul(dot + 1, NULL, 10) : oldest;
    bool known = !goes_on || (run == s_run && call->at <= s_written);
    if (!known) call->at = oldest;
    snprintf(call->head, sizeof call->head, "X-Next: %x.%u\r\n", (unsigned) s_run, (unsigned) call->until);
    call->status = 200;
    call->type = "text/plain";
    call->more = known ? log_more : log_gone;
}
