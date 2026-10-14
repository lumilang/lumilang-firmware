#include <ctype.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
/* @req HW-4 */
#include "logic.h"
#include "board_fp.h"

_Static_assert(PL_DIVIDER_CEIL_MV == BFP_DIVIDER_CEIL_MV, "one divider ceiling");
_Static_assert(PL_PKG_ESP32D2WDQ5 == BFP_PKG_ESP32D2WDQ5 && PL_PKG_ESP32PICOD4 == BFP_PKG_ESP32PICOD4,
               "one package numbering");

/* @req HW-26 - see the block comment in logic.h for what is derived here and
 * what is still a guess. */
int pl_settle_ms(const pl_rgb_timing_t *t)
{
    if (!t || t->pclk_hz <= 0) {
        return PL_SETTLE_MIN_MS;
    }
    long long h = (long long) t->h_res + t->hsync_pulse_width
                  + t->hsync_back_porch + t->hsync_front_porch;
    long long v = (long long) t->v_res + t->vsync_pulse_width
                  + t->vsync_back_porch + t->vsync_front_porch;
    if (h <= 0 || v <= 0) {
        return PL_SETTLE_MIN_MS;
    }
    /* Two frames: one may already have been half-written when the draw
     * landed, so the second is the first that is certainly all new. */
    long long ms = (2 * h * v * 1000) / t->pclk_hz;
    return ms > PL_SETTLE_MIN_MS ? (int) ms : PL_SETTLE_MIN_MS;
}

/* @req HW-25 - see the block comment in logic.h. */
const char *pl_ask_escape_value(void)
{
    return "none_of_these";
}

const char *pl_ask_escape_label(void)
{
    return "None of these - let me describe it";
}

const char *pl_ask_escape_question(void)
{
    /* Asking for the words rather than a category on purpose: the reason this
     * escape exists is that the categories were wrong, so a second list here
     * would repeat the fault it is there to catch. */
    return "Describe what you see, in your own words - short is fine.";
}

int pl_backlight_slot(pl_bus_t bus)
{
    /* Three buses, three layouts, and the backlight is last in each:
     *   i80  wr rd dc cs rst bl              -> 5
     *   spi  sck mosi miso cs dc rst bl      -> 6
     *   rgb  de vsync hsync pclk bl          -> 4
     * A constant here was wrong twice, in opposite directions. */
    switch (bus) {
        case PL_BUS_SPI: return 6;
        case PL_BUS_RGB: return 4;
        default:         return 5;
    }
}

int pl_bisect_mid(int lo, int hi)
{
    return lo + (hi - lo) / 2;
}

void pl_bisect_step(int lo, int hi, bool responded, int *new_lo, int *new_hi)
{
    int mid = pl_bisect_mid(lo, hi);
    if (responded) {
        *new_lo = lo;                       /* it is in the half we drove */
        *new_hi = mid;
    } else {
        *new_lo = mid;
        *new_hi = hi;
    }
}

const char *pl_json_escape(char *dst, size_t n, const char *src)
{
    size_t o = 0;
    if (n == 0) {
        return dst;
    }
    for (size_t i = 0; src && src[i] && o + 2 < n; i++) {
        if (src[i] == '"' || src[i] == '\\') {
            dst[o++] = '\\';
        } else if ((unsigned char) src[i] < 0x20) {
            continue;                       /* control chars have no place */
        }
        dst[o++] = src[i];
    }
    dst[o] = '\0';
    return dst;
}

bool pl_json_escape_fits(size_t n, const char *src)
{
    /* The same walk the escape does, counting instead of writing. Written as
     * a second loop rather than as a flag out of pl_json_escape because the
     * caller needs the answer *before* it decides which line to build. */
    size_t o = 0;
    if (n == 0) {
        return src == NULL || src[0] == '\0';
    }
    for (size_t i = 0; src && src[i]; i++) {
        if ((unsigned char) src[i] < 0x20) {
            continue;                       /* dropped, so it costs nothing */
        }
        /* The same guard the escape loop uses, not an idealised one. It stops
         * while two bytes still fit, because an escaped character writes two -
         * so the usable capacity is n-2 for plain text and less with quotes.
         * Counting output bytes and comparing against n would say "fits" for
         * strings the escape truncates, which is the bug this is here to
         * prevent rather than a smaller version of it. */
        if (!(o + 2 < n)) {
            return false;
        }
        o += (src[i] == '"' || src[i] == '\\') ? 2 : 1;
    }
    return true;
}

int pl_join_bits(char *out, size_t capacity, unsigned long long bits)   // namecheck: ok pl_ is logic.c's prefix
{
    int pins[64], count = 0;
    for (int bit = 0; bit < 64; bit++) {
        if (bits >> bit & 1ULL) {
            pins[count++] = bit;
        }
    }
    return pl_join_ints(out, capacity, pins, count);
}

int pl_join_ints(char *out, size_t n, const int *v, int count)
{
    if (!out || n == 0) {
        return 0;
    }
    out[0] = '\0';
    size_t o = 0;
    int written = 0;
    for (int i = 0; v && i < count; i++) {
        char one[16];
        int len = snprintf(one, sizeof(one), "%s%d", written ? "," : "", v[i]);
        if (len < 0 || o + (size_t) len + 1 > n) {
            break;
        }
        memcpy(out + o, one, (size_t) len + 1);
        o += (size_t) len;
        written++;
    }
    return written;
}

int pl_unusable_pins(const int *pins, int n, unsigned long long reserved,
                     int *out, int max)
{
    unsigned long long seen = 0;
    int count = 0;
    for (int i = 0; i < n; i++) {
        int p = pins[i];
        if (p < 0 || p > 63) {
            continue;
        }
        unsigned long long bit = 1ULL << p;
        if (!(reserved & bit) || (seen & bit)) {
            continue;
        }
        seen |= bit;
        if (out && count < max) {
            out[count] = p;
        }
        count++;
    }
    return count;
}

bool pl_signals_degenerate(const signed char *sig, int n, int min_distinct)
{
    int distinct = 0;
    for (int k = 0; k < n; k++) {
        if (sig[k] < 0) {
            continue;
        }
        bool dup = false;
        for (int j = 0; j < k; j++) {
            dup |= (sig[j] == sig[k]);
        }
        if (!dup) {
            distinct++;
        }
    }
    return distinct < min_distinct;
}

void pl_bisect_begin(pl_bisect_t *b, int lo, int hi)
{
    b->lo = lo;
    b->hi = hi;
    b->tlo = b->thi = lo;
    b->nstack = 0;
    b->found = -1;
    b->asked = 0;
    b->undriven = 0;
    b->stuck = false;
    b->exhausted = (hi - lo < 1);
}

/* The search is over, either way. Shared by ask/say/undriven so the guard is
 * written once rather than pasted into each. */
static bool bisect_done(const pl_bisect_t *b)
{
    return b->found >= 0 || b->exhausted;
}

bool pl_bisect_ask(pl_bisect_t *b, int *lo, int *hi)
{
    if (bisect_done(b)) {
        return false;
    }
    /* A window of one still gets driven. That question is the whole defence
     * against a wrong answer earlier: a phantom narrows down to some single
     * pin, and only driving it alone shows that it was never the pin. */
    b->tlo = b->lo;
    b->thi = (b->hi - b->lo <= 1) ? b->hi : pl_bisect_mid(b->lo, b->hi);
    b->asked++;
    *lo = b->tlo;
    *hi = b->thi;
    return true;
}

void pl_bisect_undriven(pl_bisect_t *b)
{
    if (bisect_done(b)) {
        return;
    }
    /* Nothing about the window changes, so the next pl_bisect_ask() offers
     * this same slice again - the whole mechanism is that no answer is
     * recorded, not that the search moves on. */
    if (++b->undriven >= PL_BISECT_DRIVE_TRIES) {
        b->stuck = true;
        b->exhausted = true;
    }
}

bool pl_bisect_stuck(const pl_bisect_t *b)
{
    return b->stuck;
}

void pl_bisect_say(pl_bisect_t *b, bool responded)
{
    if (bisect_done(b)) {
        return;
    }
    /* An answer arrived, so whatever was blocking the drive has cleared. The
     * budget is for consecutive failures on one slice, not for the run. */
    b->undriven = 0;
    if (b->hi - b->lo <= 1) {
        if (responded) {
            b->found = b->lo;
        } else if (b->nstack > 0) {
            b->nstack--;
            b->lo = b->slo[b->nstack];
            b->hi = b->shi[b->nstack];
        } else {
            b->exhausted = true;
        }
        return;
    }
    if (responded) {
        /* Keep the half this answer excluded, in case the answer was wrong. */
        if (b->nstack < PL_BISECT_DEPTH) {
            b->slo[b->nstack] = b->thi;
            b->shi[b->nstack] = b->hi;
            b->nstack++;
        }
        b->hi = b->thi;
    } else {
        b->lo = b->thi;
    }
}

int pl_bisect_result(const pl_bisect_t *b)
{
    return b->found;
}

