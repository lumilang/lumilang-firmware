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
#include "board_io_orient.h"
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
bool probe_console_line_waiting(void);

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

/* Scans. Both return the number of devices that answered, or -1 if the pins
 * are unusable on this chip. */
int probe_scan_i2c(void);                  /* every safe candidate pair: the short list on each, then a full sweep if none answered */
int probe_i2c_candidates(int (*out)[2], int most);   /* the safe pairs probe_scan_i2c reads, into out; how many */
int probe_scan_i2c_pair(int sda, int scl); /* one named bus: the short list, then the full sweep if it was silent */
/* @req HW-80. "native_usb_console" when the console owns a pin of the pair, else NULL. */
const char *probe_i2c_skip_reason(int sda, int scl);
/* @req HW-80. The `reserved` i2cscan record, with `skipped` when the console is why. */
void probe_i2c_emit_reserved(int sda, int scl);
/* The switched supply rail this run holds on: never observed, pulled or released again. @req HW-79 */
void probe_rail_hold(int gpio, int level);
int probe_rail_held(int *level);   /* level: NULL, or where its level goes */
/* rail [GPIO [high|low]] | rail hold GPIO [high|low] | rail release - rail.c. @req HW-79 */
void probe_rail_command(char *words);
/* step pins=G:L,... [hold=MS] [pairs=SDA/SCL,...] [control=G] - rail.c. @req HW-79 */
void probe_step_command(char *words);
void probe_listen_command(char *words);
/* touchrst rst=G pair=SDA/SCL [int=G] [level=0|1] - rail.c. @req HW-85 */
void probe_touch_reset_command(char *words);
/* lamp map KEY=VALUE ... | lamp [pins=G:L,...] [white=0|1] [hold=MS] [blink=MS] - lamp.c. @req HW-86 */
void probe_lamp_command(char *words);
/* draw bars|stripes|blue|red|green|white|corner|corners [hold=MS] - lamp.c. @req HW-92 */
void probe_draw_command(char *words);
/* display_id: the staged map's controller id read and judged, one `tid` line - lamp.c, display.c. @req HW-112 */
void probe_display_id_command(char *words);
void probe_display_id(const lamp_map_t *map);
/* Each expected-id row's datasheet citation, at most `max`; the row count. */
int probe_display_id_sources(const char **sources, int max);
/* False, having said `{"t":"driver","using":"none"}`, when this build has no driver for the map's controller. @req HW-86 */
bool probe_driver_check(const lamp_map_t *map);
/* @req HW-98. An SSD1683 or UC8179 map: one black and white picture, one refresh, no lamp. */
typedef enum { PROBE_EPD_DRAWN, PROBE_EPD_STUCK, PROBE_EPD_NONE } probe_epd_t;
bool probe_epaper_map(const lamp_map_t *map);
bool probe_epd_may_draw(const char *id, const char *pattern);   /* false having said why, before a pin moves */
probe_epd_t probe_epd_draw(const char *pattern);                /* the panel up; STUCK when BUSY never fell, NONE for no memory */
int probe_epd_refreshes(void);                                  /* this session's, kept across `lamp map clear` */
/* The staged map up at `at`, oriented and inverted as its line says; false having said why, `failed` gaining a pin that lost the read-back.
 * @req HW-86 @req HW-8 */
bool probe_panel_up_map(const lamp_map_t *map, pl_at_t at, unsigned long long *failed);
int  probe_panel_clock_hz(void);   /* what the last bring-up clocked its bus at, 0 when no bus opened */

