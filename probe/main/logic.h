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
    PL_CHIP_P4    = 3,      /* @req HW-29: no panel bus the probe drives */
    PL_CHIP_C3    = 4,      /* @req HW-71: no LCD_CAM, so no i80 or rgb; USB D-/D+ are 18/19 */
} pl_chip_t;

/* ---- the way out of a forced choice -------------------------------------
 * @req HW-25
 *
 * A closed list that does not contain what the operator is looking at does
 * not fail loudly - it collects a wrong answer indistinguishable from a right
 * one. probe_ask appends this to every list rather than each question
 * carrying its own, so the cost is paid once; the point of it is the
 * transcript line, not the control flow.
 */
const char *pl_ask_escape_value(void);
const char *pl_ask_escape_label(void);
/* The free-text follow-up, asked only when the escape is taken. */
const char *pl_ask_escape_question(void);

/* The option array probe_ask copies into to append the escape, and the buffer
 * it keeps the answer in - both static, both sized to what the longest real
 * question needs rather than to a round number. test_logic holds them to it,
 * because the cost is internal DRAM and the only list that has ever grown is
 * pl_rgb_saw_t. A list at the cap is asked unescaped rather than truncated:
 * dropping a real option to make room for the way out would be worse than the
 * question this exists to fix. */
#define PL_ASK_MAX_OPTS  24
#define PL_ASK_SAID_MAX  160

/* Which slot of sig[] holds the backlight.
 *
 * sig is packed per bus - wr rd dc cs rst bl on i80, sck mosi miso cs dc rst
 * bl on SPI - so this is 5 on i80 and 6 on SPI. Reading a constant 5 meant
 * every SPI board drove its reset line and never its backlight. */
int pl_backlight_slot(pl_bus_t bus);

/* What the operator says is on the desk. @req HW-4
 *
 * The one thing no instrument here reaches: unlit glass and e-paper glass
 * measure the same. PL_PANEL_UNKNOWN is the default, the timeout and the
 * "not sure" answer, and means behave as though nobody said anything. */
typedef enum {
    PL_PANEL_UNKNOWN = 0,
    PL_PANEL_LCD     = 1,   /* backlit: a lamp exists to find */
    PL_PANEL_EPAPER  = 2,   /* e-paper: no lamp exists to find */
} pl_panel_class_t;

/* The name a report and a recorded run use for a class. Never NULL. */
const char *pl_panel_class_name(pl_panel_class_t declared);

/* Drop this candidate map, given what the operator declared?
 *
 * Excludes only on a fact somebody wrote down, never on missing data, and
 * only in the e-paper direction - the reasoning, including why there is no
 * mirror rule, is at the definition. @req HW-4 */
bool pl_panel_class_excludes(pl_panel_class_t declared, pl_bus_t bus);

/* One pin's idle level as the rail measurement reads it: digital level under the
 * internal pull-up and under the pull-down, -1 when the pin is not watched. */
typedef struct { signed char up, down; } pl_idle_t;

/* Watched pins other than `driven` that read the same in both baselines and
 * differently in `now`, as a bit mask. @req HW-79 */
unsigned long long pl_idle_changed(const pl_idle_t *base, const pl_idle_t *again,   // namecheck: ok pl_ is logic.c's prefix
                                   const pl_idle_t *now, int driven);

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

/* Of the pins a trial needs, which ones can it not have?
 *
 * `reserved` is the chip's GPIO reservation mask. Fills `out` with up to
 * `max` distinct blocked pins so a refusal can name them, and returns how
 * many there were; a pin below zero is unassigned, not blocked. Zero is the
 * only result that lets a trial be put to a human - what an operator saw
 * during a trial that could not be driven is not evidence about the pin map.
 */
/* Comma-join integers into `out` for a JSON array body, e.g. "4,7,-1".
 * Truncates rather than overruns and always NUL-terminates; returns how many
 * were written, so a caller can notice it lost some. */
int pl_join_ints(char *out, size_t n, const int *v, int count);

