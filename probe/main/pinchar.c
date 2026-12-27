/*
 * Characterising a pin: what is on it, how stiff it is, and how big it is.
 *
 * `probe_pin_observe()` already asks "is anything holding this pin", and the
 * answer it gives is a word. This asks the two quantitative questions behind
 * the word, and it is careful about which of its answers are allowed to
 * eliminate a pin and which may only reorder a list.
 *
 *   1. THE DIGITAL COMPARATOR. The input buffer is a comparator with fixed
 *      thresholds, and an internal pull is a known-ish resistor to a rail.
 *      Reading the level under a pull is therefore already a measurement of
 *      the external network's stiffness, in one bit, on every GPIO with no
 *      ADC involved. Under a pull-up, a pin that still reads LOW has an
 *      external path to ground strong enough to hold the divider below V_IL
 *      = VDD/4 - which is R_ext < R_int/3, about 15 kohm. Reading HIGH says
 *      only that it is not that, which is a much weaker statement, and this
 *      file says so rather than rounding it up.
 *
 *   2. THE ADC, ON THE PINS THAT HAVE ONE. Two readings taken under the two
 *      internal pulls determine the external network completely, as a
 *      Thevenin source (V_x, R_x), and - this is the part worth having - the
 *      impedance comes out in *units of the internal pull*, where the
 *      internal pull's own tolerance cancels:
 *
 *          a = R_int/R_x = VDD/(V_up - V_dn) - 1
 *          v = V_x/VDD   = V_dn * (a + 1) / (a * VDD)
 *
 *      `a` is a measurement. R_x in ohms is `a` multiplied by a datasheet
 *      typical with no published tolerance, so it is reported as derived and
 *      never as measured, and nothing decisive is ever made to rest on it.
 *
 *      A third reading with BOTH pulls enabled is redundant, which is the
 *      point: a linear resistive network predicts it exactly, and a clamp -
 *      an LED, an ESD diode, a base-emitter junction - does not. That is the
 *      only way this file can tell a resistance from a clamp, and a method
 *      that reads a clamp as an impedance reports confident nonsense.
 *
 *   3. RC TIMING, WHICH MEASURES SOMETHING ELSE ENTIRELY. Neither of the
 *      above can see a display data line, because a display data line is a
 *      CMOS input: tens of megohms, indistinguishable from an unconnected
 *      pad by any resistive measurement. What it is not indistinguishable in
 *      is *capacitance* - a trace across a board into a controller input pin
 *      is tens of picofarads where a bare pad is a few. So discharge the pin
 *      through the internal pull-down, release it to the internal pull-up,
 *      and time the rise to the logic threshold. That is a capacitance
 *      measurement, it needs no ADC, it works on every GPIO, and it drives
 *      nothing.
 *
 * @req HW-12
 *
 * SAFETY. Nothing here drives a pin: every stimulus is a ~45 kohm internal
 * pull, which is why this may run on hardware nobody has identified.
 * `probe_pin_is_dangerous()` is the gate: flash, PSRAM, unbonded pins and the
 * console are not touched. Straps take both pulls: no latching reset keeps a
 * pull, and nothing here holds a pad (HW-12).
 */
/* @req HW-12 */
#include <stdlib.h>
#include <string.h>

#include "esp_adc/adc_oneshot.h"
#include "esp_attr.h"
#include "esp_chip_info.h"
#include "esp_cpu.h"
#include "esp_private/esp_clk.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "soc/soc.h"
#include "soc/soc_caps.h"
#include "soc/gpio_periph.h"
#include "soc/gpio_reg.h"
#include "soc/io_mux_reg.h"
#include "driver/gpio.h"
#if CONFIG_IDF_TARGET_ESP32
#include "driver/rtc_io.h"
#include "hal/rtc_io_periph.h"
#endif
#if SOC_DEDICATED_GPIO_SUPPORTED
#include "driver/dedic_gpio.h"
#include "hal/dedic_gpio_cpu_ll.h"
#endif
#if SOC_TEMP_SENSOR_SUPPORTED
#include "driver/temperature_sensor.h"
#endif
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "bfp_esp.h"
#include "panel_map.h"
#include "logic.h"
#include "probe.h"

/* ---- the constants, and what each one is worth --------------------------
 *
 * VDD is nominal. It appears in `a` through VDD/(V_up - V_dn), and the pin
 * cannot measure it: at 12 dB the ADC's trusted range stops well below the
 * rail, so a pin sitting at VDD reads saturated rather than reading VDD. A
 * board running at 3.2 V rather than 3.3 shifts every derived `a` by about
 * 3%, which is inside the error bars this file already refuses to claim
 * past.
 *
 * R_INT is the ~45 kohm internal pull. The datasheet states a typical and no
 * min/max, so a resistance in ohms derived from it carries an error nobody
 * can bound from published data. That single fact is why the output of this
 * file is a class and a dimensionless ratio, and why ohms is a derived
 * field a human may read and no rule may branch on.
 *
 * V_IL and V_IH are VDD/4 and 3*VDD/4. Between them the input buffer's
 * output is undefined, and a pin resting there is a real answer - "the
 * external network is comparable to the pull" - rather than a failed read.
 */
#define PINCHAR_VDD_MV        3300
#define PINCHAR_VIL_MV        (PINCHAR_VDD_MV / 4)
#define PINCHAR_VIH_MV        (PINCHAR_VDD_MV * 3 / 4)

/* The ADC's trusted window at 12 dB attenuation. Espressif's own guidance
 * for this attenuation is roughly 150-2450 mV; the converter still returns
 * numbers outside it and they are compressed rather than linear, which is
 * exactly the region where a stiff external pull-up parks a pin. Readings
 * outside the window are reported and are not turned into an impedance. */
#define PINCHAR_ADC_LO_MV     150
#define PINCHAR_ADC_HI_MV     2450

/* Above this a conversion is not a pad voltage at all. 3.6 V is the top of
 * the recommended supply range for every part this firmware builds for, and
 * a pad cannot sit above its own rail - so the ceiling is the datasheet's,
 * not PINCHAR_VDD_MV's nominal 3.3. It is deliberately loose: it exists to
 * refuse an impossible number, not to grade a plausible one. */
#define PINCHAR_ADC_CEIL_MV   3600

/* RC timing. The fast path runs with interrupts off so a scheduler tick
 * cannot be mistaken for capacitance, and it is deliberately short: 200 us
 * covers about 3 nF against a 45 kohm pull, and anything slower than that is
 * a net with a bypass capacitor on it, not a signal line, so it is timed
 * again without the critical section where microsecond resolution is
 * pointless anyway. */
#define PINCHAR_RC_FAST_US    200
#define PINCHAR_RC_SLOW_MS    20
#define PINCHAR_RC_TRIALS     9

/* ln(4) in fixed point: the rise from 0 to 3*VDD/4 through an RC takes
 * ln(1/(1-0.75)) = 1.3863 time constants. */
#define PINCHAR_LN4_X1000     1386

/* ---- the ADC, configured to be believed rather than to produce a number - */

/* One owner each: a second ADC unit acquisition loses and reads -1. */
static bool                      s_adc_ready;
/* Whether an internal pull survives into the conversion, measured on the part by the selftest. */
static int                       s_pull_held = -1;   /* -1 unknown, 0 no, 1 yes */
/* The selftest's free pin under the pull-up: what this converter reads at the rail, the formula's top. */
static int                       s_top_millivolts = -1;
static bool                      s_rail_noted[2];

static bool adc_channel_of(int gpio, adc_unit_t *unit, adc_channel_t *chan)
{
    return adc_oneshot_io_to_channel(gpio, unit, chan) == ESP_OK;
}

/* Said once per unit per sweep, because the cause is the part's calibration
 * and not the pin: the alternative is a transcript of -1 columns with nothing
 * saying why the converter that answered on the other unit went quiet here,
 * and every sweep prints its own columns. @req HW-12 */
static void pinchar_adc_rail_note(int unit_idx, int raw, int mv)
{
    const char *scheme = board_fingerprint_adc_scheme(unit_idx);
    if (!s_rail_noted[unit_idx]) {
        s_rail_noted[unit_idx] = true;
        probe_emitf("{\"t\":\"charac_adc\",\"unit\":%d,\"scheme\":\"%s\","
                    "\"raw\":%d,\"mv\":%d,\"reading\":\"unavailable\","
                    "\"evidence\":\"decisive\",\"why\":\"the calibrated "
                    "voltage is above %d mV, which no supply this part runs "
                    "on can reach, so it is not a pad voltage. This scheme "
                    "is fitted inside the converter's trusted window and an "
                    "internal pull parks a pin past it. ADC%d reports -1 "
                    "wherever that happens, and no class rests on a reading "
                    "it could not take\"}",
                    unit_idx + 1, scheme ? scheme : "none", raw, mv,
                    PINCHAR_ADC_CEIL_MV, unit_idx + 1);
    }
}

/*
 * Millivolts on a pin, with an internal pull still connected: board_fp's one read path (HW-12), which puts the pull
 * back after the channel configuration floated the pad. probe/test/runs/ttgo-t4-led-not-backlight.jsonl is why:
 * GPIO 0, 2, 4 and 12 read free digitally and 1857-2397 mV under the pull-up through a path that did not, which is
 * residual charge on a floating pad shared with the sampling capacitor, not a divider. Whether the pull really is
 * connected while the SAR samples is the silicon's answer, so pinchar_adc_selftest() measures it.
 */
static int pinchar_adc_mv(int gpio, bool up, bool down)
{
    adc_unit_t unit;
    adc_channel_t chan;
    if (!adc_channel_of(gpio, &unit, &chan)) {
        return -1;
    }
    int millivolts = board_fingerprint_read_millivolts(gpio, up, down, probe_adc_unit);
    board_fingerprint_above_rail_t rail;
    int unit_index = (unit == ADC_UNIT_1) ? 0 : 1;
    if (millivolts < 0 && board_fingerprint_adc_above_rail(unit_index, &rail)) {
        pinchar_adc_rail_note(unit_index, rail.raw, rail.millivolts);
    }
    return millivolts;
}

/* Which of the three ways the selftest could not run, kept beside each other
 * so the wordings stay one edit apart rather than three. @req HW-12 */
static const char *pinchar_adc_fail_reason(int tried, const char **out_why)
{
    if (!tried) {
        *out_why = "no free pin with an ADC channel on this board";
        return "no_adc_pin";
    }
    if (s_rail_noted[0] || s_rail_noted[1]) {
        *out_why = "a tried pin's conversion came back above the rail, so "
                   "the CONVERTER answered and its calibration did not - the "
                   "charac_adc record for that unit says which and what it "
                   "returned";
        return "adc_above_rail";
    }
    *out_why = "the free pins with an ADC channel were tried and none "
               "returned a reading, so the CONVERTER was unavailable";
    return "adc_unavailable";
}

/* A pin whose readings produced no impedance, and which of the two reasons.
 * Separate because the second names a cause - a stiff external pull - and in
 * the first there is no reading to have one. @req HW-12 */
