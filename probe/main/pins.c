/*
 * Suggesting a pin the board file does not know.
 *
 * The method is elimination first, popularity second, in that order. Every
 * board file records what each pin is already doing, and the chip itself rules
 * out its flash, PSRAM, unbonded and console pins — so the honest answer to
 * "which pin is the backlight on" starts by removing everything it cannot be.
 * Only then does frequency get a say, and only over what survived.
 *
 * The evidence is thin and the probe says so: the counts come from the board
 * files in this repo, and the sample size travels with every suggestion. A
 * suggestion is a place to point a multimeter, not a fact — the board file
 * stays `unknown` until something measures it.
 */
/* @req HW-4 */
#include <string.h>

#include "panel_map.h"
#include "logic.h"
#include "probe.h"
#include "board_io_pad.h"

/* ---- observing what a pin is actually doing ----------------------------- */

/*
 * A board file says what a pin is for. The pin itself says whether anything is
 * already holding it, which is a different and more trustworthy question.
 *
 * Read it twice, once against an internal pull-up and once against a
 * pull-down. A pin with nothing on it follows the internal pull both times; a
 * pin that refuses to follow is being held by something stronger, and a pin
 * that a display driver would have to swing full-rail cannot be one of those.
 *
 * Then, where the chip has an ADC on the pin, measure it. That catches the
 * case the digital test reads as an ordinary logic level but is not one: a
 * resistor divider parks the pin at mid-rail. That is exactly what GPIO17 on
 * the 3.5" board is - a battery sense divider - and it is why an I2C scan
 * there returned a confident, repeatable, entirely false ACK.
 */
#include "driver/gpio.h"
#include "esp_private/esp_gpio_reserve.h"
#include "driver/i2c_master.h"
#include "esp_rom_sys.h"
#include "esp_adc/adc_oneshot.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "bfp_esp.h"

/* The ADC units are board_fp's (bfp_adc_unit(), the one owner): a refusal here is said once,
 * or a caller in a loop would say it per reading. @req HW-12 */
bool probe_adc_unit(adc_unit_t unit, adc_oneshot_unit_handle_t *out)
{
    static bool said[2];
    int idx = (unit == ADC_UNIT_1) ? 0 : 1;
    bool ok = bfp_adc_unit(unit, out);
    if (!ok && !said[idx]) {
        said[idx] = true;
        probe_emitf("{\"t\":\"err\",\"msg\":\"ADC unit %d could not be "
                    "acquired (a C3's ADC2 never is), so mv on its pins is -1. "
                    "Reported once; not retried\",\"unit\":%d}",
                    idx + 1, idx + 1);
    }
    return ok;
}

static int hal_read_millivolts(void *context, int gpio, bool up, bool down)
{
    (void) context;
    return board_fingerprint_read_millivolts(gpio, up, down, probe_adc_unit);
}

static bool hal_reserved(void *ctx, int gpio)
{
    (void) ctx;
    return probe_pin_is_dangerous(gpio);
}

/* The shared observer's HAL, with this probe's reserved rule (19/20 and 43/44 relaxed) and its once-only
 * report of an ADC unit it could not get. */
const bfp_hal_t *probe_pin_hal(void)
{
    static bfp_hal_t hal;
    if (!hal.read_pull) {
        hal = *bfp_esp_hal();
        hal.reserved = hal_reserved;
        hal.read_millivolts = hal_read_millivolts;
    }
    return &hal;
}

const char *probe_pin_observe(int gpio, int *out_mv)
{
    return probe_pin_observe_ex(gpio, out_mv, NULL);
}

const char *probe_pin_observe_ex(int gpio, int *out_mv,
                                 probe_pin_reading_t *out)
{
    if (out) {
        out->digital_up = out->digital_dn = -1;
        out->mv_up = out->mv_dn = -1;
        out->moved = false;
    }
    if (probe_pin_is_dangerous(gpio)) {
        return "reserved";
    }
    /* Reading is high-impedance and the internal pulls are ~45k, so nothing
     * here can damage a pin or whatever is on it. What it *does* do is
     * reconfigure the pin - which floats it if it was an output, and corrupts
     * any transfer in flight. So it is refused while a panel is being driven,
     * where a data line or the pixel clock would be pulled out from under it. */
    if (probe_panel_is_up()) {
        return "busy";
    }
    /* Measured and classed by the fingerprint's own observer (board_fp), so the record's pin
     * classes are exactly this function's words. @req HW-34 */
    bfp_reading_t rd;
    char cls = bfp_observe(probe_pin_hal(), gpio, &rd);
    if (out_mv) {
        *out_mv = rd.mv_dn;
    }
    if (out) {
        out->digital_up = rd.digital_up;
        out->digital_dn = rd.digital_dn;
        out->mv_up = rd.mv_up;
        out->mv_dn = rd.mv_dn;
        out->moved = rd.moved;
    }
    return probe_pin_word(cls);
}

