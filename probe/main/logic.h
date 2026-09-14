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

/* Which silicon is asking. Declared here rather than beside pl_pin_reserved,
 * where it started, because it is no longer only about which pins the chip
 * keeps for itself: whether a bus can be driven at all is a fact about the
 * die. PL_CHIP_S2_S3 was one value for two parts while the only question was
 * flash and PSRAM pins, on which they agree. They do not agree about RGB - the
 * S3 has an LCD_CAM peripheral and the S2 has only its i80 half - so the S3 is
 * now named separately and everything pin-related still treats the two the
 * same. */
typedef enum {
    PL_CHIP_ESP32 = 0,
    PL_CHIP_S2_S3 = 1,      /* an S2, or an S3 nobody has distinguished */
    PL_CHIP_S3    = 2,
} pl_chip_t;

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
 * The corpus is 62.5% SPI and 8.9% i80. RGB is another 16.2% - 42 boards, and
 * 82% of everything in the 160-400k pixel band - and until now this build
 * could not drive one at all, which was expressed as "those candidates score
 * -1". Scoring them out was right; what was wrong is what happened next.
 *
 * On the 7" board - an 800x480 RGB panel, matched by its own board file - the
 * RGB maps scored out, six SPI maps were left standing, all six were driven
 * with an ILI9488 init sequence whatever controller they claimed, and the run
 * ended declaring a 240x240 SPI panel. Every step of that was locally
 * reasonable and the answer was not merely wrong, it was *unreachable*: the
 * right answer was not in the set being ranked.
 *
 * RGB is now in the set - on the silicon that has the peripheral, and only
 * there. `SOC_LCD_RGB_SUPPORTED` is defined in soc/esp32s3/soc_caps.h and is
 * absent for the classic ESP32, which has no LCD_CAM at all. So this is not a
 * property of the image, it is a property of the die, and the answer has to
 * depend on which chip is asking. On a classic ESP32 the refusal stands, and
 * it now says the true thing - not "this build drives only spi and i80" but
 * "this chip has no RGB peripheral to drive one with".
 *
 * QSPI, MIPI-DSI and I2C panels are still undrivable everywhere; the generator
 * drops those from the candidate set before they reach here.
 *
 * "The best of what is left" is only an answer when what is left contains the
 * answer. When the evidence says the bus is one this build cannot drive, the
 * honest output is still a refusal that names the bus.
 * ------------------------------------------------------------------------ */

/* True for a bus this build can actually initialise and send a pixel on, on
 * this chip. RGB needs the LCD_CAM peripheral, which only the S3 has here. */
bool pl_bus_drivable(pl_bus_t bus, pl_chip_t chip);

/* Why a bus is out of reach, for a refusal that says something true. NULL when
 * the bus is drivable. */
const char *pl_bus_undrivable_why(pl_bus_t bus, pl_chip_t chip);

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

/* ---------------------------------------------------------------------------
 * RGB: driving a shift register instead of a controller.
 *
 * An RGB panel has no controller and no frame buffer. It is a shift register
 * with a row driver, and everything a controller would have remembered - where
 * the line starts, how wide it is, when the frame restarts - is being restated
 * by the host on every pixel. That changes what a wrong guess looks like, and
 * the change is the whole reason this path can work without a lookup table.
 *
 * On SPI and i80 a wrong pin map is silent: the bus reports success and no
 * pixel lands. On RGB almost every error is *visible*, and the failures sort
 * themselves into a hierarchy sharp enough to search along:
 *
 *   pclk on the wrong pin      nothing at all. No clock, nothing shifted.
 *   DE on the wrong pin        usually nothing.
 *   sync polarity wrong        a picture, rolling
 *   porches wrong              a picture, shifted, or wrapped with a seam
 *   active size wrong          a picture, torn or slanted
 *   pclk frequency wrong       a picture, flickering or stretched
 *   data order wrong           a picture, in the wrong colours
 *
 * So pclk and DE are the whole game and everything below them degrades into
 * something a person can describe. Two consequences run through this file:
 *
 *   - the question has to have those descriptions in it. "Bars / colours /
 *     flash / nothing" cannot express "rolling" or "shifted", and on this bus
 *     those are the answers carrying the most information. An honest answer
 *     that is not on the list gets answered anyway, and answered wrongly.
 *   - "nothing at all" is worth spending another attempt on, because it is the
 *     signature of exactly one thing. The measured case: two boards in this
 *     family differ in one pin - pclk 42 against pclk 0 - with DE, the syncs,
 *     the backlight and all sixteen colour lines identical in the same order.
 *     That is a two-candidate search and the difference between it is a black
 *     screen and a working panel.
 *
 * Timing is generated, never looked up. Only 2 of the 42 RGB entries in the
 * corpus say anything about timing at all, and both say it in prose. So the
 * numbers here are a starting point per resolution and the operator's
 * description is what corrects them - which is the same contract as everywhere
 * else in this probe: measure, then let the panel be the judge.
 * ------------------------------------------------------------------------ */
