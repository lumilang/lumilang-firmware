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
#include <stdint.h>

#include "xpt2046_fit.h"
#include "xpt2046_press.h"   /* board_io: the panel's fit, one copy (HW-152) */

/* Bus kinds, mirrored from the generated header so this file stays free of
 * it. Kept as an enum rather than an int so a mismatch is a compile error. */
typedef enum { PL_BUS_UNKNOWN = 0, PL_BUS_SPI = 1, PL_BUS_I80 = 2, PL_BUS_RGB = 3, PL_BUS_DSI = 4, PL_BUS_QSPI = 5 } pl_bus_t;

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

/* Longest list is the colours (11) and the escape; a list at the cap is asked unescaped. */
#define PL_ASK_MAX_OPTIONS  12   // namecheck: ok pl_ prefixes every name of logic.h
#define PL_ASK_SAID_MAX  160

/* Which slot of sig[] holds the backlight.
 *
 * sig is packed per bus - wr rd dc cs rst bl on i80, sck mosi miso cs dc rst
 * bl on SPI - so this is 5 on i80 and 6 on SPI. Reading a constant 5 meant
 * every SPI board drove its reset line and never its backlight. */
int pl_backlight_slot(pl_bus_t bus);

/* One pin's idle level as the rail measurement reads it: digital level under the
 * internal pull-up and under the pull-down, -1 when the pin is not watched. */
typedef struct { signed char up, down; } pl_idle_t;

/* Watched pins other than `driven` that read the same in both baselines and
 * differently in `now`, as a bit mask. @req HW-79 */
unsigned long long pl_idle_changed(const pl_idle_t *base, const pl_idle_t *again,   // namecheck: ok pl_ is logic.c's prefix
                                   const pl_idle_t *now, int driven);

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

/* `count` bytes as lowercase hex into `out`, which holds 2 * count + 1. */
void pl_hex(char *out, const unsigned char *bytes, size_t count);   // namecheck: ok pl_ is logic.c's prefix

int pl_unusable_pins(const int *pins, int n, unsigned long long reserved,
                     int *out, int max);

/* True when a candidate's signal set is too degenerate to be a real map -
 * fewer than `min_distinct` distinct assigned pins. Corpus placeholders whose
 * pins were never filled in report every signal as 0. */
bool pl_signals_degenerate(const signed char *sig, int n, int min_distinct);

/* Can this pin be tried as a backlight? Excluded: an actively-driven pin,
 * a mid-rail divider, or a pin tied hard to a rail (a gate pull-down also
 * reads "analog" near 0 mV and is NOT excluded).
 *
 * Admission is a tier (pl_bl_tier_t below), not a boolean: "held_low"
 * alone mis-excluded a real backlight (7" board GPIO2), digitally
 * identical to a grounded pin. `mv_up` separates them - a passive
 * pull-down lifts partway; -1 (no ADC) must never exclude. Safety picks
 * the tier, likelihood only ranks within one. Numbers, derivation:
 * an earlier review of this header. */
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

/* Below this the ADC cannot tell ground from a pull-down stiffer than about
 * 2k, so a reading here is "pinned", never "grounded". */
#define PL_ADC_GROUND_MV 150

/* Above this the internal pull-up is winning comfortably, so whatever else is
 * on the pin is not fighting it. */
#define PL_PULLUP_LIFT_MV 2000

/* Mid-rail band, in millivolts. Below this a damped pin is still at ground. */
#define PL_DIVIDER_FLOOR_MV 250
#define PL_DIVIDER_CEIL_MV  2900

/* RGB is scored, not excluded: excluding it once mis-ranked a real RGB panel as a wrong SPI one. RGB needs LCD_CAM, which only the S3 has. */

/* True for a bus this build can actually initialise and send a pixel on, on
 * this chip. RGB needs the LCD_CAM peripheral, which only the S3 has here. */
bool pl_bus_probe_draws(pl_bus_t bus, pl_chip_t chip);
/* The ranker's `probe_draws: false` (lumilang-tools rank.js probeDraws) is this function's negation; test_p4 holds the matrix. Whether a firmware drives a board is the ranker's `drivable`, not this. @req SRV-89 */

/* Why a bus is out of reach, for a refusal that says something true. NULL when
 * the probe draws on the bus. */
void pl_bus_draws_list(pl_chip_t chip, char *out, size_t size);   // namecheck: ok pl_ is logic.c's prefix; the buses it draws on as "spi","i80" (HW-153)
const char *pl_bus_probe_cannot_draw_why(pl_bus_t bus, pl_chip_t chip);