const char *probe_pin_word(char cls)
{
    switch (cls) {
    case 'F': return "free";
    case 'H': return "held_high";
    case 'L': return "held_low";
    case 'A': return "analog";
    case 'X': return "active";
    case 'U': return "unstable";
    case 'R': return "reserved";
    case 'B': return "busy";
    default:  return "unusable";
    }
}

/* Each strap among the pins about to be driven is named with its boot consequence; `list` gets `,"straps":[..]` or nothing. @req HW-79 */
void probe_straps_note(const int *pins, int count, char *list, size_t size)
{
    int straps[8] = {0}, named = 0;
    for (int index = 0; index < count && named < 8; index++) {
        const char *caution = pins[index] >= 0 ? probe_pin_caution(pins[index]) : NULL;
        if (caution) {
            probe_emitf("{\"t\":\"caution\",\"pin\":%d,\"msg\":\"%s\",\"reset\":\"the probe does not reset the chip "
                        "while this pin is driven\"}", pins[index], caution);
            straps[named++] = pins[index];
        }
    }
    char body[40];
    pl_join_ints(body, sizeof body, straps, named);
    snprintf(list, size, "%s%s%s", named ? ",\"straps\":[" : "", named ? body : "", named ? "]" : "");
}

void probe_pins_observe_all(void)
{
    int free_n = 0;
    if (probe_panel_is_up()) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"a panel is being driven - "
                    "observing would reconfigure its data lines mid-transfer. "
                    "Run: panel off\"}");
        return;
    }
    for (int p = 0; p < 49; p++) {
        if (probe_pin_is_dangerous(p)) {
            continue;
        }
        int mv = -1;
        const char *state = probe_pin_observe(p, &mv);
        const char *care = probe_pin_caution(p);
        if (mv >= 0) {
            probe_emitf("{\"t\":\"observe\",\"pin\":%d,\"state\":\"%s\",\"mv\":%d%s%s%s}",
                        p, state, mv, care ? ",\"caution\":\"" : "",
                        care ? care : "", care ? "\"" : "");
        } else {
            probe_emitf("{\"t\":\"observe\",\"pin\":%d,\"state\":\"%s\"%s%s%s}",
                        p, state, care ? ",\"caution\":\"" : "",
                        care ? care : "", care ? "\"" : "");
        }
        if (!strcmp(state, "free")) {
            free_n++;
        }
    }
    probe_emitf("{\"t\":\"observe\",\"free\":%d,\"note\":\"free means the pin "
                "followed an internal pull both ways, so nothing external is "
                "holding it. analog means it sits at mid-rail - a divider, "
                "which reads as a clean logic level and is not one.\"}", free_n);
}


/* ---- finding a touch bus nobody wrote down ------------------------------ */

/*
 * An I2C bus is externally pulled up - 4.7k is the usual value, and the 7"
 * board file records exactly that. Against the chip's ~45k internal pull-down
 * a 4.7k pull-up holds the pin near 2.99 V, so it never follows the pull down
 * and the voltage estimates the resistor:
 *
 *     R_ext = R_pulldown * (VDD - V) / V
 *
 * That is enough to tell a bus line from a pin merely driven high, and it
 * turns a 40-pin guessing game into a handful of candidates. It is not proof
 * - a reset line with a pull-up looks identical - so the candidates are then
 * *scanned*, and only an address that answers is reported. Narrow by
 * measurement, confirm by transaction.
 */
#define R_PULLDOWN_OHMS 45000
#define VDD_MV          3300

typedef struct { int sda, scl; uint8_t addr; } i2c_hit_t;