static const char *pinchar_no_impedance_note(int mv_up, int mv_dn)
{
    if (mv_up < 0 && mv_dn < 0) {
        return "no reading was taken on this pin at all, so nothing here is "
               "turned into an impedance. The charac_adc record for this "
               "pin's ADC unit says why the converter went quiet";
    }
    return "no reading landed in the converter's trusted window, so nothing "
           "here is turned into an impedance. A pin held at a rail by a "
           "stiff external pull is the ordinary reason: the level that says "
           "it is stiff is past where this converter is linear";
}

/*
 * Does an internal pull survive into the conversion?
 *
 * Find a pin that the digital comparator calls free - follows the pull-up to
 * a one and the pull-down to a zero, so nothing external is stronger than
 * 45 kohm - and read it under both pulls. If the pull is connected while the
 * SAR samples, the pull-up reading must sit above V_IH and the pull-down
 * reading below V_IL, and they must be far apart. If the pad is floating
 * instead, the two readings are whatever charge was left behind, which is
 * the signature already recorded on the TTGO T4.
 *
 * A run that cannot find a free ADC pin leaves this unknown, and unknown is
 * treated as no.
 */
static const char *opened_scheme(void)
{
    const char *scheme = board_fingerprint_adc_scheme(0);
    return scheme ? scheme : board_fingerprint_adc_scheme(1) ? board_fingerprint_adc_scheme(1) : "unchecked";
}

static void pinchar_adc_selftest(void)
{
    int tried = 0;
    for (int p = 0; p < 49; p++) {
        if (probe_pin_is_dangerous(p)) {
            continue;
        }
        adc_unit_t u;
        adc_channel_t c;
        if (!adc_channel_of(p, &u, &c)) {
            continue;
        }
        probe_pin_reading_t r;
        if (strcmp(probe_pin_observe_ex(p, NULL, &r), "free") != 0) {
            continue;
        }
        tried++;
        int up = pinchar_adc_mv(p, true, false);
        int dn = pinchar_adc_mv(p, false, true);
        if (up < 0 || dn < 0) {
            continue;
        }
        s_pull_held = (up >= PINCHAR_VIH_MV && dn <= PINCHAR_VIL_MV) ? 1 : 0;
        s_top_millivolts = up;
        const char *scheme = board_fingerprint_adc_scheme(u == ADC_UNIT_1 ? 0 : 1);
        probe_emitf("{\"t\":\"charac_adc\",\"scheme\":\"%s\",\"ref_pin\":%d,"
                    "\"mv_up\":%d,\"mv_dn\":%d,\"pull_held\":%s,"
                    "\"evidence\":\"decisive\",\"why\":\"GPIO %d follows both "
                    "internal pulls digitally, so nothing external is stiffer "
                    "than the pull. With the pull connected during the "
                    "conversion it must read above %d mV pulled up and below "
                    "%d mV pulled down. If it does not, the driver floated "
                    "the pad and every impedance below is a weight, not a "
                    "measurement.\"}",
                    scheme ? scheme : "none", p, up, dn, s_pull_held ? "true" : "false",
                    p, PINCHAR_VIH_MV, PINCHAR_VIL_MV);
        return;
    }
    /* Three different failures, and conflating any two printed a false fact
     * about the board: "no free ADC pin" for a converter that was
     * unavailable, and "unavailable" for one that answered above the rail. A
     * stage that could not run its check reports which way. One record, so
     * the three stay one wording apart. @req HW-12 */
    const char *why;
    const char *reason = pinchar_adc_fail_reason(tried, &why);
    /* Nothing ever opened a calibration handle here, so "none" would be the
     * same shape of false fact this record exists to stop reporting. */
    const char *scheme = opened_scheme();
    probe_emitf("{\"t\":\"charac_adc\",\"scheme\":\"%s\",\"ref_pin\":-1,"
                "\"tried\":%d,\"reason\":\"%s\",\"pull_held\":false,"
                "\"evidence\":\"weight\",\"why\":\"%s. This says nothing "
                "about the board: whether a pull survives into a conversion "
                "could not be checked, so it is treated as not held and no "
                "impedance below is a measurement.\"}",
                scheme, tried, reason, why);
}

/* ---- the digital comparator -------------------------------------------- */

/* One level under one pull configuration, watched long enough to catch
 * something driving the pin intermittently. 24 ms is about 24 cycles of a
 * 1 kHz PWM backlight and two of a 60 Hz refresh - the same budget and the
 * same reasoning as probe_pin_observe(), deliberately, because the two must
 * not drift apart. */
static int pinchar_level(int gpio, bool up, bool down, bool *moved)
{
    return bfp_esp_read_level(gpio, up, down, moved);
}

/* Leave the pin as a plain input with no pull. Called after every pin, and
 * before returning from anywhere that could have left one applied. */
static void pinchar_release(int gpio)
{
    probe_release_one(gpio);
}

/* ---- RC timing --------------------------------------------------------- */

static portMUX_TYPE s_rc_mux = portMUX_INITIALIZER_UNLOCKED;

/* Apply, or remove, the internal pulls. GPIO_MODE_INPUT only: gpio_config()
 * reserves a pin chip-wide for any mode carrying OUTPUT and the input path has
 * no matching revoke (HW-8), so staying on the input path is both the
 * electrical safety rule of this file and the reason nothing here leaks a
 * reservation into the rest of the run. @req HW-12 */
static esp_err_t pinchar_set_pull(int gpio, bool up, bool down)
{
    gpio_config_t c = {
        .pin_bit_mask = 1ULL << gpio,
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = up   ? GPIO_PULLUP_ENABLE   : GPIO_PULLUP_DISABLE,
        .pull_down_en = down ? GPIO_PULLDOWN_ENABLE : GPIO_PULLDOWN_DISABLE,
#if SOC_GPIO_SUPPORT_PIN_HYS_FILTER
        .hys_ctrl_mode = GPIO_HYS_SOFT_DISABLE,   /* @req HW-12: where 0 is the eFuse's choice, the threshold would vary by part */
#endif
    };
    return gpio_config(&c);
}

static bool pinchar_has_adc(int gpio)
{
    adc_unit_t u;
    adc_channel_t c;
    return adc_channel_of(gpio, &u, &c);
}

/* Both sweeps share a refusal and a one-time ADC selftest. False means the
 * caller has already been told why, and must return. @req HW-12 */
static bool pinchar_sweep_guard(const char *doing)
{
    if (probe_panel_is_up()) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"a panel is being driven - %s "
                    "would reconfigure its data lines mid-transfer. Run: "
                    "panel off\"}", doing);
        return false;
    }
    /* Per sweep, not per boot: the note explains this transcript's -1 columns,
     * and a second sweep in the same session prints those columns again. The
     * selftest below stays once per boot - it measures the part. @req HW-12 */
    s_rail_noted[0] = s_rail_noted[1] = false;
    if (!s_adc_ready) {
        s_adc_ready = true;
        pinchar_adc_selftest();
    }
    return true;
}

/* ---- the 2x2 charge/decay grid, collected and not interpreted -----------
 *
 * Four raw counts per pin per repeat: {pull applied, no pull} x {rising from
 * 0, falling from 3.3}. Nothing here interprets them and nothing in the
 * firmware reads one, so this cannot change what a run concludes. Why each
 * column, the expected magnitudes and the clamp-diode reasoning:
 * the pin capacitance study (HW-12). The analysis is
 * probe/test/pin_decay_replay.py. @req HW-12
 */
#define PINDECAY_TRIALS       3
#define PINDECAY_PULL_CAP_US  1000    /* tau ~1 us: a thousandfold margin */
#define PINDECAY_FLOAT_CAP_US 20000   /* ~2.5 nA against 20 pF; a parameter */
#define PINDECAY_WATCH_US     3000    /* how long a crossing is watched after */
#define PINDECAY_SETTLE_MS    1
#define PINDECAY_EDGE_KEEP    3
#define PINDECAY_SPREAD_PCT   10      /* beyond this, two repeats disagree */

/* One scheduler tick, in ticks. pdMS_TO_TICKS(PINDECAY_SETTLE_MS) is ZERO at
 * this build's CONFIG_FREERTOS_HZ of 100, and vTaskDelay(0) yields only to
 * tasks at or above this one's priority - so a sweep whose only delay was
 * that one never let IDLE run and tripped the task watchdog. @req HW-12 */
#define PINDECAY_YIELD_TICKS  1

/* The largest ceiling the console will accept for a phase, a quarter of the
 * watchdog that phase can actually reach. A floating phase polls with the
 * scheduler up and starves IDLE, so the task watchdog bounds it. A pulled
 * phase polls with interrupts off, where IDLE never gets the chance and the
 * interrupt watchdog fires first - an order of magnitude tighter, and taken
 * from this build's own config rather than assumed. @req HW-12 */
#if CONFIG_ESP_TASK_WDT_EN
#define PINDECAY_FLOAT_MAX_US (CONFIG_ESP_TASK_WDT_TIMEOUT_S * 250000)
#else
#define PINDECAY_FLOAT_MAX_US 2000000
#endif
#if CONFIG_ESP_INT_WDT
#define PINDECAY_PULL_MAX_US  (CONFIG_ESP_INT_WDT_TIMEOUT_MS * 250)
#else
#define PINDECAY_PULL_MAX_US  75000
#endif

/* Not errors and never nulls: three different circuits. Which column a code
 * lands in is what keeps "never rose" and "never fell" apart, so they are
 * never collapsed. no_cross is the loudest - an external 4.7-10k pull parks a
 * pin short of the threshold, a different outcome from a longer time constant
 * and probably a stronger signal than any capacitance here. -4 is retired and
 * not reused: transcripts taken before 2026-09-19 carry it. @req HW-12 */
#define PINDECAY_NO_CROSS     (-1)
#define PINDECAY_NO_START     (-2)
#define PINDECAY_DECLINED     (-3)

enum { D_RISE_FL, D_RISE_PU, D_FALL_PD, D_FALL_FL, D_CELLS };

/* One floating phase. `edges` and `at[]` exist because "would not stabilise"
 * is ambiguous in a useful way: a pin something DRIVES is an active
 * peripheral announcing itself, a pin nothing drives is a high-Z node picking
 * up EMI, and only the pattern tells them apart. */
typedef struct {
    int32_t us;
    int     edges;
    int32_t at[PINDECAY_EDGE_KEEP];
    int32_t watched_us;
} pindecay_float_t;

/* SAFETY, which must be right because this runs on unidentified boards: no
 * phase below configures an output, so the most any of them puts into a clamp
 * diode is VDD/45k and never the tens of milliamps a push-pull drive into a
 * dead rail would be. Rising runs before falling because only falling charges
 * the pin at all; pins come back through probe_release_one(), which revokes the
 * reservation a config back to GPIO_MODE_INPUT would leak (HW-8). */

/* Park the pin at the rail a measurement starts from. Returns that level, or
 * -1 when the pull could not get it there - not a failure but the other half
 * of the no_cross story, seen from the far end. */