/* The same, for the set bits of a pin mask, lowest first. */
int pl_join_bits(char *out, size_t capacity, unsigned long long bits);   // namecheck: ok pl_ is logic.c's prefix

int pl_unusable_pins(const int *pins, int n, unsigned long long reserved,
                     int *out, int max);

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

/* How many times a slice may fail to be driven before the search gives up on
 * it. Three, because the one real cause is a blink task from the previous
 * question that has not finished letting go yet, and that clears in one
 * period - a bound big enough to ride that out and small enough that a pin
 * which genuinely cannot be driven does not stall the run. */
#define PL_BISECT_DRIVE_TRIES 3

typedef struct {
    int lo, hi;                                 /* window still in play */
    int tlo, thi;                               /* slice being driven now */
    int slo[PL_BISECT_DEPTH], shi[PL_BISECT_DEPTH];
    int nstack;
    int found;                                  /* index, or -1 */
    int asked;                                  /* questions spent */
    int undriven;                               /* drives that never started */
    bool stuck;                                 /* ...and gave up */
    bool exhausted;
} pl_bisect_t;

void pl_bisect_begin(pl_bisect_t *b, int lo, int hi);
/* The slice to drive next. False means the search is over - read the result. */
bool pl_bisect_ask(pl_bisect_t *b, int *lo, int *hi);
void pl_bisect_say(pl_bisect_t *b, bool responded);

/* The slice pl_bisect_ask() handed out was never actually driven, so no
 * question was asked about it and there is no answer to score.
 *
 * An unobserved slice re-enters the search instead of leaving it: the same
 * slice is offered again, up to PL_BISECT_DRIVE_TRIES times, and after that
 * the search is `stuck` rather than concluding an absence it never tested. */
void pl_bisect_undriven(pl_bisect_t *b);

/* True when the search ended because a slice could not be driven at all.
 * Distinct from an ordinary -1: "nothing lit the panel" is a finding, and
 * "this could not be tried" is not one. */
bool pl_bisect_stuck(const pl_bisect_t *b);

int  pl_bisect_result(const pl_bisect_t *b);

/* Can this pin be tried as a backlight? Excluded: an actively-driven pin,
 * a mid-rail divider, or a pin tied hard to a rail (a gate pull-down also
 * reads "analog" near 0 mV and is NOT excluded).
 *
 * Admission is a tier (pl_bl_tier_t below), not a boolean: "held_low"
 * alone mis-excluded a real backlight (7" board GPIO2), digitally
 * identical to a grounded pin. `mv_up` separates them - a passive
 * pull-down lifts partway; -1 (no ADC) must never exclude. Safety picks
 * the tier, likelihood only ranks within one. Numbers, derivation:
 * ~/research/probe-logic-h-code-diet-2026-09-17.md#1. */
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

/* Above how many claimed pins the loaded fraction of a board file's map is
 * worth reading. DETECTION-STRATEGY.md section 6 measures it: against the
 * fourteen unrelated loaded pins the NM-EPD-420 really presents - its own SD,
 * LoRa, battery-divider and codec buses - a map of eight pins or fewer is
 * identified 10% of the time and one of sixteen or more 39% of the time.
 * Below the bound the observation does not contain the answer, so a sparse
 * map measuring badly is not evidence against that map. @req HW-4 */
#define PL_INVENTORY_DECIDES_PINS 8

/* True when a map is dense enough for that fraction to mean anything. The
 * two-mechanism split of DETECTION-STRATEGY.md section 1 as one predicate:
 * false is what sends a board file to be tried on its name instead. */
bool pl_inventory_decides(int claimed_pins);

/* Mid-rail band, in millivolts. Below this a damped pin is still at ground. */
#define PL_DIVIDER_FLOOR_MV 250
#define PL_DIVIDER_CEIL_MV  2900