/* ---- what moves when you touch the panel -------------------------------- */

/*
 * A finger is an instrument. Any pin whose level changes while the panel is
 * held is wired to the touch subsystem, and therefore is not a display pin -
 * which makes this an elimination as well as an identification, and a free
 * one, since the operator is already there.
 *
 * The signal is real but narrow, and the limits matter more than the trick:
 *
 *  - A capacitive panel behind its own controller only moves its INT line, so
 *    at best this claims one pin.
 *  - If INT is not routed to the MCU, nothing moves at all. That is not a
 *    failure and must not be reported as one: this project's own 3.5" board
 *    reaches GPIO0 only through a resistor that is not populated.
 *  - A resistive panel wired straight to GPIOs is the rich case - touching it
 *    shorts two layers through 300-500 ohms of sheet resistance, which is
 *    detectable between pins with no controller involved at all. That is what
 *    MCUFRIEND's diagnose_Touchpins does, and it is the only other real pin
 *    discovery on a display board found anywhere. Not implemented here yet;
 *    it needs a drive-one-read-the-rest sweep, which is a different shape
 *    from this one.
 */
/* Shared by the two watches below, which never run at once. */
static int s_watch_pins[32], s_watch_base[32];

static bool idles_free_or_high(int gpio)
{
    if (probe_pin_is_dangerous(gpio)) {
        return false;
    }
    const char *state = probe_pin_observe(gpio, NULL);
    return !strcmp(state, "held_high") || !strcmp(state, "free");
}

/* Pins a finger may move: free or idling high under the pull-up, and the chip's input-only pins read with no
 * pull (an ESP32's 34-39, where a resistive panel's PENIRQ sits); one of those not holding still is dropped. */
static int touch_watch_setup(char *read_only, size_t size)
{
    int count = 0, quiet[8], quiet_count = 0;
    for (int gpio = 0; gpio < 49 && count < (int) (sizeof s_watch_pins / sizeof s_watch_pins[0]); gpio++) {
        bool input_only = pin_read_only(probe_chip_kind(), gpio);   /* @req HW-87 */
        if (!input_only && !idles_free_or_high(gpio)) {
            continue;
        }
        gpio_config_t config = {
            .pin_bit_mask = 1ULL << gpio,
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = input_only ? GPIO_PULLUP_DISABLE : GPIO_PULLUP_ENABLE,
        };
        gpio_config(&config);
        int level = gpio_get_level(gpio);
        bool steady = true;
        for (int read = 0; input_only && read < 8; read++) {
            vTaskDelay(pdMS_TO_TICKS(2));
            steady = steady && gpio_get_level(gpio) == level;
        }
        if (!steady) {
            continue;
        }
        if (input_only) {
            quiet[quiet_count++] = gpio;
        }
        s_watch_pins[count] = gpio;
        s_watch_base[count++] = level;
    }
    pl_join_ints(read_only, size, quiet, quiet_count);
    return count;
}

/* The pins set up, named, and a finger asked for: how many are watched, or -1 when the operator skipped. */
static int touch_watch_start(void)
{
    char read_only[40];
    int count = touch_watch_setup(read_only, sizeof read_only);
    static const probe_option_t GO[] = {
        {"ready", "I am touching it now"},
        {"skip",  "Skip this"},
    };
    probe_emitf("{\"t\":\"note\",\"msg\":\"watching %d pins, those in read_only as inputs with no pull. Press and "
                "HOLD a finger anywhere on the panel, then confirm.\",\"read_only\":[%s]}", count, read_only);
    if (probe_ask("touch.hold", "Hold a finger on the panel and confirm",
                  PROBE_UI_BUTTONS, GO, 2, 60000) != 0) {
        return -1;
    }
    return count;
}