/* @req HW-79 @req HW-84. The I2C pairs a step scans before and during its change. */
#define PROBE_PAIRS_MAX 4
typedef struct {
    int pins[PROBE_PAIRS_MAX][2], count;
} probe_pairs_t;
bool probe_pairs_parse(probe_pairs_t *pairs, char *value);   /* SDA/SCL,...; false past PROBE_PAIRS_MAX */
/* G[:L],... appended to pins/levels (level 1 when absent); false past `most` or when none. */
bool probe_pin_number(const char *word, int *pin);   /* digits only; false for anything else */
bool probe_pin_levels_parse(char *value, int *pins, int *levels, int *count, int most);
void probe_pairs_json(const probe_pairs_t *pairs, char *out, size_t size);   /* [SDA,SCL],... for a record */
/* Each `key=value` word handed to `take`; false at the first without `=` or that `take` refuses. */
typedef bool (*probe_word_t)(void *target, const char *key, char *value);
bool probe_words_parse(char *words, probe_word_t take, void *target);
/* Why a step may not drive `gpio` (a pin of `pairs`, reserved, driven by another chip), or NULL. */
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
    int reads;                 /* register reads begun, so a scan can tell an identity never tried from one that failed */
    int probes;                /* address bytes sent */
} probe_i2c_bus_t;
const char *probe_i2c_open(probe_i2c_bus_t *bus, int sda_gpio, int scl_gpio);   /* why it refused, or NULL */
bool probe_i2c_read(probe_i2c_bus_t *bus, uint8_t address, int register_byte, uint8_t *out, int count);   /* -1: none */
bool probe_i2c_write(probe_i2c_bus_t *bus, uint8_t address, const uint8_t *bytes, int count);
bool probe_i2c_answers(probe_i2c_bus_t *bus, uint8_t address);
const char *probe_i2c_expander(probe_i2c_bus_t *bus, uint8_t address);   /* AW9523, PI4IOE5V6408, TCA9555, PCA9554, MCP23017 or NULL */
void probe_i2c_close(probe_i2c_bus_t *bus);   /* both lines released as inputs */
/* expander [clear | sda=S scl=C addr=A chip=K pin=N level=L [hold=MS] [pairs=...]] - expander.c. @req HW-84 */
void probe_expander_command(char *words);
void probe_expander_boot(void);   /* a switch the last boot never finished blacklists its pin */
/* One pair, internal pull-ups only, measured, slow and repeated; one {t:i2cscan} record. Returns the
 * addresses kept, or -1 when the lines refused or the result was not plausible. @req HW-80 */
int probe_i2c_scan_pair(int sda_gpio, int scl_gpio);

/* @req HW-148. PLAIN sweeps every address and adds nothing to the record; SHORT asks a ranked list first and sweeps only on an
 * answer; FULL sweeps without the list (the second pass, when no pair answered the list). */
typedef enum { PROBE_I2C_PLAIN, PROBE_I2C_SHORT, PROBE_I2C_FULL } probe_i2c_mode_t;
#define PROBE_I2C_SHORT_MAX 16

/* @req HW-80. touch asks for a finger first: a CST816 sleeps untouched. */
typedef struct {
    bool touch;
    int  interrupt_gpio;       /* -1 none */
    probe_i2c_mode_t mode;
    uint8_t short_list[PROBE_I2C_SHORT_MAX];   /* SHORT: the server's addresses, most likely first */
    int  short_count;          /* 0: the compiled global list */
} probe_i2c_scan_options_t;

#define PROBE_I2C_FOUND_MAX 8   /* the scan calls more than 8 addresses implausible */
typedef struct {
    const char *outcome;       /* the record's: ok, stuck_low, clamped, no_rise, contention, implausible */
    bool    short_only;        /* SHORT asked its list and nothing answered: no sweep was made */
    int     count;             /* addresses kept, with outcome ok */
    uint8_t address[PROBE_I2C_FOUND_MAX];
    char    identity[PROBE_I2C_FOUND_MAX][8];   /* the ID register's reading for the record, "" none */
} probe_i2c_found_t;
/* The scan behind every caller, its record printed; the caller has refused pins it may not touch. */
void probe_i2c_scan(int sda_gpio, int scl_gpio, const probe_i2c_scan_options_t *options, probe_i2c_found_t *found);
/* `i2cscan <sda> <scl> [touch=1] [int=G] [addrs=HEX,...] [full=1]`, refusals as an err. */
void probe_i2c_scan_command(char *words);

struct probe_candidate_s;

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
bool probe_letter(void);
bool probe_letter_band(void);   /* the stripes under the F that switch every data line, HW-8 */
/* `draw stripes`: red, green and blue ramps from a labelled black end. @req WEB-106 */
bool probe_ramps(void);
bool probe_mark_corner(int corner, uint16_t colour);   /* 0=TL 1=TR 2=BL 3=BR */
bool probe_panel_round(void);                           /* the panel that is up: its marks stand inside the circle */
void probe_ask_box(int inset);                          /* the next question carries the box its corner marks were drawn in */
const char *probe_ask_box_member(void);                 /* `,"box":[x,y,w,h]` once, "" for none: for whoever asks the question */
bool probe_mark_aim(int corner, uint16_t colour);      /* the same square with a cross at its centre to aim a tap at */
void probe_set_rotation(bool swap_xy, bool mirror_x, bool mirror_y);

