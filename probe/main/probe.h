/*
 * Probe internals shared between the boot-time report and the console.
 *
 * Two seams matter here, and they are the same seam twice:
 *
 *   - output goes to a *sink*, not to printf, so the identical report can be
 *     read over Bluetooth or WiFi later without touching a report function;
 *   - a question to the human goes to an *asker*, not to the console, so the
 *     identical question can be answered by a typed value now, by a button in
 *     the flashing page, and by a tap on the panel once we can draw one.
 *
 * A question carries its own options and a hint of how to show them, so a host
 * can render real controls while knowing nothing about the probe's command
 * set. The value is always typeable, which is what keeps a plain serial
 * terminal a first-class client rather than a degraded one.
 */
/* @req HW-3 begin */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_adc/adc_oneshot.h"

#include "board_fp.h"
#include "logic.h"

struct probe_board_s;

/* Which silicon this is, as the decision layer names it. Read off the chip
 * rather than off the build, because one of the answers it feeds - whether an
 * rgb panel can be driven at all - is a fact about the die. */
pl_chip_t probe_chip_kind(void);

/* One line of report output. */
typedef void (*probe_sink_fn)(const char *line);

void probe_emit_set(probe_sink_fn sink);   /* NULL restores stdout */
size_t probe_stack_headroom(void);   /* least free stack this task has seen */
void probe_emitf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* A choice. `value` is what comes back over the wire and what a person can
 * type; `label` is what a person reads. Keeping them separate is what lets the
 * label be a sentence without making the answer a sentence. */
typedef struct {
    const char *value;
    const char *label;
} probe_option_t;

/* How the question is best shown. A hint, not an instruction - a terminal
 * ignores it entirely. */
typedef enum {
    PROBE_UI_BUTTONS,   /* a few choices, all worth seeing at once */
    PROBE_UI_SELECT,    /* many choices, better folded into a drop-down */
} probe_ui_t;

/* Ask the operator something the hardware cannot answer for itself. Returns
 * the chosen option's index, or -1 if nobody answered in time. */
typedef int (*probe_ask_fn)(const char *id, const char *question, probe_ui_t ui,
                            const probe_option_t *opts, size_t n, int timeout_ms);

/* A free-text answer, for facts the operator reads rather than chooses. */
int probe_ask_line(const char *id, const char *question, char *out, size_t n,
                   int timeout_ms);

/* @req HW-26
 * The glass has just been asked to change; hold the next question back until
 * it can honestly be answered, and discard anything typed in the meantime.
 * Called by the draw paths, not by the stages that ask - a stage knows what it
 * wants to ask, and only the draw knows when the panel was disturbed.
 * `ms` is pl_settle_ms() for the timing actually in use. */
void probe_ask_settle_after(int ms);

void probe_ask_set(probe_ask_fn asker);    /* NULL restores the console asker */
/* Returns the chosen option's index, or -1 when no usable answer came back.
 *
 * @req HW-25 - -1 now covers two cases and callers want the same thing from
 * both. Besides a timeout it means the operator took the "none of these"
 * escape this appends to every list: the run then holds no answer to the
 * question, which is the honest state, and `{"t":"unrepresented"}` carries
 * what they typed instead. logic.h's pl_ask_escape_* block says why. */
int  probe_ask(const char *id, const char *question, probe_ui_t ui,
               const probe_option_t *opts, size_t n, int timeout_ms);

/* Reports. Each is safe to run again at any time, which is what makes them
 * usable as menu actions and console commands as well as boot-time output. */
void probe_report_board(void);
void probe_report_efuse(void);
void probe_report_boards(void);            /* the generated board table */

/* Scans. Both return the number of devices that answered, or -1 if the pins
 * are unusable on this chip. */