pl_bl_tier_t pl_backlight_tier(const char *state, int mv, int mv_up)
{
    if (!state) {
        return PL_BL_NEVER;
    }
    /* Never measured, or not ours at all. */
    if (!strcmp(state, "reserved") || !strcmp(state, "unusable")
        || !strcmp(state, "busy")) {
        return PL_BL_NEVER;
    }
    /* It changed level while we held a pull, so something is switching it.
     * That is the one case where measurement is conclusive, and driving
     * against a live output is a short rather than a test. */
    if (!strcmp(state, "active")) {
        return PL_BL_NEVER;
    }
    /* A resistor divider parked between the rails. A backlight enable is not
     * one, and the boards that produced this rule have two of them. */
    if (mv > PL_DIVIDER_FLOOR_MV && mv < PL_DIVIDER_CEIL_MV) {
        return PL_BL_NEVER;
    }
    /* A pin held hard at 3v3 that does not droop when pulled is a rail, not a
     * pull-up, and driving it low is a short. */
    if (!strcmp(state, "held_high") && mv >= PL_DIVIDER_CEIL_MV) {
        return PL_BL_NEVER;
    }

    /* Everything below here is a question of how safe the pin is to drive,
     * which is what mv_up answers. Nothing below is an exclusion. */

    /* No ADC on this pin, so there is no analogue evidence and absent data is
     * not evidence of anything. "free" still means it followed the internal
     * pull both ways, which is as safe as a pin gets; anything else with no
     * reading goes in the tier that says so. */
    if (!strcmp(state, "free")) {
        return PL_BL_FREE;
    }
    if (mv_up < 0) {
        return PL_BL_UNKNOWN;
    }
    if (mv_up >= PL_PULLUP_LIFT_MV) {
        return PL_BL_FREE;          /* the pull-up wins easily */
    }
    if (mv_up > PL_ADC_GROUND_MV) {
        return PL_BL_PULLED;        /* lifts partway - a passive pull-down */
    }
    /* Pinned. The pull-up cannot move it above the ADC's own floor, which is
     * either an output holding it or a pull-down stiffer than about 2k. The
     * reading cannot say which, so this is ordered last rather than refused:
     * the 7" board's backlight lives here. */
    return PL_BL_DRIVEN;
}

const char *pl_backlight_tier_name(pl_bl_tier_t tier)
{
    switch (tier) {
        case PL_BL_FREE:    return "free";
        case PL_BL_PULLED:  return "pulled";
        case PL_BL_UNKNOWN: return "unknown";
        case PL_BL_DRIVEN:  return "driven";
        default:            return "never";
    }
}

bool pl_backlight_admits(const char *state, int mv)
{
    return pl_backlight_tier(state, mv, -1) != PL_BL_NEVER;
}

const char *pl_panel_class_name(pl_panel_class_t declared)
{
    switch (declared) {
        case PL_PANEL_LCD:    return "lcd";
        case PL_PANEL_EPAPER: return "epaper";
        default:              return "unknown";
    }
}

bool pl_panel_class_excludes(pl_panel_class_t declared, pl_bus_t bus)
{
    /* i80 and rgb are continuous-refresh parallel LCD interfaces, which no
     * e-paper panel is. spi is kept whole: an EPD is electrically a plain spi
     * command/data device (HW-23). The two are named rather than written as
     * `!= PL_BUS_SPI` because a map whose bus nobody recorded states nothing,
     * and this excludes on what a file says, never on what it omits. There is
     * deliberately no mirror rule for a declared LCD - it would drop 3 maps
     * of 155 and cost a take-back this filter does not have. */
    return declared == PL_PANEL_EPAPER
        && (bus == PL_BUS_I80 || bus == PL_BUS_RGB);
}

unsigned long long pl_idle_changed(const pl_idle_t *base, const pl_idle_t *again,   // namecheck: ok pl_ is logic.c's prefix
                                   const pl_idle_t *now, int driven)
{
    unsigned long long mask = 0;
    for (int pin = 0; pin < 49; pin++) {
        bool stable = base[pin].up >= 0 && base[pin].up == again[pin].up
                      && base[pin].down == again[pin].down;
        if (pin != driven && stable && now[pin].up >= 0
            && (now[pin].up != base[pin].up || now[pin].down != base[pin].down)) {
            mask |= 1ULL << pin;
        }
    }
    return mask;
}

bool pl_inventory_decides(int claimed_pins)
{
    /* Strictly greater, so the bound itself is a map the inventory does not
     * decide. A map with no pins at all states nothing to measure and is not
     * a sparse map that happens to measure badly - but the caller has already
     * refused one of those (`pins_known` is false), so this does not need a
     * second opinion about it and deliberately does not offer one. */
    return claimed_pins > PL_INVENTORY_DECIDES_PINS;
}

/* @req HW-34. One rule for the probe and the panel's fingerprint, in probe/components/board_fp. */
bool pl_pin_reserved(pl_chip_t chip, unsigned pkg_ver, int gpio)
{
    if ((pkg_ver & PL_PKG_USB_RELAXED) && pl_native_usb_relaxed(chip, true, gpio)) {
        return false;
    }
    bfp_chip_t family = chip == PL_CHIP_ESP32 ? BFP_ESP32 : chip == PL_CHIP_P4 ? BFP_ESP32P4
                      : chip == PL_CHIP_C3 ? BFP_ESP32C3 : BFP_ESP32S3;
    return bfp_pin_reserved(family, pkg_ver & ~PL_PKG_USB_RELAXED, gpio);
}

/* @req HW-71. Native USB D-/D+ are 19/20 on S2/S3 only: on a C3 they are 18/19 and 20 is UART0 RX. */
bool pl_native_usb_relaxed(pl_chip_t chip, bool uart0_input_seen, int gpio)
{
    return uart0_input_seen && (chip == PL_CHIP_S2_S3 || chip == PL_CHIP_S3)
        && (gpio == 19 || gpio == 20);
}

bool pl_measured_loaded(const char *state)
{
    if (!state) {
        return false;
    }
    return strcmp(state, "free") != 0 && strcmp(state, "reserved") != 0;
}

/* @req HW-12 */
int pl_adc_mv_checked(int mv, int ceil_mv)
{
    return (mv < 0 || mv > ceil_mv) ? -1 : mv;
}

/* @req HW-12 */
bool pl_mv_says_analog(int mv_dn, int mv_up)
{
    return bfp_mv_says_analog(mv_dn, mv_up);
}

/* @req HW-7 */
bool pl_bus_drivable(pl_bus_t bus, pl_chip_t chip)
{
    /* @req HW-29. Every P4 board on file is MIPI-DSI, which this probe does not drive;
     * an S3-shaped map tried on a P4 is a guess on the wrong silicon. */
    if (chip == PL_CHIP_P4) {
        return false;
    }
    if (bus == PL_BUS_SPI) {
        return true;
    }
    /* The C3 has no LCD_CAM and no i80 LCD unit (SOC_LCD_I80_SUPPORTED is absent). */
    if (bus == PL_BUS_I80) {
        return chip != PL_CHIP_C3;
    }
    /* RGB needs the LCD_CAM peripheral. SOC_LCD_RGB_SUPPORTED is defined for
     * the S3 and not for the classic ESP32, so this is a fact about the die
     * and not about which sources were compiled - the same firmware source
     * answers differently on two chips because the two chips differ. */
    if (bus == PL_BUS_RGB) {
        return chip == PL_CHIP_S3;
    }
    /* QSPI, MIPI-DSI and I2C panels are not built for any target. The
     * generator drops those from the candidate set before they reach here. */
    return false;
}

const char *pl_bus_undrivable_why(pl_bus_t bus, pl_chip_t chip)
{
    if (pl_bus_drivable(bus, chip)) {
        return NULL;
    }
    if (chip == PL_CHIP_P4) {
        return "this is an ESP32-P4: its panels on file are MIPI-DSI, which this "
               "probe does not drive - the panel image carries the board's own "
               "configuration";
    }
    if (chip == PL_CHIP_C3) {
        return "this is an ESP32-C3, which has no LCD_CAM peripheral - only an "
               "spi panel can be driven here";
    }
    if (bus == PL_BUS_RGB) {
        /* Two different sentences, and the difference matters to whoever reads
         * the transcript: one is a board on the wrong chip, the other is a
         * chip that cannot be told apart from one. */
        return (chip == PL_CHIP_ESP32)
             ? "this is a classic ESP32, which has no LCD_CAM peripheral - an "
               "rgb panel is driven by clocking sixteen colour lines out of "
               "dedicated hardware, and this die does not have it"
             : "an rgb panel needs the S3's LCD_CAM peripheral, and this run "
               "could not establish that this chip is an S3";
    }
    return "no driver for this bus is built into this image";
}

const char *pl_bus_name(pl_bus_t bus)
{
    switch (bus) {
        case PL_BUS_SPI: return "spi";
        case PL_BUS_I80: return "i80";
        case PL_BUS_RGB: return "rgb";
        default:         return "unknown";
    }
}

pl_agree_t pl_candidate_agrees(pl_bus_t cand_bus, int cand_w, int cand_h,
                               pl_bus_t file_bus, int file_w, int file_h)
{
    /* Only what the file actually states. A board file that names no bus, or
     * no resolution, is silent on that point rather than agreeing with
     * everything - and silence must not be turned into a contradiction. */
    if (file_bus != PL_BUS_UNKNOWN && cand_bus != PL_BUS_UNKNOWN
        && file_bus != cand_bus) {
        return PL_AGREE_BUS;
    }
    if (file_w > 0 && file_h > 0 && cand_w > 0 && cand_h > 0) {
        /* Orientation is a runtime setting, not a different panel: 480x320
         * and 320x480 are the same glass addressed two ways, and the corpus
         * records both for the same board. So compare the pair unordered. */
        bool same = (cand_w == file_w && cand_h == file_h)
                 || (cand_w == file_h && cand_h == file_w);
        if (!same) {
            return PL_AGREE_SIZE;
        }
    }
    return PL_AGREE_OK;
}

