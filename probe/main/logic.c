#include <string.h>
/* @req HW-4 */
#include "logic.h"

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
    b->exhausted = (hi - lo < 1);
}

bool pl_bisect_ask(pl_bisect_t *b, int *lo, int *hi)
{
    if (b->found >= 0 || b->exhausted) {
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

void pl_bisect_say(pl_bisect_t *b, bool responded)
{
    if (b->found >= 0 || b->exhausted) {
        return;
    }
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

bool pl_pin_reserved(pl_chip_t chip, unsigned pkg_ver, int gpio)
{
    if (gpio < 0) {
        return true;
    }
    if (chip == PL_CHIP_ESP32) {
        /* The package tells us where the flash actually is. On D2WD and
         * PICO-D4 it is inside the package and reaches it through GPIO 16 and
         * 17. Those two are ordinary GPIOs on a D0WD, and no measurement
         * would tell you which chip you have. */
        if ((pkg_ver == PL_PKG_ESP32D2WDQ5 || pkg_ver == PL_PKG_ESP32PICOD4)
            && (gpio == 16 || gpio == 17)) {
            return true;
        }
        if (gpio >= 6 && gpio <= 11) return true;   /* SPI flash */
        if (gpio >= 34) return true;                /* input-only, no I2C */
        if (gpio == 20 || gpio == 24) return true;  /* not bonded out */
        if (gpio >= 28 && gpio <= 31) return true;  /* not bonded out */
        if (gpio == 1 || gpio == 3) return true;    /* console UART0 */
        return false;
    }
    /* S2 / S3. 26-32 is SPI0/1 flash on every S3; 33-37 is used only by octal
     * flash or octal PSRAM, and a bare chip with discrete octal PSRAM reports
     * nothing in efuse, so no measurement proves they are free. Conservative
     * on purpose: five pins is cheaper than one board that stops booting. */
    if (gpio >= 26 && gpio <= 37) return true;
    if (gpio >= 22 && gpio <= 25) return true;      /* not bonded out on S3 */
    if (gpio > 48) return true;
    if (gpio == 43 || gpio == 44) return true;      /* console UART0 */
    return false;
}

bool pl_measured_loaded(const char *state)
{
    if (!state) {
        return false;
    }
    return strcmp(state, "free") != 0 && strcmp(state, "reserved") != 0;
}

bool pl_bus_drivable(pl_bus_t bus)
{
    /* esp_lcd's SPI and i80 paths, both built here. RGB is a different driver
     * (esp_lcd_new_rgb_panel) this build does not link, and QSPI, MIPI-DSI and
     * I2C panels are not built either - the generator drops those from the
     * candidate set before they reach here, so RGB is the one that turns up. */
    return bus == PL_BUS_SPI || bus == PL_BUS_I80;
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
    if (gate_bus && !pl_bus_drivable(bus)) {
        w = PL_FIT_BUS_UNSUPPORTED;
        goto out;
    }
    for (int k = 0; k < 7; k++) {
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
    if (pl_signals_degenerate(sig, 7, 2)) {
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
        /* Not a bus this build drives - but "is this a complete map of its
         * own bus" and "can we drive it" are two questions, and answering the
         * first for RGB is what lets the probe say *which* bus the evidence
         * points at instead of leaving the right answer silently absent from
         * the ranking. sig is de vsync hsync pclk bl; a pixel needs the first
         * four and every one of the sixteen colour lines. */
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
    return gpio == 45;                  /* S3 VDD_SPI */
}