/* Colour faults. bgr and byte-swap are creation-time and need a reapply;
 * invert and gap are runtime ops. */
/* Which sig slot holds the backlight - it differs by bus. */
int probe_backlight_slot(const struct probe_board_s *b);
void probe_panel_colour_opts(bool bgr, bool swap_bytes);
bool probe_panel_bgr(void);

/* Mounts NVS, once at startup; false when it would not mount. */
bool probe_handoff_init(void);
/* `boot panel`: otadata to ota_0 and restart; returns only when there is no panel there to boot. */
void probe_boot_panel(void);
/* The hello's `beside` fragment; its worst case is held to this size where it is written. @req WEB-105 */
#define PROBE_BESIDE_SIZE 144
void probe_panel_beside(char *out, size_t size);

bool probe_panel_swap_bytes(void);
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
/* Try the known causes of a lit-but-blank panel, one at a time. */
void probe_panel_swap_halves(bool on);
/* Whether the bus is up with its two data halves exchanged - the rescue's
 * first rung, kept when it is the one that worked. */
bool probe_panel_halves_swapped(void);
bool probe_panel_reapply(void);
void probe_panel_invert(bool on);
void probe_panel_gap(int x, int y);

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
/* @req HW-8. One pad at the weakest strength, or back at the one it has at reset, which the panel firmware runs. */
void probe_pad_strength(int gpio, bool gentle);
void probe_pad_output(int gpio, int level);   /* a gentle push-pull output, not read back */
void probe_i2c_pads(int sda_gpio, int scl_gpio);   /* 10 mA, before a bus on them opens */
void probe_pads_restore(void);                /* every pad still weakened, before a restart that would keep it so */
bool probe_pin_struck(int gpio);

/* Polls a BUSY pin until it deasserts (or the real, seconds-scale HW-23 cap
 * runs out) - a panel-refresh wait on the panels own clock, never the
 * probe_ask() human-response timeout. busy_gpio < 0 is a no-op success. */
bool probe_wait_busy_deassert(int busy_gpio, bool active_high);
int  probe_panel_width(void);
int  probe_panel_height(void);
const struct probe_board_s *probe_panel_board(void);
/* @req HW-123. reset -1 and address 0: none, the part's default. */
typedef struct {
    int         sda, scl, reset, address;
    const char *controller;
} probe_touch_part_t;
/* SILENT: lines idle high and nothing ACKed; UNUSABLE: no map, no bus, a held line or a controller not driven. */
typedef enum { PROBE_TOUCH_OPENED, PROBE_TOUCH_SILENT, PROBE_TOUCH_UNUSABLE } probe_touch_open_t;
probe_touch_open_t probe_touch_open(const probe_touch_part_t *part);
/* An STMPE610 on the display's own SPI bus at `chip_select`; *carried is false where this image has no driver for it. */
probe_touch_open_t probe_touch_open_spi(int chip_select, bool *carried);
int  probe_touch_chip_id(int *identified);   /* board_io_touch_identity of the open part */
bool probe_touch_wait(int *out_x, int *out_y, int timeout_ms);
void probe_touch_close(void);
void probe_panel_down(void);
bool probe_panel_is_up(void);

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
void probe_pins_characterise(int only_gpio, const struct probe_board_s *board);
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

/* The decay sweep and the pin race take GPIO 0-48 (the package's decayEligible says the same). */
#define PROBE_SWEPT_GPIOS 49

/* @req HW-96. The writes that reverse a parked group's pulls, one per pull register. */
typedef struct {
    uintptr_t address[BFP_GPIO_LIMIT];
    uint32_t  value[BFP_GPIO_LIMIT];
    int       count;
} probe_race_stores_t;

/* The pads the pin race touches, internal pulls only; groups are GPIO_IN bank masks. */
typedef struct {
    /* Every pin of `group` under the pull opposite `rising`, settled; `watched` the pins at the start level. */
    void (*park)(const uint32_t group[2], bool rising, probe_race_stores_t *stores, uint32_t watched[2]);
    void (*release)(const probe_race_stores_t *stores, bool backward);   /* interrupts off, then the stores */
    uint32_t (*read)(int bank);
    void (*finish)(void);                                                /* interrupts back on */
    void (*done)(const uint32_t group[2]);                               /* plain inputs, no pull */
} probe_race_hal_t;

