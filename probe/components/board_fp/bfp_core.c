/* @req HW-34 @req HW-37
 * The record's portable half: which pins a chip has and keeps, how one pin is classed, the
 * decay classes, and the serialiser. probe/FINGERPRINT.md §1 is the contract; a field added
 * here is record v3. */
#include "board_fp.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *bfp_chip_name(bfp_chip_t chip)
{
    static const char *const NAME[] = {
        [BFP_ESP32] = "ESP32",       [BFP_ESP32S2] = "ESP32-S2", [BFP_ESP32S3] = "ESP32-S3",
        [BFP_ESP32C3] = "ESP32-C3",  [BFP_ESP32C5] = "ESP32-C5", [BFP_ESP32C6] = "ESP32-C6",
        [BFP_ESP32H2] = "ESP32-H2",  [BFP_ESP32P4] = "ESP32-P4",
    };
    return chip > BFP_CHIP_UNKNOWN && chip <= BFP_ESP32P4 ? NAME[chip] : NULL;
}

bool bfp_gpio_exists(bfp_chip_t chip, unsigned pkg, int gpio)
{
    (void) pkg;
    if (gpio < 0) {
        return false;
    }
    switch (chip) {
    case BFP_ESP32:
        return gpio <= 39 && gpio != 20 && gpio != 24 && !(gpio >= 28 && gpio <= 31);
    case BFP_ESP32S2:
        return gpio <= 21 || (gpio >= 26 && gpio <= 46);
    case BFP_ESP32S3:
        return gpio <= 21 || (gpio >= 26 && gpio <= 48);
    case BFP_ESP32C3:
        return gpio <= 21;
    case BFP_ESP32P4:
        return gpio <= 54;
    default:
        return false;   /* no build targets it: list nothing rather than guess a pin map */
    }
}

static bool esp32_reserved(unsigned pkg, int gpio)
{
    /* D2WD and PICO-D4 reach their in-package flash through 16 and 17. */
    if ((pkg == BFP_PKG_ESP32D2WDQ5 || pkg == BFP_PKG_ESP32PICOD4) && (gpio == 16 || gpio == 17)) {
        return true;
    }
    if (gpio >= 6 && gpio <= 11) return true;   /* SPI flash */
    if (gpio >= 34) return true;                /* input-only, no internal pulls */
    if (gpio == 20 || gpio == 24) return true;  /* not bonded out */
    if (gpio >= 28 && gpio <= 31) return true;  /* not bonded out */
    if (gpio == 1 || gpio == 3) return true;    /* console UART0 */
    return false;
}

static bool s3_reserved(int gpio)
{
    /* 26-32 SPI flash on every S3; 33-37 octal flash/PSRAM, which a bare chip with discrete
     * octal PSRAM does not record in eFuse, so no measurement proves them free. */
    if (gpio >= 22 && gpio <= 37) return true;   /* 22-25 are not bonded out */
    if (gpio > 48) return true;
    if (gpio == 43 || gpio == 44) return true;   /* console UART0 */
    /* Native USB D-/D+: the only console on a board with no UART bridge (PROBING.md 3.3). */
    return gpio == 19 || gpio == 20;
}

static bool c3_reserved(int gpio)
{
    if (gpio >= 11 && gpio <= 17) return true;   /* 11 is VDD_SPI; 12-17 SPI flash, in-package on the C3FN4 */
    if (gpio == 18 || gpio == 19) return true;   /* native USB, the console on most C3 boards */
    if (gpio == 20 || gpio == 21) return true;   /* console UART0 */
    return gpio > 21;
}

static bool p4_reserved(int gpio)
{
    /* @req HW-8. 14-19 and 54 are the SDIO link and reset of the C6 on every P4 board on file;
     * 24/25 USB, 34-38 straps (37/38 UART0). */
    if (gpio >= 14 && gpio <= 19) return true;
    if (gpio == 24 || gpio == 25 || gpio == 54) return true;
    if (gpio >= 34 && gpio <= 38) return true;
    return gpio > 54;
}

bool bfp_pin_reserved(bfp_chip_t chip, unsigned pkg, int gpio)
{
    if (gpio < 0) {
        return true;
    }
    switch (chip) {
    case BFP_ESP32:   return esp32_reserved(pkg, gpio);
    case BFP_ESP32S2:
    case BFP_ESP32S3: return s3_reserved(gpio);
    case BFP_ESP32C3: return c3_reserved(gpio);
    case BFP_ESP32P4: return p4_reserved(gpio);
    default:          return true;
    }
}

