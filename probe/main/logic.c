#include <ctype.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
/* @req HW-4 */
#include "logic.h"
#include "board_io_backlight_slot.h"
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
    /* The panel's table, generated from the schema: a constant here was wrong three times. */
    switch (bus) {
        case PL_BUS_SPI: return BOARD_IO_BACKLIGHT_SLOT_SPI;
        case PL_BUS_RGB: return BOARD_IO_BACKLIGHT_SLOT_RGB;
        case PL_BUS_DSI: return BOARD_IO_BACKLIGHT_SLOT_DSI;
        case PL_BUS_QSPI: return BOARD_IO_BACKLIGHT_SLOT_QSPI;
        default:         return BOARD_IO_BACKLIGHT_SLOT_I80;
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

void pl_hex(char *out, const unsigned char *bytes, size_t count)   // namecheck: ok pl_ is logic.c's prefix
{
    for (size_t byte_index = 0; byte_index < count; byte_index++) {
        snprintf(out + 2 * byte_index, 3, "%02x", bytes[byte_index]);
    }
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

/* @req HW-34. One rule for the probe and the panel's fingerprint, in components/board_fp. */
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

bool logic_console_is_native_usb(pl_chip_t chip, bool uart0_input_seen, bool usb_input_seen)
{
    return usb_input_seen && !uart0_input_seen && (chip == PL_CHIP_S2_S3 || chip == PL_CHIP_S3);
}

bool pl_console_uart_pin(pl_chip_t chip, int gpio)   // namecheck: ok pl_ is logic.c's prefix
{
    return (chip == PL_CHIP_S2_S3 || chip == PL_CHIP_S3) && (gpio == 43 || gpio == 44);
}

bool pl_console_uart_pin_free(pl_chip_t chip, bool uart0_input_seen, bool usb_input_seen, int gpio)   // namecheck: ok pl_ is logic.c's prefix
{
    return pl_console_uart_pin(chip, gpio) && logic_console_is_native_usb(chip, uart0_input_seen, usb_input_seen);
}

bool logic_scan_skips_pair(bool native_usb_console, int sda, int scl)
{
    return native_usb_console && (sda == 19 || sda == 20 || scl == 19 || scl == 20);
}

bool pl_measured_loaded(const char *state)
{
    if (!state) {
        return false;
    }
    return strcmp(state, "free") != 0 && strcmp(state, "reserved") != 0;
}

/* @req HW-7 */
bool pl_bus_probe_draws(pl_bus_t bus, pl_chip_t chip)
{
    /* @req HW-154. MIPI-DSI exists on the P4 alone. */
    if (bus == PL_BUS_DSI) {
        return chip == PL_CHIP_P4;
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
        return chip == PL_CHIP_S3 || chip == PL_CHIP_P4;
    }
    /* @req HW-97. QSPI is SPI2 with four data lines, which every GPSPI die has. */
    return bus == PL_BUS_QSPI;
}

/* @req HW-153. The buses this image draws on, as the JSON list the hello record carries. */
void pl_bus_draws_list(pl_chip_t chip, char *out, size_t size)   // namecheck: ok pl_ is logic.c's prefix
{
    size_t used = 0;
    out[0] = '\0';
    for (pl_bus_t bus = PL_BUS_SPI; bus <= PL_BUS_QSPI && used < size; bus++) {
        if (pl_bus_probe_draws(bus, chip)) {
            used += (size_t) snprintf(out + used, size - used, "%s\"%s\"", used ? "," : "", pl_bus_name(bus));
        }
    }
}

const char *pl_bus_probe_cannot_draw_why(pl_bus_t bus, pl_chip_t chip)
{
    if (pl_bus_probe_draws(bus, chip)) {
        return NULL;
    }
    if (bus == PL_BUS_DSI) {
        return "MIPI-DSI exists on the ESP32-P4 alone";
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
        case PL_BUS_DSI: return "dsi";
        case PL_BUS_QSPI: return "qspi";
        default:         return "unknown";
    }
}

static bool all_known(const signed char *pins, int count)
{
    for (int slot = 0; slot < count; slot++) {
        if (pins[slot] < 0) {
            return false;
        }
    }
    return true;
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
    if (bus == PL_BUS_QSPI) {
        /* The clock and all four data lines: a half-known bus writes garbage to the pins it does know. CS and RST are optional. */
        return all_known(sig, 5);
    }
    if (bus == PL_BUS_I80) {
        /* Write strobe, command/data select, and a data bus wide enough to be one, with every line of it known. */
        return sig[0] >= 0 && sig[2] >= 0 && (data_width == 8 || data_width == 16) && all_known(data, data_width);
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

/* The consequence of driving a strap pin, from the same text PROBING.md 3.3 reports; NULL for any other pin. @req HW-79 */
const char *pl_pin_caution(pl_chip_t chip, int gpio)   // namecheck: ok pl_ is this file's prefix
{
    static const char SAMPLED[] = "boot strap - sampled at reset", BOOT[] = "BOOT strap - held low at reset enters the bootloader";
    static const struct { pl_chip_t chip; signed char gpio; const char *text; } STRAPS[] = {
        {PL_CHIP_ESP32, 0, BOOT}, {PL_CHIP_ESP32, 2, "boot strap - must be low or floating at reset"},
        {PL_CHIP_ESP32, 5, SAMPLED}, {PL_CHIP_ESP32, 15, SAMPLED},
        {PL_CHIP_ESP32, 12, "MTDI strap - selects flash voltage; wrong level can brick boot"},
        {PL_CHIP_C3, 9, BOOT}, {PL_CHIP_C3, 2, "boot strap - sampled at reset, with GPIO 9 it picks the boot mode"},
        {PL_CHIP_C3, 8, "boot strap - sampled at reset, with GPIO 9 it picks the boot mode"},
        {PL_CHIP_P4, 34, SAMPLED}, {PL_CHIP_P4, 35, SAMPLED}, {PL_CHIP_P4, 36, SAMPLED},
        {PL_CHIP_S3, 0, BOOT}, {PL_CHIP_S3, 3, "JTAG strap - picks the JTAG signal source at reset"},
        {PL_CHIP_S3, 45, "VDD_SPI strap - sets flash voltage at reset"},
        {PL_CHIP_S3, 46, "boot strap - sampled at reset, input-only on some packages"},
    };
    chip = chip == PL_CHIP_S2_S3 ? PL_CHIP_S3 : chip;
    for (size_t row = 0; row < sizeof STRAPS / sizeof *STRAPS; row++) {
        if (STRAPS[row].chip == chip && STRAPS[row].gpio == gpio) {
            return STRAPS[row].text;
        }
    }
    return NULL;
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



/* @req HW-22
 * Recognises only an exact "WxH" pair matching one of the five sizes
 * RGB_SIZES lists (any separator, either order) - not a diagonal, and not a
 * close guess. A diagonal alone cannot reliably choose between this corpus's
 * two ~4.3" sizes anyway (800x480 and 480x272 are both sold at that
 * diagonal), and seeding the wrong one from a fuzzy match would be worse
 * than seeding nothing - so this only ever acts on a number that matches
 * exactly, the way a box or listing actually states one. */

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

bool pl_panel_init_sendable(const char *controller)
{
    return controller && ci_contains(controller, "ST7701");
}

bool panel_init_unavailable(const char *controller)
{
    return controller && ci_contains(controller, "GC9503");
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


/* ---- acting on a colour fault ------------------------------------------ */
/* @req HW-4 begin */


/* ---- where the picture lands ------------------------------------------- */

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
    for (int index = 0; index < 7; index++) {
        map->expander_pins[index] = -1;
    }
    map->expander_bus[0] = map->expander_bus[1] = -1;
    map->expander_low = -1;
    for (int index = 0; index < 4; index++) {
        map->dsi_link[index] = -1;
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

/* A setup line may join controllers with '+'; the first is kept, and the cut is flagged. */
static const char *lamp_controller(lamp_map_t *map, const char *value)
{
    size_t length = strcspn(value, "+");
    for (size_t index = 0; value[index]; index++) {
        if (!isalnum((unsigned char) value[index]) && !strchr("_-.+", value[index])) {
            return "a name is letters, digits, _ - . and +";
        }
    }
    if (length == 0) {
        return "a name too long or empty";
    }
    snprintf(map->controller, sizeof map->controller, "%.*s", (int) length, value);
    map->controller_cut = value[length] || length >= sizeof map->controller;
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

typedef enum { LAMP_NAME, LAMP_NUMBER, LAMP_PINS, LAMP_FLAG, LAMP_HOLDS } lamp_kind_t;

/* The keys stored as they come: where, how many, and the range. */
static const struct {
    const char *key;
    lamp_kind_t kind;
    size_t offset;
    int count, low, high;
} LAMP_KEYS[] = {
    {"id", LAMP_NAME, offsetof(lamp_map_t, id), sizeof ((lamp_map_t *) 0)->id, 0, 0},
    {"w", LAMP_NUMBER, offsetof(lamp_map_t, width), 1, 1, 2048},
    {"h", LAMP_NUMBER, offsetof(lamp_map_t, height), 1, 1, 2048},
    {"wmm", LAMP_NUMBER, offsetof(lamp_map_t, width_millimetres), 1, 0, 2000},
    {"dmm", LAMP_NUMBER, offsetof(lamp_map_t, diagonal_millimetres), 1, 0, 3000},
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
    {"tswap_xy", LAMP_FLAG, offsetof(lamp_map_t, touch_swap_xy), 1, 0, 1},
    {"tmirror_x", LAMP_FLAG, offsetof(lamp_map_t, touch_mirror_x), 1, 0, 1},
    {"tmirror_y", LAMP_FLAG, offsetof(lamp_map_t, touch_mirror_y), 1, 0, 1},
    {"borrow", LAMP_FLAG, offsetof(lamp_map_t, borrow), 1, 0, 1},
    {"gap", LAMP_PINS, offsetof(lamp_map_t, gap), 2, 0, 400},
    {"exp", LAMP_NAME, offsetof(lamp_map_t, expander), sizeof ((lamp_map_t *) 0)->expander, 0, 0},
    {"expa", LAMP_NUMBER, offsetof(lamp_map_t, expander_address), 1, 0, 127},
    {"expbus", LAMP_PINS, offsetof(lamp_map_t, expander_bus), 2, -1, 48},
    {"expio", LAMP_PINS, offsetof(lamp_map_t, expander_pins), 7, -1, 15},
    {"explow", LAMP_NUMBER, offsetof(lamp_map_t, expander_low), 1, 0, 127},
    {"expup", LAMP_NUMBER, offsetof(lamp_map_t, expander_pull_up), 1, 0, 127},
    {"rotm", LAMP_NUMBER, offsetof(lamp_map_t, mount), 1, -1, 270},
    {"dsi", LAMP_PINS, offsetof(lamp_map_t, dsi_link), 4, 0, 4000},
    {"exhold", LAMP_HOLDS, offsetof(lamp_map_t, expander_holds), sizeof ((lamp_map_t *) 0)->expander_holds, 0, 0},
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
    case LAMP_HOLDS:   /* 0xAA:P:L,...: board_io says whether it parses, when the lines start */
        if (strlen(value) >= (size_t) count || strspn(value, "0123456789abcdefABCDEFxX:,") != strlen(value)) {
            return "exhold is 0xAA:P:L pairs";
        }
        memcpy(field, value, strlen(value) + 1);
        return NULL;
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
    if (!strcmp(key, "ctrl")) {
        return lamp_controller(map, value);
    }
    for (int row = 0; row < (int) (sizeof LAMP_KEYS / sizeof LAMP_KEYS[0]); row++) {
        if (!strcmp(key, LAMP_KEYS[row].key)) {
            return lamp_stored(map, row, value);
        }
    }
    if (!strcmp(key, "bus")) {
        map->bus = !strcmp(value, "spi") ? PL_BUS_SPI : !strcmp(value, "i80") ? PL_BUS_I80
                 : !strcmp(value, "rgb") ? PL_BUS_RGB : !strcmp(value, "dsi") ? PL_BUS_DSI
                 : !strcmp(value, "qspi") ? PL_BUS_QSPI : PL_BUS_UNKNOWN;
        return map->bus == PL_BUS_UNKNOWN ? "bus is spi, i80, rgb, dsi or qspi" : NULL;
    }
    if (!strcmp(key, "shape") && !strcmp(value, "round")) {   /* any other shape, long or unknown, is kept out below, never refused */
        map->round = true;
        return NULL;
    }
    return !strcmp(key, "pwr") ? lamp_power(map, value) : !strcmp(key, "rgb") ? lamp_rgb(map, value)
         : lamp_ignore(map, key);
}

const char *lamp_map_missing(const lamp_map_t *map)
{
    if (!map->controller[0] || (map->controller_cut && map->bus != PL_BUS_RGB)) {
        return "ctrl";
    }
    if (map->bus == PL_BUS_DSI) {   /* its reset may sit behind an expander, so sig[0] may be none; the link and the timing may not be */
        return map->dsi_link[0] < 1 || map->dsi_link[1] < 1 ? "dsi" : map->rgb_set ? NULL : "rgb";
    }
    return map->bus == PL_BUS_UNKNOWN ? "bus" : map->signals[0] < 0 ? "sig" : NULL;
}

bool lamp_map_ready(const lamp_map_t *map)
{
    return !lamp_map_missing(map);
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
    for (int index = 0; index < 2; index++) {
        pins |= map->expander_bus[index] >= 0 ? 1ULL << map->expander_bus[index] : 0;
    }
    return pins;
}
/* @req end */

/* @req HW-8 begin */
static const char *const AT_NAMES[] = {"gentle", "slow", "firmware"};

const char *pl_at_name(pl_at_t at)
{
    return AT_NAMES[at];
}

bool pl_at_parse(const char *word, pl_at_t *at)
{
    for (int index = 0; index < 3; index++) {
        if (!strcmp(word, AT_NAMES[index])) {
            *at = (pl_at_t) index;
            return true;
        }
    }
    return false;
}

int pl_picture_clock_hz(pl_at_t at, int firmware_hz, int frame_clocks)
{
    int most = frame_clocks ? PL_GENTLE_RGB_CLOCK_HZ : PL_GENTLE_CLOCK_HZ, steady = frame_clocks * PL_STEADY_FRAMES;
    if (at == PL_AT_SLOW) {
        most = steady > most ? most : steady > most / 2 ? steady : most / 2;
    }
    return at == PL_AT_FIRMWARE || firmware_hz < most ? firmware_hz : most;
}

int pl_rgb_frame_clocks(const pl_rgb_timing_t *timing)
{
    return (timing->h_res + timing->hsync_pulse_width + timing->hsync_back_porch + timing->hsync_front_porch)
           * (timing->v_res + timing->vsync_pulse_width + timing->vsync_back_porch + timing->vsync_front_porch);
}

uint16_t pl_band_pixel(int lines, bool opposed, int column)
{
    if (lines == 1) {
        return 0x5555;
    }
    if (lines == 4) {
        return opposed ? 0xA5A5 : 0x0F0F;
    }
    if (lines == 8) {
        return opposed ? 0xAA55 : 0x00FF;
    }
    uint16_t even = opposed ? 0xAAAA : 0xFFFF;
    return column % 2 ? (uint16_t) ~even : even;
}

/* The map with every key a repair may change put to nothing: what is left is what is driven, and how. */
static void wiring_of(const lamp_map_t *map, lamp_map_t *wiring)
{
    memcpy(wiring, map, sizeof *wiring);   /* the padding too: two of these are compared byte by byte */
    wiring->invert = wiring->swap_xy = wiring->mirror_x = wiring->mirror_y = wiring->bgr = wiring->swap_bytes = false;
    wiring->touch_swap_xy = wiring->touch_mirror_x = wiring->touch_mirror_y = false;
    wiring->gap[0] = wiring->gap[1] = 0;
    wiring->width_millimetres = wiring->diagonal_millimetres = 0;
    memset(wiring->ignored, 0, sizeof wiring->ignored);
}

/* The confirmation's pictures and the answer that says each was seen as drawn. */
static const char *const CONFIRMING[][2] = {{"stripes", "ok"}, {"blue", "blue"}, {"red", "red"}, {"green", "green"}, {"white", "white"}};
#define CONFIRMED_ALL ((1u << sizeof CONFIRMING / sizeof CONFIRMING[0]) - 1)

static bool wiring_same(const pl_confirmed_t *confirmed, const lamp_map_t *map)
{
    lamp_map_t wiring;
    wiring_of(map, &wiring);
    return !memcmp(&wiring, &confirmed->wiring, sizeof wiring);
}

void pl_confirm_note(pl_confirmed_t *confirmed, const lamp_map_t *map, pl_at_t at, const char *pattern, const char *answer)
{
    if (at == PL_AT_FIRMWARE || !answer) {
        return;
    }
    if (!wiring_same(confirmed, map)) {
        wiring_of(map, &confirmed->wiring);
        confirmed->right = 0;
        confirmed->at = PL_AT_GENTLE;
    }
    for (size_t row = 0; row < sizeof CONFIRMING / sizeof CONFIRMING[0]; row++) {
        if (!strcmp(pattern, CONFIRMING[row][0])) {
            bool right = !strcmp(answer, CONFIRMING[row][1]);
            confirmed->right = right ? confirmed->right | 1u << row : confirmed->right & ~(1u << row);
            confirmed->at = right && at > confirmed->at ? at : confirmed->at;
        }
    }
}

bool pl_confirmed(const pl_confirmed_t *confirmed, const lamp_map_t *map)
{
    return confirmed->right == CONFIRMED_ALL && wiring_same(confirmed, map);
}
/* @req end */

/* @req HW-87 begin */
bool pin_read_only(pl_chip_t chip, int gpio)
{
    return chip == PL_CHIP_ESP32 && gpio >= 34 && gpio <= 39;
}

bool xpt2046_at_rest(const xpt2046_sample_t *sample)
{
    return xpt2046_level(sample->z1, sample->z2) < XPT2046_STRONG;
}

xpt2046_touch_t xpt2046_sample_press(xpt2046_rule_t *press, const xpt2046_sample_t *sample)
{
    return xpt2046_press(press, xpt2046_level(sample->z1, sample->z2), sample->x, sample->y);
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

static int whole_square_root(long value)
{
    int root = 0;
    while ((long) (root + 1) * (root + 1) <= value) {
        root++;
    }
    return root;
}

void xpt2046_press_add(xpt2046_press_t *press, const xpt2046_sample_t *sample)
{
    if (press->count < XPT2046_PRESS_SAMPLES) {
        press->x[press->count] = (uint16_t) sample->x;
        press->y[press->count++] = (uint16_t) sample->y;
    }
}

/* The middle one of `count` counts, by insertion into a copy. */
static int middle_count(const uint16_t *counts, int count)
{
    uint16_t sorted[XPT2046_PRESS_SAMPLES];
    for (int next = 0; next < count; next++) {
        int at = next;
        for (; at > 0 && sorted[at - 1] > counts[next]; at--) {
            sorted[at] = sorted[at - 1];
        }
        sorted[at] = counts[next];
    }
    return (sorted[(count - 1) / 2] + sorted[count / 2]) / 2;
}

bool xpt2046_press_point(const xpt2046_press_t *press, int *x, int *y)
{
    int edge = press->count > 3 * XPT2046_PRESS_EDGE ? XPT2046_PRESS_EDGE : 0, count = press->count - 2 * edge;
    if (count < 1) {
        return false;
    }
    *x = middle_count(press->x + edge, count);
    *y = middle_count(press->y + edge, count);
    return true;
}

static int rounded(double value)
{
    return (int) (value < 0 ? value - 0.5 : value + 0.5);
}

/* One raw axis against one native axis: the pair of taps nearer 0 and the pair nearer the far edge. */
typedef struct {
    int at_start, at_end;
    double spread, disagreement;
    double off[4];   /* each tap from the line, in native pixels */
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
    for (int tap = 0; tap < 4; tap++) {
        out->off[tap] = slope == 0 ? 0 : (raw[tap] - near_mean) / slope + near_native - native[tap];
    }
    return true;
}

/* How far the taps move along both axes, less how much each pair disagrees. */
static double fit_score(const axis_line_t line[2])
{
    return line[0].spread + line[1].spread - line[0].disagreement - line[1].disagreement;
}

static bool separates(const axis_line_t line[2])
{
    return line[0].disagreement < line[0].spread && line[1].disagreement < line[1].spread;
}

/* The taps' two lines under the likelier assignment of raw axes to native ones; false when either axis does not split into pairs. */
static bool taps_lines(const xpt2046_frame_t *frame, const xpt2046_tap_t taps[4], axis_line_t line[2], bool *swap)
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
    axis_line_t crossed[2];
    if (!axis_fit(native_x, raw_x, size[0], &line[0]) || !axis_fit(native_y, raw_y, size[1], &line[1])
        || !axis_fit(native_x, raw_y, size[0], &crossed[0]) || !axis_fit(native_y, raw_x, size[1], &crossed[1])) {
        return false;
    }
    *swap = separates(crossed) == separates(line) ? fit_score(crossed) > fit_score(line) : separates(crossed);
    if (*swap) {
        memcpy(line, crossed, sizeof crossed);
    }
    return true;
}

bool xpt2046_corner_fit(const xpt2046_frame_t *frame, const xpt2046_tap_t taps[4], xpt_cal_t *out)
{
    axis_line_t line[2];
    bool swap;
    if (!taps_lines(frame, taps, line, &swap) || !separates(line)) {
        return false;
    }
    *out = (xpt_cal_t) {line[0].at_start, line[0].at_end, line[1].at_start, line[1].at_end, swap};
    return xpt_cal_ok(out);
}

int xpt2046_worst_tap(const xpt2046_frame_t *frame, const xpt2046_tap_t taps[4], int limit, unsigned but, int *off)
{
    axis_line_t line[2];
    bool swap;
    int worst = -1;
    *off = 0;
    for (int tap = 0; taps_lines(frame, taps, line, &swap) && tap < 4; tap++) {
        double square = line[0].off[tap] * line[0].off[tap] + line[1].off[tap] * line[1].off[tap];
        int distance = square < 1e8 ? whole_square_root((long) square) : 10000;
        if (distance > *off && !(but >> tap & 1)) {
            *off = distance;
            worst = tap;
        }
    }
    return *off > limit ? worst : -1;
}

void xpt2046_apply(const xpt2046_frame_t *frame, const xpt_cal_t *fit, int raw_x, int raw_y, int *x, int *y)
{
    const int size[2] = {frame->swap_xy ? frame->height : frame->width, frame->swap_xy ? frame->width : frame->height};
    uint16_t native_x, native_y;
    xpt_apply(fit, size[0], size[1], (uint16_t) raw_x, (uint16_t) raw_y, &native_x, &native_y);
    int across = frame->mirror_x ? size[0] - native_x : native_x, down = frame->mirror_y ? size[1] - native_y : native_y;
    *x = frame->swap_xy ? down : across;
    *y = frame->swap_xy ? across : down;
}
/* @req end */

/* @req HW-107 begin */
int touch_mark_inset(int width, int height, bool round)
{
    return round ? ((width < height ? width : height) * 3 + 19) / 20 : 0;   /* 15 %: over (1 - 1/sqrt 2) / 2, where the square's outer corner meets the circle */
}

void touch_mark_centre(int corner, int width, int height, bool round, int *x, int *y)
{
    int in = TOUCH_SQUARE_HALF + touch_mark_inset(width, height, round);
    *x = corner & 1 ? width - in : in;
    *y = corner & 2 ? height - in : in;
}

int touch_pixels(int tenths_millimetre, int width, int height, int width_millimetres, int diagonal_millimetres)
{
    long tenths_per_millimetre = 59;   /* 150 dpi */
    if (width_millimetres > 0) {
        tenths_per_millimetre = 10L * width / width_millimetres;
    } else if (diagonal_millimetres > 0) {
        tenths_per_millimetre = 10L * whole_square_root((long) width * width + (long) height * height) / diagonal_millimetres;
    }
    return (int) ((tenths_millimetre * tenths_per_millimetre + 50) / 100);
}

int touch_reach(int width, int height, int width_millimetres, int diagonal_millimetres)
{
    return TOUCH_SQUARE_HALF + touch_pixels(10 * TOUCH_TOLERANCE_MILLIMETRES, width, height, width_millimetres, diagonal_millimetres);
}

bool touch_within(int dx, int dy, int reach)
{
    return (long) dx * dx + (long) dy * dy <= (long) reach * reach;
}
/* @req end */

/* @req WEB-106 begin */
/* 5x7 glyphs, a row a byte, bit 4 the left column: 0 over the black end, then the labels R, G and B. */
static const uint8_t RAMP_GLYPHS[4][7] = {
    {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E},
    {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11},
    {0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F},
    {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E},
};
static const uint8_t RAMP_TOP_LEVEL[3] = {31, 63, 31};
static const uint8_t RAMP_SHIFT[3] = {11, 5, 0};

/* 1 where glyph `glyph` is lit at (across, down) from its top left, 0 where unlit, -1 outside its box. */
static int ramp_glyph(int glyph, int across, int down, int scale)
{
    if (across < 0 || across >= 5 * scale || down < 0 || down >= 7 * scale) {
        return -1;
    }
    return RAMP_GLYPHS[glyph][down / scale] >> (4 - across / scale) & 1;
}

/* A box of 0.84 by 0.5 of the short side has its corners at 0.489 of it from the centre, inside the inscribed circle. */
uint16_t pl_ramps_pixel(int width, int height, int x, int y)
{
    int side = width < height ? width : height;
    int scale = side / 80 + (side < 80), row_height = 10 * scale, box_width = side * 84 / 100;
    int left = (width - box_width) / 2, top = (height - 4 * row_height) / 2, ramp_left = left + 7 * scale;
    int row = (y - top + row_height) / row_height - 1, down = y - top - row * row_height;
    if (row < 0 || row > 3 || x < left || x >= left + box_width) {
        return 0;
    }
    int glyph = ramp_glyph(row, x - (row ? left : ramp_left), down - (row_height - 7 * scale) / 2, scale);
    if (glyph >= 0 || row == 0 || x < ramp_left || down < scale || down >= row_height - scale) {
        return glyph > 0 ? 0xFFFF : 0;
    }
    int channel = row - 1, span = left + box_width - ramp_left;
    return (uint16_t) ((x - ramp_left) * RAMP_TOP_LEVEL[channel] / (span - 1) << RAMP_SHIFT[channel]);
}
/* @req end */