int probe_scan_i2c(void);                  /* every safe candidate pair */
int probe_scan_i2c_pins(int sda, int scl); /* one named bus */
/* The switched supply rail this run holds on: never observed, pulled or released again. @req HW-79 */
void probe_rail_hold(int gpio, int level);
int probe_rail_held(int *level);   /* level: NULL, or where its level goes */
/* @req HW-83. The held rail and the shown map's power enable as `pwr=`'s text ("" none); false when it did not fit. */
bool probe_power_enables(char *out, size_t size);
/* The power enable the map now up drives (HW-78), or -1; its level into *level. */
int probe_panel_power_driven(int *level);
/* rail [GPIO [high|low]] | rail hold GPIO [high|low] | rail release - rail.c. @req HW-79 */
void probe_rail_command(char *words);
/* step pins=G:L,... [hold=MS] [pairs=SDA/SCL,...] [control=G] - rail.c. @req HW-79 */
void probe_step_command(char *words);
/* touchrst rst=G pair=SDA/SCL [int=G] [level=0|1] - rail.c. @req HW-85 */
void probe_touch_reset_command(char *words);
/* lamp map KEY=VALUE ... | lamp [pins=G:L,...] [white=0|1] [hold=MS] - lamp.c. @req HW-86 */
void probe_lamp_command(char *words);
/* draw bars|stripes|corner|corners [hold=MS] - lamp.c. @req HW-92 */
void probe_draw_command(char *words);
/* The staged map up, oriented and inverted as its line says; false having said why. @req HW-86 */
bool probe_panel_up_map(const lamp_map_t *map);

/* @req HW-79 @req HW-84. The I2C pairs a step scans before and during its change. */
#define PROBE_PAIRS_MAX 4
typedef struct {
    int pins[PROBE_PAIRS_MAX][2], count;
} probe_pairs_t;
bool probe_pairs_parse(probe_pairs_t *pairs, char *value);   /* SDA/SCL,...; false past PROBE_PAIRS_MAX */
/* G[:L],... appended to pins/levels (level 1 when absent); false past `most` or when none. */
bool probe_pin_levels_parse(char *value, int *pins, int *levels, int *count, int most);
void probe_pairs_json(const probe_pairs_t *pairs, char *out, size_t size);   /* [SDA,SCL],... for a record */
/* Each `key=value` word handed to `take`; false at the first without `=` or that `take` refuses. */
typedef bool (*probe_word_t)(void *target, const char *key, char *value);
bool probe_words_parse(char *words, probe_word_t take, void *target);
/* Why a step may not drive `gpio` (a pin of `pairs`, reserved, a boot strap, driven by another chip), or NULL. */
const char *probe_step_pin_refused(int gpio, const probe_pairs_t *pairs);
/* Makes the change (apply) or undoes it; on apply, the GPIOs it now drives, which no reading pulls. */
typedef unsigned long long (*probe_change_t)(void *context, bool apply);
typedef struct {
    char changed[160], came_back[160], kept_before[32], kept_during[32];   /* JSON list bodies */
    bool returned;
} probe_effect_t;
/* Every pin read twice and the pairs scanned, the change held `hold_ms`, read and scanned, undone, read again. */
void probe_effect_measure(const probe_pairs_t *pairs, int hold_ms, probe_change_t change, void *context,
                          probe_effect_t *out);

/* @req HW-84. A pair measured and clocked as i2cscan clocks it, for register access (expander.c). */
typedef struct {
    int sda, scl, half_us;
    bool failed;               /* a released line never came back */
} probe_i2c_bus_t;
const char *probe_i2c_open(probe_i2c_bus_t *bus, int sda_gpio, int scl_gpio);   /* why it refused, or NULL */
bool probe_i2c_read(probe_i2c_bus_t *bus, uint8_t address, int register_byte, uint8_t *out, int count);   /* -1: none */
bool probe_i2c_write(probe_i2c_bus_t *bus, uint8_t address, const uint8_t *bytes, int count);
bool probe_i2c_answers(probe_i2c_bus_t *bus, uint8_t address);
const char *probe_i2c_expander(probe_i2c_bus_t *bus, uint8_t address);   /* AW9523, TCA9555, PCA9554 or NULL */
void probe_i2c_close(probe_i2c_bus_t *bus);   /* both lines released as inputs */
/* expander [clear | sda=S scl=C addr=A chip=K pin=N level=L [hold=MS] [pairs=...]] - expander.c. @req HW-84 */
void probe_expander_command(char *words);
void probe_expander_boot(void);   /* a switch the last boot never finished blacklists its pin */
/* One pair, internal pull-ups only, measured, slow and repeated; one {t:i2cscan} record. Returns the
 * addresses kept, or -1 when the lines refused or the result was not plausible. @req HW-80 */