typedef struct {
    int pclk_hz;
    int h_res, v_res;
    int hsync_pulse_width, hsync_back_porch, hsync_front_porch;
    int vsync_pulse_width, vsync_back_porch, vsync_front_porch;
    /* The four flags esp_lcd_rgb_timing_t carries, kept as plain bools so this
     * header stays free of ESP-IDF. Idle state, not pulse state: a sync that
     * idles high pulses low, which is what almost every panel wants. */
    bool hsync_idle_low, vsync_idle_low;
    bool de_idle_high;
    bool pclk_active_neg;
} pl_rgb_timing_t;

/* Where a starting timing came from, so a report can say. */
typedef enum {
    PL_RGB_TIMING_NONE = 0,   /* no resolution stated - nothing to seed from */
    PL_RGB_TIMING_TABLE,      /* a widely-shipped configuration for this size */
    PL_RGB_TIMING_COMPUTED,   /* minimal blanking and a refresh-rate clock */
} pl_rgb_timing_src_t;

/* A starting timing for a panel of this size. False when there is none to
 * make, which is a real case: several corpus RGB entries state no resolution,
 * and an RGB panel cannot be driven without one - there is no controller to
 * ask. */
pl_rgb_timing_src_t pl_rgb_timing(int w, int h, pl_rgb_timing_t *out);

/* The ceiling this build will clock a panel at.
 *
 * The frame buffer lives in PSRAM and the DMA reads it there, so the pixel
 * clock is bounded by what the octal PSRAM will sustain rather than by the
 * panel. Past roughly this the line runs dry and the picture tears in a way
 * that looks exactly like a timing error, which would make the operator's
 * description mean the wrong thing. */
#define PL_RGB_PCLK_MAX_HZ  (20 * 1000 * 1000)
#define PL_RGB_PCLK_MIN_HZ  (4 * 1000 * 1000)

/* What the operator can actually see on an RGB panel.
 *
 * Kept here rather than in discover.c for two reasons. It is the failure
 * hierarchy written down, so the correction ladder below and the question can
 * never drift apart; and it is a wire format - one JSON line, and a question
 * that does not fit renders no controls on the flashing page - so its length
 * has to be checkable without a board. See PROBING.md section 6, rule 6.
 *
 * The order is the answer index and it is load-bearing: the two lamp answers
 * are last so that trimming them leaves every other index alone. */
typedef enum {
    PL_RGB_SAW_STRIPES = 0,   /* clean, steady, in the right colours */
    PL_RGB_SAW_COLOURS,       /* stripes, wrong colours - the data order */
    PL_RGB_SAW_ROLLING,       /* a picture that will not hold still - sync */
    PL_RGB_SAW_SHIFTED,       /* offset, or wrapped with a seam - porches */
    PL_RGB_SAW_TORN,          /* torn or slanted - the active size */
    PL_RGB_SAW_FLICKER,       /* flickering or stretched - the clock rate */
    PL_RGB_SAW_LIT_BLANK,     /* lit, and nothing on it */
    PL_RGB_SAW_BAND,          /* lit or white, with a band scrolling through */
    PL_RGB_SAW_NOTHING,       /* the screen is as it was */
    PL_RGB_SAW_AGAIN,         /* draw it again */
    PL_RGB_SAW_STOP,
    /* @req HW-22
     * Relative, not another isolated snapshot: a comparison to whatever this
     * same trial last drew. Real bring-up evidence forced these two in -
     * both live sessions on 2026-09-14 ran the identical firmware to the
     * weakest terminal state without ever offering the operator a way to say
     * "that correction just made it worse", so the ladder had no way to know
     * it had stepped the wrong way and nothing to do differently if it had.
     * Placed before the two lamp answers, not after, so trimming those two
     * still leaves every index below them alone. */
    PL_RGB_SAW_WORSE,         /* worse than the last thing this trial drew */
    PL_RGB_SAW_BETTER,        /* better, but still not a picture worth naming */
    PL_RGB_SAW_DARK,          /* it went dark - a statement about the lamp */
    PL_RGB_SAW_BACKLIGHT,     /* the lamp just came on */
    PL_RGB_SAW_N,
} pl_rgb_saw_t;