bool bfp_line_looks_typed(const char *line)
{
    for (const char *p = line; *p; p++) {
        if (!isprint((unsigned char) *p)) {
            return false;
        }
    }
    return true;
}

/* @req HW-12 */
bool bfp_mv_says_analog(int mv_dn, int mv_up)
{
    return (mv_dn >= 700 && mv_dn <= 2400) || (mv_up >= 400 && mv_up < BFP_DIVIDER_CEIL_MV);
}

/* @req HW-12 */
int board_fingerprint_rail_checked(int millivolts)
{
    return millivolts < 0 || millivolts > BOARD_FINGERPRINT_CEILING_MILLIVOLTS ? -1 : millivolts;
}

/* @req HW-12 */
bool board_fingerprint_pull_hazard(bfp_chip_t chip, int gpio, bool pull_down)
{
    /* Each strap's level for a normal flash boot; -1 floats at reset, so either pull changes it. */
    static const struct {
        bfp_chip_t chip;
        int8_t     gpio, boot_level;
    } straps[] = {
        {BFP_ESP32, 0, 1}, {BFP_ESP32, 2, 0}, {BFP_ESP32, 5, 1}, {BFP_ESP32, 12, 0}, {BFP_ESP32, 15, 1},
        {BFP_ESP32S2, 0, 1}, {BFP_ESP32S2, 45, 0}, {BFP_ESP32S2, 46, 0},
        {BFP_ESP32S3, 0, 1}, {BFP_ESP32S3, 3, -1}, {BFP_ESP32S3, 45, 0}, {BFP_ESP32S3, 46, 0},
        {BFP_ESP32C3, 2, 1}, {BFP_ESP32C3, 8, 1}, {BFP_ESP32C3, 9, 1},
        {BFP_ESP32P4, 34, -1}, {BFP_ESP32P4, 35, 1}, {BFP_ESP32P4, 36, -1}, {BFP_ESP32P4, 37, -1}, {BFP_ESP32P4, 38, -1},
    };
    bool chip_known = false;
    for (size_t row = 0; row < sizeof straps / sizeof straps[0]; row++) {
        chip_known = chip_known || straps[row].chip == chip;
        if (straps[row].chip == chip && straps[row].gpio == gpio) {
            return straps[row].boot_level < 0 || straps[row].boot_level == (pull_down ? 1 : 0);
        }
    }
    return !chip_known;
}

/* @req HW-12. The S3 latches straps only at Chip Reset, which resets every pull first (TRM v1.8 7.1.3, 8.1). */
bool board_fingerprint_bus_pull_up_hazard(bfp_chip_t chip, int gpio)
{
    return gpio >= 0 && chip != BFP_ESP32S3 && board_fingerprint_pull_hazard(chip, gpio, false);
}

/* @req HW-12 */
board_fingerprint_ohms_t board_fingerprint_external_pull_ohms(int millivolts, int top_millivolts, bool pulled_up)
{
    board_fingerprint_ohms_t none = {-1, -1, -1};
    if (millivolts < BOARD_FINGERPRINT_RAIL_MARGIN_MILLIVOLTS || millivolts > top_millivolts - BOARD_FINGERPRINT_RAIL_MARGIN_MILLIVOLTS) {
        return none;
    }
    /* Under the pull-up the external resistor is the divider's lower leg; under the pull-down, its upper one. */
    int64_t lower = pulled_up ? millivolts : top_millivolts - millivolts;
    int64_t upper = pulled_up ? top_millivolts - millivolts : millivolts;
    return (board_fingerprint_ohms_t) {
        .ohms = (int) ((BOARD_FINGERPRINT_PULL_OHMS * lower + upper / 2) / upper),
        .low = (int) ((BOARD_FINGERPRINT_PULL_OHMS_LOW * lower + upper / 2) / upper),
        .high = (int) ((BOARD_FINGERPRINT_PULL_OHMS_HIGH * lower + upper / 2) / upper),
    };
}