int probe_i2c_scan_pair(int sda_gpio, int scl_gpio);
/* Same, but also reports which addresses answered, for callers that want to
 * go on and talk to them. */
int probe_scan_i2c_pins_collect(int sda, int scl, uint8_t *out, int max);

/* Panel and touch. The only part of the probe that must ask a person, because
 * the display bus cannot be read back. */
void probe_panel_test(const char *board_id);   /* NULL/"" picks, or asks */
void probe_panel_offer(void);                  /* the boot-time path to a lit panel */

/* Guided bring-up: ordered stages, each narrowing what the board could be,
 * measuring first and asking only what measurement cannot decide. */
void probe_flow_run(void);

/* Work out a board that is in no board file: measure every pin, rank the
 * reference pin maps against what was measured, then try them in order and
 * let the panel be the judge. */
bool probe_discover(void);   /* true if a map lit the panel; leaves it up */
struct probe_candidate_s;
bool probe_panel_up_candidate(const struct probe_candidate_s *c);

/* Bring an rgb panel up on its four control pins alone - pclk, DE, hsync and
 * vsync - with the sixteen colour lines left unrouted.
 *
 * `sig` is the candidate layout: de, vsync, hsync, pclk. The timing has to be
 * set with probe_panel_rgb_timing() first, exactly as for a full trial, and
 * the run's proved backlight is inherited rather than restated.
 *
 * This is the smaller half of the rgb search. A panel scans on those four and
 * on nothing else; the sixteen decide what appears once it does. So one
 * question - is anything at all happening on the glass - settles all four at
 * once, and it settles them while four pins are driven rather than twenty. */
bool probe_panel_rgb_control(const char *id, const signed char *sig,
                             int width, int height);
/* The controller and 3-wire init bus the next four-pin scans send first
 * (a candidate's own); NULLs for a bare corpus tuple. @req HW-31 */
void probe_panel_rgb_control_init(const char *controller,
                                  const signed char *init_spi);

/* True only once rgb.go was asked this run and answered yes. A decline and
 * a timeout both read false: a timeout is not consent. Every rgb bring-up a
 * discovery path makes is refused while this is false. @req HW-8 */
bool probe_rgb_consented(void);
bool probe_rgb_consent(void);   /* asks rgb.go once a run; the answer */

/* Pins this run must never give full drive to, whatever map names them: a
 * BUSY or touch INT a board file in contention names, and any pin measurement
 * caught being driven. Set by the discovery run; read by every bring-up and
 * by the backlight search. @req HW-8 */
void probe_panel_never_drive(unsigned long long mask);
bool probe_pin_never_drive(int gpio);

/* Primitives the flow drives. */
bool probe_panel_up(const struct probe_board_s *b);
bool probe_pins_known(const struct probe_board_s *b);
bool probe_fill(uint16_t colour);
bool probe_bars(void);
/* 16 stripes, one per data bit - a dead wire shows as a black stripe whose
 * position is its bit number. */
bool probe_bit_stripes(void);
bool probe_mark_corner(int corner, uint16_t colour);   /* 0=TL 1=TR 2=BL 3=BR */
void probe_set_rotation(bool swap_xy, bool mirror_x, bool mirror_y);

/* Whether this run has a backlight verdict yet, and how to go back and get
 * one when a later stage produces evidence the search did not have.
 *
 * The search can fail and the lamp can still be found, because the operator
 * goes on looking at the panel. Two things count as evidence: they volunteer
 * that it came on, or they report a blank screen at a stage that cannot mean
 * anything on an unlit panel. Both call probe_backlight_retry(), which
 * reconsiders only the pins this run has a reason to suspect - the map that
 * was being driven, and the pins the first pass set aside for measuring like
 * ground - and runs at most once per session. `hint` is a pin the caller
 * suspects specifically, or -1. True means a backlight was found, in which
 * case everything judged on a dark screen is worth judging again. */
bool probe_backlight_known(void);

/* Nothing left to find: the pin is known, or the operator said this panel
 * has no lamp. What the standing "the BACKLIGHT just came on" option is
 * counted off, and what probe_backlight_retry() refuses on. @req HW-4 */
bool probe_backlight_settled(void);
void probe_backlight_set_lampless(bool lampless);
/* Lit, and no pin turns it off: settled with no pin to hold. @req HW-76 */
void probe_backlight_set_always_on(const char *why);
bool probe_backlight_retry(const char *reason, int hint);

