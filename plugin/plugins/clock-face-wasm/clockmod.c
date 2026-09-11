/*
 * The clock, as a WebAssembly module - and the first module in this tree that
 * reads a capability rather than only calling back into the plugin API.
 *
 * clock_face.c's logic, transcribed rather than improved, for the reason
 * calc.c transcribes calculator.c: a port is evidence only while the module
 * and the plugin it replaces answer the same.
 *
 * Four imports, and three of them are `time`: plug_refresh, cap_time_state,
 * cap_time_hhmm and cap_time_date. The host side of all four is
 * clock_face_wasm.c; the three `time` verbs and why the format is baked into
 * each of them are cap_time_wasm.h's, and requirements/PLG-62.md has the
 * argument behind both.
 *
 * -nostdlib for wasm32, so there is no libc here: put_str and eq below are
 * calc.c's, under calc.c's names, and are what this file actually used.
 */
/* @req PLG-62 */
/* @req PLG-38 */
#include "clock_doc.h"

/* ------------------------------------------------------------- the imports */

__attribute__((import_module("env"), import_name("plug_refresh")))
extern void host_refresh(const char *state_json);

__attribute__((import_module("env"), import_name("cap_time_state")))
extern int host_time_state(void);

__attribute__((import_module("env"), import_name("cap_time_hhmm")))
extern int host_time_hhmm(char *buf, int cap);

__attribute__((import_module("env"), import_name("cap_time_date")))
extern int host_time_date(char *buf, int cap);

/* cap_time_state_t's three values as the wire carries them. A module compiled
 * by a different compiler for a different machine cannot include the header
 * that defines them; clock_face_wasm.c static-asserts that they still agree. */
#define TIME_UNASKED 0
#define TIME_WAITING 1
#define TIME_SYNCED  2

/* ------------------------------------------------------- the missing libc */

static int put_str(char *out, const char *s)
{
    int w = 0;
    while (*s) out[w++] = *s++;
    return w;
}

static int eq(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

/* ------------------------------------------------------------- the plugin */

/* The two bound values as a state document, and what was last put on the
 * glass - clock_face.c's own pair, for its reason: LumiLang re-renders a document
 * rather than mutating widgets, so refreshing every second for a face whose
 * digits change once a minute is a full screen rebuild every second.
 *
 * 72 because put_str takes no bound, so this is a real limit rather than a
 * margin: 9 + 7 (hhmm) + 10 + 39 (date) + 2 + NUL = 68 is the most build()
 * below can write, given the two buffers it fills. */
static char s_state[72];
static char s_drawn[72];

static void build(void)
{
    char hhmm[8], date[40];
    int w;

    /* All three capability imports on every tick, in every state. The native
     * plugin asks for the date only once it knows there is a time; asking
     * anyway costs one time() and one localtime_r (cap_time_format returns
     * before strftime when the clock is not trustworthy) and makes each entry
     * of the import table something a boot exercises rather than something a
     * boot might exercise. The document built from the answers is the same
     * either way, which is the part that has to stay true. */
    int state = host_time_state();
    int nh = host_time_hhmm(hhmm, (int) sizeof hhmm);
    int nd = host_time_date(date, (int) sizeof date);

    /* nd is not redundant with nh: both are cap_time_format, so they agree on
     * whether there is a time, but nd is also 0 for a strftime that did not
     * fit - and an unterminated `date` is what would reach put_str below. */
    if (nh <= 0 || nd <= 0) {
        hhmm[put_str(hhmm, "--:--")] = '\0';
        /* Two states, two sentences: `no network yet` on a panel ten seconds
         * into a boot and `no answer from the time server` on one up all day
         * are different problems for whoever is in front of the glass. */
        date[put_str(date, state == TIME_WAITING
                               ? "no answer from the time server"
                               : "no network yet")] = '\0';
    }

    w  = put_str(s_state, "{\"time\":\"");
    w += put_str(s_state + w, hhmm);
    w += put_str(s_state + w, "\",\"note\":\"");
    w += put_str(s_state + w, date);
    w += put_str(s_state + w, "\"}");
    s_state[w] = '\0';
}

/* --------------------------------------------------------- the five exports
 *
 * plug_event is empty because this face has no verbs - clock_face.c has no
 * .event either, and the shim's plug_api_t leaves the slot unset so the call
 * is never made. It is exported anyway: the module contract is five names,
 * plugin/test/test_wasm_conformance.py is the floor that checks all five, and
 * "this one is special" is how a floor stops being a floor. */

__attribute__((export_name("plug_init")))
int plug_init(void)
{
    s_drawn[0] = '\0';
    return 0;                    /* ESP_OK, as an integer the host understands */
}

/* Offset in the high half, length in the low. The document is a constant in
 * this module's data segment; the host copies it out anyway, because it
 * cannot know that and must not assume it. */
__attribute__((export_name("plug_view")))
unsigned long long plug_view(void)
{
    unsigned int off = (unsigned int) (unsigned long) CLOCK_DOC;
    unsigned int len = (unsigned int) (sizeof(CLOCK_DOC) - 1);
    return ((unsigned long long) off << 32) | (unsigned long long) len;
}

__attribute__((export_name("plug_event")))
void plug_event(void) { }

__attribute__((export_name("plug_stop")))
void plug_stop(void) { s_drawn[0] = '\0'; }

__attribute__((export_name("plug_tick")))
void plug_tick(void)
{
    build();
    if (!eq(s_state, s_drawn)) {
        s_drawn[put_str(s_drawn, s_state)] = '\0';
        host_refresh(s_state);
    }
}