static int pindecay_park(int gpio, bool rising)
{
    int start = rising ? 0 : 1;
    pinchar_set_pull(gpio, !rising, rising);
    vTaskDelay(pdMS_TO_TICKS(PINDECAY_SETTLE_MS));
    return gpio_get_level(gpio) == start ? start : -1;
}

/* ---- the pulled phases (HW-12) ----------------------------------------- */
typedef struct {
    volatile uint32_t *address;
    uint32_t up, down;
} pull_register_t;

/* The classic ESP32 keeps an RTC pad's pulls in its RTC_IO register; every other pad and chip in IO_MUX. */
static pull_register_t pull_register_of(int gpio)
{
#if CONFIG_IDF_TARGET_ESP32
    if (rtc_gpio_is_valid_gpio(gpio)) {
        const rtc_io_desc_t *pad = &rtc_io_desc[rtc_io_num_map[gpio]];
        return (pull_register_t) {(volatile uint32_t *) pad->reg, pad->pullup, pad->pulldown};
    }
#endif
    return (pull_register_t) {(volatile uint32_t *) GPIO_PIN_MUX_REG[gpio], FUN_PU, FUN_PD};
}

typedef struct {
    uint32_t mask;
#if SOC_DEDICATED_GPIO_SUPPORTED
    dedic_gpio_bundle_handle_t bundle;
    int core;
#else
    uint32_t in_register;
#endif
} pad_input_t;

#if SOC_DEDICATED_GPIO_SUPPORTED
#define PAD_INPUT_NAME "dedic"
#else
#define PAD_INPUT_NAME "gpio_in"
#endif

/* Hazard: a bundle reads only on the core that made it; the task is unpinned. */
static bool pad_input_open(int gpio, pad_input_t *input)
{
#if SOC_DEDICATED_GPIO_SUPPORTED
    int pin = gpio, core = esp_cpu_get_core_id();
    dedic_gpio_bundle_config_t config = {.gpio_array = &pin, .array_size = 1, .flags.in_en = 1};
    if (dedic_gpio_new_bundle(&config, &input->bundle) != ESP_OK) {
        return false;
    }
    input->core = core;
    if (dedic_gpio_get_in_mask(input->bundle, &input->mask) != ESP_OK) {
        dedic_gpio_del_bundle(input->bundle);
        return false;
    }
    return true;
#else
    input->in_register = gpio < 32 ? GPIO_IN_REG : GPIO_IN1_REG;
    input->mask = 1u << (gpio % 32);
    return true;
#endif
}

static void pad_input_close(pad_input_t *input)
{
#if SOC_DEDICATED_GPIO_SUPPORTED
    dedic_gpio_del_bundle(input->bundle);
#else
    (void) input;
#endif
}

static inline bool pad_input_here(const pad_input_t *input)
{
#if SOC_DEDICATED_GPIO_SUPPORTED
    return esp_cpu_get_core_id() == input->core;
#else
    (void) input;
    return true;
#endif
}

static inline __attribute__((always_inline)) uint32_t pad_input_read(const pad_input_t *input)
{
#if SOC_DEDICATED_GPIO_SUPPORTED
    return dedic_gpio_cpu_ll_read_in() & input->mask;
#else
    return REG_READ(input->in_register) & input->mask;
#endif
}

/* Hazard: interrupts are off and nothing here may live in flash; inlined into its caller, it would. */
static IRAM_ATTR NOINLINE_ATTR int32_t flip_and_poll(volatile uint32_t *pull, uint32_t flipped,
                                                     const pad_input_t *input, uint32_t start_bits, uint32_t budget)
{
    uint32_t level, now, began = esp_cpu_get_cycle_count();
    *pull = flipped;
    do {
        level = pad_input_read(input);
        now = esp_cpu_get_cycle_count();
    } while (level == start_bits && now - began < budget);
    return level != start_bits ? (int32_t) (now - began) : PINDECAY_NO_CROSS;
}

/* The same loop with nothing flipped and no exit: what one poll costs on this chip, for the record. */
static IRAM_ATTR NOINLINE_ATTR uint32_t poll_period(const pad_input_t *input)
{
    uint32_t seen = 0, now = 0, began = esp_cpu_get_cycle_count();
    for (int poll = 0; poll < BOARD_FINGERPRINT_POLLS; poll++) {
        seen |= pad_input_read(input);
        now = esp_cpu_get_cycle_count();
    }
    (void) seen;
    return now - began;
}

/* Hazard: one store swaps the pulls; two writes would leave both or neither on in between. */
static int32_t pindecay_pulled(int gpio, bool rising, uint32_t budget)
{
    int start = pindecay_park(gpio, rising);
    if (start < 0) {
        return PINDECAY_NO_START;
    }
    pull_register_t pull = pull_register_of(gpio);
    for (int attempt = 0; attempt < 3; attempt++) {
        pad_input_t input;
        if (!pad_input_open(gpio, &input)) {
            break;
        }
        /* After the bundle took the pad (function and input enable live in this register too). */
        uint32_t parked = *pull.address;
        uint32_t flipped = rising ? (parked | pull.up) & ~pull.down : (parked | pull.down) & ~pull.up;
        int32_t cycles = PINDECAY_NO_START;
        taskENTER_CRITICAL(&s_rc_mux);
        bool here = pad_input_here(&input);
        if (here) {
            cycles = flip_and_poll(pull.address, flipped, &input, start ? input.mask : 0, budget);
        }
        taskEXIT_CRITICAL(&s_rc_mux);
        pad_input_close(&input);
        if (here) {
            return cycles;
        }
    }
    return PINDECAY_NO_START;
}

/* 64 polls on the first pin the sweep may pull, in the window's own conditions; -1 when none could be read. */
static int32_t pindecay_poll_cycles(int only_gpio)
{
    for (int gpio = 0; gpio < 49; gpio++) {
        if ((only_gpio >= 0 && gpio != only_gpio) || probe_pin_is_dangerous(gpio)) {
            continue;
        }
        pad_input_t input;
        if (!pad_input_open(gpio, &input)) {
            return -1;
        }
        uint32_t cycles = 0;
        taskENTER_CRITICAL(&s_rc_mux);
        bool here = pad_input_here(&input);
        if (here) {
            cycles = poll_period(&input);
        }
        taskEXIT_CRITICAL(&s_rc_mux);
        pad_input_close(&input);
        probe_release_one(gpio);
        return here ? (int32_t) cycles : -1;
    }
    return -1;
}

/* Microseconds from removing every pull to the pin leaving where the pull put
 * it, and what it did next. Milliseconds are the scale, so this runs off
 * esp_timer with the scheduler up: twenty milliseconds in a critical section
 * would be a worse defect than any measurement it bought. Preemption only
 * ever lengthens a reading, so every repeat is logged and the analysis takes
 * the minimum. Both directions, because the SIGN reads the panel's power
 * state - see the report. */
static void pindecay_float(int gpio, bool rising, uint32_t cap_us, int watch_us,
                           pindecay_float_t *out)
{
    memset(out, 0, sizeof(*out));
    for (int i = 0; i < PINDECAY_EDGE_KEEP; i++) {
        out->at[i] = -1;
    }
    int start = pindecay_park(gpio, rising);
    if (start < 0) {
        out->us = PINDECAY_NO_START;
        return;
    }
    int64_t t0 = esp_timer_get_time(), now = t0, stop = t0 + (int64_t) cap_us;
    pinchar_set_pull(gpio, false, false);    /* no pull at all: leakage only */

    int last = start;
    int32_t first = PINDECAY_NO_CROSS;
    while (now < stop) {
        now = esp_timer_get_time();
        int lvl = gpio_get_level(gpio);
        if (lvl == last) {
            continue;
        }
        last = lvl;
        if (out->edges < PINDECAY_EDGE_KEEP) {
            out->at[out->edges] = (int32_t) (now - t0);
        }
        out->edges++;
        if (first == PINDECAY_NO_CROSS) {
            first = (int32_t) (now - t0);
            /* Long enough for a driven line to show a period or a bouncing
             * threshold its cluster; short enough that an early crossing does
             * not cost what a timeout costs. */
            if (now + watch_us < stop) {
                stop = now + watch_us;
            }
        }
    }
    out->watched_us = (int32_t) (now - t0);
    /* The first crossing, whatever happened after it. A slow analog ramp
     * through an input buffer with no hysteresis bounces, so edge count is a
     * property of the threshold and not of the net: discarding a bounced
     * crossing threw away readings that repeat to about 1% across trials.
     * `edges` and `at[]` still travel with it and are what separate a driven
     * pin from a high-Z one picking up EMI. @req HW-12 */
    out->us = first;
}

/* How far two repeats of one phase disagree, as a percentage of the smaller.
 * A code matches only itself, and two of the same code agree without anything
 * having been measured, which is not the same claim as 0%. @req HW-12 */
#define PINDECAY_SPREAD_MIXED (-1)    /* one repeat crossed, the other did not */
#define PINDECAY_SPREAD_NONE  (-2)    /* both returned the same code */

static int pindecay_spread_pct(int32_t a, int32_t b)
{
    if (a < 0 || b < 0) {
        return a == b ? PINDECAY_SPREAD_NONE : PINDECAY_SPREAD_MIXED;
    }
    int32_t lo = a < b ? a : b, hi = a < b ? b : a;
    return lo == 0 ? (hi ? 100 : 0) : (int) ((hi - lo) * 100 / lo);
}

static void pindecay_yield(void)
{
    vTaskDelay(PINDECAY_YIELD_TICKS);
}

/*
 * Die temperature in tenths of a degree, or PINDECAY_NO_TEMP.
 *
 * A floating time is C/I and pad leakage roughly doubles per 10 C, so without
 * a temperature beside it two runs of the same board cannot be told from two
 * different boards: the same board an hour apart drifted a uniform ~5% in the
 * floating column. It is the die, not the room, and the sensor is not on the
 * classic ESP32 at all. @req HW-12
 */
#define PINDECAY_NO_TEMP  BFP_TEMP_NONE

static int pindecay_temp_dc(void)
{
#if SOC_TEMP_SENSOR_SUPPORTED
    temperature_sensor_handle_t h = NULL;
    temperature_sensor_config_t cfg = TEMPERATURE_SENSOR_CONFIG_DEFAULT(-10, 80);
    if (temperature_sensor_install(&cfg, &h) != ESP_OK) {
        return PINDECAY_NO_TEMP;
    }
    int out = PINDECAY_NO_TEMP;
    float c = 0;
    if (temperature_sensor_enable(h) == ESP_OK
        && temperature_sensor_get_celsius(h, &c) == ESP_OK) {
        out = (int) (c * 10);
    }
    temperature_sensor_disable(h);
    temperature_sensor_uninstall(h);
    return out;
#else
    return PINDECAY_NO_TEMP;
#endif
}

/* `,"temp_dc":N` for a scan line, or nothing where the chip has no sensor. */
static const char *pindecay_temp_json(int dc)
{
    static char buf[24];
    snprintf(buf, sizeof(buf), dc == PINDECAY_NO_TEMP ? "" : ",\"temp_dc\":%d", dc);
    return buf;
}