/* The lamp this run has proved, and the level that lights it.
 *
 * Once a pin has been driven and the panel has been seen to light, that pin is
 * the run's backlight - not the pin whichever candidate map happens to declare
 * next. Holding the map's declared pin instead put the screen back into the
 * dark immediately after the search had got it lit, and every answer after
 * that was given about a panel nothing was lighting. So every path that lights
 * a panel asks here first, and only falls back to the map when this says the
 * lamp is still unknown. Returns false when there is no verdict yet. */
bool probe_backlight_verdict(int *pin, int *level);
/* Record one. Called wherever a pin is proved to be the lamp. */
void probe_backlight_set_verdict(int pin, int level, bool late);

/* Record the pins a map is about to drive, so "the backlight just came on"
 * has a specific field to look in rather than starting a blind search over
 * again. Called from probe_panel_up - every path to a lit pin goes through it,
 * and the map's own backlight pin, the one reported as
 * {"t":"roles",...,"backlight":N}, goes to the front of that field. */
void probe_backlight_note_driven(const struct probe_board_s *b);

/* Colour faults. bgr and byte-swap are creation-time and need a reapply;
 * invert and gap are runtime ops. */
/* Which sig slot holds the backlight - it differs by bus. */
int probe_backlight_slot(const struct probe_board_s *b);
void probe_panel_colour_opts(bool bgr, bool swap_bytes);
bool probe_panel_bgr(void);

/* Mounts NVS. Nothing else in this firmware needs a key-value store, so it
 * was never mounted, and every run ended with
 * "cannot open NVS (ESP_ERR_NVS_NOT_INITIALIZED)" - the one line that says
 * the result of the whole run was thrown away. Called once at startup. */
bool probe_handoff_init(void);

/* Stores this run's result in NVS, where an application flashed afterwards
 * finds it. The namespace and keys are a contract with panel/. */
bool probe_handoff_write(const probe_board_t *b, bool bgr, bool swap_bytes,
                         bool invert, bool mirror_x, bool mirror_y,
                         int touch_sda, int touch_scl);
bool probe_panel_swap_bytes(void);
void probe_panel_bus_opts(int pclk_hz, bool pclk_neg, bool dc_data_low,
                          int width_override);
/* The timing the next rgb panel is built with, or NULL to seed it from the
 * candidate's declared resolution.
 *
 * On an rgb bus the timing IS the driver - nothing on the far end holds a
 * window, so the host restates the whole frame geometry on every pixel - which
 * makes this the thing the operator's description corrects. Setting it needs
 * the bus rebuilt, like the colour options above and for the same reason. */
void probe_panel_rgb_timing(const pl_rgb_timing_t *t);
/* The timing the panel that is up actually came up on - corrections included.
 * False before any rgb panel has started. This is what has to be carried to
 * the next firmware: on this bus nothing on the far end holds the geometry,
 * so a board handed the generated default where a corrected timing was needed
 * comes up showing exactly the fault the correction removed. */
bool probe_panel_rgb_used(pl_rgb_timing_t *out);
/* The init bus the panel that is up was brought up with, and whether an init
 * was sent on it (@req HW-31). */
bool probe_panel_init_spi(int out[3]);
/* Try the known causes of a lit-but-blank panel, one at a time. */
void probe_panel_swap_halves(bool on);
/* Whether the bus is up with its two data halves exchanged - the rescue's
 * first rung, kept when it is the one that worked. */
bool probe_panel_halves_swapped(void);
/* Which init sequence to send, overriding the controller the map declares.
 * 0 auto (the declared controller), 1 ili9341, 2 ili9488, 3 ili9488 IPS,
 * 4 st7789, 5 st7796, 6 gc9a01. Only the rescue ladder sets this: trying a
 * deliberately different controller is a technique, and it is a rescue rather
 * than the normal path. */
void probe_panel_driver_override(int which);
bool probe_rescue_white(void);
bool probe_panel_reapply(void);
void probe_panel_invert(bool on);
void probe_panel_gap(int x, int y);
/* The window gap the geometry step settled on (spi/i80), 0,0 if none. */
void probe_refine_gap(int *x, int *y);
/* The board file whose id `b` carries, else `b` (handoff.c). */
const struct probe_board_s *probe_file_for(const struct probe_board_s *b);