static int score_impl(const signed char *sig, const signed char *data,
                      int data_width, pl_bus_t bus,
                      pl_chip_t chip, unsigned pkg_ver,
                      const char *const *state, unsigned long long taken,
                      pl_fit_t *why, int *blocking_pin, bool gate_bus)
{
    pl_fit_t w = PL_FIT_OK;
    int bp = -1, s = 0;

    /* Enough of a map to send a pixel with? Several corpus entries are
     * placeholders whose pins never got filled in, and trying one wastes the
     * operator's only scarce resource. */
    if (!pl_map_drivable(sig, data, data_width, bus)) {
        w = PL_FIT_DEGENERATE;
        goto out;
    }
    /* Only buses this build can actually drive are worth offering - unless the
     * caller is asking the other question, which is what the map would have
     * scored had the bus been drivable. */
    if (gate_bus && !pl_bus_drivable(bus, chip)) {
        w = PL_FIT_BUS_UNSUPPORTED;
        goto out;
    }
    for (int k = 0; k < 8; k++) {
        int pin = sig[k];
        if (pin < 0 || pin > 48) {
            continue;
        }
        if (pl_pin_reserved(chip, pkg_ver, pin)) {
            w = PL_FIT_RESERVED; bp = pin; goto out;
        }
        if ((taken >> pin) & 1ULL) {
            w = PL_FIT_TAKEN; bp = pin; goto out;
        }
        if (pl_measured_loaded(state[pin])) {
            s += 2;
        }
    }
    for (int k = 0; k < data_width; k++) {
        int pin = data[k];
        if (pin < 0 || pin > 48) {
            continue;
        }
        if (pl_pin_reserved(chip, pkg_ver, pin)) {
            w = PL_FIT_RESERVED; bp = pin; goto out;
        }
        if ((taken >> pin) & 1ULL) {
            w = PL_FIT_TAKEN; bp = pin; goto out;
        }
        /* A data line has to swing. One tied hard to ground cannot be one -
         * unlike CS or RST, which are legitimately strapped low. */
        if (state[pin] && !strcmp(state[pin], "held_low")) {
            w = PL_FIT_DATA_GROUNDED; bp = pin; goto out;
        }
        if (pl_measured_loaded(state[pin])) {
            s += 1;
        }
    }
out:
    if (why) *why = w;
    if (blocking_pin) *blocking_pin = bp;
    return (w == PL_FIT_OK) ? s : -1;
}

int pl_score_candidate(const signed char *sig, const signed char *data,
                       int data_width, pl_bus_t bus,
                       pl_chip_t chip, unsigned pkg_ver,
                       const char *const *state, unsigned long long taken,
                       pl_fit_t *why, int *blocking_pin)
{
    return score_impl(sig, data, data_width, bus, chip, pkg_ver, state, taken,
                      why, blocking_pin, true);
}

int pl_score_candidate_any_bus(const signed char *sig, const signed char *data,
                               int data_width, pl_bus_t bus,
                               pl_chip_t chip, unsigned pkg_ver,
                               const char *const *state,
                               unsigned long long taken,
                               pl_fit_t *why, int *blocking_pin)
{
    return score_impl(sig, data, data_width, bus, chip, pkg_ver, state, taken,
                      why, blocking_pin, false);
}

bool pl_map_drivable(const signed char *sig, const signed char *data,
                     int data_width, pl_bus_t bus)
{
    /* A map whose assigned pins are all the same pin is a corpus entry
     * nobody filled in. One distinct value is the giveaway, not three. */
    if (pl_signals_degenerate(sig, 8, 2)) {
        return false;
    }
    if (bus == PL_BUS_SPI) {
        /* Clock, data out, and the command/data select. Without any of the
         * three there is nothing to send or no way to say what it is. MISO is
         * optional - most panels never answer - and so are CS and RST. */
        return sig[0] >= 0 && sig[1] >= 0 && sig[4] >= 0;
    }
    if (bus == PL_BUS_I80) {
        /* Write strobe, command/data select, and a data bus wide enough to
         * be one, with every line of it known. A half-known bus is worse than
         * none: it writes garbage to the pins it does know. */
        if (sig[0] < 0 || sig[2] < 0) {
            return false;
        }
        if (data_width != 8 && data_width != 16) {
            return false;
        }
        for (int i = 0; i < data_width; i++) {
            if (data[i] < 0) {
                return false;
            }
        }
        return true;
    }
    if (bus == PL_BUS_RGB) {
        /* "Is this a complete map of its own bus" and "can we drive it here"
         * are two questions. Keeping them apart is what let the probe name the
         * bus the evidence pointed at while it had no RGB driver, and it is
         * what lets the S3 build now rank those same maps rather than discard
         * them. sig is de vsync hsync pclk bl; a pixel needs the first four
         * and every one of the sixteen colour lines. */
        for (int i = 0; i < 4; i++) {
            if (sig[i] < 0) {
                return false;
            }
        }
        if (data_width != 16) {
            return false;
        }
        for (int i = 0; i < data_width; i++) {
            if (data[i] < 0) {
                return false;
            }
        }
        return true;
    }
    return false;
}

bool pl_pin_boot_strap(pl_chip_t chip, int gpio)
{
    if (chip == PL_CHIP_ESP32) {
        return gpio == 12;              /* MTDI - flash voltage select */
    }
    if (chip == PL_CHIP_P4) {
        return gpio >= 34 && gpio <= 38;
    }
    if (chip == PL_CHIP_C3) {
        return gpio == 2 || gpio == 8 || gpio == 9;   /* strapping: boot mode, ROM log, download */
    }
    return gpio == 45;                  /* S3 VDD_SPI */
}

/* ---------------------------------------------------------------------------
 * RGB timing, the questions it produces, and how an answer corrects it.
 * ------------------------------------------------------------------------ */

/* Starting timings, by resolution.
 *
 * Each row is the configuration that the projects shipping that panel size
 * converged on - not a datasheet, and not measured here. It is a *seed*: on
 * this bus a wrong porch shifts the picture, a wrong clock makes it flicker
 * and a wrong sync polarity makes it roll, and every one of those is something
 * an operator can describe and pl_rgb_correct can act on. What a seed has to
 * be is close enough that a picture appears at all.
 *
 * The corpus cannot supply these. 42 of its boards are RGB and none of them
 * record a timing as data; two mention in prose that neighbouring variants
 * "reuse the same RGB pinout with different timings", which is a warning
 * rather than a number. So this table is per *resolution*, which is the thing
 * the timing actually depends on, and not per board id - a board-keyed table
 * would be a lookup wearing a general mechanism's clothes, and it would be
 * empty for 21 of the 21 distinct wirings.
 *
 * The sizes are the ones the corpus's complete RGB maps actually are:
 * 800x480 (20 entries), 480x480 (13), 480x272 (4), 1024x600 (1), 376x960 (1). */
struct rgb_seed {
    int w, h;
    int pclk_hz;
    int hpw, hbp, hfp;
    int vpw, vbp, vfp;
    bool pclk_active_neg;
};

static const struct rgb_seed RGB_SEEDS[] = {
    /* 800x480 - ST7262 / EK9716 class, the Sunton and Waveshare 4.3"-7"
     * boards. Minimal blanking and a slow clock; 20 of the corpus's complete
     * RGB maps are this size. */
    {800, 480, 14000000,  4,  8,  8,  4,  8,  8, true},
    /* 480x272 - the 4.3" ILI6485 / ST7262 panels, which want a much longer
     * horizontal back porch than the 800x480 parts do. */
    {480, 272,  9000000,  4, 43,  8,  4, 12,  8, true},
    /* 480x480 - ST7701 and GC9503V round and square panels. These have a
     * separate SPI init the probe does not send, so a picture here is less
     * likely than on the ST7262 boards; the timing is still worth being
     * right, because "nothing" then means the missing init rather than the
     * porches. */
    {480, 480, 12000000,  8, 10, 20,  2, 12, 10, false},
    /* 1024x600 - the RPi DPI panels. Their native clock is around 50 MHz,
     * which is past what a PSRAM frame buffer will feed; clamped, the picture
     * refreshes slowly rather than not at all. */
    {1024, 600, PL_RGB_PCLK_MAX_HZ, 20, 140, 160, 3, 20, 12, false},
};

pl_rgb_timing_src_t pl_rgb_timing(int w, int h, pl_rgb_timing_t *out)
{
    if (!out) {
        return PL_RGB_TIMING_NONE;
    }
    memset(out, 0, sizeof(*out));
    /* No resolution is a real answer, not a zero. An RGB panel has no
     * controller to ask how big it is, so a corpus entry that never recorded a
     * size cannot be driven at all - and saying that is better than driving
     * 240x240 into an 800x480 shift register and asking what happened. */
    if (w <= 0 || h <= 0) {
        return PL_RGB_TIMING_NONE;
    }
    out->h_res = w;
    out->v_res = h;
    for (size_t i = 0; i < sizeof(RGB_SEEDS) / sizeof(RGB_SEEDS[0]); i++) {
        const struct rgb_seed *s = &RGB_SEEDS[i];
        if (s->w != w || s->h != h) {
            continue;
        }
        out->pclk_hz = s->pclk_hz;
        out->hsync_pulse_width = s->hpw;
        out->hsync_back_porch = s->hbp;
        out->hsync_front_porch = s->hfp;
        out->vsync_pulse_width = s->vpw;
        out->vsync_back_porch = s->vbp;
        out->vsync_front_porch = s->vfp;
        out->pclk_active_neg = s->pclk_active_neg;
        return PL_RGB_TIMING_TABLE;
    }
    /* Nothing on file for this size. Minimal blanking - which shifts the
     * picture rather than hiding it, and shifting is the fault the operator
     * can name most easily - and a clock chosen for about 55 Hz, clamped to
     * what the frame buffer will actually feed. */
    out->hsync_pulse_width = 4;
    out->hsync_back_porch = 8;
    out->hsync_front_porch = 8;
    out->vsync_pulse_width = 4;
    out->vsync_back_porch = 8;
    out->vsync_front_porch = 8;
    long long total = (long long) (w + 20) * (h + 20) * 55;
    if (total > PL_RGB_PCLK_MAX_HZ) {
        total = PL_RGB_PCLK_MAX_HZ;
    }
    if (total < PL_RGB_PCLK_MIN_HZ) {
        total = PL_RGB_PCLK_MIN_HZ;
    }
    out->pclk_hz = (int) total;
    return PL_RGB_TIMING_COMPUTED;
}

/* The answers, and the labels a person reads.
 *
 * Short on purpose. The whole question - text, twelve options and their
 * values - is one JSON line into a 1024-byte buffer, and a line that does not
 * fit is replaced by a values-only form with no question on it. That is the
 * degraded case working as designed, and it is still a worse question than one
 * that fits, so test_logic measures this. */