const probe_race_hal_t *probe_race_hal(void);
/* Host tests only (probe/test/race_model.c): samples until a parked pin flips, 0 never. */
int race_model_samples(int gpio, bool rising);
/* The candidates (a GPIO mask) below PROBE_SWEPT_GPIOS that are not dangerous, raced 8 times each way; ranks only. */
void probe_pins_race(uint64_t candidates, board_fingerprint_race_t *out);

/* The last I2C bus that answered, if any. */
bool probe_last_i2c_bus(int *sda, int *scl);
/* The touch part that answered on it, up to its first space - "GT911",
 * "FT6236". Empty when nothing did, or when the only answer was an RTC. */
const char *probe_last_i2c_chip(void);
void probe_find_touch_int(int seconds);

/* Pins that change while the panel is held are wired to touch, so they are
 * not display pins. Returns how many moved, or -1 if it was skipped. */
int probe_touch_moved(uint64_t *moved, int seconds);

/* @req HW-87. An XPT2046 on SPI: the console step, stage 7's try when the operator said there is touch and no
 * I2C part answered, and what the handoff writes for the panel. */
typedef struct {
    bool found, fitted;
    int chip_select, data_in, interrupt;   /* -1: none */
    xpt_cal_t fit;
} probe_xpt2046_t;

void probe_xpt2046_note_touch(uint64_t moved);   /* the operator said there is touch; these pins moved */
void probe_xpt2046_command(char *words);

/* @req HW-107. One mark of the touch test: tapped, and whether the tap lies within touch_reach() of the mark's centre; x, y in
 * the frame the probe draws in (-1: unknown), dx, dy the tap less the centre (0 with x -1), raw_x, raw_y the controller's own
 * counts (-1: none), misses the taps off the square before it. */
typedef struct {
    bool tapped, hit;
    int x, y, dx, dy, raw_x, raw_y, misses;
} probe_hit_t;
/* The reach in pixels of the staged panel's marks (touch_reach with the map's size). */
int probe_touch_reach_pixels(void);
/* The flips the picture took: the touch test reads taps through them. */
board_io_flip_t probe_picture_flip(void);
/* The touch-only flips the staged map states, applied over the picture's in the touch test. */
board_io_flip_t probe_touch_flips(void);
/* The mounting rotation the staged map states (rotm), 0 unstated. */
int probe_touch_mount(void);
/* The four corner marks tapped on the display's SPI bus through the XPT2046 that answers at rest: NULL when it ran, else the
 * cause class it could not (no_answer, ctrl_refused, map_unready, other). `fit`: what the four taps made, all 0 for none. */
const char *probe_xpt2046_marks(char *words, probe_hit_t hits[4], int *chip_select, xpt_cal_t *fit);
/* The staged map up for another step, or the cause class it could not come up (no_driver, map_unready, ctrl_refused, other). */
const char *probe_staged_up(void);
void probe_staged_down(void);
void probe_touch_command(char *words);

/* True for a pin that must never be driven on the running chip. */
bool probe_pin_is_dangerous(int gpio);
/* @req HW-116. Whether probe_release_one() may let go of `gpio`: any pin that is not dangerous, and 43/44 once they were freed. */
bool probe_pin_release_allowed(int gpio);

/* True when this board has reset repeatedly without a run completing, which
 * is what driving a pin that resets the board looks like from the inside.
 * Everything that drives a pin must check this and decline. */
bool probe_safe_mode(void);

/* Usable, but with a consequence worth naming - straps.
 * Returns NULL when there is nothing to say. */
const char *probe_pin_caution(int gpio);
/* The strap pins among those about to be driven, each named in a caution record; `list` takes the begin record's `,"straps":[..]` member. */
void probe_straps_note(const int *pins, int count, char *list, size_t size);
/* Lets go of the held rail pin; false when none was held. Called before any reset, so no strap is driven across one. */
bool probe_rail_release(void);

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
/* True when the console is the chip's own USB, so 19/20 are its D-/D+. @req HW-80 */
bool probe_console_is_native_usb(void);
/* One preformatted line to the current sink, past probe_emitf's 1024-byte buffer. */
void probe_emit_line(const char *line);
/* `fingerprint [silicon|pins|decay|i2c|all|collect [order=down]]`: one record v4 line. @req HW-34 */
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

/* The report the board prints for itself at boot: stages 1 to 3, which
 * measure and match and ask nothing. Flash-and-read still works unattended
 * because of this; what it deliberately does not do is walk into stage 4 and
 * block on a question nobody is there to see. @req HW-3 */
void probe_boot_report(void);
/* @req end */