/* Which buses this build can put a pixel on. RGB is a real corpus bus
 * (16.2%, 42 boards) and must be scored, not excluded - excluding it once
 * mis-ranked a real RGB panel as a wrong SPI one, since the right answer
 * wasn't in the set being ranked. Drivability is a die property, not an
 * image one: `SOC_LCD_RGB_SUPPORTED` (LCD_CAM) exists only on the S3, so
 * a classic ESP32's refusal names the real reason. QSPI/MIPI-DSI/I2C stay
 * undrivable everywhere. Incident: ~/research/probe-logic-h-code-diet-2026-09-17.md#2. */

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

/* The ranking cannot tell an off-bus board from an on-bus one - two tried
 * statistics both failed on the real corpus (raw score mis-ranked 3
 * boards; loaded-pin fraction called every complete RGB map a 100% SPI
 * fit) and no third exists: PROBING.md section 4 - a panel's inputs are
 * high impedance, so loading ranks and never decides the bus. Only a
 * matched board file can, so the refusal rests on that, never a ranking
 * heuristic. Detail: ~/research/probe-logic-h-code-diet-2026-09-17.md#3. */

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

/* Not an efuse value: OR'd into pkg_ver by a caller that has seen UART0
 * input this boot (pl_native_usb_relaxed below), so every scoring and tuple
 * check frees 19/20 exactly where probe_pin_is_dangerous() does. */
#define PL_PKG_USB_RELAXED  0x10000u

bool pl_pin_reserved(pl_chip_t chip, unsigned pkg_ver, int gpio);

/* Native USB D-/D+ (19/20) stay reserved chip-wide (pl_pin_reserved above)
 * except for one narrow, session-scoped case: once real input has arrived
 * over UART0 this boot, a bridge chip is proven to exist, so 19/20 no
 * longer need protecting. Kept apart from pl_pin_reserved() so that stays
 * pure over chip identity alone - PROBING.md 3.3 has the rest. */
bool pl_native_usb_relaxed(pl_chip_t chip, bool uart0_input_seen, int gpio);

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

/* ---- an ADC reading the probe is allowed to believe ---------------------
 * @req HW-12
 *
 * A calibrated conversion can come back above the supply: the scheme is
 * fitted inside the converter's characterised range, and an internal pull
 * parks a pin well past it. A pad cannot exceed its own rail, so such a
 * number is not a measurement. `ceil_mv` is the part's maximum supply, not
 * its nominal one. Returns the reading, or -1 - which is what "not measured"
 * is everywhere else in this firmware, and stays here.
 */
int pl_adc_mv_checked(int mv, int ceil_mv);

/* The two windows that call a pin analog: parked mid-rail under the
 * pull-down, or pulled up and still short of the rail. -1 is "not measured"
 * and a load may never be inferred from one - the window floors are what
 * enforce that, so neither may be lowered to zero. @req HW-12 */
bool pl_mv_says_analog(int mv_dn, int mv_up);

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

/* On RGB the host restates frame geometry every pixel, so almost every wrong
 * guess is *visible* (unlike SPI/i80), in the hierarchy pl_rgb_saw_t below
 * names - which is about the timing, not about the panel lacking a
 * controller (pl_panel_init_t). Two boards in one
 * family differ only in pclk pin, otherwise identical - only "nothing at
 * all" distinguishes them, which is why the question vocabulary must carry
 * exact descriptions, not generic "flash/nothing". Timing is generated,
 * corrected from what the operator describes. Detail:
 * ~/research/probe-logic-h-code-diet-2026-09-17.md#4. */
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
 * and an RGB panel cannot be driven without one - nothing on this bus reads a
 * geometry back off the glass. */
pl_rgb_timing_src_t pl_rgb_timing(int w, int h, pl_rgb_timing_t *out);

/* ---- when a question about the glass can be answered --------------------
 * @req HW-26
 *
 * Answer the instant a draw is issued and you describe the previous frame;
 * nothing tells that apart from a considered answer.
 *
 * The panel term is derived - a frame is (h_res + blanking) * (v_res +
 * blanking) pixel clocks, and the second is the first certainly all new. The
 * transport term, console to browser to eye, is NOT measured:
 * PL_SETTLE_MIN_MS is a provisional floor under it, not a constant standing
 * in for it.
 */
#define PL_SETTLE_MIN_MS 250