/* Never NULL for an index below PL_RGB_SAW_N. */
const char *pl_rgb_saw_value(int i);
const char *pl_rgb_saw_label(int i);
/* The question itself, so the length check has the whole line to measure. */
const char *pl_rgb_saw_question(void);

/* @req HW-22
 * How many times one trial's answer is asked for before it is trusted as the
 * trigger for a correction - a redraw of the exact same timing, the exact
 * same question, asked again. Real evidence forced this: two runs of the
 * identical firmware against the identical board, on 2026-09-14, produced
 * two different failure shapes from what a one-shot design can only read as
 * two different boards. Bounded at two on purpose - this is "ask again and
 * see if it agrees", not a statistical model, and a third question buys very
 * little more confidence for a real cost: the operator's attention. */
#define PL_RGB_REPEAT_OBSERVATIONS 2

/* One correction, given what was seen and how many corrections this candidate
 * has already had. Returns false when the ladder for that answer is spent, in
 * which case the map has been given every chance this build knows how to give
 * it. `what` gets a short phrase naming the change, for the report.
 *
 * The ladders are short on purpose. Each rung costs a question, and a question
 * spends the operator's attention - which PROBING.md calls the scarcest thing
 * the probe has. Three rungs is about as far as a description like "it rolls"
 * can carry before the next thing to do is a different pin map. */
#define PL_RGB_CORRECTIONS 3

bool pl_rgb_correct(pl_rgb_timing_t *t, pl_rgb_saw_t saw, int attempt,
                    const char **what);

/* ---------------------------------------------------------------------------
 * A band scrolling through a lit screen, and why it gets its own ladder.
 *
 * Observed on the 7" board, on real glass, and it is the most informative
 * answer this question can receive: a white field with a black/white band
 * scrolling top to bottom, repeating. Nothing in the vocabulary above fitted
 * it - "blank" says lit and nothing on it, "rolling" says a picture that
 * rolls and there is no picture - so the operator could not answer, which is
 * PROBING.md section 6 rule 2 happening live rather than in a comment.
 *
 * What it means is sharp. Something is being clocked out and the panel is
 * displaying it, so pclk and hsync are on the right pins; a band that scrolls
 * rather than holding still is the panel and the host disagreeing about where
 * a FRAME starts. That is geometry before it is polarity - but geometry is
 * two different faults with the same symptom, and the ladder used to test
 * only one of them: a wrong resolution, never a right resolution with a wrong
 * porch. The measured case that motivated the ladder happened to be the
 * first kind (480x272 declared, 800x480 glass); a second board measured
 * later produced the same "band" answer at its own declared size and the
 * ladder had no rung that ever tried that size's own timing before giving up
 * on it.
 *
 * So the ladder now tries the declared size's own timing first, then the
 * resolution, then the pins, then the polarities:
 *
 *   0, 1   the vertical back porch lengthened, and then the front porch with
 *          it, at the size the map already declares - mirroring
 *          PL_RGB_SAW_SHIFTED's own two rungs of back-porch lengthening,
 *          because a band and a shift are the same disagreement about where
 *          a frame starts, described differently depending on whether it
 *          scrolls through the picture or wraps past its edge.
 *   2, 3   the next corpus resolution, most boards first. The corpus has five
 *          sizes across 39 complete rgb maps and 800x480 alone is 20 of them,
 *          so this is a two-rung walk rather than a search.
 *   4      DE and VSYNC swapped. Also measured: the corpus entry for this
 *          board says de 40 / vsync 41 and the schematic-derived file says de
 *          41 / vsync 40. With those two exchanged a panel still scans - both
 *          pins carry a real signal - which is exactly why this shows as a
 *          band rather than as nothing.
 *   5      sync idle levels, which is where a rolling picture goes and is the
 *          last thing left once the geometry and the pins are right.
 *
 * The porch rung is not routed through pl_rgb_correct, for the same reason
 * the size rungs are not: this is the band ladder counting its own rungs, and
 * pl_rgb_correct's own BAND case is what is left once this ladder is spent,
 * not an alternative to it.
 *
 * The DE/VSYNC swap is a change to the PIN MAP and not to the timing, which is
 * why it cannot live in pl_rgb_correct. It is also why it is not a rung of the
 * four-pin scan phase: with the two exchanged the panel still scans, so the
 * scan test cannot tell them apart and asking would spend a question for no
 * discrimination. It belongs where a picture can be judged.
 * ------------------------------------------------------------------------ */