char bfp_observe(const bfp_hal_t *hal, bfp_chip_t chip, int gpio, bfp_reading_t *out)   // namecheck: ok the component's existing prefix
{
    /* Both pulls, not one: a 10k bus pull-up and a divider overlap under one pull, and a
     * divider is tied to both rails so neither internal pull can win against it. */
    bool moved = false;
    bool up_safe = !board_fingerprint_pull_hazard(chip, gpio, false);
    bool down_safe = !board_fingerprint_pull_hazard(chip, gpio, true);
    int level_up = up_safe ? hal->read_pull(hal->ctx, gpio, true, &moved) : -1;
    int millivolts_up = up_safe ? hal->read_millivolts(hal->ctx, gpio, true, false) : -1;
    int level_down = down_safe ? hal->read_pull(hal->ctx, gpio, false, &moved) : -1;
    int millivolts_down = down_safe ? hal->read_millivolts(hal->ctx, gpio, false, true) : -1;
    hal->release(hal->ctx, gpio);
    if (out) {
        *out = (bfp_reading_t) {.digital_up = level_up, .digital_dn = level_down, .mv_up = millivolts_up,
                                .mv_dn = millivolts_down, .moved = moved};
    }
    if (level_up < 0 || level_down < 0) {
        return 'N';
    }
    if (moved) {
        return 'X';   /* something drives it: outranks every other class */
    }
    if (level_up == 0 && level_down == 0) {
        return 'L';
    }
    if (bfp_mv_says_analog(millivolts_down, millivolts_up)) {
        return 'A';
    }
    if (level_up == 1 && level_down == 0) {
        return 'F';
    }
    return level_up == 1 ? 'H' : 'U';
}

void bfp_record_init(bfp_record_t *r, const char *src, bfp_chip_t chip, unsigned pkg)
{
    memset(r, 0, sizeof(*r));
    r->src = src;
    r->chip = chip;
    r->pkg = pkg;
    r->blk = r->strap = r->rst = BFP_NULL;
    r->decay_scan.temp_dc = BFP_TEMP_NONE;
    r->decay_scan.poll_cycles = r->decay_scan.floor_cycles = -1;
    r->adc.reference_gpio = r->adc.pull_held = -1;
    r->flash_mfr = r->flash_dev = r->psram_vid = BFP_NULL;
    r->psram_src = "none";
}

static int16_t millivolts16(int millivolts)
{
    return (int16_t) (millivolts < 0 ? -1 : millivolts > INT16_MAX ? INT16_MAX : millivolts);
}

/* Hazard: both pulls on a strap put it mid-rail if a reset lands, so either direction's hazard skips them. */
static void read_operating_points(const bfp_record_t *record, const bfp_hal_t *hal, int gpio, const bfp_reading_t *reading,
                                  bfp_pin_t *pin)
{
    bool up_safe = !board_fingerprint_pull_hazard(record->chip, gpio, false);
    bool down_safe = !board_fingerprint_pull_hazard(record->chip, gpio, true);
    bool both_safe = up_safe && down_safe;
    int first[3] = {reading->mv_up, reading->mv_dn, both_safe ? hal->read_millivolts(hal->ctx, gpio, true, true) : -1};
    int again[3] = {up_safe ? hal->read_millivolts(hal->ctx, gpio, true, false) : -1,
                    down_safe ? hal->read_millivolts(hal->ctx, gpio, false, true) : -1,
                    both_safe ? hal->read_millivolts(hal->ctx, gpio, true, true) : -1};
    hal->release(hal->ctx, gpio);
    int spread = -1;
    for (int point = 0; point < 3; point++) {
        int gap = first[point] > again[point] ? first[point] - again[point] : again[point] - first[point];
        spread = first[point] >= 0 && again[point] >= 0 && gap > spread ? gap : spread;
    }
    pin->millivolts_up = millivolts16(first[0]);
    pin->millivolts_down = millivolts16(first[1]);
    pin->millivolts_both = millivolts16(first[2]);
    pin->millivolts_spread = millivolts16(spread);
}

