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

/* Would every byte of `src` survive an escape into an n-byte buffer?
 *
 * The escape itself truncates cleanly and always leaves valid JSON, which is
 * why nothing ever errored: a 200-character question escaped into 160 bytes
 * produced a well-formed line asking half a question. That is the failure
 * PROBING.md section 6 rule 6 is about - the line survives the wire and the
 * meaning does not - so the length has to be checked before the line is built,
 * not after. */
bool pl_json_escape_fits(size_t n, const char *src);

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
 *
 * ---------------------------------------------------------------------------
 * And the correction that cost two boards: exclusion and ordering are two
 * decisions, and this rule was making one of them do both jobs.
 *
 * The rule above refused "held_low" because a pin tied hard to ground is a
 * short. That is true, and the counter-example arrived from hardware twice:
 *
 *   - the 7" board's backlight is GPIO2, a 100R series resistor into a boost
 *     converter's ENABLE input. At rest it measured held_low, mv_up 0. It was
 *     refused, the search drove 19 other pins in both polarities and found
 *     nothing, and the panel lit later when a trial's pin map drove GPIO2.
 *   - the 2.4" board's backlight is GPIO27 through a 2N7002 gate with a 10k
 *     pull-down. Against our ~45k internal pull-up that divides to roughly
 *     600 mV, which is below the input threshold, so both digital reads are 0
 *     and it classifies held_low as well.
 *
 * The digital pair cannot separate those from a grounded pin, because
 * digitally they are the same reading. The analogue one can, and the probe
 * has been recording it all along: `mv_up` is the pin measured with the
 * ~45 kOhm internal pull-up applied, and it says how hard the line is held.
 *
 *   mv_up near the rail      nothing is fighting the pull-up. Driving it
 *                            sources current into a resistor, or into
 *                            nothing. Safest thing on the board.
 *   mv_up lifts partway      a passive pull-down. 10k against our 45k lands
 *                            near 600 mV; the 2.4" board's backlight gate
 *                            measured 1857. Safe, and this is the signature a
 *                            real backlight leaves.
 *   mv_up == -1              this pin has no ADC. No evidence either way, and
 *                            absent data must never be an exclusion: GPIO46
 *                            on the 3.5" board reads -1 and is its backlight.
 *   mv_up pinned at ground   the pull-up cannot move it. Either something is
 *                            driving it low, or a pull-down stiffer than
 *                            about 2k - the ADC saturates at the bottom the
 *                            same way it does at 3100 mV, so it cannot say
 *                            which. This is the risky one: driving it may put
 *                            two drivers in contention. Last, and announced.
 *
 * So the answer is not a boolean, it is an order - and the order is by how
 * safe the pin is to test, not by how likely it is to be the answer.
 * Likelihood ranks pins *within* a tier; safety chooses the tier.
 *
 * The safety argument the old rule made survives intact, because it was
 * always an argument about *how many at once*: "eight of those browns out the
 * regulator". The pinned-at-ground tier is driven PL_BL_LAST_RESORT_GROUP at
 * a time, at the weakest drive strength, only after every safer tier has
 * failed, and only after saying so. And a halving group must never mix tiers,
 * because the group is the unit of risk.
 * ------------------------------------------------------------------------ */
typedef enum {
    PL_BL_NEVER   = 0,  /* an output that moves, a divider, or a rail */
    PL_BL_DRIVEN  = 1,  /* the pull-up cannot lift it: driver, or a stiff pull */
    PL_BL_UNKNOWN = 2,  /* no ADC on this pin - no evidence either way */
    PL_BL_PULLED  = 3,  /* lifts partway: a passive pull-down */
    PL_BL_FREE    = 4,  /* follows the pull-up: nothing is fighting it */
} pl_bl_tier_t;

/* `mv` is the reading under the internal pull-DOWN and `mv_up` the one under
 * the pull-UP; either is -1 when the chip has no ADC on that pin. */
pl_bl_tier_t pl_backlight_tier(const char *state, int mv, int mv_up);

/* The name a report and a recorded run use for a tier. Never NULL. */
const char *pl_backlight_tier_name(pl_bl_tier_t tier);

/* Offered by the ordinary search at all: tier is not PL_BL_NEVER. Called
 * without an mv_up when only the two older readings are to hand. */
bool pl_backlight_admits(const char *state, int mv);

/* Below this the ADC cannot tell ground from a pull-down stiffer than about
 * 2k, so a reading here is "pinned", never "grounded". */