/* Two frames of `t`, floored at PL_SETTLE_MIN_MS. `t` NULL means no timing is
 * known - a bus that is not RGB, or a panel not yet up - and returns the
 * floor alone. */
int pl_settle_ms(const pl_rgb_timing_t *t);


/* ---- what an RGB panel's controller needs before it will scan -------------
 * @req HW-24
 *
 * "An rgb panel has no controller" is true of a pure TCON (ST7262) and false
 * of ST7701 and GC9503, which scan only once a register init has arrived over
 * a separate 3-wire SPI bus. Evidence:
 * research/rgb-st7701-init-requirement.md.
 *
 * Classified from the controller string the corpus already carries, because
 * that is the only fact available before anything is driven. */
typedef enum {
    PL_PANEL_INIT_UNKNOWN = 0, /* the corpus never named a controller */
    PL_PANEL_INIT_NONE,        /* a pure RGB TCON - nothing to send */
    PL_PANEL_INIT_SPI3,        /* needs a register init over 3-wire SPI */
} pl_panel_init_t;

pl_panel_init_t pl_panel_init_kind(const char *controller);

/* Whether a map's init_spi[3] (cs, sck, mosi) is three usable GPIOs. False
 * for an unsourced bus and for one behind an IO expander - both are reasons a
 * candidate cannot be brought up, and the caller tells them apart by reading
 * the pins. */
bool pl_panel_init_pins_usable(const signed char *init_spi);

/* Whether this build carries an init for `controller`: the ST7701 sequence
 * components/board_io/board_io_st7701.c sends (@req HW-31). GC9503 has none yet. */
bool pl_panel_init_sendable(const char *controller);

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
    /* @req HW-25
     * Line-level artifacts, added after a 2026-09-18 bring-up where a board
     * was scanning a recognisable pattern with "every other line in a
     * different color" and no option said so. These are phase faults rather
     * than the sync and porch faults above - corrected by moving the clock
     * edge and the line length, not the frame. */
    PL_RGB_SAW_ALT_LINES,     /* every other line wrong - line-length phase */
    PL_RGB_SAW_LINES,         /* fine line structure over the picture */
    PL_RGB_SAW_NOISE,         /* snow with no pattern - parity with rgb.scan */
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

/* @req HW-4 - a band (observed on real 7" glass) means the panel and host
 * disagree where a FRAME starts: a wrong porch OR a wrong resolution, same
 * symptom. Rungs below (pl_rgb_band_t) try the declared size's own porches
 * first, then the resolution, then a DE/VSYNC swap (panel still scans -
 * why this reads as a band, not nothing), then sync idle levels - counted
 * separately from pl_rgb_correct's own rungs, since a DE/VSYNC swap is a
 * pin-map change the scan phase can't discriminate. Incident and fix:
 * ~/research/rgb-band-fix.md, ~/research/probe-logic-h-code-diet-2026-09-17.md#5. */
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

/* @req HW-22 - a rough shape asked for before any pin is driven, a fact
 * replacing a guess (real 2026-09-14 incident: a wrong declared resolution
 * was found only several questions into the band ladder). Free text, not a
 * fixed choice ("4 inches" and "800x480" are both real, non-interchangeable
 * answers), trusted only as an exact "WxH" match against the corpus's five
 * RGB_SIZES - a diagonal guess risks seeding the wrong size, an exact match
 * either recognises the number or contributes nothing. Goes through
 * pl_rgb_timing same as any candidate's own width/height. */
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

/* The four control pins are a *combination* (one question settles all
 * four); the sixteen colour lines are independent facts a stripe pattern
 * names in one draw once scanning. Doing the four first is smaller (only
 * 16 distinct control tuples across 42 RGB boards), safer (4 outputs
 * instead of 20), and works where the corpus doesn't: colour wiring
 * within a tuple varies only in ORDER. Detail:
 * ~/research/probe-logic-h-code-diet-2026-09-17.md#6. */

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