/* The refinement ladder run once pixels are on the glass. */
/* True when the backlight was found only after the pin maps had started being
 * tried, so the maps tried before it were judged on an unlit panel. */
bool probe_backlight_found_late(void);

/* Returns true when the colour test found a uniformly white panel and the
 * backlight had only just been discovered - meaning the last thing that
 * changed was the lamp, not the bus, and the maps need judging again with the
 * panel lit. */
bool probe_refine(void);
/* Name the individual data line that is wrong, using the stripe pattern. */
void probe_diagnose_bus(void);

/* @req HW-4. The sixteen bit-stripes drawn on the panel that is up, and what
 * the operator says of their order. Four solid bars cannot see two lines
 * swapped inside a channel or a channel reversed; these can, down to the
 * lines bright enough to see. `group` is 0 blue, 1 green, 2 red for
 * REVERSED. UNDRAWN when the panel refused the draw. */
typedef enum {
    PROBE_STRIPES_OK,
    PROBE_STRIPES_REVERSED,
    PROBE_STRIPES_ORDER,
    PROBE_STRIPES_JUMBLED,
    PROBE_STRIPES_STOP,
    PROBE_STRIPES_UNDRAWN,
} probe_stripes_t;
probe_stripes_t probe_stripes_ask(int *group);
/* Bisect the free pins to find panel reset, using a drawn picture as the
 * thing that breaks. */
void probe_find_reset(void);
void probe_drive_low(const int *pins, int n);
void probe_release(const int *pins, int n);
void probe_release_one(int gpio);
/* Drives one pin at the weakest drive strength and reads the pad back to see
 * whether it actually went there. False means it did not - the pin has been
 * released and struck off for the run - and is the only honest answer to "is
 * something else driving this?" that does not need a second instrument.
 * Not for a pin the LCD peripheral is clocking: nothing here can sample a
 * pixel clock, which is why the four control pins are checked before they are
 * handed over rather than while they are running. */
bool probe_drive_checked(int gpio, int level);
bool probe_pin_struck(int gpio);

/* Polls a BUSY pin until it deasserts (or the real, seconds-scale HW-23 cap
 * runs out) - a panel-refresh wait on the panels own clock, never the
 * probe_ask() human-response timeout. busy_gpio < 0 is a no-op success. */
bool probe_wait_busy_deassert(int busy_gpio, bool active_high);
int  probe_panel_width(void);
int  probe_panel_height(void);
const struct probe_board_s *probe_panel_board(void);
bool probe_touch_open(int sda, int scl, bool swap_xy, bool mirror_x, bool mirror_y);
bool probe_touch_wait(int *out_x, int *out_y, int timeout_ms);
void probe_touch_close(void);
void probe_touch_test(int seconds);
void probe_panel_down(void);
bool probe_panel_is_up(void);

/* Suggest a pin for a role the board file leaves unknown: eliminate what is
 * already in use and what the chip reserves, then rank what survives by how
 * often it has been seen. Declared here rather than in board_profiles.h so the
 * generated header stays pure data. */
struct probe_board_s;
void probe_pins_suggest(const char *role, const struct probe_board_s *b);

/* What a pin is actually doing right now, measured rather than declared:
 * "free" (follows an internal pull both ways), "held_high", "held_low",
 * "analog" (parked at mid-rail by a divider - reads as a logic level and is
 * not one), "unstable", "reserved" or "unusable". mv is -1 with no ADC. */
/* Everything one observation produces, not just the word it is filed under.
 *
 * The classification is lossy on purpose - the probe has to act on something -
 * but the loss is expensive offline: "analog at 0 mV" is a MOSFET gate behind
 * a pull-down and "analog at 597 mV" is a battery divider, and once both are
 * called "analog" no transcript can tell them apart afterwards. Two rules for
 * choosing backlight pins were written against the word and were wrong on real
 * hardware; the numbers that showed it were in the log by accident.
 *
 * These are the raw readings the classification is derived from, so a rule can
 * be re-derived from a recorded run instead of from another flash cycle. */