static void adc_reference(bfp_record_t *record, const bfp_hal_t *hal)
{
    board_fingerprint_adc_t *adc = &record->adc;
    *adc = (board_fingerprint_adc_t) {.reference_gpio = -1, .pull_held = -1, .reference_up = -1, .reference_down = -1,
                                      .reference_both = -1};
    for (int unit = 0; unit < 2; unit++) {
        adc->scheme[unit] = hal->adc_scheme ? hal->adc_scheme(hal->ctx, unit) : NULL;
    }
    for (int gpio = 0; gpio < BFP_GPIO_LIMIT; gpio++) {
        const bfp_pin_t *pin = &record->pins[gpio];
        if (pin->cls == 'F' && pin->millivolts_up >= 0 && pin->millivolts_down >= 0) {
            adc->reference_gpio = (int8_t) gpio;
            adc->reference_up = pin->millivolts_up;
            adc->reference_down = pin->millivolts_down;
            adc->reference_both = pin->millivolts_both;
            adc->pull_held = pin->millivolts_up >= BOARD_FINGERPRINT_HIGH_MILLIVOLTS
                             && pin->millivolts_down <= BOARD_FINGERPRINT_LOW_MILLIVOLTS;
            return;
        }
    }
}

void bfp_collect_pins(bfp_record_t *r, const bfp_hal_t *hal, uint64_t owned, bool busy)
{
    r->have_pins = true;
    for (int g = 0; g < BFP_GPIO_LIMIT; g++) {
        bfp_pin_t *p = &r->pins[g];
        *p = (bfp_pin_t) {.cls = 0, .up = -1, .dn = -1, .millivolts_up = -1, .millivolts_down = -1,
                          .millivolts_both = -1, .millivolts_spread = -1};
        if (!bfp_gpio_exists(r->chip, r->pkg, g)) {
            continue;
        }
        if (hal->reserved ? hal->reserved(hal->ctx, g) : bfp_pin_reserved(r->chip, r->pkg, g)) {
            p->cls = 'R';
        } else if (g < 64 && (owned >> g & 1u)) {
            p->cls = 'O';
        } else if (busy) {
            p->cls = 'B';
        } else {
            bfp_reading_t rd;
            p->cls = bfp_observe(hal, r->chip, g, &rd);
            p->up = (int8_t) (rd.digital_up < 0 ? -1 : rd.digital_up);
            p->dn = (int8_t) (rd.digital_dn < 0 ? -1 : rd.digital_dn);
            if (rd.mv_up >= 0 || rd.mv_dn >= 0) {
                read_operating_points(r, hal, g, &rd, p);
            }
        }
    }
    adc_reference(r, hal);
}

static uint64_t s_claimed;

void bfp_claim(int gpio)
{
    if (gpio >= 0 && gpio < 64) {
        s_claimed |= 1ULL << gpio;
    }
}

uint64_t bfp_claimed(void)
{
    return s_claimed;
}

static int cmp_i32(const void *a, const void *b)
{
    int32_t x = *(const int32_t *) a, y = *(const int32_t *) b;
    return (x > y) - (x < y);
}

static char crossing(int32_t us, bool quick)
{
    if (quick) {
        return us >= 0 && us < BFP_DECAY_CAP_US ? 'u' : 'n';
    }
    return us < 0 ? 'n' : us < 1000 ? 'u' : 'm';
}

/* The pulled-rise median over the pins that rose and were not declined. */
static int32_t rise_median(const bfp_decay_obs_t *observations, int count)
{
    int32_t v[BFP_GPIO_LIMIT];
    int k = 0;
    for (int index = 0; index < count && k < BFP_GPIO_LIMIT; index++) {
        if (!observations[index].declined && observations[index].rise_pu >= 0) {
            v[k++] = observations[index].rise_pu;
        }
    }
    if (!k) {
        return 0;
    }
    qsort(v, (size_t) k, sizeof(v[0]), cmp_i32);
    return k % 2 ? v[k / 2] : (int32_t) (((int64_t) v[k / 2 - 1] + v[k / 2]) / 2);
}

static char pull_class(const bfp_decay_obs_t *o, int64_t median)
{
    if (o->declined) {
        return 'd';
    }
    if (o->rise_pu < 0) {
        return 'h';
    }
    if ((int64_t) o->rise_pu * 100 < median * 105) {
        return 'b';
    }
    return (int64_t) o->rise_pu < median * 3 ? 's' : 'v';
}