/* Splits the colour bus in half for a scan test that answers a CHANGE
 * question, not a level (PROBING.md rule 4 - a static level can't tell
 * scanning from dead): one byte pulls up, the other down, swapped
 * ~2x/sec. Split at the byte the two phases are 0x00FF/0xFF00 - saturated
 * blue/yellow in RGB565, so a backlight (brightness) change can't be
 * mistaken for this (colour); a ~45 kOhm pull can't short anything real.
 * `data` is bus order; pins past sixteen alternate between halves.
 * Detail: ~/research/probe-logic-h-code-diet-2026-09-17.md#7. */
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

/* Places every one of `matched`'s `n_matched` candidate indices at the front
 * of `order`, best score first, and returns how many were placed (capped at
 * `max_order`). An index whose own score is negative is skipped, and a
 * repeated index is only placed once.
 *
 * The promotion a pin-inventory match earns: ahead of the harvested corpus,
 * but only among themselves - `score` is untouched, and unranked entries
 * still fall through to whatever ranks the rest. Ties keep `matched`'s own
 * order. @req HW-4 */
int pl_promote_matched(const int *matched, int n_matched, const int *score,
                       int *order, int max_order);

/* ---- acting on a colour fault, and on an offset -------------------------
 * @req HW-4
 *
 * `drive[k]` is the GPIO the host puts RGB565 bit k on; `wire[j]` the GPIO the
 * panel reads its bit j from (5 blue, 6 green, 5 red, LSB first); -1 none. A
 * panel bit with no driven line reads 0. */
typedef enum {
    PL_HUE_BLACK = 0, PL_HUE_RED, PL_HUE_GREEN, PL_HUE_BLUE, PL_HUE_YELLOW,
    PL_HUE_CYAN, PL_HUE_PURPLE, PL_HUE_WHITE, PL_HUE_N,
} pl_hue_t;

/* 0xRRGGBB of RGB565 `v` driven on `drive` and read on `wire`. */
unsigned pl_rgb565_through(unsigned v, const signed char *drive,
                           const signed char *wire);
/* The colour name a person gives 0xRRGGBB. */
pl_hue_t pl_hue_of(unsigned rgb888);
/* Answer value and label for the leftmost-stripe question; never NULL below
 * PL_HUE_N. */
const char *pl_hue_value(int h);
const char *pl_hue_label(int h);

/* A data order to try instead of `drive`, and what it is called. */
typedef struct {
    signed char data[16];
    const char *why;    /* "the red and blue lines are swapped", or an alt id */
    int alt;            /* index into the caller's alternatives, or -1 */
} pl_colour_fix_t;

#define PL_COLOUR_FIX_MAX 8

/* Every correction under which `expected` drawn on `drive` looks `seen`,
 * cheapest first: the caller's `alts` (maps on file sharing this bus, in its
 * order), then red/blue swapped, then the bytes swapped, then each channel's
 * lines reversed. `n_alts` rows of 16. Returns how many were written. */
int pl_colour_explain(const signed char *drive, const signed char (*alts)[16],
                      const char *const *alt_ids, int n_alts,
                      unsigned expected, pl_hue_t seen,
                      pl_colour_fix_t *out, int max);

/* ---- where the picture lands ------------------------------------------- */

/* Pixels in `mm` on a w x h panel of diagonal `diag_mm`; 0 diag is ~165 dpi. */
int pl_mm_to_px(double mm, int w, int h, int diag_mm);

/* Moves an RGB picture `dx` px left (negative: right) and `dy` px up by taking
 * back porch and giving it to the front porch. False, changing nothing, when a
 * back porch would go below 1. */
bool pl_rgb_shift(pl_rgb_timing_t *t, int dx, int dy);

/* ---- a pin map sent for one lamp step (HW-86) ---------------------------- */

#define LAMP_POWER_MAX 4   /* pwr='s 1 to 4 pairs (HW-83) */