typedef enum {
    PL_RGB_BAND_PORCH = 0,    /* lengthen the declared size's own porches */
    PL_RGB_BAND_SIZE,         /* the next corpus resolution */
    PL_RGB_BAND_DE_VSYNC,     /* exchange the DE and VSYNC pins */
    PL_RGB_BAND_SYNC,         /* sync idle levels */
    PL_RGB_BAND_SPENT,
} pl_rgb_band_t;

/* How many attempts each rung above spends, named rather than counted at the
 * call site - discover.c has to translate a raw attempt index into "which
 * porch step", "which size alternative" and "jump past the size rungs",
 * and re-deriving those from bare numbers is exactly the class of bug the
 * comment on pl_rgb_band_rung's DE/VSYNC case already names once. */
#define PL_RGB_BAND_PORCH_RUNGS 2
#define PL_RGB_BAND_SIZE_RUNGS  2
#define PL_RGB_BAND_RUNGS 6

pl_rgb_band_t pl_rgb_band_rung(int attempt);

/* Lengthens the vertical porches at whatever size `t` already states -
 * PL_RGB_SAW_SHIFTED's own two rungs of back-porch lengthening, applied here
 * because the band ladder counts its rungs separately from pl_rgb_correct's
 * (see the block comment above). `attempt` is 0 or 1, the two porch rungs
 * above, not a raw discover.c counter. `what` gets a short phrase naming the
 * change, the same contract pl_rgb_correct's callers already rely on. */
void pl_rgb_band_porch(pl_rgb_timing_t *t, int attempt, const char **what);

/* The corpus's rgb resolutions, most boards first, skipping the one being
 * tried. `attempt` walks that list. False when it is spent.
 *
 * Sizes rather than porch numbers because that is what the corpus disagrees
 * about: a pinout ships under two panel sizes - 800x480 and 480x272 share one
 * in this corpus - and a map's declared resolution is a fact about whichever
 * one the harvested project happened to build for. */
bool pl_rgb_other_size(int w, int h, int attempt, int *nw, int *nh);

/* @req HW-22
 * A rough shape the operator can supply before any pin is driven - a fact
 * replacing a guess, rather than a symptom correcting one after the fact.
 *
 * The real 2026-09-14 session's worst failure traced to exactly this gap:
 * the board file's declared resolution was wrong for the glass, and the only
 * way this build had of finding that out was the band ladder - several
 * questions deep, and it corrected wrongly. A person looking at the panel
 * usually knows its rough size, or has the box or a product listing that
 * states it outright (these boards are typically sold with the resolution in
 * the listing title), which is a fact worth asking for before the guessing
 * starts.
 *
 * Free text rather than a fixed choice, because "roughly 4 inches, square"
 * and "800x480" are both real answers and neither is reliably folded into
 * the other - two of the corpus's five sizes are both sold at "4.3 inch".
 * What is trusted from it is narrow on purpose: only an exact "WxH" match
 * against one of the corpus's five recorded rgb sizes (RGB_SIZES). Guessing
 * a resolution from a diagonal alone risks seeding the wrong one, which is
 * worse than not asking; matching only an exact stated resolution cannot do
 * that - it either recognises the number the operator gave it, or
 * contributes nothing. A matched size still goes through pl_rgb_timing the
 * same as any candidate's own declared width/height would - four of the
 * five have a real seed (PL_RGB_TIMING_TABLE); the fifth (376x960, one
 * board in the corpus) gets the same computed fallback it would if a
 * candidate's own map declared it, not a false table hit. */