#define PL_ADC_GROUND_MV 150

/* Above this the internal pull-up is winning comfortably, so whatever else is
 * on the pin is not fighting it. */
#define PL_PULLUP_LIFT_MV 2000

/* How many of the pinned-at-ground pins may be driven at one time. The number
 * is the whole safety argument, so it is stated once, here, and the replay
 * checker asserts against it. */
#define PL_BL_LAST_RESORT_GROUP 2

/* Mid-rail band, in millivolts. Below this a damped pin is still at ground. */
#define PL_DIVIDER_FLOOR_MV 250
#define PL_DIVIDER_CEIL_MV  2900

/* ---------------------------------------------------------------------------
 * Which buses this build can put a pixel on, and what to do about the rest.
 *
 * The corpus is 62.5% SPI and 8.9% i80, which is what this build drives. The
 * other 28.6% - 42 RGB boards, 17 QSPI, 12 MIPI-DSI, 3 I2C - it cannot drive
 * at all, and until now that was expressed only as "those candidates score
 * -1". Scoring them out is right; what was wrong is what happened next.
 *
 * On the 7" board - an 800x480 RGB panel, matched by its own board file - the
 * RGB maps scored out, six SPI maps were left standing, all six were driven
 * with an ILI9488 init sequence whatever controller they claimed, and the run
 * ended declaring a 240x240 SPI panel. Every step of that was locally
 * reasonable and the answer was not merely wrong, it was *unreachable*: the
 * right answer was not in the set being ranked.
 *
 * "The best of what is left" is only an answer when what is left contains the
 * answer. When the evidence says the bus is one this build cannot drive, the
 * honest output is a refusal that names the bus - which is a real finding, and
 * a shorter path to a working panel than six wrong SPI maps.
 * ------------------------------------------------------------------------ */

/* True for a bus this build can actually initialise and send a pixel on. */
bool pl_bus_drivable(pl_bus_t bus);

/* The name a report uses. Never NULL. */
const char *pl_bus_name(pl_bus_t bus);

/* Whether a candidate could be the same panel as a board file the run has
 * already matched. Only facts the file actually states are compared: a file
 * that declares no size cannot contradict anything on size. */
typedef enum {
    PL_AGREE_OK = 0,
    PL_AGREE_BUS,       /* different bus - not the same panel, at all */
    PL_AGREE_SIZE,      /* both state a size and the two are different panels */
} pl_agree_t;

pl_agree_t pl_candidate_agrees(pl_bus_t cand_bus, int cand_w, int cand_h,
                               pl_bus_t file_bus, int file_w, int file_h);

/* Can the ranking tell an off-bus board from an on-bus one? No - and the two
 * ways it cannot are worth recording, because both look plausible.
 *
 * Comparing raw scores fails because the layouts pack different numbers of
 * scored slots: rgb has five signal slots against i80's six and spi's seven,
 * but an i80 map commonly assigns only four of its six, so on the same board
 * an rgb map outscores the i80 map that is actually right - by one point, for
 * no reason but the packing. Measured on the corpus, that mis-ranked three
 * real boards.
 *
 * Comparing the fraction of each map's own pins that measured loaded fixes the
 * scale and breaks the other way: on an rgb board with 21 loaded pins, any
 * four-pin spi map whose pins happen to fall inside those 21 fits "100%".
 * Measured on the corpus, that is every one of the 22 complete rgb maps.
 *
 * There is no third statistic here, and the reason is the one PROBING.md
 * section 4 gives: a panel's inputs are high impedance, so loading ranks and
 * never decides. What the bus is cannot be measured from the pins. It can be
 * *looked up* - which is why the refusal that works is the exact one, against
 * a board file this run matched, and why an empty shortlist plus a complete
 * off-bus map is a statement about reach rather than about the corpus. */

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

/* The same score with the bus gate lifted: what this map would have scored if
 * the build could drive its bus. Every other rule still applies.
 *
 * This exists so that "the evidence points at a bus we cannot drive" is a
 * measurement rather than an assumption. Without it an RGB board's own map is
 * simply absent from the ranking, and absence is indistinguishable from a
 * board the corpus has never seen. */
int pl_score_candidate_any_bus(const signed char *sig, const signed char *data,
                               int data_width, pl_bus_t bus,
                               pl_chip_t chip, unsigned pkg_ver,
                               const char *const *state,
                               unsigned long long taken,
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