int probe_touch_moved(uint64_t *moved, int seconds)
{
    *moved = 0;
    probe_xpt2046_note_touch(0);   /* @req HW-87: asked only after the operator said there is touch */
    int watched_count = touch_watch_start();
    if (watched_count < 0) {
        return -1;
    }

    int count = 0;
    TickType_t end = xTaskGetTickCount() + pdMS_TO_TICKS(seconds * 1000);
    while (xTaskGetTickCount() < end) {
        for (int watched = 0; watched < watched_count; watched++) {
            int gpio = s_watch_pins[watched];
            if (gpio_get_level(gpio) != s_watch_base[watched]) {
                if (!(*moved >> gpio & 1ULL)) {
                    probe_emitf("{\"t\":\"activity\",\"pin\":%d,\"idle\":%d,"
                                "\"note\":\"moved under a finger - wired to touch, "
                                "so not a display pin\"}", gpio, s_watch_base[watched]);
                    count++;
                }
                *moved |= 1ULL << gpio;
                s_watch_base[watched] = !s_watch_base[watched];
            }
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    probe_xpt2046_note_touch(*moved);
    return count;
}

/* ---- the pin that moves when you touch the panel ------------------------ */

/*
 * A touch INT line idles high and pulses low on contact. Nothing measurable
 * distinguishes it from any other pulled-up pin while the panel is untouched -
 * so this is a genuine fork: the probe cannot proceed without a finger.
 */
void probe_find_touch_int(int seconds)
{
    if (probe_panel_is_up()) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"a panel is up - run: panel off\"}");
        return;
    }
    int watched_count = touch_watch_start();
    if (watched_count < 0) {
        return;
    }

    int moved = 0;
    TickType_t end = xTaskGetTickCount() + pdMS_TO_TICKS(seconds * 1000);
    while (xTaskGetTickCount() < end) {
        for (int watched = 0; watched < watched_count; watched++) {
            if (gpio_get_level(s_watch_pins[watched]) != s_watch_base[watched]) {
                probe_emitf("{\"t\":\"activity\",\"pin\":%d,\"idle\":%d,\"now\":%d,"
                            "\"likely\":\"touch INT - it moved while the panel was "
                            "held\"}", s_watch_pins[watched], s_watch_base[watched], !s_watch_base[watched]);
                s_watch_base[watched] = !s_watch_base[watched];
                moved++;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (!moved) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"nothing moved. Either the INT line "
                    "is not wired to the MCU - which the 3.5\\\" board file records "
                    "as the case there - or the controller needs its I2C bus "
                    "initialised before it will assert it.\"}");
    }
}


/* ---- driving, and then checking that it worked --------------------------
 *
 * @req HW-8
 * Until the person confirmed the screen every output is at GPIO_DRIVE_CAP_0, about 5 mA: a contest is survivable, not unlikely. So the level
 * is read back off the pad, and a pin that loses is released at once and never tried harder, which could damage something. That finds a short
 * or a strong driver, not every output: against one of some 100 to 300 ohms the pad stops between the levels and may read as having followed. */
/* How long a pad is given to arrive, how often it is looked at, and the point
 * past which arriving is worth reporting. */
#define DRIVE_SETTLE_US  8000
#define DRIVE_POLL_US      25
#define DRIVE_SLOW_US     500

static unsigned long long s_struck;

bool probe_pin_struck(int gpio)
{
    return gpio >= 0 && gpio < 64 && (s_struck >> gpio & 1ULL) != 0;
}

void probe_release_one(int gpio)
{
    if (gpio < 0 || !probe_pin_release_allowed(gpio)) {
        return;
    }
    /* The reservation an output config took, then a plain floating input. Not gpio_reset_pin(): it pulls the line up on the way,
     * and on a clock whose panel has no chip select that edge is one bit too many. @req HW-8 */
    gpio_config_t floating = {.pin_bit_mask = 1ULL << gpio, .mode = GPIO_MODE_INPUT};
    esp_gpio_revoke(1ULL << gpio);   /* first: gpio_config warns about a pin still reserved */
    gpio_config(&floating);
    probe_pad_strength(gpio, false);
}

/* A pad the chip itself took (flash, PSRAM): its strength is the chip's. */
static bool pad_is_the_chips(int gpio)
{
    return probe_pin_is_dangerous(gpio) && esp_gpio_is_reserved(1ULL << gpio);
}

/* @req HW-8. The one place a picture's drive strength is set. The bus drivers and gpio_config() never touch it, so what is set before a bus
 * opens holds while it runs. A pad the chip itself took is not weakened, and one with no output is left alone. */
void probe_pad_strength(int gpio, bool gentle)
{
    if (!GPIO_IS_VALID_OUTPUT_GPIO(gpio) || (gentle && pad_is_the_chips(gpio))) {
        return;
    }
    gpio_set_drive_capability(gpio, gentle ? BOARD_IO_PAD_GENTLE : board_io_pad_default(gpio));
}

/* @req HW-8. The same for an I2C pair, at 10 mA rather than 5, set before a bus opens. A pad left so is only weaker than at reset;
 * whatever drives it next sets its own strength. */
void probe_i2c_pads(int sda_gpio, int scl_gpio)
{
    const int pins[] = {sda_gpio, scl_gpio};
    for (int line = 0; line < 2; line++) {
        if (GPIO_IS_VALID_OUTPUT_GPIO(pins[line]) && !pad_is_the_chips(pins[line])) {
            gpio_set_drive_capability(pins[line], BOARD_IO_PAD_I2C);
        }
    }
}

/* Read from the pads, not from a list: a crash clears a list and leaves the pads weak. No pad leaves reset at the gentle strength, so one that
 * reads it was weakened by a probe; one at the I2C strength was too, unless it leaves reset there or the chip took it (its bootloader may set
 * its own). It is let go first, since an output still held must not turn strong. */
void probe_pads_restore(void)
{
    for (int gpio = 0; gpio < GPIO_NUM_MAX; gpio++) {
        gpio_drive_cap_t strength;
        if (!GPIO_IS_VALID_OUTPUT_GPIO(gpio) || gpio_get_drive_capability(gpio, &strength) != ESP_OK) {
            continue;
        }
        if (strength == BOARD_IO_PAD_GENTLE || (strength == BOARD_IO_PAD_I2C && (int) strength < board_io_pad_default(gpio) && !pad_is_the_chips(gpio))) {
            probe_release_one(gpio);
            probe_pad_strength(gpio, false);   /* a console pin is not let go of, and put back all the same */
        }
    }
}

/* A push-pull output at the weakest strength, for a line a bit-banged bus toggles; the level is latched before the output is enabled. */
void probe_pad_output(int gpio, int level)
{
    gpio_set_level(gpio, level);
    probe_pad_strength(gpio, true);
    gpio_config_t output = {.pin_bit_mask = 1ULL << gpio, .mode = GPIO_MODE_OUTPUT};
    gpio_config(&output);
    gpio_set_level(gpio, level);
}

/* HW-23: BUSY-gated bring-up. RockBase's own hardware test log measured a
 * 2873ms BUSY-hold during a real NM-EPD-420 refresh (github.com/RockBase-iot/
 * NM-EPD-420, README.md, the "[T1] BUSY self-check" line, fetched
 * 2026-09-18) - this cap is sized off that real figure with real margin, not
 * guessed. This is a PANEL-REFRESH wait on the panel's own clock, and must
 * never be confused with probe_ask()'s 120000ms *human-response* timeout -
 * different waits, on different clocks. Conflating them (an instant-redraw
 * assumption carried over from LCD bring-up) is the exact mistake this
 * requirement exists to correct. */
#define PROBE_BUSY_WAIT_CAP_MS 8000
#define PROBE_BUSY_POLL_MS     20

/* Polls a BUSY pin until it deasserts. Returns true if it deasserted inside
 * the cap; false if the wait was cut short - a false return is diagnostic
 * (the panel may still genuinely be mid-refresh), never silently read as
 * "the panel is broken". busy_gpio < 0 (no busy pin sourced, e.g. an LCD
 * board) is a no-op success - there is nothing to wait on. @req HW-23 */
bool probe_wait_busy_deassert(int busy_gpio, bool active_high)
{
    if (busy_gpio < 0) {
        return true;
    }
    /* Every other gpio_config() call site in this file checks this first;
     * this one did not, and a bad match handing back 19/20 as "busy" would
     * have driven native USB the same way the observation sweep once did. */
    if (probe_pin_is_dangerous(busy_gpio)) {
        return false;
    }
    gpio_config_t in = {.pin_bit_mask = 1ULL << busy_gpio,
                        .mode = GPIO_MODE_INPUT};
    if (gpio_config(&in) != ESP_OK) {
        return false;
    }
    int waited = 0;
    int busy_level = active_high ? 1 : 0;
    while (gpio_get_level(busy_gpio) == busy_level
           && waited < PROBE_BUSY_WAIT_CAP_MS) {
        vTaskDelay(pdMS_TO_TICKS(PROBE_BUSY_POLL_MS));
        waited += PROBE_BUSY_POLL_MS;
    }
    bool deasserted = gpio_get_level(busy_gpio) != busy_level;
    if (!deasserted) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"BUSY (GPIO %d) did not "
                    "deassert within %dms - the panel may still be "
                    "mid-refresh, not necessarily broken\",\"pin\":%d,"
                    "\"waited_ms\":%d}", busy_gpio, PROBE_BUSY_WAIT_CAP_MS,
                    busy_gpio, waited);
    }
    return deasserted;
}