/* The name a report uses. Never NULL. */
const char *pl_bus_name(pl_bus_t bus);

/* The ranking cannot tell an off-bus board from an on-bus one - two tried
 * statistics both failed on the real corpus (raw score mis-ranked 3
 * boards; loaded-pin fraction called every complete RGB map a 100% SPI
 * fit) and no third exists: PROBING.md section 4 - a panel's inputs are
 * high impedance, so loading ranks and never decides the bus. Only a
 * matched board file can, so the refusal rests on that, never a ranking
 * heuristic (HW-24). */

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

/* @req HW-116. UART0's TX and RX on an S2/S3 (43/44), which pl_pin_reserved() keeps from every session. */
bool pl_console_uart_pin(pl_chip_t chip, int gpio);   // namecheck: ok pl_ is logic.c's prefix

/* @req HW-116. 43/44 are free once the console is native USB; that is no proof of no bridge on them, the 5 mA read-back catches its output. */
bool pl_console_uart_pin_free(pl_chip_t chip, bool uart0_input_seen, bool usb_input_seen, int gpio);   // namecheck: ok pl_ is logic.c's prefix

/* @req HW-80. The console is the chip's own USB: lines arrived over it and none over UART0 (S2/S3 only). */
bool logic_console_is_native_usb(pl_chip_t chip, bool uart0_input_seen, bool usb_input_seen);

/* @req HW-80. An I2C scan leaves a pair out, unknown rather than clean, when it touches 19 or 20 on a native USB console. */
bool logic_scan_skips_pair(bool native_usb_console, int sda, int scl);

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

/* What driving a strap pin does if the chip resets while it is held, or NULL for any other pin.
 * Straps are driven like any pin (PROBING.md 3.3): this is the report's text, never a gate. */
const char *pl_pin_caution(pl_chip_t chip, int gpio);   // namecheck: ok pl_ is this file's prefix

/* RGB frame timing; the host restates geometry every pixel. */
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
 * HW-24. */

/* Whether a map's init_spi[3] (cs, sck, mosi) is three usable GPIOs. False
 * for an unsourced bus and for one behind an IO expander - both are reasons a
 * candidate cannot be brought up, and the caller tells them apart by reading
 * the pins. */
bool pl_panel_init_pins_usable(const signed char *init_spi);

/* Whether this build carries an init for `controller`: the ST7701 sequence
 * components/board_io/board_io_st7701.c sends (@req HW-31). GC9503 has none yet. */
bool pl_panel_init_sendable(const char *controller);
/* Whether `controller` is an RGB controller that scans nothing until an init this build lacks (GC9503). */
bool panel_init_unavailable(const char *controller);

/* The ceiling this build will clock a panel at.
 *
 * The frame buffer lives in PSRAM and the DMA reads it there, so the pixel
 * clock is bounded by what the octal PSRAM will sustain rather than by the
 * panel. Past roughly this the line runs dry and the picture tears in a way
 * that looks exactly like a timing error, which would make the operator's
 * description mean the wrong thing. */
#define PL_RGB_PCLK_MAX_HZ  (20 * 1000 * 1000)
#define PL_RGB_PCLK_MIN_HZ  (4 * 1000 * 1000)

/* ---- a pin map sent for one lamp step (HW-86) ---------------------------- */

#define LAMP_POWER_MAX 4   /* pwr='s 1 to 4 pairs (HW-83) */

/* A setup line's display keys, staged by `lamp map`. Pins -1: none. */
typedef struct {
    char id[40], controller[16];   /* controller: the first '+'-joined part, cut to fit */
    bool controller_cut;           /* the name had more than this holds */
    pl_bus_t bus;
    int width, height, data_width;
    int signals[8], data[16], init_spi[3];   /* signals: the setup line's sig */
    int power[LAMP_POWER_MAX][2], power_count;   /* gpio, level */
    bool invert, backlight_active_low, swap_xy, mirror_x, mirror_y, bgr, swap_bytes, rgb_set;
    bool touch_swap_xy, touch_mirror_x, touch_mirror_y;   /* tswap_xy, tmirror_x, tmirror_y: the touch part's own, over the picture's */
    bool borrow;   /* @req HW-164. borrow=1: a fallthrough controller may be sent the ILI9341 init, said in the driver line */
    int gap[2];   /* the controller window's x, y offset */
    int mount;   /* @req HW-280. rotm: where the panel reads the touch upright, which the fit's frame follows */
    int width_millimetres, diagonal_millimetres;   /* @req HW-107. wmm, dmm: the glass's size, 0 unstated */
    /* @req HW-152. exp, expa, expbus, expio, explow, expup, exhold as the setup line writes them; explow -1: unstated. */
    char expander[16], expander_holds[40];
    int expander_address, expander_bus[2], expander_pins[7], expander_low, expander_pull_up;
    int dsi_link[4];   /* @req HW-154. dsi=lanes,Mbps a lane,LDO channel,LDO mV; the timing is rgb= */
    pl_rgb_timing_t rgb;
    char ignored[96];   /* keys kept out, comma-separated */
    char shape[8];      /* shape=round: the corner marks stand inside the glass circle */
} lamp_map_t;

