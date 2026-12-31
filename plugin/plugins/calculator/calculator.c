/*
 * Four functions, on the glass.
 *
 * This plugin is here to be the first one that is *used* rather than merely
 * composed. An earlier clock proved a set could be built without touching the core;
 * this one proves a set can be interacted with - a tap reaches code, code
 * changes a value, and the value comes back through the same renderer that
 * drew the keypad. Nothing else in the tree exercised that round trip.
 *
 * It asks for no capabilities. No network, no storage, no time source: the
 * arithmetic is the whole plugin, and a set built from it alone carries no
 * lwIP and no mbedTLS, which is the size claim in PLG-1 stated as a thing you
 * can weigh.
 *
 * The display is a binding rather than a literal (`{"$": "readout"}`) and the
 * state travels separately, which is FMT-1's §6 doing exactly what it was
 * designed for: the keypad is drawn once and only the number changes.
 */
/* @req PLG-2 */
/* @req FMT-1 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "plug.h"

extern const char calc_view_start[] asm("_binary_calculator_lumi_json_start");

/* Deliberately integer, and deliberately small.
 *
 * A float readout on a 320x240 panel is a formatting problem with a rounding
 * problem attached, and neither is what this plugin is evidence for. Division
 * truncates and says so by simply being integer division; a real calculator
 * plugin would be a different plugin, and the point of this one is the round
 * trip, not the arithmetic. */
static long  s_acc;                  /* the left-hand side, once an op is held */
static long  s_cur;                  /* what the keypad is building */
static char  s_op;                   /* the pending operator, 0 for none */
static bool  s_fresh = true;         /* next digit starts a new number */
static bool  s_error;                /* division by zero, until cleared */

/* The readout, as a state document the renderer can bind to. Static because
 * plug_refresh() does not take ownership and the renderer reads it before
 * returning - the same contract lumilang_load() already has for a view. */
static char s_state[64];

/* Whether the readout has been drawn since this app was opened. */
static bool s_painted;

static const char *view(void)
{
    return calc_view_start;
}

static void redraw(void)
{
    if (s_error) {
        snprintf(s_state, sizeof(s_state), "{\"readout\":\"cannot divide by 0\"}");
    } else {
        snprintf(s_state, sizeof(s_state), "{\"readout\":\"%ld\"}", s_cur);
    }
    plug_refresh(s_state);
}

/* Fold the pending operation. Called when an operator arrives and when `=`
 * does, because `2 + 3 + 4` has to settle the first addition before it can
 * hold the second - which is the one piece of state a four-function keypad
 * actually needs and the place this would go wrong if it were implicit. */
static void settle(void)
{
    if (!s_op) {
        s_acc = s_cur;
        return;
    }
    switch (s_op) {
    case '+': s_acc += s_cur; break;
    case '-': s_acc -= s_cur; break;
    case '*': s_acc *= s_cur; break;
    case '/':
        if (s_cur == 0) {
            /* Refused rather than crashed, and said on the panel. An
             * unhandled failure path in a plugin is PLG-16, and dividing by
             * zero is the one this plugin can actually reach. */
            s_error = true;
            s_acc = 0;
            break;
        }
        s_acc /= s_cur;
        break;
    default: break;
    }
    s_cur = s_acc;
}

static void reset(void)
{
    s_acc = 0;
    s_cur = 0;
    s_op = 0;
    s_fresh = true;
    s_error = false;
    s_painted = false;
}

static void event(const char *verb)
{
    if (!verb) {
        return;
    }

    /* Home is the launcher's, not this plugin's: closing an app returns to a
     * defined screen (PLG-9) and the core decides which. */
    if (!strcmp(verb, "home")) {
        plug_home();
        return;
    }

    /* The system back gesture, offered to this app before the runtime acts on
     * it - the same shape as Android's onBackPressed. @req UI-3
     *
     * A calculator with something entered treats back as "undo that", which is
     * what a person swiping back in the middle of a sum almost certainly
     * means. With nothing entered there is nothing to undo, so it is *not*
     * consumed and the runtime does the navigating: back out of the app.
     *
     * That asymmetry is the whole point of the mechanism. An app that
     * consumed back unconditionally would be an app you could never leave by
     * swiping, which is why the runtime only asks - it does not obey - and why
     * a second back inside 1.5 s arrives with the ask skipped entirely. */
    if (!strcmp(verb, PLUG_VERB_BACK)) {
        if (s_error || s_op || s_cur != 0 || !s_fresh) {
            reset();
            redraw();
            plug_back_consumed();
        }
        return;
    }

    if (!strcmp(verb, "clear")) {
        reset();
        redraw();
        return;
    }

    /* Any key after an error clears it. A calculator that has to be told twice
     * that you are finished being wrong is a calculator nobody uses. */
    if (s_error) {
        reset();
    }

    if (!strncmp(verb, "d.", 2) && verb[2] >= '0' && verb[2] <= '9') {
        long d = verb[2] - '0';
        if (s_fresh) {
            s_cur = d;
            s_fresh = false;
        } else if (s_cur < 10000000L) {
            /* Bounded rather than wrapped: eight digits is what the readout
             * has room for, and silently overflowing a long would put a
             * negative number on screen for no reason a person could see.
             *
             * The bound is on what the *next* digit would make, not on what
             * is already there. It used to be `s_cur < 99999999L`, which
             * reads like the same thing and is not: 11111111 is below that
             * ceiling, so a ninth 1 was accepted and the readout ran to nine
             * digits, while a ninth 9 was refused. A ceiling that depends on
             * which digits you happened to press is not a ceiling. Found by
             * plugin/plugins/calculator/test_calculator.c on a host, which is
             * the kind of thing PLG-21 exists for - it is invisible on the
             * emulator unless somebody sits there pressing 1 nine times. */
            s_cur = s_cur * 10 + d;
        }
        redraw();
        return;
    }

    if (!strncmp(verb, "op.", 3) && verb[3]) {
        settle();
        s_op = verb[3];
        s_fresh = true;
        redraw();
        return;
    }

    if (!strcmp(verb, "eq")) {
        settle();
        s_op = 0;
        s_fresh = true;
        redraw();
        return;
    }
}

/* Every open starts from zero. A calculator that remembers the number the last
 * person left on it is a calculator that lies about what it is showing. */
static esp_err_t init(void)
{
    reset();
    return ESP_OK;
}

static void stop(void)
{
    reset();
}

/* The first paint.
 *
 * render() is called with no state when an app is opened, and a binding with
 * nothing behind it resolves to an empty string - so without this the keypad
 * comes up with a blank readout and looks broken until the first key. One tick
 * after opening, the zero goes on. */
static void tick(void)
{
    if (!s_painted) {
        s_painted = true;
        redraw();
    }
}

const plug_api_t calculator_api = {
    .init  = init,
    .view  = view,
    .event = event,
    .stop  = stop,
    .tick  = tick,
};