static const struct { const char *v, *l; } RGB_SAW[] = {
    [PL_RGB_SAW_STRIPES]   = {"stripes",  "Clean colour stripes, steady"},
    [PL_RGB_SAW_COLOURS]   = {"colours",  "Stripes, but the wrong colours"},
    [PL_RGB_SAW_ROLLING]   = {"rolling",  "A picture that rolls or scrolls"},
    [PL_RGB_SAW_SHIFTED]   = {"shifted",  "A picture, shifted or wrapped"},
    [PL_RGB_SAW_TORN]      = {"torn",     "A picture, torn or slanted"},
    [PL_RGB_SAW_FLICKER]   = {"flicker",  "A picture, flickering or stretched"},
    /* @req HW-25 - in the operator's own words, 2026-09-18: "colors are there
     * in stripes but the left side has every other line in a different color,
     * the pattern is still recognizable". */
    [PL_RGB_SAW_ALT_LINES] = {"alt_lines","A picture, but every other line is "
                                          "wrong"},
    [PL_RGB_SAW_LINES]     = {"lines",    "Fine lines ruled over the picture"},
    [PL_RGB_SAW_NOISE]     = {"noise",    "Noise or snow, no pattern"},
    [PL_RGB_SAW_LIT_BLANK] = {"blank",    "Lit, but blank - no picture"},
    /* Written from what an operator actually said, in their words: "the screen
     * is white but a black/white thing scrolls from top to bottom". None of
     * the other eleven fitted it and they answered none of them. */
    [PL_RGB_SAW_BAND]      = {"band",     "Lit or white, with a band scrolling "
                                          "through it"},
    [PL_RGB_SAW_NOTHING]   = {"nothing",  "Nothing - the screen is as it was"},
    [PL_RGB_SAW_AGAIN]     = {"again",    "Draw it again"},
    [PL_RGB_SAW_STOP]      = {"stop",     "Stop trying"},
    /* @req HW-22
     * A comparison rather than a fresh snapshot - see logic.h's PL_RGB_SAW_N
     * comment for why these two exist. Both compare against whatever this
     * same candidate last drew, which is why they mean nothing on the very
     * first question of a trial and discover.c says so rather than guessing. */
    [PL_RGB_SAW_WORSE]     = {"worse",    "Worse than what I just saw"},
    [PL_RGB_SAW_BETTER]    = {"better",   "Better, but still not right"},
    [PL_RGB_SAW_DARK]      = {"dark",     "The screen went DARK"},
    [PL_RGB_SAW_BACKLIGHT] = {"backlight","The BACKLIGHT just came on"},
};

const char *pl_rgb_saw_value(int i)
{
    return (i >= 0 && i < PL_RGB_SAW_N) ? RGB_SAW[i].v : "";
}

const char *pl_rgb_saw_label(int i)
{
    return (i >= 0 && i < PL_RGB_SAW_N) ? RGB_SAW[i].l : "";
}

const char *pl_rgb_saw_question(void)
{
    /* Names the pattern, because someone who does not know that vertical
     * stripes are the target reads a striped screen as noise - and on this bus
     * it also has to say that a moving or crooked picture is a good answer,
     * not a failure to be reported as "nothing". */
    return "Vertical colour stripes have been clocked out to the panel. "
           "Anything on the glass counts, even if it moves, is crooked or is "
           "the wrong colour - which of these is it?";
}

/* The corpus's rgb resolutions, most boards first.
 *
 * Counted over the 39 complete rgb entries: 800x480 is 20 of them, 480x480 is
 * 13, 480x272 is 4, and 1024x600 and 376x960 are one each. Ordering by that
 * rather than by anything about the map is the point - the map's declared
 * resolution is the thing suspected, so it cannot also be the thing that
 * orders the alternatives. */
static const struct { int w, h; } RGB_SIZES[] = {
    {800, 480}, {480, 480}, {480, 272}, {1024, 600}, {376, 960},
};

bool pl_rgb_other_size(int w, int h, int attempt, int *nw, int *nh)
{
    int seen = 0;
    if (attempt < 0 || !nw || !nh) {
        return false;
    }
    for (size_t i = 0; i < sizeof(RGB_SIZES) / sizeof(RGB_SIZES[0]); i++) {
        /* Unordered, because 480x320 and 320x480 are the same glass addressed
         * two ways - the same comparison pl_candidate_agrees makes. */
        if ((RGB_SIZES[i].w == w && RGB_SIZES[i].h == h)
            || (RGB_SIZES[i].w == h && RGB_SIZES[i].h == w)) {
            continue;
        }
        if (seen++ == attempt) {
            *nw = RGB_SIZES[i].w;
            *nh = RGB_SIZES[i].h;
            return true;
        }
    }
    return false;
}

const char *pl_rgb_size_question(void)
{
    return "Before any pin is driven: if you have the box or a product "
           "listing for this panel, what resolution does it state (for "
           "example 800x480)? Leave blank if you do not have one.";
}

/* @req HW-22
 * Recognises only an exact "WxH" pair matching one of the five sizes
 * RGB_SIZES lists (any separator, either order) - not a diagonal, and not a
 * close guess. A diagonal alone cannot reliably choose between this corpus's
 * two ~4.3" sizes anyway (800x480 and 480x272 are both sold at that
 * diagonal), and seeding the wrong one from a fuzzy match would be worse
 * than seeding nothing - so this only ever acts on a number that matches
 * exactly, the way a box or listing actually states one. */
/* strtol does the digit accumulation a hand-rolled loop would otherwise
 * repeat twice over (mature-tool default, CLAUDE.md's "Tools are your
 * friend") - it also keeps this function's branching down to the actual
 * decision it is making (is there a WxH pair here, does it match), rather
 * than reimplementing what libc already does correctly. */
static bool rgb_size_match(long a, long b, int *w, int *h)
{
    for (size_t i = 0; i < sizeof(RGB_SIZES) / sizeof(RGB_SIZES[0]); i++) {
        if ((RGB_SIZES[i].w == a && RGB_SIZES[i].h == b)
            || (RGB_SIZES[i].w == b && RGB_SIZES[i].h == a)) {
            *w = RGB_SIZES[i].w;
            *h = RGB_SIZES[i].h;
            return true;
        }
    }
    return false;
}

static const char *rgb_skip_spaces(const char *s)
{
    while (*s == ' ') {
        s++;
    }
    return s;
}

bool pl_rgb_size_parse(const char *text, int *w, int *h)
{
    if (!text || !w || !h) {
        return false;
    }
    for (const char *p = text; *p; p++) {
        if (*p < '0' || *p > '9') {
            continue;
        }
        char *sep = NULL;
        long a = strtol(p, &sep, 10);
        sep = (char *) rgb_skip_spaces(sep);
        if (*sep != 'x' && *sep != 'X' && *sep != '*') {
            p = sep - 1;    /* not a pair here - resume just past this number */
            continue;
        }
        sep = (char *) rgb_skip_spaces(sep + 1);
        char *end = NULL;
        long b = strtol(sep, &end, 10);
        if (end == sep) {
            p = sep - 1;
            continue;
        }
        if (rgb_size_match(a, b, w, h)) {
            return true;
        }
        p = end - 1;        /* resume scanning right after this unrecognised pair */
    }
    return false;
}

pl_rgb_band_t pl_rgb_band_rung(int attempt)
{
    /* Boundaries derived from the two named rung counts rather than spelled
     * out as case labels a second time, so the two can never drift apart -
     * see the comment beside PL_RGB_BAND_PORCH_RUNGS. */
    const int size_start = PL_RGB_BAND_PORCH_RUNGS;
    const int de_vsync_at = PL_RGB_BAND_PORCH_RUNGS + PL_RGB_BAND_SIZE_RUNGS;
    const int sync_at = de_vsync_at + 1;
    if (attempt < 0) {
        return PL_RGB_BAND_SPENT;
    }
    if (attempt < size_start) {
        return PL_RGB_BAND_PORCH;
    }
    if (attempt < de_vsync_at) {
        return PL_RGB_BAND_SIZE;
    }
    if (attempt == de_vsync_at) {
        return PL_RGB_BAND_DE_VSYNC;
    }
    if (attempt == sync_at) {
        return PL_RGB_BAND_SYNC;
    }
    return PL_RGB_BAND_SPENT;
}

void pl_rgb_band_porch(pl_rgb_timing_t *t, int attempt, const char **what)
{
    const char *why;
    if (!t) {
        return;
    }
    if (attempt == 0) {
        t->vsync_back_porch += 12;
        why = "vertical back porch lengthened, at the size the map already "
              "declares";
    } else {
        t->vsync_back_porch += 12;
        t->vsync_front_porch += 8;
        why = "vertical back porch lengthened again, and the front porch "
              "with it";
    }
    if (what) {
        *what = why;
    }
}

/* @req HW-25
 * A defect repeating per LINE is a phase fault, not a frame fault: the wrong
 * clock edge, or a line length the panel does not latch, so each line starts
 * further out of step. Corrected horizontally, which is what separates this
 * from ROLLING (vsync), SHIFTED (frame porches) and COLOURS (bit order). The
 * edge goes first - one bit, free to undo. Pixel clock is FLICKER's ladder,
 * and a steady recognisable picture says the rate is already close. */
static const char *rgb_line_rung(pl_rgb_timing_t *t, int attempt)
{
    if (attempt == 0) {
        t->pclk_active_neg = !t->pclk_active_neg;
        return "data clocked out on the other edge";
    }
    if (attempt == 1) {
        t->pclk_active_neg = !t->pclk_active_neg;        /* back */
        t->hsync_back_porch += 1;
        return "line lengthened by one pixel at the back porch";
    }
    t->hsync_back_porch -= 1;                            /* back */
    t->hsync_front_porch += 1;
    return "line lengthened by one pixel at the front porch instead";
}