bool probe_drive_checked(int gpio, int level)
{
    if (gpio < 0 || probe_pin_is_dangerous(gpio) || probe_pin_struck(gpio)) {
        return false;
    }
    level = level ? 1 : 0;
    gpio_set_level(gpio, level);                 /* latch before enabling */
    /* INPUT_OUTPUT rather than OUTPUT. The input path is the entire point:
     * without it gpio_get_level() reports what was written, which is never
     * the question. */
    gpio_config_t out = {.pin_bit_mask = 1ULL << gpio,
                         .mode = GPIO_MODE_INPUT_OUTPUT};
    probe_pad_strength(gpio, true);
    if (gpio_config(&out) != ESP_OK) {
        return false;
    }
    gpio_set_level(gpio, level);

    /* A pad does not arrive instantly, and how long it takes is a fact about
     * the board rather than about the pin. A colour line at the far end of a
     * flex, a gate with a snubber on it, an input behind a series resistor -
     * all of them are slower than a read taken a few microseconds later, and
     * a single sample would call every one of them a short. So wait for the
     * level rather than sampling once, and only call it a contest when the
     * level never comes.
     *
     * The budget is milliseconds because that is where the distinction
     * actually lives. A pad this drive can move reaches the rail in
     * microseconds even heavily loaded; a pad something else is holding never
     * reaches it at all. There is very little in between, so a generous
     * budget costs a few milliseconds once and removes a whole class of false
     * accusation. Arriving late is still worth saying out loud - it is the
     * only measurement of load this firmware takes while driving - so a slow
     * pin is reported rather than quietly accepted. */
    int waited = 0, got = gpio_get_level(gpio);
    while (got != level && waited < DRIVE_SETTLE_US) {
        esp_rom_delay_us(DRIVE_POLL_US);
        waited += DRIVE_POLL_US;
        got = gpio_get_level(gpio);
    }
    if (got == level) {
        if (waited >= DRIVE_SLOW_US) {
            probe_emitf("{\"t\":\"drive_slow\",\"pin\":%d,\"level\":%d,"
                        "\"after_us\":%d,\"msg\":\"GPIO %d took %d us to "
                        "follow a 5 mA drive. It got there, so it is not a "
                        "contest - but that is a loaded line, and the load is "
                        "worth knowing about: a long flex, a series resistor "
                        "or a bypass capacitor on the net all look like "
                        "this.\"}", gpio, level, waited, gpio, waited);
        }
        return true;
    }
    probe_release_one(gpio);
    if (gpio < 64) {
        s_struck |= 1ULL << gpio;
    }
    probe_emitf("{\"t\":\"contention\",\"pin\":%d,\"drove\":%d,"
                "\"read\":%d,\"after_us\":%d,\"msg\":\"GPIO %d was "
                "driven %s at the weakest drive strength and the pad still "
                "read %s after %d us, so something else is holding it and the "
                "two were sourcing current at each other. Released, and not "
                "driven again this run. At about 5 mA a pin that loses like "
                "this is into a short or a pull stiffer than the drive, and "
                "the answer to either is never a stronger drive.\"}",
                gpio, level, got, waited, gpio,
                level ? "high" : "low", got ? "high" : "low", waited);
    return false;
}

/* Drive a group low / hand it back. Shared by the reset bisection, which
 * needs to pull candidate pins down without owning the blink machinery. */
void probe_drive_low(const int *pins, int n)
{
    for (int i = 0; i < n; i++) {
        probe_drive_checked(pins[i], 0);
    }
}

void probe_release(const int *pins, int n)
{
    for (int i = 0; i < n; i++) {
        probe_release_one(pins[i]);
    }
}