const char *pl_rgb_size_question(void);

/* Parses free text for an exact "WxH" (or "W x H", "W times H") matching one
 * of the corpus's five recorded rgb sizes (RGB_SIZES). False, leaving w and
 * h untouched, for anything else - blank, a diagonal in inches, a size not
 * in that list - which is read as "no fact was given", not as a wrong one. */
bool pl_rgb_size_parse(const char *text, int *w, int *h);

/* The pixel clock is the pin worth a second attempt, and the only one.
 *
 * Everything else in an RGB map fails visibly, so a wrong guess about it
 * produces a description the ladder above can act on. pclk failing produces
 * silence, which is indistinguishable from a wrong map, a dark panel or a dead
 * board - and it is also, measurably, the pin that varies within a family.
 * DE is the other silent one; it is not retried because the corpus's DE column
 * is far more concentrated than its pclk column and because a second retried
 * pin multiplies the questions rather than adding to them.
 *
 * Ranks a set of alternatives for the pixel clock: pins the corpus has used
 * for one, minus the ones this map already uses for something else, minus the
 * ones the chip or the run has claimed. Returns how many were written. */
#define PL_RGB_PCLK_TRIES 3

int pl_rgb_pclk_alternatives(const signed char *sig, const signed char *data,
                             int data_width, pl_chip_t chip, unsigned pkg_ver,
                             const char *const *state, unsigned long long taken,
                             const int *corpus_pins, const int *corpus_counts,
                             int n_corpus, int *out, int max);

/* ---------------------------------------------------------------------------
 * The four pins first, the sixteen after.
 *
 * An RGB panel is a shift register and a row driver. pclk, hsync, vsync and DE
 * are what make it scan; the sixteen colour lines only decide what appears
 * once it is scanning. So the search decomposes, and the two halves are
 * different problems:
 *
 *   - the four control pins are a *combination*, and a combination is either
 *     right or wrong as a whole. One question settles all four: is anything at
 *     all happening on the glass.
 *   - the sixteen colour lines are sixteen independent facts, and once the
 *     panel scans the stripe pattern names them in a single draw.
 *
 * That is worth doing for three reasons, and the third is the one that makes
 * it more than a tidy-up.
 *
 * It is smaller. The corpus records all four pins on all 42 of its RGB boards
 * and they make only 16 distinct tuples, four of which cover 30 boards. So
 * "which four pins scan this panel" is a bounded sweep even for a board the
 * corpus has never seen, where "which sixteen colour lines, in which order" is
 * not a search anybody can run.
 *
 * It is safer. Four outputs on unidentified hardware rather than twenty, for
 * as long as a question is open. PROBING.md calls the twenty-pin trial the
 * riskiest thing this probe does, and most maps now never reach it.
 *
 * And it works where the corpus does not. A board whose colour bus nobody has
 * written down can still have its four control pins found, and that is not a
 * consolation prize: 14 of the corpus's 15 tuples that have a colour bus at
 * all have a data *set* of exactly sixteen pins across every board that names
 * them - 34 of the 39 complete entries. Within a tuple the wiring varies in
 * the ORDER of the sixteen, which is what the stripe pattern reads off in one
 * draw. So the four pins very nearly hand you the sixteen.
 * ------------------------------------------------------------------------ */

/* Why a control tuple cannot be driven. Each names a fact about the chip, the
 * board or the evidence - never about this build. */