/* Snow with no pattern means something is being clocked and none of it lands
 * where it was addressed - the clock far enough out that the line runs dry or
 * the panel never latches. Halves it first, the same rung FLICKER takes, then
 * tries the other edge. Deliberately short: two rungs in, a different pin map
 * is a better question than a third timing. NULL when the ladder is spent. */
static const char *rgb_noise_rung(pl_rgb_timing_t *t, int attempt)
{
    const char *why;
    if (attempt == 0) {
        t->pclk_hz = t->pclk_hz / 2;
        why = "pixel clock halved";
    } else if (attempt == 1) {
        t->pclk_active_neg = !t->pclk_active_neg;
        why = "data clocked out on the other edge";
    } else {
        return NULL;
    }
    if (t->pclk_hz > PL_RGB_PCLK_MAX_HZ) t->pclk_hz = PL_RGB_PCLK_MAX_HZ;
    if (t->pclk_hz < PL_RGB_PCLK_MIN_HZ) t->pclk_hz = PL_RGB_PCLK_MIN_HZ;
    return why;
}

/* A picture that will not hold still means the panel is not agreeing with us
 * about where a frame starts. Three possibilities, enumerable rather than
 * searchable: vsync, hsync, or both. */
static const char *rgb_rolling_rung(pl_rgb_timing_t *t, int attempt)
{
    if (attempt == 0) {
        t->vsync_idle_low = !t->vsync_idle_low;
        return "vsync polarity flipped";
    }
    if (attempt == 1) {
        t->vsync_idle_low = !t->vsync_idle_low;          /* back */
        t->hsync_idle_low = !t->hsync_idle_low;
        return "hsync polarity flipped instead";
    }
    t->vsync_idle_low = !t->vsync_idle_low;
    return "both sync polarities flipped";
}

/* Offset or wrapped is the back porch: the panel starts its line before or
 * after we start sending one. The seed is deliberately at minimal blanking,
 * so the ladder goes upward. */
static const char *rgb_shifted_rung(pl_rgb_timing_t *t, int attempt)
{
    if (attempt == 0) {
        t->hsync_back_porch += 40;
        t->vsync_back_porch += 12;
        return "back porches lengthened";
    }
    if (attempt == 1) {
        t->hsync_back_porch += 48;
        t->hsync_front_porch += 40;
        return "back porches lengthened again, and the front ones with them";
    }
    t->hsync_back_porch = 4;
    t->vsync_back_porch = 4;
    t->hsync_front_porch = 4;
    t->vsync_front_porch = 4;
    return "blanking cut to the minimum instead";
}

bool pl_rgb_correct(pl_rgb_timing_t *t, pl_rgb_saw_t saw, int attempt,
                    const char **what)
{
    const char *why = NULL;
    if (!t || attempt < 0 || attempt >= PL_RGB_CORRECTIONS) {
        if (what) *what = "";
        return false;
    }
    switch (saw) {
    case PL_RGB_SAW_ROLLING:
        why = rgb_rolling_rung(t, attempt);
        break;
    case PL_RGB_SAW_SHIFTED:
        why = rgb_shifted_rung(t, attempt);
        break;
    case PL_RGB_SAW_TORN:
        /* Torn or slanted is a line length disagreement, which on this bus is
         * the active width: every line lands one step further along than the
         * last, and the picture leans. The candidate's declared width is a
         * corpus fact and may simply be the other member of a family - the
         * corpus has 800x480 and 480x272 sharing a pinout - so the ladder
         * tries the neighbouring shapes rather than nudging by pixels. */
        if (attempt == 0) {
            t->hsync_front_porch += 8;
            why = "line lengthened by 8 pixels of front porch";
        } else if (attempt == 1 && t->h_res == 800) {
            t->h_res = 480; t->v_res = 272;
            why = "retried as 480x272, the other panel this pinout ships with";
        } else if (attempt == 1 && t->h_res == 480 && t->v_res == 272) {
            t->h_res = 800; t->v_res = 480;
            why = "retried as 800x480, the other panel this pinout ships with";
        } else {
            return false;       /* no neighbour to try, and nudging is not a
                                 * search - a different map is the next move */
        }
        break;
    case PL_RGB_SAW_FLICKER:
        /* Visible flicker is the frame rate, which is the clock. Down first:
         * too fast is the failure a PSRAM frame buffer actually produces,
         * because the DMA cannot keep the line fed. */
        if (attempt == 0) {
            t->pclk_hz = t->pclk_hz / 2;
            why = "pixel clock halved";
        } else if (attempt == 1) {
            t->pclk_hz = t->pclk_hz * 3;    /* 1.5x the original */
            why = "pixel clock raised above where it started";
        } else {
            t->pclk_active_neg = !t->pclk_active_neg;
            why = "data clocked out on the other edge";
        }
        if (t->pclk_hz > PL_RGB_PCLK_MAX_HZ) t->pclk_hz = PL_RGB_PCLK_MAX_HZ;
        if (t->pclk_hz < PL_RGB_PCLK_MIN_HZ) t->pclk_hz = PL_RGB_PCLK_MIN_HZ;
        break;
    case PL_RGB_SAW_BAND:
        /* The band ladder above has already spent its rungs by the time this
         * is reached, and what is left is where a rolling picture goes: the
         * panel and the host disagreeing about where a frame starts. Falling
         * through to the default here would have made "band" a dead end, and
         * on the measured board it was one rung from a scanning panel. */
        if (attempt == 0) {
            t->vsync_idle_low = !t->vsync_idle_low;
            why = "vsync polarity flipped";
        } else if (attempt == 1) {
            t->vsync_idle_low = !t->vsync_idle_low;      /* back */
            t->hsync_idle_low = !t->hsync_idle_low;
            why = "hsync polarity flipped instead";
        } else {
            t->de_idle_high = !t->de_idle_high;
            why = "DE idle level flipped";
        }
        break;
    case PL_RGB_SAW_ALT_LINES:
    case PL_RGB_SAW_LINES:
        why = rgb_line_rung(t, attempt);
        break;
    case PL_RGB_SAW_NOISE:
        why = rgb_noise_rung(t, attempt);
        if (!why) {
            return false;
        }
        break;
    case PL_RGB_SAW_LIT_BLANK:
        /* Lit and blank is the one answer that has two unrelated causes on
         * this bus, and only the timing one is correctable here: either DE is
         * idling at the level that says "this line is not data", or the clock
         * edge is putting the colour lines in the wrong place - both one bit.
         * The other cause is a controller that never got its register init
         * (PL_PANEL_INIT_SPI3), which no rung of this ladder can reach; that
         * is refused before a trial starts rather than corrected here. */
        if (attempt == 0) {
            t->de_idle_high = !t->de_idle_high;
            why = "DE idle level flipped";
        } else if (attempt == 1) {
            t->de_idle_high = !t->de_idle_high;          /* back */
            t->pclk_active_neg = !t->pclk_active_neg;
            why = "data clocked out on the other edge instead";
        } else {
            t->de_idle_high = !t->de_idle_high;
            why = "DE idle level and clock edge both flipped";
        }
        break;
    default:
        /* Wrong colours are a data-line order fault, which is a property of
         * the map rather than of the timing - and it is already a verdict,
         * because pixels are landing where they were addressed. Nothing here
         * would improve it. */
        return false;
    }
    if (what) {
        *what = why;
    }
    return true;
}

int pl_rgb_pclk_alternatives(const signed char *sig, const signed char *data,
                             int data_width, pl_chip_t chip, unsigned pkg_ver,
                             const char *const *state, unsigned long long taken,
                             const int *corpus_pins, const int *corpus_counts,
                             int n_corpus, int *out, int max)
{
    int n = 0;
    (void) corpus_counts;       /* the caller hands them in rank order */
    if (!out || max <= 0) {
        return 0;
    }
    for (int i = 0; i < n_corpus && n < max; i++) {
        int p = corpus_pins[i];
        if (p < 0 || p > 48) {
            continue;
        }
        if (p == sig[3]) {
            continue;           /* the one already tried */
        }
        if (pl_pin_reserved(chip, pkg_ver, p)) {
            continue;
        }
        if ((taken >> p) & 1ULL) {
            continue;           /* an answer or a scan claimed it */
        }
        /* A pin this map already uses for a colour line or a sync cannot also
         * be its clock. This is what stops the retry proposing a "different"
         * map that is really the same one with two signals shorted together. */
        bool clash = false;
        for (int k = 0; k < 8; k++) {
            clash |= (sig[k] >= 0 && sig[k] == p);
        }
        for (int k = 0; k < data_width; k++) {
            clash |= (data[k] >= 0 && data[k] == p);
        }
        if (clash) {
            continue;
        }
        /* And never a pin something is actively driving. A pixel clock is a
         * push-pull output at megahertz; putting one onto a line another
         * driver is holding is a short, not a test.
         *
         * Two words mean that, and both have to be here. "active" is a pin
         * that changed level while a pull was held; "unstable" is a pin whose
         * two readings came back inverted, which nothing passive can do. */
        if (state && state[p]
            && (!strcmp(state[p], "active") || !strcmp(state[p], "unstable"))) {
            continue;
        }
        bool dup = false;
        for (int k = 0; k < n; k++) {
            dup |= (out[k] == p);
        }
        if (!dup) {
            out[n++] = p;
        }
    }
    return n;
}

/* ---------------------------------------------------------------------------
 * Control pins first. See the block comment in logic.h.
 * ------------------------------------------------------------------------ */

/* @req HW-24 */
static bool ci_contains(const char *hay, const char *needle)
{
    if (!hay || !needle) {
        return false;
    }
    for (size_t i = 0; hay[i]; i++) {
        size_t k = 0;
        while (needle[k] && tolower((unsigned char) hay[i + k])
                            == tolower((unsigned char) needle[k])) {
            k++;
        }
        if (!needle[k]) {
            return true;
        }
    }
    return false;
}