/* A setup line's display keys, staged by `lamp map`. Pins -1: none. */
typedef struct {
    char id[40], controller[16];
    pl_bus_t bus;
    int width, height, data_width;
    int signals[8], data[16], init_spi[3];   /* signals: the setup line's sig */
    int power[LAMP_POWER_MAX][2], power_count;   /* gpio, level */
    bool invert, backlight_active_low, swap_xy, mirror_x, mirror_y, bgr, swap_bytes, rgb_set;
    int gap[2];   /* the controller window's x, y offset */
    pl_rgb_timing_t rgb;
    char ignored[96];   /* keys kept out, comma-separated */
} lamp_map_t;

void lamp_map_clear(lamp_map_t *map);
/* One `key=value`: stored, or kept out as ignored; why it is refused, or NULL. */
const char *lamp_map_word(lamp_map_t *map, const char *key, const char *value);
/* ctrl, bus and sig are staged: enough to bring the map up. */
bool lamp_map_ready(const lamp_map_t *map);
/* Every GPIO the map drives or holds: bus, data, init bus, power enables. */
unsigned long long lamp_map_pins(const lamp_map_t *map);

/* ---- an XPT2046 resistive touch controller (HW-87) ----------------------- */
/* @req HW-87 begin */

/* Input-only pins: unsafe to drive, always safe to read with no pull. */
bool pin_read_only(pl_chip_t chip, int gpio);

/* One reading, 12-bit counts: pressure Z1 and Z2, then X (0xD0) and Y (0x90). */
typedef struct {
    int z1, z2, x, y;
} xpt2046_sample_t;

#define XPT2046_PRESSURE_MIN 400   /* the panel driver's CONFIG_XPT2046_Z_THRESHOLD */
#define XPT2046_EDGE 50            /* the panel driver drops X or Y this close to either rail */
#define XPT2046_MIN_SPAN 400       /* panel/main/xpt2046_fit.h XPT_MIN_SPAN */

/* Z1 + 4095 - Z2 under the threshold. A line stuck at either rail reads Z1 == Z2, which is never at rest. */
bool xpt2046_at_rest(const xpt2046_sample_t *sample);
/* At or above the threshold with X and Y inside the rails. */
bool xpt2046_pressed(const xpt2046_sample_t *sample);

typedef enum {
    XPT2046_PRESENT = 0,
    XPT2046_SILENT,          /* under three quarters at rest while untouched: no controller, or a stuck line */
    XPT2046_NOT_PRESSED,     /* under half pressed while held */
    XPT2046_NOT_RELEASED,    /* under three quarters at rest after letting go */
} xpt2046_verdict_t;

/* Samples in each phase that read at rest (idle, released) or pressed (held), and how many were taken. An INT
 * candidate's levels tally the same way, high at rest and low pressed: it follows the panel when that verdict is present. */
typedef struct {
    int idle_at_rest, idle_count, held_pressed, held_count, released_at_rest, released_count;
} xpt2046_tally_t;

/* A CS answers when at least three quarters of its idle samples are at rest. */
bool xpt2046_answers_at_rest(const xpt2046_tally_t *tally);
xpt2046_verdict_t xpt2046_verdict(const xpt2046_tally_t *tally);
const char *xpt2046_verdict_name(xpt2046_verdict_t verdict);

/* The frame the probe draws in and hands on: configured width and height, then its swap and mirrors. */
typedef struct {
    int width, height;
    bool swap_xy, mirror_x, mirror_y;
} xpt2046_frame_t;

/* The panel's fit (panel/main/xpt2046_fit.h xpt_cal_t, NVS tcx0 tcx1 tcy0 tcy1 tcsw): raw at native x 0 and w-1, y 0 and h-1. */
typedef struct {
    int x0, x1, y0, y1, swap;
} xpt2046_fit_t;

/* One tap: the configured point it was asked at, the raw counts it read. */
typedef struct {
    int target_x, target_y, raw_x, raw_y;
} xpt2046_tap_t;

/* Four corner taps to the panel's native-frame fit; false when they do not split into two columns and two rows,
 * the two pairs along an axis disagree by as much as they move, or a span is under 400 counts. */
bool xpt2046_corner_fit(const xpt2046_frame_t *frame, const xpt2046_tap_t taps[4], xpt2046_fit_t *out);
/* @req end */
