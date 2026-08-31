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
 *     that are battery sense, not backlights;
 *   - a pin tied hard to either rail, where driving it is a short. "held_low"
 *     means exactly that: it did not lift under an internal pull-up. A gate
 *     pull-down does lift, and reads as "analog" near ground instead.
 * Everything else gets a turn. A wrong guess here costs one question; an
 * excluded pin costs the whole run.
 *
 * `mv` is -1 when no analogue reading was taken.
 * ------------------------------------------------------------------------ */
bool pl_backlight_admits(const char *state, int mv);

/* Mid-rail band, in millivolts. Below this a damped pin is still at ground. */
#define PL_DIVIDER_FLOOR_MV 250
#define PL_DIVIDER_CEIL_MV  2900

/* ---------------------------------------------------------------------------
 * Which pins the chip will not let us have, and how well a map fits.
 *
 * Both were target-coupled C in the firmware, which meant the only way to ask
 * "would this board be identified?" was to flash a board and find out. They
 * are decisions about numbers, so they belong here, where a board can be
 * described and the answer read off without a soldering iron.
 * ------------------------------------------------------------------------ */
typedef enum { PL_CHIP_ESP32 = 0, PL_CHIP_S2_S3 = 1 } pl_chip_t;

/* D2WD and PICO-D4 reach in-package flash through GPIO 16 and 17. Nothing
 * measurable says so - the pads are inside the package and read as free - so
 * the package version has to be passed in. Pass 0 when it is not known. */
#define PL_PKG_ESP32D2WDQ5  2
#define PL_PKG_ESP32PICOD4  4

bool pl_pin_reserved(pl_chip_t chip, unsigned pkg_ver, int gpio);

/* Why a candidate cannot be this board. */
typedef enum {
    PL_FIT_OK = 0,
    PL_FIT_DEGENERATE,      /* a placeholder map whose pins were never set */
    PL_FIT_RESERVED,        /* needs a pin the chip keeps for itself */
    PL_FIT_TAKEN,           /* needs a pin an answer or a scan claimed */
    PL_FIT_DATA_GROUNDED,   /* a data line tied hard to ground cannot swing */
    PL_FIT_BUS_UNSUPPORTED, /* a bus this build cannot drive */
} pl_fit_t;

/* Scores one map against a set of measurements. Returns the score, or -1 when
 * the map is impossible - `why` then says which rule rejected it and
 * `blocking_pin` which pin did, both optional. `state` is indexed by GPIO and
 * may hold NULL for pins never measured. */
int pl_score_candidate(const signed char *sig, const signed char *data,
                       int data_width, pl_bus_t bus,
                       pl_chip_t chip, unsigned pkg_ver,
                       const char *const *state, unsigned long long taken,
                       pl_fit_t *why, int *blocking_pin);

/* True when a measured state means something is holding or damping the pin. */
bool pl_measured_loaded(const char *state);

/* True when a map carries enough to actually drive the panel.
 *
 * This replaces a cruder test that counted distinct pins in the seven signal
 * slots and called anything with fewer than three a placeholder. That is two
 * questions mixed together, and the corpus contains all four combinations. A
 * 16-bit parallel map with WR, DC and sixteen good data lines but no CS, RST
 * or backlight is a perfectly drivable board - CS and RST pass to esp_lcd as
 * -1 - and it was being discarded as a placeholder because the check never
 * looked at the data bus. Meanwhile {0,0,0,0,0,0,-1} really is a placeholder,
 * and has three "distinct" pins by nobody's useful definition.
 *
 * So: what does each bus actually need to send a pixel? */
bool pl_map_drivable(const signed char *sig, const signed char *data,
                     int data_width, pl_bus_t bus);

/* Pins that decide, at reset, what voltage the flash runs at.
 *
 * Driving one of these is not dangerous while the chip is running - the strap
 * is latched at reset and nothing reads it afterwards. It is dangerous if the
 * board resets while we hold it, because the chip then comes up configured for
 * a flash chip it does not have and cannot boot. On classic ESP32 that is
 * GPIO12 (MTDI): high at reset means a 1.8 V flash rail, and a 3.3 V part on
 * it does not answer. On the S3 it is GPIO45 (VDD_SPI).
 *
 * This is not a reason to refuse them everywhere. A map that names GPIO45 as
 * its DC line - the 3.5" board does - is using it exactly as its designer
 * intended, and the panel is torn down before anything can reset. It IS a
 * reason to keep them out of the blind backlight search, which drives pins it
 * knows nothing about, eight at a time, and then holds the winner on
 * indefinitely. */
bool pl_pin_boot_strap(pl_chip_t chip, int gpio);