pl_panel_init_t pl_panel_init_kind(const char *controller)
{
    if (!controller || !*controller) {
        return PL_PANEL_INIT_UNKNOWN;
    }
    /* Asked in this order because one corpus entry (esp32_s3_lcd_ev_board)
     * names both families in one string - a board whose two sub-panels differ.
     * The one that needs an init decides, because trying it without one is the
     * failure this exists to stop. */
    if (ci_contains(controller, "ST7701") || ci_contains(controller, "GC9503")) {
        return PL_PANEL_INIT_SPI3;
    }
    /* A pure RGB TCON: no register file, so the premise the rgb path was
     * written on holds here and only here. */
    if (ci_contains(controller, "ST7262")) {
        return PL_PANEL_INIT_NONE;
    }
    return PL_PANEL_INIT_UNKNOWN;
}

bool pl_panel_init_sendable(const char *controller)
{
    return controller && ci_contains(controller, "ST7701");
}

bool pl_panel_init_pins_usable(const signed char *init_spi)
{
    if (!init_spi) {
        return false;
    }
    for (int i = 0; i < 3; i++) {
        if (init_spi[i] < 0 || init_spi[i] > 48) {
            return false;
        }
    }
    return true;
}

const char *pl_rgb_ctl_why(pl_rgb_ctl_t r)
{
    switch (r) {
    case PL_RGB_CTL_OK:
        return "";
    case PL_RGB_CTL_INCOMPLETE:
        return "this map does not state all four of pclk, DE, hsync and vsync, "
               "and a panel scans on all four or on none";
    case PL_RGB_CTL_DEGENERATE:
        return "two of the four signals name the same pin, which is one wire "
               "carrying two clocks rather than a wiring anybody built";
    case PL_RGB_CTL_RESERVED:
        return "this chip needs that pin for flash, PSRAM or the console, so "
               "driving it stops the part executing";
    case PL_RGB_CTL_TAKEN:
        return "this run has already accounted for that pin - a scan answered "
               "on it, or a verdict named it";
    case PL_RGB_CTL_DRIVEN:
        return "that pin measured as something driving it, and two outputs on "
               "one pin at a pixel clock is a short rather than a test";
    case PL_RGB_CTL_NO_SIZE:
        return "no panel resolution is stated, and nothing on this bus reads "
               "one back off the glass - here the timing IS the driver";
    }
    return "";
}

pl_rgb_ctl_t pl_rgb_control_check(const signed char *sig, int w, int h,
                                  pl_chip_t chip, unsigned pkg_ver,
                                  const char *const *state,
                                  unsigned long long taken, int *bad_pin)
{
    if (bad_pin) {
        *bad_pin = -1;
    }
    if (!sig) {
        return PL_RGB_CTL_INCOMPLETE;
    }
    for (int i = 0; i < 4; i++) {
        if (sig[i] < 0 || sig[i] > 48) {
            if (bad_pin) *bad_pin = sig[i];
            return PL_RGB_CTL_INCOMPLETE;
        }
    }
    for (int i = 0; i < 4; i++) {
        for (int k = i + 1; k < 4; k++) {
            if (sig[i] == sig[k]) {
                if (bad_pin) *bad_pin = sig[i];
                return PL_RGB_CTL_DEGENERATE;
            }
        }
    }
    /* A resolution, before a pin moves. There is no controller on this bus to
     * ask how big the glass is, so a tuple with no size behind it has nothing
     * to clock out - and the sweep would otherwise drive four pins to ask a
     * question it could not have answered. */
    if (w <= 0 || h <= 0) {
        return PL_RGB_CTL_NO_SIZE;
    }
    for (int i = 0; i < 4; i++) {
        int p = sig[i];
        if (pl_pin_reserved(chip, pkg_ver, p)) {
            if (bad_pin) *bad_pin = p;
            return PL_RGB_CTL_RESERVED;
        }
        if ((taken >> p) & 1ULL) {
            if (bad_pin) *bad_pin = p;
            return PL_RGB_CTL_TAKEN;
        }
        if (state && state[p]
            && (!strcmp(state[p], "active") || !strcmp(state[p], "unstable"))) {
            if (bad_pin) *bad_pin = p;
            return PL_RGB_CTL_DRIVEN;
        }
    }
    return PL_RGB_CTL_OK;
}

void pl_rgb_control_split(const signed char *data, int n_data,
                          const signed char *sig, pl_chip_t chip,
                          unsigned pkg_ver, const char *const *state,
                          unsigned long long taken,
                          int *lo, int *n_lo, int *hi, int *n_hi, int max)
{
    int nl = 0, nh = 0;
    if (n_lo) *n_lo = 0;
    if (n_hi) *n_hi = 0;
    if (!data || !lo || !hi || max <= 0) {
        return;
    }
    for (int i = 0; i < n_data; i++) {
        int p = data[i];
        if (p < 0 || p > 48) {
            continue;
        }
        if (pl_pin_reserved(chip, pkg_ver, p)) {
            continue;
        }
        if ((taken >> p) & 1ULL) {
            continue;
        }
        /* A pull is 73 uA and cannot damage anything, but a pin something is
         * driving is a pin whose level is already someone else's statement,
         * and pulling it says nothing while making the picture harder to read.
         * Left out for the same reason it is refused as a control pin. */
        if (state && state[p]
            && (!strcmp(state[p], "active") || !strcmp(state[p], "unstable"))) {
            continue;
        }
        /* Never the four that are being clocked. They are outputs of the LCD
         * peripheral for as long as the panel is up; reconfiguring one as a
         * pulled input in the middle of that would stop the panel scanning and
         * the answer would be about us. */
        bool is_ctl = false;
        if (sig) {
            for (int k = 0; k < 4; k++) {
                is_ctl |= (sig[k] == p);
            }
        }
        if (is_ctl) {
            continue;
        }
        bool dup = false;
        for (int k = 0; k < nl; k++) dup |= (lo[k] == p);
        for (int k = 0; k < nh; k++) dup |= (hi[k] == p);
        if (dup) {
            continue;
        }
        /* The two bytes of the bus. In RGB565 the low byte is all five blue
         * bits plus the bottom three green ones and the high byte is the top
         * three green plus all five red, so the two phases are a saturated
         * blue and a yellow - which is what makes the answer a colour rather
         * than a brightness. Past sixteen the entries are pins only some board
         * behind the tuple uses; they alternate, so neither half is starved. */
        bool high = (i < 16) ? (i >= 8) : ((i & 1) != 0);
        if (high) {
            if (nh < max) hi[nh++] = p;
        } else {
            if (nl < max) lo[nl++] = p;
        }
    }
    if (n_lo) *n_lo = nl;
    if (n_hi) *n_hi = nh;
}

static const struct { const char *v, *l; } RGB_SCAN[] = {
    [PL_RGB_SCAN_COLOURS] = {"colours", "Two different COLOURS, alternating"},
    [PL_RGB_SCAN_BRIGHT]  = {"bright",  "Alternating lighter and darker"},
    /* Worded from what an operator seeing exactly this said on the 7" board -
     * "a black/white thing scrolls from top to bottom" - because on that run
     * nothing in the vocabulary fitted it and they answered nothing at all. */
    [PL_RGB_SCAN_NOISE]   = {"noise",   "A band scrolling through it, or noise"},
    [PL_RGB_SCAN_NOTHING] = {"nothing", "Nothing - the screen is as it was"},
    [PL_RGB_SCAN_AGAIN]   = {"again",   "Show me again"},
    [PL_RGB_SCAN_STOP]    = {"stop",    "Stop trying"},
};

const char *pl_rgb_scan_value(int i)
{
    return (i >= 0 && i < PL_RGB_SCAN_N) ? RGB_SCAN[i].v : "";
}

const char *pl_rgb_scan_label(int i)
{
    return (i >= 0 && i < PL_RGB_SCAN_N) ? RGB_SCAN[i].l : "";
}

const char *pl_rgb_scan_question(void)
{
    /* It has to say what is being done, because the thing being looked for is
     * not a picture and nobody would call it a success otherwise. It also has
     * to say that any change counts: the informative answer here is "something
     * moved", and an operator told to look for a picture reports "nothing"
     * when they see bands. */
    return "Four pins are being clocked as a panel's pixel clock and syncs. "
           "The colour lines are not driven - they are pulled, half up and "
           "half down, swapping about twice a second. On a panel that is "
           "scanning that is two colours alternating. What is the screen "
           "doing?";
}

bool pl_rgb_scan_scanning(int i)
{
    return i == PL_RGB_SCAN_COLOURS || i == PL_RGB_SCAN_BRIGHT
        || i == PL_RGB_SCAN_NOISE;
}

int pl_promote_matched(const int *matched, int n_matched, const int *score,
                       int *order, int max_order)
{
    int n = 0;
    for (int i = 0; i < n_matched && n < max_order; i++) {
        int idx = matched[i];
        if (score[idx] < 0) {
            continue;
        }
        bool dup = false;
        for (int k = 0; k < n; k++) {
            dup |= (order[k] == idx);
        }
        if (dup) {
            continue;
        }
        /* Insertion sort: shift everything scoring lower than this entry
         * right by one, then drop it in. n_matched is a handful of board
         * files, never the corpus, so this is cheap. */
        int pos = n;
        while (pos > 0 && score[order[pos - 1]] < score[idx]) {
            order[pos] = order[pos - 1];
            pos--;
        }
        order[pos] = idx;
        n++;
    }
    return n;
}

/* ---- acting on a colour fault ------------------------------------------ */
/* @req HW-4 begin */

unsigned pl_rgb565_through(unsigned v, const signed char *drive,
                           const signed char *wire)
{
    unsigned seen = 0;
    for (int j = 0; j < 16; j++) {
        if (wire[j] < 0) {
            continue;
        }
        for (int k = 0; k < 16; k++) {
            if (drive[k] == wire[j] && ((v >> k) & 1)) {
                seen |= 1u << j;
                break;
            }
        }
    }
    unsigned b = seen & 0x1F, g = (seen >> 5) & 0x3F, r = (seen >> 11) & 0x1F;
    return ((r * 255 / 31) << 16) | ((g * 255 / 63) << 8) | (b * 255 / 31);
}