/* min/max only. A pin that averages to a plausible number while swinging
 * wildly is the clean-looking wrong data this sweep exists not to
 * manufacture, so no mean is ever computed. A code has no span. */
static void pindecay_span(int32_t v, int32_t *lo, int32_t *hi)
{
    if (v < 0) {
        return;
    }
    if (*lo < 0 || v < *lo) {
        *lo = v;
    }
    if (v > *hi) {
        *hi = v;
    }
}



static int cmp_u32(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *) a, y = *(const uint32_t *) b;
    return (x > y) - (x < y);
}

/*
 * Nanoseconds for the pin to rise from the pull-down rail to the input
 * buffer's high threshold under the internal pull-up. Returns -1 when the
 * pin never gets there, which is not a failure: it means something external
 * is holding it, and the digital comparator has already said so.
 *
 * The measurement is a median of PINCHAR_RC_TRIALS, not a mean, because the
 * failure mode is an outlier - one trial that caught an interrupt or a
 * refresh - and a mean carries an outlier into the answer while a median
 * discards it.
 *
 * Resolution is the poll loop, which is a register read and a compare: tens
 * of nanoseconds at 240 MHz. That is the floor, and it is stated in the
 * record rather than hidden, because it is what decides whether two pins can
 * be told apart. A bare pad is a few picofarads - a couple of hundred
 * nanoseconds - and a bus line into a controller input is tens, which is
 * microseconds. The gap is a factor of five or better, so the floor is not
 * the binding constraint; what is, is that the *baseline* differs per board
 * and per package, which is why this is only ever compared within one run.
 */
static int32_t pinchar_rise_ns(int gpio)
{
    int mhz = esp_clk_cpu_freq() / 1000000;
    if (mhz <= 0) {
        return -1;
    }
    uint32_t budget = (uint32_t) PINCHAR_RC_FAST_US * mhz;
    uint32_t got[PINCHAR_RC_TRIALS];
    int n = 0;

    for (int t = 0; t < PINCHAR_RC_TRIALS; t++) {
        /* The fast path is pindecay_pulled() rising - discharge through the
         * pull-down, release to the pull-up, time the rise with interrupts
         * off - so it lives there. What this adds is the two things the grid
         * deliberately has not got: a slow fallback for a net with a real
         * capacitor on it, and a median. */
        int32_t cyc = pindecay_pulled(gpio, true, budget);
        if (cyc == PINDECAY_NO_START) {
            return -1;              /* cannot be pulled down: not our question */
        }
        if (cyc == PINDECAY_NO_CROSS) {
            /* Slower than the fast budget. Anything out here is a net with a
             * capacitor on it rather than a signal line, so it is timed at
             * millisecond resolution with the scheduler running - the
             * distinction being made no longer needs nanoseconds. */
            int waited_us = 0;
            while (waited_us < PINCHAR_RC_SLOW_MS * 1000 && !gpio_get_level(gpio)) {
                esp_rom_delay_us(50);
                waited_us += 50;
            }
            if (!gpio_get_level(gpio)) {
                return -1;
            }
            got[n++] = (uint32_t) waited_us * mhz;
            continue;
        }
        got[n++] = (uint32_t) cyc;
    }
    if (!n) {
        return -1;
    }
    qsort(got, n, sizeof(got[0]), cmp_u32);
    uint32_t med = got[n / 2];
    return (int32_t) ((uint64_t) med * 1000 / mhz);
}

/* ---- turning readings into a class ------------------------------------- */

/*
 * The two channels this file is allowed to speak through, and the whole
 * point of separating them.
 *
 * DECISIVE is a fact about the circuit that survives every tolerance in this
 * file: it holds whatever the internal pull's real value is, whatever the
 * ADC's calibration is, whatever the supply is doing. Only a decisive class
 * may eliminate a pin.
 *
 * WEIGHT is everything else, and it may only reorder. A wrong weight costs
 * somebody a few minutes with a multimeter. A wrong elimination costs them
 * the right answer and they never find out it was available. Those are not
 * the same mistake and this file must not be able to confuse them.
 */
/* Inside the converter's trusted window at 12 dB. Outside it the response
 * compresses rather than staying linear, and the amplification from voltage
 * error to impedance error is worst exactly there. */
static bool in_window(int mv)
{
    return mv >= PINCHAR_ADC_LO_MV && mv <= PINCHAR_ADC_HI_MV;
}

static const char *EV_DECISIVE = "decisive";
static const char *EV_WEIGHT   = "weight";

/* What the board file, if there is one, says this pin is for. This is what
 * makes a recorded run scoreable against a netlist somebody traced from a
 * schematic: the class and the ground truth land on the same line. */
static const char *pinchar_role(const probe_board_t *b, int gpio)
{
    static const char *SPI[8] = {"sck", "mosi", "miso", "cs", "dc", "rst", "backlight", "busy"};
    static const char *I80[8] = {"wr", "rd", "dc", "cs", "rst", "backlight", "-", "-"};
    static const char *RGB[8] = {"de", "vsync", "hsync", "pclk", "backlight", "-", "-", "-"};
    static const char *QSPI[8] = {"sclk", "d0", "d1", "d2", "d3", "cs", "rst", "backlight"};
    if (!b) {
        return "";
    }
    const char **names = (b->bus == BUS_I80) ? I80
                       : (b->bus == BUS_RGB) ? RGB : (b->bus == BUS_QSPI) ? QSPI : SPI;
    for (int i = 0; i < 8; i++) {
        if (b->sig[i] == gpio) {
            return names[i];
        }
    }
    for (int i = 0; i < b->data_width && i < 16; i++) {
        if (b->data[i] == gpio) {
            return "data";
        }
    }
    for (int i = 0; i < 4; i++) {
        if (b->touch[i] == gpio) {
            return "touch";
        }
    }
    for (int i = 0; i < b->in_use_n && i < 40; i++) {
        if (b->in_use[i] == gpio) {
            return "in_use";
        }
    }
    return "";
}

/* @req HW-12 */
typedef struct {
    const char *model, *note;
    int a_x100, v_x100;
    board_fingerprint_ohms_t ohms;
} pinchar_impedance_t;

static const pinchar_impedance_t NO_IMPEDANCE = {"", "", -1, -1, {-1, -1, -1}};

static pinchar_impedance_t pinchar_impedance(const char *cls, int up_millivolts, int down_millivolts)
{
    pinchar_impedance_t out = NO_IMPEDANCE;
    bool up_ok = in_window(up_millivolts), dn_ok = in_window(down_millivolts), held_low = !strcmp(cls, "held_low");
    if (s_pull_held != 1) {
        out.note = "the internal pull does not survive into the conversion on this part, so the millivolts are a "
                   "floating pad and no impedance is derived from them";
    } else if (up_ok && dn_ok && up_millivolts > down_millivolts) {
        out.model = "thevenin";
        out.a_x100 = (PINCHAR_VDD_MV * 100) / (up_millivolts - down_millivolts) - 100;
        if (out.a_x100 > 0) {
            out.v_x100 = (int) (((int64_t) down_millivolts * (out.a_x100 + 100) * 100) / ((int64_t) out.a_x100 * PINCHAR_VDD_MV));
            out.ohms = (board_fingerprint_ohms_t) {
                .ohms = (int) ((int64_t) BOARD_FINGERPRINT_PULL_OHMS * 100 / out.a_x100),
                .low = (int) ((int64_t) BOARD_FINGERPRINT_PULL_OHMS_LOW * 100 / out.a_x100),
                .high = (int) ((int64_t) BOARD_FINGERPRINT_PULL_OHMS_HIGH * 100 / out.a_x100)};
        }
    } else if ((held_low && up_ok) || (!strcmp(cls, "held_high") && dn_ok)) {
        /* The other end assumed at a rail; `top` is a free pin's pull-up reading, not a nominal 3.3 V. */
        out.model = held_low ? "pulldown_assumed" : "pullup_assumed";
        out.v_x100 = held_low ? 0 : 100;
        out.ohms = board_fingerprint_external_pull_ohms(held_low ? up_millivolts : down_millivolts, s_top_millivolts, held_low);
        out.a_x100 = out.ohms.ohms > 0 ? (int) ((int64_t) BOARD_FINGERPRINT_PULL_OHMS * 100 / out.ohms.ohms) : -1;
        out.note = out.ohms.ohms > 0 ? "" : "within 30 mV of a rail, or no free pin read the rail this run, so the "
                                            "divider has no answer";
    } else {
        out.note = pinchar_no_impedance_note(up_millivolts, down_millivolts);
    }
    return out;
}

/* ---- the sweep --------------------------------------------------------- */