typedef struct {
    int digital_up, digital_dn;     /* the pin's level under each internal pull */
    int mv_up, mv_dn;               /* and what the ADC read under each */
    bool moved;                     /* changed while held: something drives it */
} probe_pin_reading_t;

/* Borrow an ADC unit handle. pins.c owns both; a second acquirer anywhere
 * would be refused by the driver and read -1 for the rest of the run, which
 * is the defect this replaces. False means the unit could not be acquired,
 * which has already been reported once. @req HW-12 */
bool probe_adc_unit(adc_unit_t unit, adc_oneshot_unit_handle_t *out);

const char *probe_pin_observe(int gpio, int *out_mv);
const char *probe_pin_observe_ex(int gpio, int *out_mv,
                                 probe_pin_reading_t *out);
/* The shared observer's primitives with this firmware's ADC owner, and its class letters as
 * the words above. @req HW-34 */
const bfp_hal_t *probe_pin_hal(void);
const char *probe_pin_word(char cls);
void probe_pins_observe_all(void);

/* Characterise a pin rather than name it: how stiff the external network is
 * (the digital comparator, every GPIO), what it is made of (the ADC, where
 * the chip has one), and how big it is (RC timing, every GPIO). -1 sweeps
 * every pin the chip does not reserve; a board file, where one is known,
 * annotates each record with the role it claims for that pin so a recorded
 * run can be scored against a netlist. Drives nothing: internal pulls only.
 * @req HW-12 */
void probe_pins_characterise(int only_gpio, const probe_board_t *board);
/* Why an internal pull must not be left on this pin in this direction, or
 * NULL when it is safe. Straps only - a pull left on one across a reset
 * changes the next boot rather than the current measurement. @req HW-12 */
const char *pinchar_pull_hazard(int gpio, bool pull_down);

/* Time every usable pin charging through an internal pull and then decaying
 * through nothing, and log the raw counts beside what the inventory already
 * concluded about that pin. Collects; it decides nothing and nothing reads it.
 * `state` is the 49-entry array of observe() words to pair each record with,
 * or NULL to observe each pin first. probe/test/pin_decay_replay.py turns a
 * captured transcript into the comparison. @req HW-12 */
typedef struct {
    int  float_cap_us;      /* 0 takes the built-in ceiling */
    int  trials;            /* 0 takes the built-in repeat count */
    int  pull_cap_us;       /* 0 takes the built-in ceiling */
    int  only_gpio;         /* < 0 sweeps every pin the chip does not reserve */
    bool descending;        /* pin 48 down to 0 rather than 0 up to 48 */
    /* @req HW-34. The fingerprint's sweep: no lines and no coupling phase; each pin's outcome
     * goes here instead. */
    void (*on_pin)(void *ctx, const bfp_decay_obs_t *obs);
    void *ctx;
    bool quick;             /* the identify scan: BFP_DECAY_CAP_US ceiling, one trial, no watch, one yield per pin */
    int  sid;               /* > 0 with on_pin: also print the raw scan as fpscan lines tagged with this */
    bfp_decay_scan_t *scan; /* out: the settings the sweep ran with and its die temperature (BFP_TEMP_NONE: no sensor) */
} probe_decay_opts_t;

void probe_pins_decay_sweep(const char **state, const probe_decay_opts_t *opts);

/* Find an I2C touch bus nobody wrote down: narrow to externally pulled-up
 * pins by measurement, then confirm by scanning them for a controller that
 * answers. probe_find_touch_int needs a finger, so it asks for one. */
void probe_find_touch_bus(void);
/* The last I2C bus that answered, if any. */
bool probe_last_i2c_bus(int *sda, int *scl);
/* The touch part that answered on it, up to its first space - "GT911",
 * "FT6236". Empty when nothing did, or when the only answer was an RTC. */
const char *probe_last_i2c_chip(void);
/* Name every board known to use this touch bus, aliases included. */
void probe_match_boards(int sda, int scl);
/* Match the board files against the measured pin inventory instead of against
 * a touch bus, so a board with resistive touch can still be identified - the
 * touch-bus match needs an I2C device to answer and such a board has none.
 * Reports what each file claims and what is actually on those pins. */
void probe_match_boards_by_pins(void);
/* The one board file whose every claimed pin measures as wired, if exactly one
 * did. Weaker evidence than a touch-bus match on purpose: it decides what is
 * tried first and nothing else - no refusal and no verdict rests on it. */