/* ---- gentle until the person confirmed the screen (HW-8) ------------------ */

/* What a picture is driven at: 5 mA and a clock 5 mA carries, the same at half that clock, or the panel firmware's own drive and clock. */
typedef enum { PL_AT_GENTLE, PL_AT_SLOW, PL_AT_FIRMWARE } pl_at_t;   // namecheck: ok pl_ is logic.c's prefix
#define PL_GENTLE_CLOCK_HZ     (10 * 1000 * 1000)
#define PL_GENTLE_RGB_CLOCK_HZ (16 * 1000 * 1000)
#define PL_STEADY_FRAMES       30   /* a second: an RGB panel holds no picture of its own, so a slower clock flickers or fades */
const char *pl_at_name(pl_at_t at);                /* namecheck: ok pl_ is logic.c's prefix */
bool pl_at_parse(const char *word, pl_at_t *at);   /* namecheck: ok pl_ is logic.c's prefix */
/* The clock a bus runs at `at`, never above the one the panel firmware runs it at. `frame_clocks` is an RGB frame's, blanking included, 0 on
 * a bus whose panel keeps the picture itself: `slow` halves the clock, on RGB only as far as PL_STEADY_FRAMES. */
int pl_picture_clock_hz(pl_at_t at, int firmware_hz, int frame_clocks);   // namecheck: ok pl_ is logic.c's prefix
int pl_rgb_frame_clocks(const pl_rgb_timing_t *timing);   /* namecheck: ok pl_ is logic.c's prefix */
/* A pixel of the letter's band on a bus of `lines` data lines, so that every line changes at every clock: all together, or `opposed`,
 * neighbours against each other. On one line there is no neighbour. */
uint16_t pl_band_pixel(int lines, bool opposed, int column);   // namecheck: ok pl_ is logic.c's prefix

/* The pictures answered as drawn on one wiring this boot; zeroed: none. */
typedef struct {
    lamp_map_t wiring;    /* the staged map less what only turns, shifts or recolours the picture */
    unsigned   right;     /* a bit per picture of the confirmation */
    pl_at_t    at;        /* the gentlest setting one of them needed */
} pl_confirmed_t;
/* One answered picture: right sets its bit, wrong clears it, no answer (NULL) or another picture leaves it; other wiring starts again. Gentle and
 * slow count alike: both show the pins are this screen's. */
void pl_confirm_note(pl_confirmed_t *confirmed, const lamp_map_t *map, pl_at_t at, const char *pattern, const char *answer);   // namecheck: ok pl_ is logic.c's prefix
/* Whether the ramps and the four colours were all right on this map's wiring. */
bool pl_confirmed(const pl_confirmed_t *confirmed, const lamp_map_t *map);   // namecheck: ok pl_ is logic.c's prefix

void lamp_map_clear(lamp_map_t *map);
/* One `key=value`: stored, or kept out as ignored; why it is refused, or NULL. */
const char *lamp_map_word(lamp_map_t *map, const char *key, const char *value);
/* What keeps the map from coming up: "ctrl", "bus" or "sig" (not staged), else NULL. Only an RGB map may carry a cut name. */
const char *lamp_map_missing(const lamp_map_t *map);
bool lamp_map_ready(const lamp_map_t *map);
/* Every GPIO the map drives or holds: bus, data, init bus, power enables, the expander's I2C pair. */
unsigned long long lamp_map_pins(const lamp_map_t *map);

/* ---- an XPT2046 resistive touch controller (HW-87) ----------------------- */
/* @req HW-87 begin */