void probe_pins_characterise(int only_gpio, const probe_board_t *board)
{
    if (!pinchar_sweep_guard("characterising")) {
        return;
    }
    char chip_json[BFP_CHIP_KEY_BYTES];   /* @req HW-275 - the chip from this image's target, or no key at all */
    probe_emitf("{\"t\":\"charac\",\"phase\":\"start\",%s"
                "\"r_int_ohms\":%d,\"vil_mv\":%d,\"vih_mv\":%d,"
                "\"adc_window_mv\":[%d,%d],\"board\":\"%s\","
                "\"note\":\"r_int is a datasheet typical with no published "
                "tolerance, so ohms below are derived and never decisive\"}",
                bfp_chip_key_json(CONFIG_IDF_TARGET, chip_json, sizeof(chip_json)),
                BOARD_FINGERPRINT_PULL_OHMS, PINCHAR_VIL_MV, PINCHAR_VIH_MV,
                PINCHAR_ADC_LO_MV, PINCHAR_ADC_HI_MV, board ? board->id : "-");

    int n_meas = 0, n_adc = 0, n_decl = 0, n_loaded = 0;

    for (int p = 0; p < 49; p++) {
        if (only_gpio >= 0 && p != only_gpio) {
            continue;
        }
        const char *role = pinchar_role(board, p);
        if (probe_pin_is_dangerous(p)) {
            if (only_gpio >= 0) {
                probe_emitf("{\"t\":\"charac\",\"gpio\":%d,\"class\":\"reserved\","
                            "\"evidence\":\"decisive\",\"why\":\"this chip keeps "
                            "it for flash, PSRAM, the console, or does not bond "
                            "it out\"}", p);
            }
            n_decl++;
            continue;
        }

        bool moved = false;
        int up = pinchar_level(p, true, false, &moved);
        int dn = pinchar_level(p, false, true, &moved);
        /* Both pulls at once: two ~45 kohm resistors, one to each rail, so
         * the pin rests at VDD/2 from a 22.5 kohm source. That is the most
         * sensitive configuration available without an ADC - the resting
         * point is in the middle rather than at a rail, so an external
         * impedance comparable to the pull tips the reading instead of being
         * swamped by it - and it is also where the ADC is most accurate. */
        int both = pinchar_level(p, true, true, &moved);

        int mv_up = -1, mv_dn = -1, mv_both = -1;
        bool has_adc = pinchar_has_adc(p);
        if (has_adc) {
            n_adc++;
            mv_up = pinchar_adc_mv(p, true, false);
            mv_dn = pinchar_adc_mv(p, false, true);
            mv_both = pinchar_adc_mv(p, true, true);
        }

        /* --- the class, most decisive statement first ---------------------
         *
         * Order matters and it is the same order as probe_pin_observe(): a
         * pin that moved while a pull was held is being driven by something
         * else, and that outranks every other reading because it is the one
         * that says "do not drive this". */
        const char *cls, *ev, *why;
        int32_t rise = -1;

        if (moved) {
            cls = "driven"; ev = EV_DECISIVE;
            why = "the level changed while an internal pull was held, so "
                  "something else is driving this pin";
        } else if (up == 0 && dn == 0) {
            cls = "held_low"; ev = EV_DECISIVE;
            why = "reads low even against the internal pull-up, so the "
                  "external path to ground is stiffer than about a third of "
                  "the pull - roughly 15k or less. Nothing that has to swing "
                  "full-rail can live here";
        } else if (up == 1 && dn == 1) {
            cls = "held_high"; ev = EV_DECISIVE;
            why = "reads high even against the internal pull-down, so there "
                  "is an external pull-up stiffer than about 15k, or "
                  "something driving it high";
        } else if (up == 0 && dn == 1) {
            cls = "inverted"; ev = EV_DECISIVE;
            why = "follows the opposite of every pull applied to it. This "
                  "should not be physically possible and is worth "
                  "investigating before anything else in this run is trusted";
        } else if (up == 1 && dn == 0) {
            cls = "free"; ev = EV_DECISIVE;
            why = "follows both internal pulls, so nothing external is "
                  "stiffer than the pull. That is decisive about resistance "
                  "and says nothing at all about capacitance";
        } else {
            cls = "partial"; ev = EV_WEIGHT;
            why = "a pull could not be applied, so the pair that would "
                  "classify this pin was never completed";
        }

        /* --- the ADC refinement, where there is one and it is believable -
         *
         * Two readings under the two pulls determine (V_x, R_x) completely,
         * and a = R_int/R_x comes out with the internal pull's tolerance
         * cancelled. It is computed only when both readings are inside the
         * converter's trusted window: outside it the numbers are compressed
         * rather than linear, and the amplification factor VDD/(VDD - V)
         * turns a small voltage error into a large resistance error exactly
         * there. A stiff external pull-up to the rail is the case that lands
         * outside, which is worth saying plainly - it is the case this
         * method cannot measure. */
        /* Which reading can carry an impedance, and under what model.
         *
         * The two-reading solve is the general one and it needs both
         * readings inside the converter's trusted window. A pin stiff enough
         * to be interesting usually does not oblige: an external pull-UP
         * parks the pin above 2475 mV even against the internal pull-down,
         * because that is what "held high" means, and 2475 mV is already
         * past where this converter is linear. So an externally pulled-up
         * pin - an I2C bus, a reset line, a button - can be *detected* by
         * the comparator and cannot be *graded* by the ADC. That asymmetry
         * is not a limitation of this code, it is where the silicon's
         * measurement range and the input buffer's threshold happen to sit
         * relative to each other, and it is worth knowing before anybody
         * writes 4.7k into a board file.
         *
         * A pin held low by an external pull-DOWN is the case that works:
         * the internal pull-up lifts it to VDD/(a+1), which for anything
         * between about 2k and 15k lands in the middle of the converter's
         * range. That is a MOSFET gate resistor, which is a backlight.
         *
         * Where only one reading is usable, the other end of the network is
         * assumed rather than measured - tied to VDD for a pin held high,
         * to ground for one held low - and the record says so in `model`,
         * because an assumption that is not visible is an assumption
         * somebody will read as a measurement.
         */
        pinchar_impedance_t impedance = has_adc ? pinchar_impedance(cls, mv_up, mv_dn) : NO_IMPEDANCE;
        int a_x100 = impedance.a_x100, v_x100 = impedance.v_x100;
        const char *model = impedance.model, *adc_note = impedance.note;
        board_fingerprint_ohms_t ohms = impedance.ohms;   /* derived from a typical - never decisive */

        /* The redundant third reading. A linear resistive network puts the
         * both-pulls point at VDD (a v + 1)/(a + 2) and a clamp does not, so
         * a large disagreement is the one thing here that can separate a
         * resistance from a diode. Deliberately generous: it is only allowed
         * to say "not a plain resistor", never to say what it is instead. */
        if (a_x100 > 0 && v_x100 >= 0 && mv_both >= 0 && in_window(mv_both)) {
            int pred = (int) (((int64_t) PINCHAR_VDD_MV
                               * ((int64_t) a_x100 * v_x100 / 100 + 100))
                              / (a_x100 + 200));
            int err = mv_both > pred ? mv_both - pred : pred - mv_both;
            if (err > 250) {
                cls = "nonlinear"; ev = EV_WEIGHT;
                why = "the reading with both pulls applied disagrees with "
                      "what a resistive divider predicts, which is what a "
                      "clamp does - an LED, an ESD diode, a base-emitter "
                      "junction. Reading a clamp as an impedance is how this "
                      "method would report confident nonsense, so it reports "
                      "the disagreement instead";
            }
        }

        /* --- capacitance, for the pins resistance has nothing to say about
         *
         * Only meaningful on a pin the comparator called free: anything held
         * either way is not charging through our pull, and the rise time
         * would be measuring the external pull rather than the net. */
        if (!strcmp(cls, "free")) {
            rise = pinchar_rise_ns(p);
        }
        int c_pf = -1;
        if (rise > 0) {
            /* C = t / (R ln4). In femtofarads first so the integer division
             * does not eat the answer on a bare pad. */
            int64_t ff = ((int64_t) rise * 1000000)
                         / ((int64_t) BOARD_FINGERPRINT_PULL_OHMS * PINCHAR_LN4_X1000 / 1000);
            c_pf = (int) (ff / 1000);
        }

        n_meas++;
        if (strcmp(cls, "free") != 0) {
            n_loaded++;
        }

        probe_emitf("{\"t\":\"charac\",\"gpio\":%d,\"class\":\"%s\","
                    "\"evidence\":\"%s\",\"up\":%d,\"dn\":%d,\"both\":%d,"
                    "\"mv_up\":%d,\"mv_dn\":%d,\"mv_both\":%d,"
                    "\"a_x100\":%d,\"v_x100\":%d,\"r_ohms\":%d,\"r_ohms_range\":[%d,%d],\"model\":\"%s\","
                    "\"rise_ns\":%d,\"c_pf\":%d,\"adc\":%s,\"role\":\"%s\","
                    "\"why\":\"%s\"%s%s%s}",
                    p, cls, ev, up, dn, both, mv_up, mv_dn, mv_both,
                    a_x100, v_x100, ohms.ohms, ohms.low, ohms.high, model, (int) rise, c_pf,
                    has_adc ? "true" : "false", role, why,
                    adc_note[0] ? ",\"adc_note\":\"" : "",
                    adc_note[0] ? adc_note : "", adc_note[0] ? "\"" : "");
        pinchar_release(p);
    }

    /* The capacitance baseline, and why it is only computed at the end.
     *
     * A picofarad figure on its own means very little: it carries the pad,
     * the package and whatever the board does everywhere. What carries
     * information is the spread across one chip in one run, because every
     * pin on it shares the same internal pull, the same threshold and the
     * same temperature - so the comparison between pins is clean even though
     * neither number is. A pin well above the run's own floor is a pin with
     * something on it, and that is a weight and never more. */
    probe_emitf("{\"t\":\"charac\",\"phase\":\"done\",\"measured\":%d,"
                "\"with_adc\":%d,\"declined_by_chip\":%d,\"not_free\":%d,"
                "\"evidence\":\"weight\",\"note\":\"compare rise_ns between "
                "pins in THIS run, never between runs or boards: the pull, "
                "the threshold and the package are shared within a run and "
                "not across them. A pin several times the run's floor has a "
                "net on it; that reorders what to probe first and eliminates "
                "nothing.\"}", n_meas, n_adc, n_decl, n_loaded);
}

/* Isolation, for every pin and not pin by pin: a pull left on a neighbour
 * couples into whatever is measured next, so a sweep that parked only the pin
 * it was about to read would describe the board's surroundings and call them
 * the pin. probe_release_one() is gpio_reset_pin() plus a plain input config
 * with neither pull bit set, which is that state exactly. @req HW-12 */
static void pindecay_park_all(int *parked, int *unparked)
{
    for (int p = 0; p < 49; p++) {
        if (probe_pin_is_dangerous(p)) {
            (*unparked)++;
        } else {
            probe_release_one(p);
            (*parked)++;
        }
    }
}

/* The run-wide constants three functions here need, so they are passed once
 * rather than as eight positional arguments each. @req HW-12 */
typedef struct {
    int      mhz;
    int      trials;
    int      float_cap_us;
    int      pull_cap_us;
    int      only_gpio;
    bool     descending;
    uint32_t pull_cap_cyc;
    int      watch_us;     /* how long a crossing is watched after; 0 stops at the first */
    bool     quick;        /* the identify scan: one yield per pin, not per phase */
    int      sid;          /* > 0: the raw scan goes out as fpscan lines tagged with this */
    int      temp_dc;
    int32_t  poll_cycles;  /* BOARD_FINGERPRINT_POLLS polls of the window's input, cycles; -1 unread */
    void   (*on_pin)(void *ctx, const bfp_decay_obs_t *obs);   /* set: quiet, @req HW-34 */
    void    *ctx;
} pindecay_run_t;

/* The conditions, so a pasted transcript is comparable to another one without
 * anybody having to remember what was true at the time. @req HW-12 */