const struct probe_board_s *probe_pin_matched_file(void);
/* How many board files earn a trial ahead of the harvested corpus - those
 * that agreed on every claimed pin, plus those whose map is too sparse for
 * that test to decide (pl_inventory_decides). Can be more than one, unlike
 * probe_pin_matched_file() above which names one only when exactly one
 * agreed. */
int probe_pin_matched_count(void);
/* The n-th such file, 0 <= n < probe_pin_matched_count(). */
const struct probe_board_s *probe_pin_matched_at(int n);
void probe_find_touch_int(int seconds);

/* Pins that change while the panel is held are wired to touch, so they are
 * not display pins. Returns how many moved, or -1 if it was skipped. */
int probe_touch_moved(uint64_t *moved, int seconds);

/* @req HW-87. An XPT2046 on SPI: the console step, stage 7's try when the operator said there is touch and no
 * I2C part answered, and what the handoff writes for the panel. */
typedef struct {
    bool found, fitted;
    int chip_select, data_in, interrupt;   /* -1: none */
    xpt2046_fit_t fit;
} probe_xpt2046_t;

void probe_xpt2046_note_touch(uint64_t moved);   /* the operator said there is touch; these pins moved */
void probe_xpt2046_command(char *words);
bool probe_xpt2046_fallback(const xpt2046_frame_t *frame);
const probe_xpt2046_t *probe_xpt2046_result(void);
void probe_xpt2046_handoff(void);

/* True for a pin that must never be driven on the running chip. */
bool probe_pin_is_dangerous(int gpio);

/* True when this board has reset repeatedly without a run completing, which
 * is what driving a pin that resets the board looks like from the inside.
 * Everything that drives a pin must check this and decline. */
bool probe_safe_mode(void);

/* Usable, but with a consequence worth naming - straps and native USB.
 * Returns NULL when there is nothing to say. */
const char *probe_pin_caution(int gpio);

/* Console. dispatch() handles one line and is the whole command surface —
 * a different transport calls it directly and needs nothing else. */
void probe_console_dispatch(const char *line, probe_sink_fn reply);
/* on_ready runs inside the console task before it starts dispatching, so
 * anything that asks a question can do so without racing the dispatcher for
 * the answer. NULL to just take commands. */
void probe_console_start(void (*on_ready)(void));
/* True once a complete line has been read off real UART0, this boot - see
 * pl_native_usb_relaxed() in logic.h for why this matters. Never true on
 * classic ESP32 builds by way of being irrelevant there (pl_pin_reserved()
 * never reserved 19/20 on that chip in the first place). */
bool probe_console_uart0_input_seen(void);
/* The same for a line on the native USB-Serial-JTAG; never relaxes 19/20. @req HW-34 */
bool probe_console_usj_input_seen(void);
/* One preformatted line to the current sink, past probe_emitf's 1024-byte buffer. */
void probe_emit_line(const char *line);
/* `fingerprint [silicon|pins|decay|i2c|all|collect [order=down]]`: one record v2 line. @req HW-34 */
void probe_fingerprint(const char *what);

/* Say where the run is and what it is waiting on, without changing either.
 *
 * A host that attaches part-way through a session - which is the normal case
 * for the flashing page, because the installer holds the port for a second or
 * two after the write - has missed the lines that told it who this board is
 * and what question is on screen. There is no second chance at a line that
 * has gone past, so there has to be a way to ask. `!sync` is that way: it is
 * answerable at any moment, from the dispatcher and from inside an open
 * question alike, and it is never taken as an answer to anything. */
void probe_state_report(void);
/* Called by the guided run at its two ends, so `!sync` can say whether one is
 * under way. Nothing else should call it. */
/* The run number (0 before any run) and the stage it is in, which every ask,
 * answer and state line carries (@req HW-3). */
int probe_run_no(void);
void probe_stage_note(int n);
void probe_run_state_set(int active);

/* The report the board prints for itself at boot: stages 1 to 3, which
 * measure and match and ask nothing. Flash-and-read still works unattended
 * because of this; what it deliberately does not do is walk into stage 4 and
 * block on a question nobody is there to see. @req HW-3 */
void probe_boot_report(void);
/* @req end */