bool bfp_decay_classes(bfp_record_t *r, const bfp_decay_obs_t *obs, int n, const bfp_decay_scan_t *scan)
{
    int measured = 0;
    for (int i = 0; i < n; i++) {
        measured += !obs[i].declined && obs[i].gpio >= 0 && obs[i].gpio < BFP_GPIO_LIMIT;
    }
    if (measured < BFP_DECAY_MIN_PINS || !r->decay_obs) {
        return false;
    }
    int32_t median = rise_median(obs, n), floor_cycles = -1;
    memset(r->decay, 0, sizeof(r->decay));
    for (int i = 0; i < n; i++) {
        const bfp_decay_obs_t *o = &obs[i];
        if (o->gpio < 0 || o->gpio >= BFP_GPIO_LIMIT) {
            continue;
        }
        if (!o->declined && o->rise_pu >= 0 && (floor_cycles < 0 || o->rise_pu < floor_cycles)) {
            floor_cycles = o->rise_pu;
        }
        char *c = r->decay[o->gpio];
        c[0] = pull_class(o, median);
        c[1] = o->declined ? 'n' : crossing(o->fall_us, scan->quick);
        c[2] = o->declined ? 'n' : crossing(o->rise_us, scan->quick);
        c[3] = '\0';
        r->decay_obs[o->gpio] = *o;
    }
    r->decay_scan = *scan;
    r->decay_scan.floor_cycles = floor_cycles;
    r->have_decay = true;
    return true;
}

bool bfp_add_i2c(bfp_record_t *r, int sda, int scl, const uint8_t *addr, const char (*id)[8],
                 int n, bool from_driver)
{
    if (r->n_i2c >= BFP_I2C_MAX) {
        return false;
    }
    bfp_i2c_t *e = &r->i2c[r->n_i2c++];
    memset(e, 0, sizeof(*e));
    e->sda = (int8_t) sda;
    e->scl = (int8_t) scl;
    e->from_driver = from_driver;
    r->have_i2c = true;
    /* Ascending, as §1.4 says, whatever order the scan asked in. */
    for (int i = 0; i < n && e->n < BFP_I2C_ADDRS; i++) {
        int at = e->n;
        while (at > 0 && e->addr[at - 1] > addr[i]) {
            e->addr[at] = e->addr[at - 1];
            memcpy(e->id[at], e->id[at - 1], sizeof(e->id[0]));
            at--;
        }
        e->addr[at] = addr[i];
        snprintf(e->id[at], sizeof(e->id[0]), "%s", id ? id[i] : "");
        e->n++;
    }
    return true;
}

/* ---- serialising -------------------------------------------------------- */

typedef struct {
    char  *p;
    size_t len, cap;
    bool   over;
} out_t;