static void pindecay_emit_header(const pindecay_run_t *r, int parked,
                                 int unparked, bool paired)
{
    if (r->sid > 0) {
        probe_emitf("{\"t\":\"fpscan\",\"sid\":%d,\"sweep\":\"%s\",\"phase\":\"begin\",\"cap_us\":%d,"
                    "\"trials\":%d,\"pull_cap_us\":%d,\"watch_us\":%d,\"order\":\"%s\",\"cpu_mhz\":%d,"
                    "\"input\":\"%s\",\"polls\":%d,\"poll_cyc\":%d%s}",
                    r->sid, r->quick ? "quick" : "full", r->float_cap_us, r->trials, r->pull_cap_us,
                    r->watch_us, r->descending ? "down" : "up", r->mhz, PAD_INPUT_NAME, BOARD_FINGERPRINT_POLLS,
                    (int) r->poll_cycles, pindecay_temp_json(r->temp_dc));
    }
    if (r->on_pin) {
        return;   /* the fingerprint's sweep says nothing more of its own */
    }
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    probe_emitf("{\"t\":\"decay\",\"phase\":\"begin\",\"chip\":%d,\"rev\":%d,"
                "\"cpu_mhz\":%d,\"trials\":%d,\"pull_cap_cyc\":%u,"
                "\"pull_cap_us\":%d,\"float_cap_us\":%d,\"watch_us\":%d,"
                "\"panel_driven\":false,\"adc_pull_held\":%d,"
                "\"isolation\":\"all others Hi-Z, no pull\",\"parked\":%d,"
                "\"unparked\":%d,\"order\":\"%s\",\"only_gpio\":%d,"
                "\"spread_pct\":%d,\"temp_dc\":%d,\"paired_with\":\"%s\","
                "\"pulled\":\"register flip\",\"input\":\"%s\",\"polls\":%d,\"poll_cyc\":%d}",
                (int) chip.model, (int) chip.revision, r->mhz, r->trials,
                (unsigned) r->pull_cap_cyc, r->pull_cap_us, r->float_cap_us,
                r->watch_us, s_pull_held, parked, unparked,
                r->descending ? "descending" : "ascending", r->only_gpio,
                PINDECAY_SPREAD_PCT, pindecay_temp_dc(),
                paired ? "the run's own inventory" : "a fresh observe", PAD_INPUT_NAME,
                BOARD_FINGERPRINT_POLLS, (int) r->poll_cycles);
    /* The sentinels as a map a parser can read, and a pointer to the prose.
     * Two lines of English - 786 and 820 bytes - used to follow this one and
     * were dropped unprinted in every run ever taken, because they did not fit
     * the emit buffer. No measurement was ever lost; 1.6 kB of documentation
     * per boot was, and documentation belongs where a reader looks it up.
     * @req HW-12 */
    probe_emitf("{\"t\":\"decay\",\"phase\":\"begin\",\"codes\":{\"no_cross\":"
                "%d,\"no_start\":%d,\"declined\":%d},\"docs\":\"probe/"
                "PROBING.md 4.1\"}",
                PINDECAY_NO_CROSS, PINDECAY_NO_START, PINDECAY_DECLINED);
}

/* A phase polls without yielding, so the verbose sweep yields after each. The quick one keeps the pins' own yield only:
 * a phase is <= 1 ms (float cap 1 ms, pull cap 1 ms), so IDLE and the task watchdog are served once per pin. @req HW-12 */
static void pindecay_phase_yield(const pindecay_run_t *r)
{
    if (!r->quick) {
        pindecay_yield();
    }
}

/* One pin, one repeat: the four cells and the line that carries them. `v` is
 * filled with a count or a code per cell. `edges` takes the rising and falling
 * crossing counts. A yield between phases, because a phase polls without one
 * and the sweep must not starve IDLE. @req HW-12 */
static void pindecay_one_trial(int gpio, int t, int seq, const char *word, int idle,   // namecheck: ok existing names, only the strap argument removed
                               const pindecay_run_t *r, int32_t *v, int *edges)
{
    pindecay_float_t rf, ff;
    memset(&rf, 0, sizeof(rf));
    memset(&ff, 0, sizeof(ff));
    rf.us = ff.us = PINDECAY_DECLINED;
    for (int i = 0; i < PINDECAY_EDGE_KEEP; i++) {
        rf.at[i] = ff.at[i] = -1;
    }
    for (int i = 0; i < D_CELLS; i++) {
        v[i] = PINDECAY_DECLINED;
    }
    /* The rising pair first: only a falling measurement charges the pin,
     * so if the falling pair ever has to be withdrawn every transcript
     * already taken still carries the rising. */
    pindecay_float(gpio, true, (uint32_t) r->float_cap_us, r->watch_us, &rf);
    v[D_RISE_FL] = rf.us;
    pindecay_phase_yield(r);
    v[D_RISE_PU] = pindecay_pulled(gpio, true, r->pull_cap_cyc);
    pindecay_phase_yield(r);
    v[D_FALL_PD] = pindecay_pulled(gpio, false, r->pull_cap_cyc);
    pindecay_phase_yield(r);
    pindecay_float(gpio, false, (uint32_t) r->float_cap_us, r->watch_us, &ff);
    v[D_FALL_FL] = ff.us;
    pindecay_phase_yield(r);
    edges[0] = rf.edges;
    edges[1] = ff.edges;
    if (r->on_pin) {
        return;
    }
    /* One line per pin per trial, carrying its own measurement and nothing
     * else: the run's constants are stated once in `begin`, and no parser
     * reads them from here. @req HW-12 */
    probe_emitf("{\"t\":\"decay\",\"gpio\":%d,\"seq\":%d,\"trial\":%d,"
                "\"state\":\"%s\",\"loaded\":%s,\"idle\":%d,"
                "\"rise_pu_cyc\":%d,\"fall_pd_cyc\":%d,"
                "\"rise_float_us\":%d,\"rise_edges\":%d,"
                "\"rise_at\":[%d,%d,%d],\"rise_watch_us\":%d,"
                "\"fall_float_us\":%d,\"fall_edges\":%d,"
                "\"fall_at\":[%d,%d,%d],\"fall_watch_us\":%d}",
                gpio, seq, t, word, pl_measured_loaded(word) ? "true" : "false",
                idle, (int) v[D_RISE_PU], (int) v[D_FALL_PD],
                (int) v[D_RISE_FL], rf.edges,
                (int) rf.at[0], (int) rf.at[1], (int) rf.at[2],
                (int) rf.watched_us,
                (int) v[D_FALL_FL], ff.edges,
                (int) ff.at[0], (int) ff.at[1], (int) ff.at[2],
                (int) ff.watched_us);
}

/* What one pin's repeats came to, so the summary is a plain print. `worst_pct`
 * is -1 when no two repeats were comparable - fewer than two of them, or one
 * crossed where another did not - and never a percentage nobody measured.
 * @req HW-12 */
typedef struct {
    int32_t lo[D_CELLS], hi[D_CELLS];
    int     edge_lo[2], edge_hi[2];
    int     done;
    int     worst_pct;
    bool    unstable;
    char    why[120];
} pindecay_pin_t;

/* The spread, and deliberately no central value, plus the settled divider
 * where the chip can read one. The ADC comes AFTER the timing grid because
 * configuring a channel floats the pad; it is read twice per pull so the log
 * carries a spread rather than one sample of something that may be moving.
 * @req HW-12 */
static void pindecay_emit_summary(int gpio, int seq, const char *word, int idle,
                                  const pindecay_pin_t *s, bool measure_adc)
{
    int mv[4] = {-1, -1, -1, -1};
    if (measure_adc) {
        mv[0] = pinchar_adc_mv(gpio, true, false);
        mv[1] = pinchar_adc_mv(gpio, true, false);
        mv[2] = pinchar_adc_mv(gpio, false, true);
        mv[3] = pinchar_adc_mv(gpio, false, true);
    }
    probe_emitf("{\"t\":\"decay\",\"gpio\":%d,\"seq\":%d,\"summary\":true,"
                "\"state\":\"%s\",\"loaded\":%s,\"idle\":%d,"
                "\"trials_done\":%d,\"unstable\":%s,\"float_spread_pct\":%d,"
                "\"why\":\"%s\","
                "\"rise_pu_cyc\":[%d,%d],\"fall_pd_cyc\":[%d,%d],"
                "\"rise_float_us\":[%d,%d],\"fall_float_us\":[%d,%d],"
                "\"rise_edges\":[%d,%d],\"fall_edges\":[%d,%d],"
                "\"adc\":%s,\"mv_up\":[%d,%d],\"mv_dn\":[%d,%d],"
                "\"adc_pull_held\":%d}",
                gpio, seq, word, pl_measured_loaded(word) ? "true" : "false",
                idle, s->done, s->unstable ? "true" : "false", s->worst_pct,
                s->why,
                (int) s->lo[D_RISE_PU], (int) s->hi[D_RISE_PU],
                (int) s->lo[D_FALL_PD], (int) s->hi[D_FALL_PD],
                (int) s->lo[D_RISE_FL], (int) s->hi[D_RISE_FL],
                (int) s->lo[D_FALL_FL], (int) s->hi[D_FALL_FL],
                s->edge_lo[0], s->edge_hi[0], s->edge_lo[1], s->edge_hi[1],
                measure_adc ? "true" : "false",
                mv[0], mv[1], mv[2], mv[3], s_pull_held);
}

/* The two float cells of this repeat against the last one, worst first, and
 * the verdict that goes with it. @req HW-12 */
static void pindecay_compare(pindecay_pin_t *s, const int32_t *v,
                             const int32_t *prev)
{
    int a = pindecay_spread_pct(v[D_RISE_FL], prev[D_RISE_FL]);
    int b = pindecay_spread_pct(v[D_FALL_FL], prev[D_FALL_FL]);
    if (a == PINDECAY_SPREAD_MIXED || b == PINDECAY_SPREAD_MIXED) {
        s->unstable = true;
        strlcpy(s->why, "one repeat of a floating phase crossed and another "
                        "did not", sizeof(s->why));
        return;                 /* a percentage measured earlier still stands */
    }
    int worst = a > b ? a : b;  /* both PINDECAY_SPREAD_NONE: nothing to keep */
    if (worst > s->worst_pct) {
        s->worst_pct = worst;
    }
    if (worst > PINDECAY_SPREAD_PCT) {
        s->unstable = true;
        snprintf(s->why, sizeof(s->why),
                 "two repeats of a floating phase disagreed by %d%%, past the "
                 "%d%% this run calls noise", worst, PINDECAY_SPREAD_PCT);
    }
}

/* The raw scan of one pin, one short line: per trial the pulled rise and fall cycles and the first rise and fall
 * crossing in us (a negative number is a code). About 40 bytes per trial, so 3 trials stay under 300 bytes, far
 * inside probe_emitf's 1024. @req HW-12 */
static void pindecay_emit_raw(int gpio, int seq, const char *word, const pindecay_run_t *r,
                              const int32_t raw[][4], int n)
{
    char tr[200];
    int len = 0;
    for (int t = 0; t < n && len < (int) sizeof(tr) - 48; t++) {
        len += snprintf(tr + len, sizeof(tr) - (size_t) len, "%s[%d,%d,%d,%d]", t ? "," : "", (int) raw[t][0],
                        (int) raw[t][1], (int) raw[t][2], (int) raw[t][3]);
    }
    probe_emitf("{\"t\":\"fpscan\",\"sid\":%d,\"sweep\":\"%s\",\"g\":%d,\"seq\":%d,\"state\":\"%s\",\"tr\":[%s]}",
                r->sid, r->quick ? "quick" : "full", gpio, seq, word, tr);
}

/* A count or percentage for the record's int16 field; the grammar allows 6 digits, the spread 3. */
static int16_t pindecay_count16(int v)
{
    return (int16_t) (v > INT16_MAX ? INT16_MAX : v);
}

/* The fewest and most edges seen after each release over the repeats. */
static void pindecay_edge_span(pindecay_pin_t *s, const int *edges)
{
    for (int i = 0; i < 2; i++) {
        if (s->edge_lo[i] < 0 || edges[i] < s->edge_lo[i]) {
            s->edge_lo[i] = edges[i];
        }
        if (edges[i] > s->edge_hi[i]) {
            s->edge_hi[i] = edges[i];
        }
    }
}