typedef enum {
    PL_RGB_CTL_OK = 0,
    PL_RGB_CTL_INCOMPLETE,   /* fewer than four pins stated */
    PL_RGB_CTL_DEGENERATE,   /* two of the four are the same pin */
    PL_RGB_CTL_RESERVED,     /* the chip needs one for something else */
    PL_RGB_CTL_TAKEN,        /* this run has already accounted for one */
    PL_RGB_CTL_DRIVEN,       /* a measurement caught something driving one */
    PL_RGB_CTL_NO_SIZE,      /* no resolution, and the timing IS the driver */
} pl_rgb_ctl_t;

/* A sentence naming the constraint, for the refusal line. Never NULL. */
const char *pl_rgb_ctl_why(pl_rgb_ctl_t r);

/* Can these four be driven as a panel's clock and syncs? `sig` is the
 * candidate layout - de, vsync, hsync, pclk - and only the first four entries
 * are read. `bad_pin` gets the offending GPIO, or -1.
 *
 * The `active`/`unstable` refusal is the same one the twenty-pin trial makes
 * and for the same reason: on this bus a wrong guess is an output against
 * another output at a megahertz clock, which is a short rather than a glitch.
 * Four pins is less exposure than twenty. It is not none. */
pl_rgb_ctl_t pl_rgb_control_check(const signed char *sig, int w, int h,
                                  pl_chip_t chip, unsigned pkg_ver,
                                  const char *const *state,
                                  unsigned long long taken, int *bad_pin);

/* The two halves of the colour bus, for the scan test.
 *
 * The test has to make a scanning panel look DIFFERENT from a dead one, and
 * the trap is that it easily does not: sixteen undriven inputs may settle at a
 * stable low, which paints a uniformly black screen - indistinguishable from
 * "not scanning", the exact question being asked. Worse in the other
 * direction, a panel with no signal at all commonly shows a bright white
 * screen, so a static all-ones test would call a dead panel alive.
 *
 * So the answer is not a level, it is a change: one byte of the bus pulled up
 * and the other pulled down, swapped about twice a second. Three properties
 * come out of that and each one closes a hole:
 *
 *   - it is a CHANGE question, which PROBING.md's rule 4 prefers, and a panel
 *     that is not scanning cannot change what is on it;
 *   - splitting at the byte makes the two phases 0x00FF and 0xFF00, which in
 *     RGB565 are a saturated blue and a yellow. A backlight can change how
 *     bright a screen is. It cannot change what colour it is;
 *   - a pull is an input with a ~45 kOhm resistor on it - about 73 uA, no
 *     output driver, and it loses to anything real. It cannot short anything.
 *
 * `data` is written in bus order, so 0-7 is the low byte and 8-15 the high
 * one. Pins past sixteen - a tuple's colour set is a union across boards and
 * one of them has twenty - alternate between the halves. Pins the chip
 * reserves, pins the run has claimed, pins something is driving and the four
 * control pins themselves are all left out. */
void pl_rgb_control_split(const signed char *data, int n_data,
                          const signed char *sig, pl_chip_t chip,
                          unsigned pkg_ver, const char *const *state,
                          unsigned long long taken,
                          int *lo, int *n_lo, int *hi, int *n_hi, int max);

/* What the operator can see while four pins are driven and sixteen are pulled.
 *
 * Three of these mean the panel is scanning and they are not the same
 * observation: two colours is the pulls arriving, brighter/darker is the pulls
 * arriving into a bus whose halves happen to be balanced, and noise is the
 * panel clocking something our pulls are losing to. All three prove the four
 * pins; only the first is unmistakable, and it is listed first for that
 * reason. */
typedef enum {
    PL_RGB_SCAN_COLOURS = 0,  /* two different colours, alternating */
    PL_RGB_SCAN_BRIGHT,       /* alternating lighter and darker */
    PL_RGB_SCAN_NOISE,        /* snow, bands, a flicker - it is moving */
    PL_RGB_SCAN_NOTHING,      /* the screen is as it was */
    PL_RGB_SCAN_AGAIN,
    PL_RGB_SCAN_STOP,
    PL_RGB_SCAN_N,
} pl_rgb_scan_t;

const char *pl_rgb_scan_value(int i);
const char *pl_rgb_scan_label(int i);
const char *pl_rgb_scan_question(void);
/* True for the three answers that prove the four pins. */
bool pl_rgb_scan_scanning(int i);
