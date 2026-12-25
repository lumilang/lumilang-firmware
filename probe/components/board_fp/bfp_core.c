/* @req HW-34 @req HW-37
 * The record's portable half: which pins a chip has and keeps, how one pin is classed, the
 * decay classes, and the serialiser. probe/FINGERPRINT.md §1 is the contract; a field added
 * here is record v4 (v3 for the panel, whose record has no decay). */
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

/* @req HW-275. Espressif's targets are "esp32" and "esp32" + a letter + digits, and the marketing name is that uppercased
 * behind a dash. An image boots only on the target it was built for, so this names the silicon with no table to go stale;
 * a target of another shape is named by nobody here, and the caller leaves its key out. */
/* @req HW-275. One place writes a chip into a line, so no reader of ours meets two spellings or a word in a chip's place.
 * Espressif's targets are "esp32" and "esp32" + a letter + digits, and the marketing name is that uppercased behind a dash;
 * an image boots only on the target it was built for, so this names the silicon with no table to go stale. A target of
 * another shape is named by nobody here and leaves no key, because an absence is honest where a placeholder is not. */
const char *bfp_chip_key_json(const char *target, char *out, size_t size)
{
    static const char HEAD[] = "\"chip\":\"ESP32";
    if (!out || size < BFP_CHIP_KEY_BYTES || !target || strncmp(target, "esp32", 5) != 0) {
        return "";
    }
    const char *suffix = target + 5;
    const size_t length = strlen(suffix);
    if (length > sizeof("C61") - 1 || (length > 0 && (suffix[0] < 'a' || suffix[0] > 'z'))) {
        return "";
    }
    for (size_t at = 1; at < length; at++) {
        if (suffix[at] < '0' || suffix[at] > '9') {
            return "";
        }
    }
    memcpy(out, HEAD, sizeof(HEAD) - 1);
    char *end = out + sizeof(HEAD) - 1;
    if (length > 0) {
        *end++ = '-';
        *end++ = (char) (suffix[0] - ('a' - 'A'));   /* the letter, uppercased; the digits need no change */
        memcpy(end, suffix + 1, length - 1);
        end += length - 1;
    }
    memcpy(end, "\",", sizeof("\","));
    return out;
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
     * 24/25 USB, 37/38 UART0 (34-36 are straps, driven like any pin). */
    if (gpio >= 14 && gpio <= 19) return true;
    if (gpio == 24 || gpio == 25 || gpio == 54) return true;
    if (gpio == 37 || gpio == 38) return true;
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

char bfp_observe(const bfp_hal_t *hal, int gpio, bfp_reading_t *out)   // namecheck: ok the component's existing prefix
{
    /* Both pulls, not one: a 10k bus pull-up and a divider overlap under one pull, and a
     * divider is tied to both rails so neither internal pull can win against it. */
    bool moved = false;
    int level_up = hal->read_pull(hal->ctx, gpio, true, &moved);
    int millivolts_up = hal->read_millivolts(hal->ctx, gpio, true, false);
    int level_down = hal->read_pull(hal->ctx, gpio, false, &moved);
    int millivolts_down = hal->read_millivolts(hal->ctx, gpio, false, true);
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

static void read_operating_points(const bfp_hal_t *hal, int gpio, const bfp_reading_t *reading, bfp_pin_t *pin)
{
    int first[3] = {reading->mv_up, reading->mv_dn, hal->read_millivolts(hal->ctx, gpio, true, true)};
    int again[3] = {hal->read_millivolts(hal->ctx, gpio, true, false), hal->read_millivolts(hal->ctx, gpio, false, true),
                    hal->read_millivolts(hal->ctx, gpio, true, true)};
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
            p->cls = bfp_observe(hal, g, &rd);
            p->up = (int8_t) (rd.digital_up < 0 ? -1 : rd.digital_up);
            p->dn = (int8_t) (rd.digital_dn < 0 ? -1 : rd.digital_dn);
            if (rd.mv_up >= 0 || rd.mv_dn >= 0) {
                read_operating_points(hal, g, &rd, p);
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

/* An unread millivolt prints as `-`. */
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
    put(o, "{\"t\":\"fp\",\"v\":%d,\"src\":", r->src && !strcmp(r->src, "probe") ? 4 : 3);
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

/* v4 (§1.3): only what was measured, each after its letter; a phase that did not cross is left out, never coded. */
static bool put_decay_pin(out_t *out, const bfp_record_t *record, int gpio, bool first)
{
    const bfp_decay_obs_t *observation = &record->decay_obs[gpio];
    int cap = record->decay_scan.cap_us;
    const struct {
        const char *name;
        int value;
        bool kept;
    } field[] = {
        {"u", (int) observation->rise_pu, observation->rise_pu >= 0},
        {"d", (int) observation->fall_pd, observation->fall_pd >= 0},
        {"r", (int) observation->rise_us, observation->rise_us >= 0 && observation->rise_us < cap},
        {"f", (int) observation->fall_us, observation->fall_us >= 0 && observation->fall_us < cap},
        {"a", observation->edges_after_rise, observation->edges_after_rise >= 0},
        {"b", observation->edges_after_fall, observation->edges_after_fall >= 0},
        {"s", observation->spread_percent, observation->spread_percent >= 0},
        {"i", observation->idle_level, observation->idle_level >= 0},
    };
    if (observation->declined || !(field[0].kept || field[1].kept || field[2].kept || field[3].kept)) {
        return false;
    }
    put(out, "%s%d=", first ? "" : " ", gpio);
    for (size_t index = 0; index < sizeof(field) / sizeof(field[0]); index++) {
        if (field[index].kept) {
            put(out, "%s%d", field[index].name, field[index].value);
        }
    }
    put(out, "%s", observation->unstable ? "!" : "");
    return true;
}

static void put_decay(out_t *out, const bfp_record_t *record)
{
    const bfp_decay_scan_t *scan = &record->decay_scan;
    if (scan->temp_dc != BFP_TEMP_NONE) {
        put(out, ",\"temp_dc\":%d", scan->temp_dc);
    } else {
        put(out, ",\"temp_dc\":null");
    }
    put(out, ",\"decay\":{\"sweep\":\"%s\",\"cap_us\":%d,\"pull_cap_us\":%d,\"watch_us\":%d,\"trials\":%d,"
           "\"order\":\"%s\"", scan->quick ? "quick" : "full", scan->cap_us, scan->pull_cap_us, scan->watch_us,
        scan->trials, scan->descending ? "down" : "up");
    if (scan->id > 0) {
        put(out, ",\"scan\":%d", scan->id);
    }
    put(out, ",\"method\":\"reg\",\"input\":");
    if (scan->input) {
        put_str(out, scan->input);
    } else {
        put(out, "null");
    }
    put(out, ",\"polls\":%d", BOARD_FINGERPRINT_POLLS);
    put_nullable(out, "poll_cyc", (int) scan->poll_cycles);
    put_nullable(out, "floor_cyc", (int) scan->floor_cycles);
    put(out, ",\"pins\":\"");
    bool first = true;
    for (int gpio = 0; gpio < BFP_GPIO_LIMIT; gpio++) {
        if (record->decay[gpio][0] && put_decay_pin(out, record, gpio, first)) {
            first = false;
        }
    }
    put(out, "\"}");
}

/* One direction's outcomes (§1.6): each distinct one once, [repeats, then each rank's pins], unflipped pins unlisted. */
static void put_race_direction(out_t *out, const board_fingerprint_race_t *race, int direction)
{
    const uint8_t (*rank)[BFP_GPIO_LIMIT] = race->rank[direction];
    size_t width = (size_t) race->count;
    const char *outcome_comma = "";
    for (int repeat = 0; repeat < BOARD_FINGERPRINT_RACE_REPEATS; repeat++) {
        int same = 0, top = 0;
        bool seen = false;
        for (int other = 0; other < BOARD_FINGERPRINT_RACE_REPEATS; other++) {
            bool equal = !memcmp(rank[other], rank[repeat], width);
            seen |= equal && other < repeat;
            same += equal;
        }
        if (seen) {
            continue;
        }
        for (size_t pin = 0; pin < width; pin++) {
            top = rank[repeat][pin] > top ? rank[repeat][pin] : top;
        }
        put(out, "%s[%d", outcome_comma, same);
        for (int place = 1; place <= top; place++) {
            const char *pin_comma = "";
            put(out, ",[");
            for (size_t pin = 0; pin < width; pin++) {
                if (rank[repeat][pin] == place) {
                    put(out, "%s%d", pin_comma, race->gpio[pin]);
                    pin_comma = ",";
                }
            }
            put(out, "]");
        }
        put(out, "]");
        outcome_comma = ",";
    }
}

static void put_race(out_t *out, const board_fingerprint_race_t *race)
{
    put(out, ",\"race\":{\"n\":%d,\"pins\":[", BOARD_FINGERPRINT_RACE_REPEATS);
    for (int pin = 0; pin < race->count; pin++) {
        put(out, "%s%d", pin ? "," : "", race->gpio[pin]);
    }
    put(out, "],\"rise\":[");
    put_race_direction(out, race, BOARD_FINGERPRINT_RISE);
    put(out, "],\"fall\":[");
    put_race_direction(out, race, BOARD_FINGERPRINT_FALL);
    put(out, "]}");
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

/* Steps 3 and 4: decay, the race and the I2C pairs, each when collected. */
static void put_measured(out_t *out, const bfp_record_t *record)
{
    if (record->have_decay) {
        put_decay(out, record);
    }
    if (record->race && record->race->count > 0) {
        put_race(out, record->race);
    }
    if (record->have_i2c) {
        put(out, ",\"i2c\":[");
        for (int index = 0; index < record->n_i2c; index++) {
            put_i2c_entry(out, &record->i2c[index], index == 0);
        }
        put(out, "]");
    }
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
    put_measured(&o, r);
    put(&o, "}");
    return o.over ? -1 : (int) o.len;
}