/* The pin's raw values to the record's collector; a cell no trial gave a time for keeps its first trial's code. */
static void pindecay_hand_over(int gpio, int idle, const pindecay_pin_t *s, const int32_t *code,   // namecheck: ok existing names, only the strap argument removed
                               const pindecay_run_t *r)
{
    int32_t cell[D_CELLS];
    for (int i = 0; i < D_CELLS; i++) {
        cell[i] = s->lo[i] >= 0 ? s->lo[i] : code[i];
    }
    bfp_decay_obs_t observation = {.gpio = gpio, .rise_pu = cell[D_RISE_PU], .fall_pd = cell[D_FALL_PD],
                         .rise_us = cell[D_RISE_FL], .fall_us = cell[D_FALL_FL], .edges_after_rise = pindecay_count16(s->edge_lo[0]),
                         .edges_after_fall = pindecay_count16(s->edge_lo[1]), .spread_percent = pindecay_count16(s->worst_pct < 999 ? s->worst_pct : 999),
                         .idle_level = (int8_t) idle, .unstable = s->unstable};
    r->on_pin(r->ctx, &observation);
}

/* Every repeat of one pin. Returns true if it would not agree with itself.
 * @req HW-12 */
static bool pindecay_one_pin(int gpio, int seq, const char *word, int idle, const pindecay_run_t *r)   // namecheck: ok existing names, only the strap argument removed
{
    int32_t prev[D_CELLS];
    pindecay_pin_t s;
    memset(&s, 0, sizeof(s));
    for (int i = 0; i < D_CELLS; i++) {
        s.lo[i] = s.hi[i] = -1;
        prev[i] = 0;
    }
    s.edge_lo[0] = s.edge_lo[1] = -1;
    s.worst_pct = -1;

    int32_t raw[9][4];
    int32_t code[D_CELLS];   /* the first trial's code per cell: what a cell holds when no trial gave a time */
    for (int t = 0; t < r->trials; t++) {
        int32_t v[D_CELLS];
        int edges[2];
        pindecay_one_trial(gpio, t, seq, word, idle, r, v, edges);
        raw[t][0] = v[D_RISE_PU];
        raw[t][1] = v[D_FALL_PD];
        raw[t][2] = v[D_RISE_FL];
        raw[t][3] = v[D_FALL_FL];
        s.done++;
        for (int i = 0; i < D_CELLS; i++) {
            pindecay_span(v[i], &s.lo[i], &s.hi[i]);
        }
        if (t == 0) {
            memcpy(code, v, sizeof(code));
        }
        pindecay_edge_span(&s, edges);
        /* Stop early on a pin that will not agree with itself: it would
         * otherwise burn the full ceiling on every remaining repeat for a
         * number nothing will use, and across 40 pins and four phases that is
         * where the time goes. Two readings establish disagreement; a third
         * would not resolve it. */
        if (t > 0) {
            pindecay_compare(&s, v, prev);
            if (s.unstable) {
                break;
            }
        }
        for (int i = 0; i < D_CELLS; i++) {
            prev[i] = v[i];
        }
    }
    if (r->on_pin) {
        if (r->sid > 0) {
            pindecay_emit_raw(gpio, seq, word, r, raw, s.done);
        }
        pindecay_hand_over(gpio, idle, &s, code, r);
    } else {
        pindecay_emit_summary(gpio, seq, word, idle, &s, pinchar_has_adc(gpio));
    }
    return s.unstable;
}

/* A ceiling in microseconds: the caller's, the built-in default, or the most
 * this phase may poll for without reaching the watchdog that can see it. */
static int pindecay_cap(int want, int fallback, int ceiling)
{
    int v = want > 0 ? want : fallback;
    return v > ceiling ? ceiling : v;
}

/* ---- N+1 coupling: does holding one pin move its neighbours? ------------
 *
 * @req HW-27 (need/accepts: requirements/HW-27.md)
 *
 * Finds what the fully-isolated sweep above cannot by design: an
 * enable/reset line shared across nets, seen as U moving while only H was
 * touched. SAFETY: H is soft-driven by the internal pull only, same as the
 * file header, never GPIO_MODE_OUTPUT. COST: every U is parked, released
 * together, and watched by ONE poll per (H, direction) over
 * GPIO_IN_REG/GPIO_IN1_REG - O(H x directions), not O(H x U x directions).
 */

#define PINCOUPLE_CAP_US     5000   /* generous next to a shared net's
                                     * few-hundred-nanosecond-to-microsecond
                                     * coupling; the isolated sweep's own
                                     * float phase runs 4x longer (20000 us)
                                     * because THAT is timing leakage-limited
                                     * decay on a bare pad, which this is
                                     * not - a pin actually tied to H moves
                                     * far faster. Still clamped below like
                                     * every other ceiling in this file. */
#define PINCOUPLE_SETTLE_MS  1

/* Every U pin's outcome from one shared poll, indexed by gpio number
 * directly so a caller never reconstructs which bit was which. `watched`
 * is false for H itself, a dangerous pin, or a pin this direction's park
 * would have stranded across a reset. @req HW-27 */
typedef struct {
    int32_t first_us[49];
    bool    watched[49];
} pincouple_group_t;

static inline bool pincouple_masked(int gpio, uint32_t mask0, uint32_t mask1)
{
    return gpio < 32 ? (mask0 & (1u << gpio)) != 0
                     : (mask1 & (1u << (gpio - 32))) != 0;
}

/* Every bit in `moved` (bank base 0 or 32) gets `now - t0` as its first
 * crossing, and is cleared from it. Called once per bank per poll iteration
 * so pincouple_watch_group() never repeats the scan-and-record loop. */
static inline void pincouple_record_crossings(uint32_t moved, int base,
                                              int64_t now, int64_t t0,
                                              int32_t *first_us)
{
    while (moved) {
        int b = __builtin_ctz(moved);
        first_us[base + b] = (int32_t) (now - t0);
        moved &= moved - 1;
    }
}

/* Which pins may join U for this H: not H, not one probe_pin_is_dangerous() already keeps Hi-Z for the run. @req HW-27 */
static int pincouple_build_group(int h, uint32_t *mask0, uint32_t *mask1)   // namecheck: ok existing names, only the strap argument removed
{
    *mask0 = *mask1 = 0;
    int n = 0;
    for (int u = 0; u < 49; u++) {
        if (u == h || probe_pin_is_dangerous(u)) {
            continue;
        }
        if (u < 32) {
            *mask0 |= (1u << u);
        } else {
            *mask1 |= (1u << (u - 32));
        }
        n++;
    }
    return n;
}

static void pincouple_set_group_pull(uint32_t mask0, uint32_t mask1,
                                     bool up, bool down)
{
    for (int u = 0; u < 49; u++) {
        if (pincouple_masked(u, mask0, mask1)) {
            pinchar_set_pull(u, up, down);
        }
    }
}

/* Pins 32 and up; a die with fewer pins (the C3) has no such register. */
static uint32_t gpio_in_upper_word(void)
{
#if SOC_GPIO_PIN_COUNT > 32
    return REG_READ(GPIO_IN1_REG);
#else
    return 0;
#endif
}

/* Every watched pin, one crossing time each, from a single register read per
 * iteration - scheduler up, never a critical section, like pindecay_float().
 * `parked_high` says which rail the group was parked to (watch a fall vs a
 * rise). Stops the moment every watched pin has crossed, so real coupling
 * finishes in microseconds and only nothing-coupled spends the full cap_us.
 * @req HW-27 */
static void pincouple_watch_group(uint32_t mask0, uint32_t mask1,
                                  bool parked_high, uint32_t cap_us,
                                  pincouple_group_t *out)
{
    memset(out, 0, sizeof(*out));
    for (int p = 0; p < 49; p++) {
        out->first_us[p] = PINDECAY_NO_CROSS;
        out->watched[p]  = pincouple_masked(p, mask0, mask1);
    }

    uint32_t remaining0 = mask0, remaining1 = mask1;
    int64_t t0 = esp_timer_get_time();
    int64_t stop = t0 + (int64_t) cap_us;
    int64_t now = t0;
    while (now < stop && (remaining0 || remaining1)) {
        now = esp_timer_get_time();
        uint32_t in0 = REG_READ(GPIO_IN_REG);
        uint32_t in1 = gpio_in_upper_word();
        uint32_t moved0 = remaining0 & (parked_high ? ~in0 : in0);
        uint32_t moved1 = remaining1 & (parked_high ? ~in1 : in1);
        pincouple_record_crossings(moved0, 0, now, t0, out->first_us);
        pincouple_record_crossings(moved1, 32, now, t0, out->first_us);
        remaining0 &= ~moved0;
        remaining1 &= ~moved1;
    }
}

/* One held pin, one direction. U is parked opposite the rail H is about to
 * be held at, so a pin actually coupled to H shows up as an early crossing
 * TOWARD H's level: park U low and watch it rise when H is held up, park U
 * high and watch it fall when H is held down - the same rising/falling
 * framing pindecay_pulled()/pindecay_float() use, watched as one group
 * instead of one pin at a time. @req HW-27 */
static void pincouple_one_direction(int h, bool hold_up, uint32_t cap_us)
{
    uint32_t mask0, mask1;
    pincouple_build_group(h, &mask0, &mask1);
    /* Park U opposite the rail H is about to be held at. */
    pincouple_set_group_pull(mask0, mask1, /*up=*/!hold_up, /*down=*/hold_up);
    vTaskDelay(pdMS_TO_TICKS(PINCOUPLE_SETTLE_MS));

    /* Confirm the park actually took before H moves and before release: a
     * bit that never reached its park level is no_start, not no_cross -
     * pindecay_park()'s distinction, generalised to the group, and dropped
     * from the watched set so it cannot be misread as a pin that stayed put
     * once H was held. @req HW-27 */
    uint32_t in0 = REG_READ(GPIO_IN_REG), in1 = gpio_in_upper_word();
    uint32_t good0 = hold_up ? (mask0 & ~in0) : (mask0 & in0);
    uint32_t good1 = hold_up ? (mask1 & ~in1) : (mask1 & in1);
    uint32_t bad0 = mask0 & ~good0, bad1 = mask1 & ~good1;

    pinchar_set_pull(h, hold_up, !hold_up);   /* the one pull driving anything */
    pincouple_set_group_pull(mask0, mask1, false, false);   /* Hi-Z, together */

    pincouple_group_t g;
    pincouple_watch_group(good0, good1, /*parked_high=*/!hold_up, cap_us, &g);
    for (int p = 0; p < 49; p++) {
        if (pincouple_masked(p, bad0, bad1)) {
            g.watched[p] = true;
            g.first_us[p] = PINDECAY_NO_START;
        }
    }

    pinchar_release(h);

    /* Two parallel arrays, one line per (h, dir): a transcript with every
     * held pin never needs one line per pair - see the cost note above
     * pincouple_watch_group(). Sized for 49 pins with room to spare;
     * probe_emitf refuses rather than truncates if this ever overflows. */
    char u_list[220] = "", t_list[300] = "";
    size_t up_ = 0, tp_ = 0;
    int n = 0;
    for (int p = 0; p < 49; p++) {
        if (!g.watched[p]) {
            continue;
        }
        up_ += (size_t) snprintf(u_list + up_, sizeof(u_list) - up_,
                                 "%s%d", n ? "," : "", p);
        tp_ += (size_t) snprintf(t_list + tp_, sizeof(t_list) - tp_,
                                 "%s%d", n ? "," : "", (int) g.first_us[p]);
        n++;
    }
    probe_emitf("{\"t\":\"couple\",\"h\":%d,\"dir\":\"%s\",\"n\":%d,"
                "\"u\":[%s],\"first_us\":[%s]}",
                h, hold_up ? "up" : "down", n, u_list, t_list);
}