pl_hue_t pl_hue_of(unsigned rgb)
{
    int c[3] = {(int) (rgb >> 16) & 0xFF, (int) (rgb >> 8) & 0xFF, (int) rgb & 0xFF};
    int max = c[0] > c[1] ? c[0] : c[1];
    max = max > c[2] ? max : c[2];
    if (max < 40) {
        return PL_HUE_BLACK;
    }
    /* A channel counts when it is at least half the strongest: 0x00F8 (blue
     * with a trace of green) is blue to a person, 15/31 red + 16/31 blue is
     * purple. */
    int on = 0;
    for (int i = 0; i < 3; i++) {
        if (c[i] * 2 >= max) {
            on |= 1 << i;
        }
    }
    static const pl_hue_t BY[8] = {PL_HUE_BLACK, PL_HUE_RED, PL_HUE_GREEN,
        PL_HUE_YELLOW, PL_HUE_BLUE, PL_HUE_PURPLE, PL_HUE_CYAN, PL_HUE_WHITE};
    return BY[on];
}

static const struct { const char *v, *l; } HUE[PL_HUE_N] = {
    [PL_HUE_BLACK]  = {"black",  "Black or very dark"},
    [PL_HUE_RED]    = {"red",    "Red"},
    [PL_HUE_GREEN]  = {"green",  "Green"},
    [PL_HUE_BLUE]   = {"blue",   "Blue"},
    [PL_HUE_YELLOW] = {"yellow", "Yellow or orange"},
    [PL_HUE_CYAN]   = {"cyan",   "Cyan or teal"},
    [PL_HUE_PURPLE] = {"purple", "Purple, magenta or pink"},
    [PL_HUE_WHITE]  = {"white",  "White or grey"},
};

const char *pl_hue_value(int h) { return (h >= 0 && h < PL_HUE_N) ? HUE[h].v : ""; }
const char *pl_hue_label(int h) { return (h >= 0 && h < PL_HUE_N) ? HUE[h].l : ""; }

/* The panel's wiring under one hypothesis about `drive`: wire[j] = drive[perm[j]]. */
static void permuted(const signed char *drive, const int *perm, signed char *wire)
{
    for (int j = 0; j < 16; j++) {
        wire[j] = drive[perm[j]];
    }
}

int pl_colour_explain(const signed char *drive, const signed char (*alts)[16],
                      const char *const *alt_ids, int n_alts,
                      unsigned expected, pl_hue_t seen,
                      pl_colour_fix_t *out, int max)
{
    /* Each row: panel bit j is on the line the host drives as bit perm[j]. */
    static const struct { int perm[16]; const char *why; } SHAPES[] = {
        {{11, 12, 13, 14, 15, 5, 6, 7, 8, 9, 10, 0, 1, 2, 3, 4},
         "the red and blue lines are swapped"},
        {{8, 9, 10, 11, 12, 13, 14, 15, 0, 1, 2, 3, 4, 5, 6, 7},
         "the two bytes of every pixel are swapped"},
        {{4, 3, 2, 1, 0, 10, 9, 8, 7, 6, 5, 15, 14, 13, 12, 11},
         "each colour's lines are in reverse order"},
        {{15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0},
         "all sixteen lines are in reverse order"},
    };
    if (pl_hue_of(pl_rgb565_through(expected, drive, drive)) == seen) {
        return 0;       /* the colour drawn is the colour seen */
    }
    int n = 0;
    for (int i = 0; i < n_alts + (int) (sizeof SHAPES / sizeof SHAPES[0])
                    && n < max; i++) {
        signed char wire[16];
        const char *why;
        if (i < n_alts) {
            memcpy(wire, alts[i], 16);
            why = alt_ids ? alt_ids[i] : "a map on file";
        } else {
            permuted(drive, SHAPES[i - n_alts].perm, wire);
            why = SHAPES[i - n_alts].why;
        }
        if (memcmp(wire, drive, 16) == 0
            || pl_hue_of(pl_rgb565_through(expected, drive, wire)) != seen) {
            continue;
        }
        bool dup = false;
        for (int k = 0; k < n; k++) {
            dup |= memcmp(out[k].data, wire, 16) == 0;
        }
        if (dup) {
            continue;
        }
        memcpy(out[n].data, wire, 16);
        out[n].why = why;
        out[n].alt = i < n_alts ? i : -1;
        n++;
    }
    return n;
}

/* ---- where the picture lands ------------------------------------------- */

int pl_mm_to_px(double mm, int w, int h, int diag_mm)
{
    double per_mm = 165.0 / 25.4;
    if (diag_mm > 0 && w > 0 && h > 0) {
        double d2 = (double) w * w + (double) h * h, d = d2;
        for (int i = 0; i < 40; i++) {
            d = (d + d2 / d) / 2;           /* no libm on the host test link */
        }
        per_mm = d / diag_mm;
    }
    return (int) (mm * per_mm + 0.5);
}

bool pl_rgb_shift(pl_rgb_timing_t *t, int dx, int dy)
{
    if (!t || t->hsync_back_porch - dx < 1 || t->vsync_back_porch - dy < 1) {
        return false;
    }
    t->hsync_back_porch -= dx;
    t->vsync_back_porch -= dy;
    /* The front porch gives the time back where it can; where it cannot the
     * line or frame grows, which costs refresh rate and nothing else. */
    if (t->hsync_front_porch + dx >= 1) {
        t->hsync_front_porch += dx;
    }
    if (t->vsync_front_porch + dy >= 1) {
        t->vsync_front_porch += dy;
    }
    return true;
}
/* @req end */

/* ---- a pin map sent for one lamp step (HW-86) ---------------------------- */
/* @req HW-86 begin */

void lamp_map_clear(lamp_map_t *map)
{
    memset(map, 0, sizeof *map);
    for (int index = 0; index < 8; index++) {
        map->signals[index] = -1;
    }
    for (int index = 0; index < 16; index++) {
        map->data[index] = -1;
    }
    for (int index = 0; index < 3; index++) {
        map->init_spi[index] = -1;
    }
}

/* Comma-separated integers in [low, high] into out[0..most); how many, or -1. */
static int lamp_ints(const char *value, int *out, int most, int low, int high)
{
    int count = 0;
    for (const char *at = value; *at; count++) {
        char *end = NULL;
        long number = strtol(at, &end, 10);
        if (end == at || count == most || number < low || number > high || (*end && *end != ',')) {
            return -1;
        }
        out[count] = (int) number;
        at = *end ? end + 1 : end;
    }
    return count;
}

static const char *lamp_power(lamp_map_t *map, const char *value)
{
    static const char WHY[] = "pwr is 1 to 4 GPIO:LEVEL pairs";
    int count = 0;
    map->power_count = 0;
    for (const char *at = value; *at; count++) {
        char *end = NULL;
        long gpio = strtol(at, &end, 10);
        if (end == at || *end != ':' || count == LAMP_POWER_MAX || gpio < 0 || gpio > 48) {
            return WHY;
        }
        long level = strtol(end + 1, &end, 10);
        if ((level != 0 && level != 1) || (*end && *end != ',')) {
            return WHY;
        }
        map->power[count][0] = (int) gpio;
        map->power[count][1] = (int) level;
        at = *end ? end + 1 : end;
    }
    map->power_count = count;
    return count ? NULL : WHY;
}

/* rgb=pclk_hz,hpw,hbp,hfp,vpw,vbp,vfp,flags as the panel's setup line writes it. */
static const char *lamp_rgb(lamp_map_t *map, const char *value)
{
    int word[8];
    if (lamp_ints(value, word, 8, 0, 80000000) != 8 || word[0] == 0) {
        return "rgb is pclk_hz,hpw,hbp,hfp,vpw,vbp,vfp,flags";
    }
    map->rgb = (pl_rgb_timing_t) {
        .pclk_hz = word[0], .hsync_pulse_width = word[1], .hsync_back_porch = word[2], .hsync_front_porch = word[3],
        .vsync_pulse_width = word[4], .vsync_back_porch = word[5], .vsync_front_porch = word[6],
        .hsync_idle_low = word[7] & 1, .vsync_idle_low = word[7] & 2, .de_idle_high = word[7] & 4,
        .pclk_active_neg = word[7] & 8,
    };
    map->rgb_set = true;
    return NULL;
}

static const char *lamp_name(char *out, size_t size, const char *value)
{
    size_t length = strlen(value);
    for (size_t index = 0; index < length; index++) {
        if (!isalnum((unsigned char) value[index]) && !strchr("_-.", value[index])) {
            return "a name is letters, digits, _ - and .";
        }
    }
    if (length == 0 || length >= size) {
        return "a name too long or empty";
    }
    memcpy(out, value, length + 1);
    return NULL;
}

static const char *lamp_ignore(lamp_map_t *map, const char *key)
{
    size_t used = strlen(map->ignored);
    if (used + strlen(key) + 2 > sizeof map->ignored) {
        return "too many keys this probe does not use";
    }
    snprintf(map->ignored + used, sizeof map->ignored - used, "%s%s", used ? "," : "", key);
    return NULL;
}

typedef enum { LAMP_NAME, LAMP_NUMBER, LAMP_PINS, LAMP_FLAG } lamp_kind_t;