/* Input-only pins: unsafe to drive, always safe to read with no pull. */
bool pin_read_only(pl_chip_t chip, int gpio);

/* One reading, 12-bit counts: pressure Z1 and Z2, then X (0xD0) and Y (0x90). */
typedef struct {
    int z1, z2, x, y;
} xpt2046_sample_t;

/* Z1 + 4095 - Z2 under XPT2046_STRONG: how a controller is told from no controller. A line stuck at either rail reads
 * Z1 == Z2, which is never at rest. Whether the glass is pressed is xpt2046_press.h's to say, the panel's own rule (HW-277). */
bool xpt2046_at_rest(const xpt2046_sample_t *sample);
xpt2046_touch_t xpt2046_sample_press(xpt2046_rule_t *press, const xpt2046_sample_t *sample);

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

/* @req HW-280. One press from landing to lift: its pressed samples, the first XPT2046_PRESS_SAMPLES of them. */
#define XPT2046_PRESS_SAMPLES 64
#define XPT2046_PRESS_EDGE 2   /* samples at each end taken while the finger lands or lifts, when the counts wander */
typedef struct {
    uint16_t x[XPT2046_PRESS_SAMPLES], y[XPT2046_PRESS_SAMPLES];
    int count;
} xpt2046_press_t;
void xpt2046_press_add(xpt2046_press_t *press, const xpt2046_sample_t *sample);
/* Where the press was: the median of each axis without its ends, so a stray sample moves nothing. False for an empty one. */
bool xpt2046_press_point(const xpt2046_press_t *press, int *x, int *y);

/* One tap: the configured point it was asked at, the raw counts it read. */
typedef struct {
    int target_x, target_y, raw_x, raw_y;
} xpt2046_tap_t;

/* Four corner taps to the panel's native-frame fit; false when they do not split into two columns and two rows,
 * the two pairs along an axis disagree by as much as they move, or a span is under 400 counts. */
bool xpt2046_corner_fit(const xpt2046_frame_t *frame, const xpt2046_tap_t taps[4], xpt_cal_t *out);
/* @req HW-280. The tap that disagrees most with the one beside it and the one above or below it, when it lies more than `limit` pixels off the
 * four's common fit; else -1. Taps whose bit is in `but` are never named. `off`: how far the worst one left lies. */
int xpt2046_worst_tap(const xpt2046_frame_t *frame, const xpt2046_tap_t taps[4], int limit, unsigned but, int *off);
/* Raw counts through a fit (NVS tcx0 tcx1 tcy0 tcy1 tcsw) to the frame the glass is drawn in: xpt_apply, then esp_lcd_touch's mirror and swap undone. */
void xpt2046_apply(const xpt2046_frame_t *frame, const xpt_cal_t *fit, int raw_x, int raw_y, int *x, int *y);
/* @req end */

/* ---- the touch test's reach (HW-107) -------------------------------------- */
/* @req HW-107 begin */
#define TOUCH_SQUARE_HALF 24     /* probe_mark_corner()'s 48 px square, centre to edge */
#define TOUCH_TOLERANCE_MILLIMETRES 6     /* a finger lands this far past the square's edge and still counts */

/* How far a corner mark stands in from each edge: 0 on a rectangle; on a round glass the whole 48 px square lies inside the circle. */
int touch_mark_inset(int width, int height, bool round);
/* The centre of corner mark `corner` (0 TL, 1 TR, 2 BL, 3 BR) in a width x height frame. */
void touch_mark_centre(int corner, int width, int height, bool round, int *x, int *y);
/* Pixels from a mark's centre within which a tap is a hit: the square's half plus the tolerance, the millimetres turned to
 * pixels by the width, else the diagonal, else 150 dpi. */
int touch_reach(int width, int height, int width_millimetres, int diagonal_millimetres);
int touch_pixels(int tenths_millimetre, int width, int height, int width_millimetres, int diagonal_millimetres);
/* Whether a tap at (dx, dy) from the centre is within `reach` pixels. */
bool touch_within(int dx, int dy, int reach);
/* @req end */

/* ---- the colour ramps `draw stripes` draws (WEB-106) ---------------------- */
/* @req WEB-106 begin */
/* The RGB565 word at (x, y) of a width x height screen: red, green and blue ramps from black, each labelled R, G or B at its black end, a 0 above
 * that end, white on black, all inside the inscribed circle. */
uint16_t pl_ramps_pixel(int width, int height, int x, int y);
/* @req end */