/* Runs immediately after the isolated sweep, in the same `decay` command and
 * the same transcript - all measurements belong in one place, not a
 * second command somebody has to remember to also run. `only_gpio` narrows
 * H the same way it narrows the sweep above; every other safe pin is still
 * eligible as U. @req HW-27 */
static void probe_pins_couple_sweep(int only_gpio, uint32_t cap_us)
{
    int64_t began = esp_timer_get_time();
    int n_h = 0;

    probe_emitf("{\"t\":\"couple\",\"phase\":\"begin\",\"cap_us\":%u,"
                "\"settle_ms\":%d,\"only_gpio\":%d,\"directions\":[\"up\","
                "\"down\"],\"isolation\":\"H held by one internal pull "
                "only, never an output; every other safe pin parked then "
                "released together and watched as one group, not one pin "
                "at a time\"}",
                (unsigned) cap_us, PINCOUPLE_SETTLE_MS, only_gpio);
    probe_emitf("{\"t\":\"couple\",\"phase\":\"begin\",\"codes\":{"
                "\"no_cross\":%d,\"no_start\":%d},\"note\":\"first-crossing "
                "us per (h,dir,u); compare against this pin's own "
                "rise_float_us/fall_float_us above, within this run only - "
                "nothing here decides that\",\"docs\":\"probe/PROBING.md "
                "4.1\"}",
                PINDECAY_NO_CROSS, PINDECAY_NO_START);

    for (int h = 0; h < 49; h++) {
        if (only_gpio >= 0 && h != only_gpio) {
            continue;
        }
        if (probe_pin_is_dangerous(h)) {
            continue;
        }
        pincouple_one_direction(h, true, cap_us);
        pindecay_yield();
        pincouple_one_direction(h, false, cap_us);
        pindecay_yield();
        n_h++;
    }

    probe_emitf("{\"t\":\"couple\",\"phase\":\"done\",\"h_pins\":%d,"
                "\"ms\":%d,\"note\":\"collected, not interpreted - nothing "
                "in this firmware compares a couple record to a decay "
                "record. python3 probe/test/pin_decay_replay.py "
                "<transcript>\"}",
                n_h, (int) ((esp_timer_get_time() - began) / 1000));
}

/* @req HW-12 */
/* The run's closing line, then phase 2 - unless the fingerprint ran it. @req HW-12 */
static void pindecay_finish(const pindecay_run_t *r, int n_pins, int n_unstable, int64_t began)
{
    if (r->sid > 0) {
        probe_emitf("{\"t\":\"fpscan\",\"sid\":%d,\"sweep\":\"%s\",\"phase\":\"done\",\"pins\":%d,\"ms\":%d%s}",
                    r->sid, r->quick ? "quick" : "full", n_pins, (int) ((esp_timer_get_time() - began) / 1000),
                    pindecay_temp_json(pindecay_temp_dc()));
    }
    if (r->on_pin) {
        return;
    }
    probe_emitf("{\"t\":\"decay\",\"phase\":\"done\",\"pins\":%d,"
                "\"unstable\":%d,\"ms\":%d,\"temp_dc\":%d,\"note\":\"collected, not "
                "interpreted: nothing in this firmware reads these numbers and "
                "no question is asked about them. rise_pu_cyc and fall_pd_cyc "
                "are CPU cycles under an internal pull and scale with the "
                "net's capacitance - the same capacitance through different "
                "resistors, so a pin where they disagree has something "
                "asymmetric on it, which is what a clamp diode is. "
                "rise_float_us and fall_float_us are microseconds with NO pull "
                "applied and scale with capacitance over leakage current. "
                "Every array is [min,max] over the repeats and never a mean. "
                "Compare pins WITHIN this run only. python3 "
                "probe/test/pin_decay_replay.py <transcript>\"}",
                n_pins, n_unstable,
                (int) ((esp_timer_get_time() - began) / 1000),
                pindecay_temp_dc());

    /* Phase 2, same command, same transcript: does holding one pin move a
     * neighbour nothing was applied to. See the section above this
     * function for why it is a group measurement and not a matrix. */
    uint32_t couple_cap = (uint32_t) pindecay_cap(0, PINCOUPLE_CAP_US,
                                                  PINDECAY_FLOAT_MAX_US);
    probe_pins_couple_sweep(r->only_gpio, couple_cap);
}

/* The quick form's settings are fixed, the verbose form's are the caller's within the watchdog ceilings. */
static pindecay_run_t pindecay_make_run(const probe_decay_opts_t *d)
{
    pindecay_run_t r = {
        .mhz          = esp_clk_cpu_freq() / 1000000,
        .trials       = d->quick ? 1 : (d->trials > 0 && d->trials <= 9) ? d->trials : PINDECAY_TRIALS,
        .float_cap_us = d->quick ? BFP_DECAY_CAP_US
                                 : pindecay_cap(d->float_cap_us, PINDECAY_FLOAT_CAP_US, PINDECAY_FLOAT_MAX_US),
        .watch_us     = d->quick ? 0 : PINDECAY_WATCH_US,
        .quick        = d->quick,
        .sid          = d->sid,
        .temp_dc      = pindecay_temp_dc(),
        .poll_cycles  = -1,
        .pull_cap_us  = pindecay_cap(d->pull_cap_us, PINDECAY_PULL_CAP_US, PINDECAY_PULL_MAX_US),
        .only_gpio    = d->only_gpio,
        .descending   = d->descending,
        .on_pin       = d->on_pin,
        .ctx          = d->ctx,
    };
    r.pull_cap_cyc = (uint32_t) r.pull_cap_us * r.mhz;
    if (d->scan) {
        *d->scan = (bfp_decay_scan_t) {.quick = r.quick, .descending = r.descending, .cap_us = r.float_cap_us,
                                       .pull_cap_us = r.pull_cap_us, .watch_us = r.watch_us, .trials = r.trials,
                                       .temp_dc = r.temp_dc, .id = r.sid, .input = PAD_INPUT_NAME,
                                       .poll_cycles = -1, .floor_cycles = -1};
    }
    return r;
}

void probe_pins_decay_sweep(const char **state, const probe_decay_opts_t *opts)
{
    if (!pinchar_sweep_guard("a decay sweep")) {
        return;
    }
    probe_decay_opts_t d = {.only_gpio = -1};
    if (opts) {
        d = *opts;
    }
    pindecay_run_t r = pindecay_make_run(&d);

    int parked = 0, unparked = 0;
    pindecay_park_all(&parked, &unparked);
    r.poll_cycles = pindecay_poll_cycles(r.only_gpio);
    if (d.scan) {
        d.scan->poll_cycles = r.poll_cycles;
    }
    pindecay_emit_header(&r, parked, unparked, state != NULL);

    int64_t began = esp_timer_get_time();
    int n_pins = 0, n_unstable = 0;
    for (int i = 0; i < 49; i++) {
        int p = r.descending ? 48 - i : i;
        if (r.only_gpio >= 0 && p != r.only_gpio) {
            continue;
        }
        const char *word = probe_pin_is_dangerous(p) ? NULL
                         : state ? state[p] : probe_pin_observe(p, NULL);
        if (!word) {
            continue;           /* reserved, or the caller never measured it */
        }
        /* Where the pin rests with nothing applied - what "it was already at
         * the target level" looks like, and on a floating pad a reading. */
        pinchar_set_pull(p, false, false);
        vTaskDelay(pdMS_TO_TICKS(PINDECAY_SETTLE_MS));
        int idle = gpio_get_level(p);
        if (pindecay_one_pin(p, n_pins, word, idle, &r)) {
            n_unstable++;
        }
        n_pins++;
        probe_release_one(p);
        pindecay_yield();
    }
    pindecay_finish(&r, n_pins, n_unstable, began);
}

/* ---- the pin race's pads (HW-96) --------------------------------------- */

static void race_park(const uint32_t group[2], bool rising, probe_race_stores_t *stores, uint32_t watched[2])
{
    for (int gpio = 0; gpio < 49; gpio++) {
        if (pincouple_masked(gpio, group[0], group[1])) {
            pinchar_set_pull(gpio, !rising, rising);
        }
    }
    vTaskDelay(PINDECAY_YIELD_TICKS);
    uint32_t level[2] = {REG_READ(GPIO_IN_REG), gpio_in_upper_word()};
    stores->count = 0;
    for (int bank = 0; bank < 2; bank++) {
        watched[bank] = group[bank] & (rising ? ~level[bank] : level[bank]);
    }
    for (int gpio = 0; gpio < 49; gpio++) {
        if (!pincouple_masked(gpio, group[0], group[1])) {
            continue;
        }
        /* Hazard: the classic ESP32's GPIO 32 and 33 share one RTC_IO register, so their bits go in one store. */
        pull_register_t pull = pull_register_of(gpio);
        int at = 0;
        while (at < stores->count && stores->address[at] != (uintptr_t) pull.address) {
            at++;
        }
        if (at == stores->count) {
            stores->address[at] = (uintptr_t) pull.address;
            stores->value[at] = *pull.address;
            stores->count++;
        }
        uint32_t value = stores->value[at];
        stores->value[at] = rising ? (value | pull.up) & ~pull.down : (value | pull.down) & ~pull.up;
    }
}

/* Hazard: interrupts stay off from here until race_finish(); nothing between may live in flash. */
static IRAM_ATTR void race_release(const probe_race_stores_t *stores, bool backward)
{
    taskENTER_CRITICAL(&s_rc_mux);
    for (int index = 0; index < stores->count; index++) {
        int at = backward ? stores->count - 1 - index : index;
        *(volatile uint32_t *) stores->address[at] = stores->value[at];
    }
}

static IRAM_ATTR uint32_t race_read(int bank)
{
#if SOC_GPIO_PIN_COUNT > 32
    return REG_READ(bank ? GPIO_IN1_REG : GPIO_IN_REG);
#else
    return bank ? 0 : REG_READ(GPIO_IN_REG);
#endif
}

static IRAM_ATTR void race_finish(void)
{
    taskEXIT_CRITICAL(&s_rc_mux);
}

static void race_done(const uint32_t group[2])
{
    for (int gpio = 0; gpio < 49; gpio++) {
        if (pincouple_masked(gpio, group[0], group[1])) {
            probe_release_one(gpio);
        }
    }
}

const probe_race_hal_t *probe_race_hal(void)
{
    static const probe_race_hal_t HAL = {.park = race_park, .release = race_release, .read = race_read,
                                         .finish = race_finish, .done = race_done};
    return &HAL;
}