/* The keys stored as they come: where, how many, and the range. */
static const struct {
    const char *key;
    lamp_kind_t kind;
    size_t offset;
    int count, low, high;
} LAMP_KEYS[] = {
    {"id", LAMP_NAME, offsetof(lamp_map_t, id), sizeof ((lamp_map_t *) 0)->id, 0, 0},
    {"ctrl", LAMP_NAME, offsetof(lamp_map_t, controller), sizeof ((lamp_map_t *) 0)->controller, 0, 0},
    {"w", LAMP_NUMBER, offsetof(lamp_map_t, width), 1, 1, 2048},
    {"h", LAMP_NUMBER, offsetof(lamp_map_t, height), 1, 1, 2048},
    {"dw", LAMP_NUMBER, offsetof(lamp_map_t, data_width), 1, 0, 16},
    {"sig", LAMP_PINS, offsetof(lamp_map_t, signals), 8, -1, 48},
    {"data", LAMP_PINS, offsetof(lamp_map_t, data), 16, -1, 48},
    {"ispi", LAMP_PINS, offsetof(lamp_map_t, init_spi), 3, -1, 48},
    {"invert", LAMP_FLAG, offsetof(lamp_map_t, invert), 1, 0, 1},
    {"bl_low", LAMP_FLAG, offsetof(lamp_map_t, backlight_active_low), 1, 0, 1},
    {"swap_xy", LAMP_FLAG, offsetof(lamp_map_t, swap_xy), 1, 0, 1},
    {"mirror_x", LAMP_FLAG, offsetof(lamp_map_t, mirror_x), 1, 0, 1},
    {"mirror_y", LAMP_FLAG, offsetof(lamp_map_t, mirror_y), 1, 0, 1},
    {"bgr", LAMP_FLAG, offsetof(lamp_map_t, bgr), 1, 0, 1},
    {"swap_bytes", LAMP_FLAG, offsetof(lamp_map_t, swap_bytes), 1, 0, 1},
    {"gap", LAMP_PINS, offsetof(lamp_map_t, gap), 2, 0, 400},
};

static const char *lamp_stored(lamp_map_t *map, int row, const char *value)
{
    char *field = (char *) map + LAMP_KEYS[row].offset;
    int count = LAMP_KEYS[row].count, number = 0;
    switch (LAMP_KEYS[row].kind) {
    case LAMP_NAME:
        return lamp_name(field, (size_t) count, value);
    case LAMP_PINS:
        for (int index = 0; index < count; index++) {
            ((int *) field)[index] = -1;
        }
        return lamp_ints(value, (int *) field, count, LAMP_KEYS[row].low, LAMP_KEYS[row].high) < 0 ? "a list out of range" : NULL;
    case LAMP_FLAG:
        if (strcmp(value, "0") && strcmp(value, "1")) {
            return "a flag is 0 or 1";
        }
        *(bool *) field = value[0] == '1';
        return NULL;
    default:
        if (lamp_ints(value, &number, 1, LAMP_KEYS[row].low, LAMP_KEYS[row].high) != 1) {
            return "a size or data width out of range";
        }
        *(int *) field = number;
        return NULL;
    }
}

const char *lamp_map_word(lamp_map_t *map, const char *key, const char *value)
{
    for (int row = 0; row < (int) (sizeof LAMP_KEYS / sizeof LAMP_KEYS[0]); row++) {
        if (!strcmp(key, LAMP_KEYS[row].key)) {
            return lamp_stored(map, row, value);
        }
    }
    if (!strcmp(key, "bus")) {
        map->bus = !strcmp(value, "spi") ? PL_BUS_SPI : !strcmp(value, "i80") ? PL_BUS_I80
                 : !strcmp(value, "rgb") ? PL_BUS_RGB : PL_BUS_UNKNOWN;
        return map->bus == PL_BUS_UNKNOWN ? "bus is spi, i80 or rgb" : NULL;
    }
    return !strcmp(key, "pwr") ? lamp_power(map, value) : !strcmp(key, "rgb") ? lamp_rgb(map, value)
         : lamp_ignore(map, key);
}

bool lamp_map_ready(const lamp_map_t *map)
{
    return map->controller[0] && map->bus != PL_BUS_UNKNOWN && map->signals[0] >= 0;
}

unsigned long long lamp_map_pins(const lamp_map_t *map)
{
    unsigned long long pins = 0;
    const int *lists[] = {map->signals, map->data, map->init_spi};
    const int sizes[] = {8, 16, 3};
    for (int list = 0; list < 3; list++) {
        for (int index = 0; index < sizes[list]; index++) {
            pins |= lists[list][index] >= 0 ? 1ULL << lists[list][index] : 0;
        }
    }
    for (int index = 0; index < map->power_count; index++) {
        pins |= 1ULL << map->power[index][0];
    }
    return pins;
}
/* @req end */

/* @req HW-87 begin */
bool pin_read_only(pl_chip_t chip, int gpio)
{
    return chip == PL_CHIP_ESP32 && gpio >= 34 && gpio <= 39;
}

bool xpt2046_at_rest(const xpt2046_sample_t *sample)
{
    return sample->z1 + 4095 - sample->z2 < XPT2046_PRESSURE_MIN;
}

bool xpt2046_pressed(const xpt2046_sample_t *sample)
{
    const int top = 4095 - XPT2046_EDGE;
    return !xpt2046_at_rest(sample) && sample->x >= XPT2046_EDGE && sample->x <= top && sample->y >= XPT2046_EDGE
           && sample->y <= top;
}

bool xpt2046_answers_at_rest(const xpt2046_tally_t *tally)
{
    return tally->idle_count > 0 && tally->idle_at_rest * 4 >= tally->idle_count * 3;
}

xpt2046_verdict_t xpt2046_verdict(const xpt2046_tally_t *tally)
{
    if (!xpt2046_answers_at_rest(tally)) {
        return XPT2046_SILENT;
    }
    if (tally->held_count <= 0 || tally->held_pressed * 2 < tally->held_count) {
        return XPT2046_NOT_PRESSED;
    }
    return tally->released_count > 0 && tally->released_at_rest * 4 >= tally->released_count * 3
           ? XPT2046_PRESENT : XPT2046_NOT_RELEASED;
}

const char *xpt2046_verdict_name(xpt2046_verdict_t verdict)
{
    static const char *const NAMES[] = {"present", "silent", "not_pressed", "not_released"};
    return verdict <= XPT2046_NOT_RELEASED ? NAMES[verdict] : "?";
}

static int rounded(double value)
{
    return (int) (value < 0 ? value - 0.5 : value + 0.5);
}

/* One raw axis against one native axis: the pair of taps nearer 0 and the pair nearer the far edge. */
typedef struct {
    int at_start, at_end;
    double spread, disagreement;
} axis_line_t;

static bool axis_fit(const int native[4], const int raw[4], int length, axis_line_t *out)
{
    int near_raw[2], far_raw[2], near_count = 0, far_count = 0;
    double near_native = 0, far_native = 0;
    for (int tap = 0; tap < 4; tap++) {
        bool near = native[tap] < length / 2;
        if ((near ? near_count : far_count) == 2) {
            return false;
        }
        if (near) {
            near_raw[near_count++] = raw[tap];
            near_native += native[tap] / 2.0;
        } else {
            far_raw[far_count++] = raw[tap];
            far_native += native[tap] / 2.0;
        }
    }
    double near_mean = (near_raw[0] + near_raw[1]) / 2.0, far_mean = (far_raw[0] + far_raw[1]) / 2.0;
    double slope = (far_mean - near_mean) / (far_native - near_native);
    out->at_start = rounded(near_mean - slope * near_native);
    out->at_end = rounded(near_mean + slope * (length - 1 - near_native));
    out->spread = far_mean > near_mean ? far_mean - near_mean : near_mean - far_mean;
    out->disagreement = abs(near_raw[0] - near_raw[1]) + abs(far_raw[0] - far_raw[1]);
    return true;
}

/* Both axes under one assignment of raw axes to native ones; false when either does not separate cleanly. */
static bool assignment_fit(const int native_x[4], const int native_y[4], const int raw_for_x[4],
                           const int raw_for_y[4], const int size[2], axis_line_t line[2])
{
    return axis_fit(native_x, raw_for_x, size[0], &line[0]) && axis_fit(native_y, raw_for_y, size[1], &line[1])
           && line[0].disagreement < line[0].spread && line[1].disagreement < line[1].spread;
}

/* How far the taps move along both axes, less how much each pair disagrees. */
static double fit_score(const axis_line_t line[2])
{
    return line[0].spread + line[1].spread - line[0].disagreement - line[1].disagreement;
}

bool xpt2046_corner_fit(const xpt2046_frame_t *frame, const xpt2046_tap_t taps[4], xpt2046_fit_t *out)
{
    const int size[2] = {frame->swap_xy ? frame->height : frame->width, frame->swap_xy ? frame->width : frame->height};
    int native_x[4], native_y[4], raw_x[4], raw_y[4];
    for (int tap = 0; tap < 4; tap++) {
        /* The panel's configured_to_native(): esp_lcd_touch mirrors against the native maxima, then swaps. */
        int x = frame->swap_xy ? taps[tap].target_y : taps[tap].target_x;
        int y = frame->swap_xy ? taps[tap].target_x : taps[tap].target_y;
        native_x[tap] = frame->mirror_x ? size[0] - x : x;
        native_y[tap] = frame->mirror_y ? size[1] - y : y;
        raw_x[tap] = taps[tap].raw_x;
        raw_y[tap] = taps[tap].raw_y;
    }
    axis_line_t straight[2], crossed[2];
    bool straight_ok = assignment_fit(native_x, native_y, raw_x, raw_y, size, straight);
    bool crossed_ok = assignment_fit(native_x, native_y, raw_y, raw_x, size, crossed);
    if (!straight_ok && !crossed_ok) {
        return false;
    }
    bool swap = !straight_ok || (crossed_ok && fit_score(crossed) > fit_score(straight));
    const axis_line_t *line = swap ? crossed : straight;
    *out = (xpt2046_fit_t) {line[0].at_start, line[0].at_end, line[1].at_start, line[1].at_end, swap};
    return abs(out->x1 - out->x0) >= XPT2046_MIN_SPAN && abs(out->y1 - out->y0) >= XPT2046_MIN_SPAN;
}
/* @req end */
