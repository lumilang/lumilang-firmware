/*
 * The parts of the probe that are arithmetic and string handling rather than
 * hardware, split out so they can be tested on a host.
 *
 * Every one of these exists because a bug in it reached real hardware and
 * cost a flash cycle to find: a slot index read from the wrong bus layout, a
 * bisection whose bounds drifted when an option list grew, a JSON line that
 * silently truncated mid-string. None of them needed a panel to catch.
 *
 * Nothing here may include an ESP-IDF header.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

/* Bus kinds, mirrored from the generated header so this file stays free of
 * it. Kept as an enum rather than an int so a mismatch is a compile error. */
typedef enum { PL_BUS_UNKNOWN = 0, PL_BUS_SPI = 1, PL_BUS_I80 = 2, PL_BUS_RGB = 3 } pl_bus_t;

/* Which slot of sig[] holds the backlight.
 *
 * sig is packed per bus - wr rd dc cs rst bl on i80, sck mosi miso cs dc rst
 * bl on SPI - so this is 5 on i80 and 6 on SPI. Reading a constant 5 meant
 * every SPI board drove its reset line and never its backlight. */
int pl_backlight_slot(pl_bus_t bus);

/* One step of the halving search.
 *
 * Given the current bounds and whether the driven half responded, produce the
 * new bounds. Pure, so the arithmetic can be checked without a panel - it
 * drifted once already when an option list gained an entry and the index
 * comparisons were not all updated. */
void pl_bisect_step(int lo, int hi, bool responded, int *new_lo, int *new_hi);

/* The half that gets driven next, given bounds. */
int pl_bisect_mid(int lo, int hi);

/* Escape a string for embedding in a JSON double-quoted value.
 *
 * Board names contain quotes - `3.5"` - and one unescaped quote makes the
 * whole line unparseable, which renders no controls and looks like nothing
 * happened. Returns dst. Always NUL-terminates, never overruns. */
const char *pl_json_escape(char *dst, size_t n, const char *src);

/* True when a candidate's signal set is too degenerate to be a real map -
 * fewer than `min_distinct` distinct assigned pins. Corpus placeholders whose
 * pins were never filled in report every signal as 0. */
bool pl_signals_degenerate(const signed char *sig, int n, int min_distinct);

/* ---------------------------------------------------------------------------
 * Bisection that can survive a wrong answer.
 *
 * Plain bisection trusts every answer forever. On a real board the field was
 * [2,45,21,5,48,1,4,46] with the backlight on 46, and one "it blinked, but it
 * is dark now" on the first half sent the search into the half that could not
 * contain it. From there 46 was unreachable: one run confirmed pin 2 and
 * reported it, the next dead-ended and reported no backlight at all.
 *
 * So a positive answer now stashes the half it excluded. If the search
 * dead-ends, it pops that half and carries on there rather than concluding
 * anything. Consistent answers never touch the stack, so nothing is slower
 * when the operator is right, and the worst case is linear rather than wrong.
 * ------------------------------------------------------------------------ */
#define PL_BISECT_DEPTH 8

typedef struct {
    int lo, hi;                                 /* window still in play */
    int tlo, thi;                               /* slice being driven now */
    int slo[PL_BISECT_DEPTH], shi[PL_BISECT_DEPTH];
    int nstack;
    int found;                                  /* index, or -1 */
    int asked;                                  /* questions spent */
    bool exhausted;
} pl_bisect_t;

void pl_bisect_begin(pl_bisect_t *b, int lo, int hi);
/* The slice to drive next. False means the search is over - read the result. */
bool pl_bisect_ask(pl_bisect_t *b, int *lo, int *hi);
void pl_bisect_say(pl_bisect_t *b, bool responded);
int  pl_bisect_result(const pl_bisect_t *b);

/* ---------------------------------------------------------------------------
 * Can this pin be tried as a backlight?
 *
 * The rule this replaced was written from what a backlight circuit ought to
 * measure. Real boards disagreed twice. Requiring "free" cut the list on a
 * 2.4" board to the 5 pins nothing was touching, and its backlight was not
 * among them. Guessing "held_low" next was also wrong: that board's GPIO4
 * measures analog at 0 mV, because a MOSFET gate behind a 10k pull-down damps
 * the pin rather than holding it anywhere.
 *
 * So the rule is stated as what must be excluded, which is short and does not
 * depend on guessing a circuit:
 *   - a pin something is actively driving, because driving against an output
 *     is a short rather than a test;
 *   - a pin sitting at mid-rail, which is a divider and cannot be a control
 *     line. The same boards give the counter-examples: 490 mV and 570 mV pins
 *     that are battery sense, not backlights.
 * Everything else gets a turn. A wrong guess here costs one question; an
 * excluded pin costs the whole run.
 *
 * `mv` is -1 when no analogue reading was taken.
 * ------------------------------------------------------------------------ */
bool pl_backlight_admits(const char *state, int mv);

/* Mid-rail band, in millivolts. Below this a damped pin is still at ground. */
#define PL_DIVIDER_FLOOR_MV 250
#define PL_DIVIDER_CEIL_MV  2900