static void put(out_t *o, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

static void put(out_t *o, const char *fmt, ...)
{
    if (o->over) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    int k = vsnprintf(o->p + o->len, o->cap - o->len, fmt, ap);
    va_end(ap);
    if (k < 0 || (size_t) k >= o->cap - o->len) {
        o->over = true;
        return;
    }
    o->len += (size_t) k;
}

static void put_int(out_t *o, const char *key, int v)
{
    if (v == BFP_NULL) {
        put(o, ",\"%s\":null", key);
    } else {
        put(o, ",\"%s\":%d", key, v);
    }
}

/* MB as a JSON number: 16, 8, 0.5. */
static void put_mb(out_t *o, const char *key, uint32_t bytes)
{
    uint32_t mb = bytes >> 20, rest = bytes & 0xFFFFF;
    if (!rest) {
        put(o, "\"%s\":%u", key, (unsigned) mb);
    } else {
        unsigned milli = (unsigned) (((uint64_t) rest * 1000 + 0x80000) >> 20);
        while (milli && milli % 10 == 0) {
            milli /= 10;
        }
        put(o, "\"%s\":%u.%u", key, (unsigned) mb, milli);
    }
}

/* A string field from firmware data: printable ASCII without quote or backslash, else '?'. */
static void put_str(out_t *o, const char *s)
{
    put(o, "\"");
    for (; s && *s; s++) {
        char c = (*s < 0x20 || *s > 0x7e || *s == '"' || *s == '\\') ? '?' : *s;
        put(o, "%c", c);
    }
    put(o, "\"");
}

/* A cell or count that is a code or unread prints as `-` when the grammar allows it, else as the number. */
static void put_optional(out_t *o, int v)
{
    if (v < 0) {
        put(o, "-");
    } else {
        put(o, "%d", v);
    }
}

static void put_pins(out_t *o, const bfp_record_t *r)
{
    bool first = true;
    for (int g = 0; g < BFP_GPIO_LIMIT; g++) {
        const bfp_pin_t *p = &r->pins[g];
        if (!p->cls) {
            continue;
        }
        put(o, "%s%d=%c%c%c", first ? "" : " ", g, p->cls,
            p->up < 0 ? '-' : '0' + p->up, p->dn < 0 ? '-' : '0' + p->dn);
        if (p->millivolts_up >= 0 || p->millivolts_down >= 0) {
            put(o, ":");
            put_optional(o, p->millivolts_up);
            put(o, ",");
            put_optional(o, p->millivolts_down);
            put(o, ",");
            put_optional(o, p->millivolts_both);
            if (p->millivolts_spread >= 0) {
                put(o, "~%d", p->millivolts_spread);
            }
        }
        first = false;
    }
}

static void put_nullable(out_t *out, const char *key, int value)
{
    put_int(out, key, value < 0 ? BFP_NULL : value);
}

static void put_adc(out_t *out, const board_fingerprint_adc_t *adc)
{
    put(out, ",\"adc\":{\"path\":%d,\"scheme\":[", BOARD_FINGERPRINT_ADC_PATH);
    for (int unit = 0; unit < 2; unit++) {
        put(out, "%s", unit ? "," : "");
        if (adc->scheme[unit]) {
            put_str(out, adc->scheme[unit]);
        } else {
            put(out, "null");
        }
    }
    put(out, "],\"atten\":%d,\"settle_us\":%d,\"n\":%d,\"pull_held\":%s", BOARD_FINGERPRINT_ADC_ATTENUATION_DECIBELS,
        BOARD_FINGERPRINT_ADC_SETTLE_US, BOARD_FINGERPRINT_ADC_SAMPLES,
        adc->pull_held < 0 ? "null" : adc->pull_held ? "true" : "false");
    if (adc->reference_gpio < 0) {
        put(out, ",\"ref\":null}");
        return;
    }
    put(out, ",\"ref\":{\"pin\":%d,\"up\":%d,\"dn\":%d", adc->reference_gpio, adc->reference_up, adc->reference_down);
    put_nullable(out, "both", adc->reference_both);
    put(out, "}}");
}

int bfp_format_pins(const bfp_record_t *r, char *out, size_t n)
{
    out_t o = {.p = out, .cap = n};
    if (n) {
        out[0] = '\0';
    }
    put_pins(&o, r);
    return o.over ? -1 : (int) o.len;
}

static void put_silicon(out_t *o, const bfp_record_t *r)
{
    put(o, "{\"t\":\"fp\",\"v\":3,\"src\":");
    put_str(o, r->src);
    put(o, ",\"fw\":");
    put_str(o, r->fw);
    put(o, ",\"chip\":\"%s\",\"rev\":%d,\"cores\":%d", bfp_chip_name(r->chip), r->rev, r->cores);
    if (r->cpu_mhz > 0) {
        put(o, ",\"cpu_mhz\":%d", r->cpu_mhz);
    }
    put(o, ",\"pkg\":%u", r->pkg);
    put_int(o, "blk", r->blk);
    put_int(o, "strap", r->strap);
    put_int(o, "rst", r->rst);
    put(o, ",\"flash\":{");
    put_mb(o, "mb", r->flash_bytes);
    if (r->flash_mfr == BFP_NULL) {
        put(o, ",\"mfr\":null,\"dev\":null}");
    } else {
        put(o, ",\"mfr\":\"%02x\",\"dev\":\"%04x\"}", r->flash_mfr & 0xFF, r->flash_dev & 0xFFFF);
    }
}

static void put_psram_con(out_t *o, const bfp_record_t *r)
{
    put(o, ",\"psram\":{");
    if (r->psram_mode && strcmp(r->psram_mode, "none")) {
        put_mb(o, "mb", r->psram_bytes);
    } else {
        put(o, "\"mb\":null");
    }
    if (r->psram_mode) {
        put(o, ",\"mode\":\"%s\"", r->psram_mode);
    } else {
        put(o, ",\"mode\":null");
    }
    if (r->psram_vid == BFP_NULL) {
        put(o, ",\"vid\":null");
    } else {
        put(o, ",\"vid\":\"%02x\"", r->psram_vid & 0xFF);
    }
    put(o, ",\"src\":\"%s\"}", r->psram_src ? r->psram_src : "none");
    put(o, ",\"con\":{\"u0\":%s,\"usj\":%s}", r->con_u0 ? "true" : "false", r->con_usj ? "true" : "false");
}

static void put_decay_pin(out_t *o, const bfp_record_t *r, int gpio)
{
    const bfp_decay_obs_t *p = &r->decay_obs[gpio];
    if (p->declined) {
        put(o, "%d=dnn", gpio);
        return;
    }
    put(o, "%d=%s%c:%d,%d,%d,%d,", gpio, r->decay[gpio], p->idle_level < 0 ? '-' : '0' + p->idle_level,
        (int) p->rise_pu, (int) p->fall_pd, (int) p->rise_us, (int) p->fall_us);
    put_optional(o, p->edges_after_rise);
    put(o, ",");
    put_optional(o, p->edges_after_fall);
    put(o, ",");
    put_optional(o, p->spread_percent);
    put(o, "%s", p->unstable ? "!" : "");
}

static void put_decay(out_t *o, const bfp_record_t *r)
{
    const bfp_decay_scan_t *s = &r->decay_scan;
    if (s->temp_dc != BFP_TEMP_NONE) {
        put(o, ",\"temp_dc\":%d", s->temp_dc);
    } else {
        put(o, ",\"temp_dc\":null");
    }
    put(o, ",\"decay\":{\"sweep\":\"%s\",\"cap_us\":%d,\"pull_cap_us\":%d,\"watch_us\":%d,\"trials\":%d,"
           "\"order\":\"%s\"", s->quick ? "quick" : "full", s->cap_us, s->pull_cap_us, s->watch_us, s->trials,
        s->descending ? "down" : "up");
    if (s->id > 0) {
        put(o, ",\"scan\":%d", s->id);
    }
    put(o, ",\"method\":\"reg\",\"input\":");
    if (s->input) {
        put_str(o, s->input);
    } else {
        put(o, "null");
    }
    put(o, ",\"polls\":%d", BOARD_FINGERPRINT_POLLS);
    put_nullable(o, "poll_cyc", (int) s->poll_cycles);
    put_nullable(o, "floor_cyc", (int) s->floor_cycles);
    put(o, ",\"pins\":\"");
    bool first = true;
    for (int g = 0; g < BFP_GPIO_LIMIT; g++) {
        if (r->decay[g][0]) {
            put(o, "%s", first ? "" : " ");
            put_decay_pin(o, r, g);
            first = false;
        }
    }
    put(o, "\"}");
}

static void put_i2c_entry(out_t *o, const bfp_i2c_t *e, bool first_entry)
{
    put(o, "%s{\"sda\":%d,\"scl\":%d,\"a\":[", first_entry ? "" : ",", e->sda, e->scl);
    for (int k = 0; k < e->n; k++) {
        put(o, "%s\"%02x\"", k ? "," : "", e->addr[k]);
    }
    put(o, "],\"id\":{");
    bool first = true;
    for (int k = 0; k < e->n; k++) {
        if (e->id[k][0]) {
            put(o, "%s\"%02x\":", first ? "" : ",", e->addr[k]);
            put_str(o, e->id[k]);
            first = false;
        }
    }
    put(o, "}%s}", e->from_driver ? ",\"src\":\"driver\"" : "");
}

int bfp_format(const bfp_record_t *r, char *out, size_t n)
{
    if (!bfp_chip_name(r->chip) || !n || !r->flash_bytes || !r->fw[0] || r->cores < 1) {
        return -1;   /* chip, fw, cores and flash.mb are required (§1.1): no record without them */
    }
    if (r->have_decay && r->cpu_mhz <= 0) {
        return -1;   /* the cycles in decay mean nothing without the clock */
    }
    out_t o = {.p = out, .cap = n > BFP_RECORD_MAX + 1 ? BFP_RECORD_MAX + 1 : n};
    put_silicon(&o, r);
    put_psram_con(&o, r);
    if (r->have_pins) {
        put(&o, ",\"pins\":\"");
        put_pins(&o, r);
        put(&o, "\"");
        put_adc(&o, &r->adc);
    }
    if (r->have_decay) {
        put_decay(&o, r);
    }
    if (r->have_i2c) {
        put(&o, ",\"i2c\":[");
        for (int i = 0; i < r->n_i2c; i++) {
            put_i2c_entry(&o, &r->i2c[i], i == 0);
        }
        put(&o, "]");
    }
    put(&o, "}");
    return o.over ? -1 : (int) o.len;
}
