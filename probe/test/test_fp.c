/* @req HW-34
 * board_fp's portable half: the class table probe_pin_observe_ex() answers with, the collector's
 * R/O/B gating and operating points, the decay classes, the I2C entry and the serialiser's budget.
 * Prints each sample record as `RECORD <json>` for probe/test/test_fingerprint.py to validate
 * against §1; `test_fp pull` answers the external-pull vectors on stdin (@req HW-12).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board_fp.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("  FAIL  "); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

/* ---- a scripted pin -------------------------------------------------- */

typedef struct {
    int up, dn, mv_up, mv_dn;
    bool moved;
    uint64_t touched;
    int millivolts_both, repeat_offset;   /* every second reading of a point adds repeat_offset */
    int reads[3];                 /* per point: pull-up, pull-down, both */
    uint64_t both_on;             /* pins read with both pulls on */
    uint64_t pulled_up, pulled_down;   /* pins any call put under that pull */
} script_t;

static int s_read_pull(void *ctx, int g, bool up, bool *moved)
{
    script_t *s = ctx;
    s->touched |= 1ULL << g;
    *(up ? &s->pulled_up : &s->pulled_down) |= 1ULL << g;
    if (s->moved && moved) {
        *moved = true;
    }
    return up ? s->up : s->dn;
}

static int s_read_millivolts(void *context, int gpio, bool up, bool down)
{
    script_t *script = context;
    script->touched |= 1ULL << gpio;
    int point = up && down ? 2 : up ? 0 : 1;
    script->both_on |= (uint64_t) (point == 2) << gpio;
    script->pulled_up |= (uint64_t) up << gpio;
    script->pulled_down |= (uint64_t) down << gpio;
    int millivolts = point == 2 ? script->millivolts_both : up ? script->mv_up : script->mv_dn;
    return millivolts >= 0 && script->reads[point]++ % 2 ? millivolts + script->repeat_offset : millivolts;
}

static const char *s_scheme(void *context, int unit)
{
    (void) context;
    return unit == 0 ? "curve_fitting" : NULL;
}

static void s_release(void *ctx, int g)
{
    ((script_t *) ctx)->touched |= 1ULL << g;
}

static char classify(int up, int dn, int mv_up, int mv_dn, bool moved)
{
    script_t script = {up, dn, mv_up, mv_dn, moved, 0, -1, 0, {0}, 0, 0, 0};
    bfp_hal_t hal = {.ctx = &script, .read_pull = s_read_pull, .read_millivolts = s_read_millivolts, .release = s_release};
    return bfp_observe(&hal, BFP_ESP32S3, 5, NULL);
}

static void test_classes(void)
{
    /* probe_pin_observe_ex()'s table, word for letter. */
    CHECK(classify(1, 0, -1, -1, false) == 'F', "follows both pulls: free");
    CHECK(classify(1, 1, -1, -1, false) == 'H', "high under both: held_high");
    CHECK(classify(0, 0, -1, -1, false) == 'L', "low under both: held_low");
    CHECK(classify(0, 1, -1, -1, false) == 'U', "inverted: unstable");
    CHECK(classify(1, 0, -1, -1, true) == 'X', "moved under a pull: active");
    CHECK(classify(0, 0, -1, 1500, true) == 'X', "active outranks every other class");
    CHECK(classify(1, 1, 2683, 1500, false) == 'A', "a divider: analog");
    CHECK(classify(1, 0, 3100, 0, false) == 'F', "rail to rail is not analog");
    CHECK(classify(-1, 0, -1, -1, false) == 'N', "an unusable read: no reading");
    CHECK(bfp_mv_says_analog(700, -1) && bfp_mv_says_analog(-1, 400) && !bfp_mv_says_analog(-1, -1),
          "the analog windows, and -1 never one");
}

static void test_reserved(void)
{
    CHECK(bfp_pin_reserved(BFP_ESP32S3, 0, 19) && bfp_pin_reserved(BFP_ESP32S3, 0, 43)
          && bfp_pin_reserved(BFP_ESP32S3, 0, 33) && !bfp_pin_reserved(BFP_ESP32S3, 0, 45),
          "S3: native USB, UART0 and octal pins reserved, 45 not");
    CHECK(bfp_pin_reserved(BFP_ESP32, BFP_PKG_ESP32PICOD4, 16) && !bfp_pin_reserved(BFP_ESP32, 0, 16)
          && bfp_pin_reserved(BFP_ESP32, 0, 6) && bfp_pin_reserved(BFP_ESP32, 0, 36),
          "ESP32: flash, input-only, and 16 only on PICO-D4");
    CHECK(bfp_pin_reserved(BFP_ESP32C3, 0, 12) && bfp_pin_reserved(BFP_ESP32C3, 0, 18)
          && bfp_pin_reserved(BFP_ESP32C3, 0, 21) && !bfp_pin_reserved(BFP_ESP32C3, 0, 4),
          "C3: flash, USB and UART0 reserved, 4 not");
    CHECK(!bfp_gpio_exists(BFP_ESP32S3, 0, 22) && bfp_gpio_exists(BFP_ESP32S3, 0, 48)
          && !bfp_gpio_exists(BFP_ESP32, 0, 24) && !bfp_gpio_exists(BFP_ESP32C3, 0, 22),
          "the universes");
    CHECK(bfp_line_looks_typed("") && bfp_line_looks_typed("fingerprint pins")
          && !bfp_line_looks_typed("\x01\xff"), "a typed line");
}

static bool no_hal_reserved(void *ctx, int g)
{
    (void) ctx;
    return g == 19;   /* the probe's own rule, here relaxing nothing else */
}

static void test_collect(void)
{
    script_t script = {1, 0, -1, -1, false, 0, -1, 0, {0}, 0, 0, 0};
    bfp_hal_t hal = {.ctx = &script, .read_pull = s_read_pull, .read_millivolts = s_read_millivolts, .release = s_release};
    bfp_record_t *r = malloc(sizeof(*r));
    bfp_record_init(r, "panel", BFP_ESP32S3, 0);
    uint64_t owned = 1ULL << 4 | 1ULL << 45 | 1ULL << 26;   /* 26 is reserved: R wins */
    bfp_collect_pins(r, &hal, owned, false);
    CHECK(r->pins[4].cls == 'O' && r->pins[45].cls == 'O' && r->pins[26].cls == 'R', "O and R");
    CHECK(!(script.touched & (owned | 1ULL << 26 | 1ULL << 19 | 1ULL << 43)), "an owned or reserved pin is never touched");
    CHECK(r->pins[5].cls == 'F' && r->pins[22].cls == 0, "measured, and not on the chip");
    script.touched = 0;
    bfp_collect_pins(r, &hal, 0, true);
    CHECK(!script.touched && r->pins[5].cls == 'B' && r->pins[33].cls == 'R', "a driven panel: B, nothing touched");
    hal.reserved = no_hal_reserved;
    bfp_collect_pins(r, &hal, 0, false);
    CHECK(r->pins[19].cls == 'R' && r->pins[20].cls == 'F', "the caller's rule decides R (the probe's 19/20)");
    CHECK(r->adc.reference_gpio == -1 && r->adc.pull_held == -1, "no ADC reading, no reference");
    free(r);
}

/* @req HW-12. Each chip's straps written out here, not read from the rule under test. */
static void test_straps(void)
{
    static const struct {
        bfp_chip_t chip;
        uint64_t   never_down, never_up;
    } straps[] = {
        {BFP_ESP32,   1ULL << 0 | 1ULL << 5 | 1ULL << 15, 1ULL << 2 | 1ULL << 12},
        {BFP_ESP32S2, 1ULL << 0, 1ULL << 45 | 1ULL << 46},
        {BFP_ESP32S3, 1ULL << 0 | 1ULL << 3, 1ULL << 3 | 1ULL << 45 | 1ULL << 46},
        {BFP_ESP32C3, 1ULL << 2 | 1ULL << 8 | 1ULL << 9, 0},
        {BFP_ESP32P4, 0x1FULL << 34, 0x1FULL << 34 & ~(1ULL << 35)},
    };
    bfp_record_t *record = malloc(sizeof(*record));
    for (size_t row = 0; row < sizeof straps / sizeof straps[0]; row++) {
        script_t script = {1, 0, 2000, 1000, false, 0, 1500, 0, {0}, 0, 0, 0};
        bfp_hal_t hal = {.ctx = &script, .read_pull = s_read_pull, .read_millivolts = s_read_millivolts,
                         .release = s_release};
        bfp_record_init(record, "probe", straps[row].chip, 0);
        bfp_collect_pins(record, &hal, 0, false);
        CHECK(!(script.pulled_down & straps[row].never_down) && !(script.pulled_up & straps[row].never_up),
              "%s: no strap pulled against its boot level (down %llx, up %llx)", bfp_chip_name(straps[row].chip),
              (unsigned long long) (script.pulled_down & straps[row].never_down),
              (unsigned long long) (script.pulled_up & straps[row].never_up));
    }
    script_t script = {1, 0, -1, -1, false, 0, -1, 0, {0}, 0, 0, 0};
    bfp_hal_t hal = {.ctx = &script, .read_pull = s_read_pull, .read_millivolts = s_read_millivolts, .release = s_release};
    bfp_record_init(record, "probe", BFP_ESP32C3, 0);
    bfp_collect_pins(record, &hal, 0, false);
    CHECK(record->pins[9].cls == 'N' && record->pins[9].up == 1 && record->pins[9].dn == -1,
          "C3 GPIO9 keeps its pull-up half and says the other was not read");
    free(record);
}

static void silicon_fields(bfp_record_t *record);
static void operating_points_record(bfp_record_t *record, char *out);

/* @req HW-12. On a pin whose ADC answered: three operating points, each read twice, the largest gap kept; both pulls
 * never on a strap that one direction would change; the first free pin with readings is the run's reference. */
static void test_operating_points(void)
{
    script_t script = {1, 0, 3139, 128, false, 0, 1650, 7, {0}, 0, 0, 0};
    bfp_hal_t hal = {.ctx = &script, .read_pull = s_read_pull, .read_millivolts = s_read_millivolts, .release = s_release,
                     .adc_scheme = s_scheme};
    bfp_record_t *record = malloc(sizeof(*record));
    char *out = malloc(4096);
    bfp_record_init(record, "probe", BFP_ESP32S3, 0);
    bfp_collect_pins(record, &hal, 0, false);
    const bfp_pin_t *pin = &record->pins[5];
    CHECK(pin->millivolts_up == 3139 && pin->millivolts_down == 128 && pin->millivolts_both == 1650
              && pin->millivolts_spread == 7, "the first reading of each point and the gap to its repeat: %d %d %d ~%d",
          pin->millivolts_up, pin->millivolts_down, pin->millivolts_both, pin->millivolts_spread);
    CHECK(!(script.both_on & (1ULL << 0 | 1ULL << 3 | 1ULL << 45 | 1ULL << 46)) && (script.both_on & 1ULL << 47),
          "both pulls never on an S3 strap");
    CHECK(record->pins[0].millivolts_both == -1 && record->pins[0].millivolts_down == -1
              && record->pins[0].millivolts_spread == 7, "a strap keeps its safe single-pull point");
    CHECK(record->adc.reference_gpio == 1 && record->adc.pull_held == 1 && record->adc.reference_up == 3139
              && !strcmp(record->adc.scheme[0], "curve_fitting") && !record->adc.scheme[1], "the reference pin and the schemes");
    operating_points_record(record, out);
    script.mv_up = 1200;
    script.mv_dn = 1100;
    bfp_collect_pins(record, &hal, 0, false);
    CHECK(record->pins[5].cls == 'A' && record->adc.reference_gpio == -1 && record->adc.pull_held == -1, "no free pin, no reference");
    free(out);
    free(record);
}

/* The collected record as v3 prints it: full millivolts, a strap with its refused half unread, the adc block. */
static void operating_points_record(bfp_record_t *record, char *out)
{
    silicon_fields(record);
    CHECK(bfp_format(record, out, 4096) > 0 && strstr(out, "\"v\":3,") && strstr(out, " 5=F10:3139,128,1650~7 ")
              && strstr(out, "\"pins\":\"0=N1-:3139,-,-~7 ")
              && strstr(out, "\"adc\":{\"path\":1,\"scheme\":[\"curve_fitting\",null],\"atten\":12,\"settle_us\":500,"
                             "\"n\":16,\"pull_held\":true,\"ref\":{\"pin\":1,\"up\":3139,\"dn\":128,\"both\":1650}}"),
          "v3 pins and the adc block: %s", out);
    printf("RECORD %s\n", out);
}

/* stdin: `<millivolts> <top> <up 0|1>` per line; prints `<ohms> <low> <high>`. */
static int pull_vectors(void)
{
    int millivolts, top, up;
    while (scanf("%d %d %d", &millivolts, &top, &up) == 3) {
        board_fingerprint_ohms_t ohms = board_fingerprint_external_pull_ohms(millivolts, top, up != 0);
        printf("%d %d %d\n", ohms.ohms, ohms.low, ohms.high);
    }
    return 0;
}

/* One pin's outcome; the pulled fall is 3855 cycles where the pin rose, a code where it could not start. */
#define OBS(gpio_, declined_, rise_pu_, fall_us_, rise_us_) \
    {.gpio = (gpio_), .declined = (declined_), .rise_pu = (rise_pu_), .fall_pd = (rise_pu_) < 0 ? -2 : 3855, \
     .rise_us = (rise_us_), .fall_us = (fall_us_), .edges_after_rise = 0, .edges_after_fall = 0, .spread_percent = -1, \
     .idle_level = -1}

static bfp_decay_obs_t s_decay_storage[BFP_GPIO_LIMIT];
static const bfp_decay_scan_t FULL_SWEEP = {.cap_us = 20000, .pull_cap_us = 1000, .watch_us = 3000, .trials = 3,
                                            .temp_dc = 243, .input = "dedic", .poll_cycles = 150};
static const bfp_decay_scan_t QUICK_SWEEP = {.quick = true, .cap_us = BFP_DECAY_CAP_US, .pull_cap_us = 1000, .trials = 1,
                                             .temp_dc = BFP_TEMP_NONE, .input = "gpio_in", .poll_cycles = -1};

static void test_decay(void)
{
    bfp_record_t *r = malloc(sizeof(*r));
    bfp_record_init(r, "probe", BFP_ESP32S3, 0);
    r->decay_obs = s_decay_storage;
    /* one median over every pad, 1000: the register flip leaves no driver path to group pads by */
    bfp_decay_obs_t o[] = {
        OBS(1, false, 1000, 500, 2000), OBS(2, false, 1040, -1, 900), OBS(3, false, 2900, 1000, -1),
        OBS(4, false, 3000, 10, 10), OBS(5, false, -1, -1, -1), OBS(6, true, 0, 0, 0),
        OBS(7, false, 1000, 1, 1), OBS(8, false, 1000, 1, 1), OBS(9, false, 1000, 1, 1),
        OBS(38, false, 990, 1, 1), OBS(39, false, 1040, 1, 1), OBS(40, false, 1000, 1, 1),
    };
    CHECK(bfp_decay_classes(r, o, (int) (sizeof(o) / sizeof(o[0])), &FULL_SWEEP), "11 measured pins are enough");
    CHECK(!strcmp(r->decay[1], "bum") && !strcmp(r->decay[2], "bnu") && !strcmp(r->decay[3], "smn"),
          "b < 1.05x, s < 3x, fall and rise crossings: %s %s %s", r->decay[1], r->decay[2], r->decay[3]);
    CHECK(!strcmp(r->decay[4], "vuu") && !strcmp(r->decay[5], "hnn") && !strcmp(r->decay[6], "dnn"),
          "v >= 3x, held, declined: %s %s %s", r->decay[4], r->decay[5], r->decay[6]);
    CHECK(r->decay[38][0] == 'b' && r->decay[39][0] == 'b' && r->decay[40][0] == 'b',
          "the S3's upper pads against the one median");
    CHECK(r->have_decay && !r->decay_scan.quick && r->decay_obs[3].rise_pu == 2900, "the full sweep fills decay and keeps the values");
    CHECK(r->decay_scan.floor_cycles == 990, "the floor is the least pulled rise: %d", (int) r->decay_scan.floor_cycles);
    free(r);
}

/* Nine floating pins on a fresh S3 record. */
static void quick_record(bfp_record_t *r)
{
    bfp_record_init(r, "probe", BFP_ESP32S3, 0);
    r->have_pins = true;
    for (int g = 1; g < 10; g++) {
        r->pins[g] = (bfp_pin_t) {'F', 1, 0, -1, -1, -1, -1};
    }
}

static void silicon_fields(bfp_record_t *r)
{
    r->flash_bytes = 16u << 20;
    r->cores = 2;
    r->cpu_mhz = 160;
    strcpy(r->fw, "x");
}

/* The record states the sweep, the clock and the raw values; a record with decay and no clock is refused. */
static void test_decay_record(bfp_record_t *r, char *out, const bfp_decay_obs_t *o, int n)
{
    quick_record(r);
    r->decay_obs = s_decay_storage;
    silicon_fields(r);
    CHECK(!bfp_decay_classes(r, o, 7, &QUICK_SWEEP) && !r->have_decay, "7 pins write no section");
    bfp_decay_obs_t held = OBS(1, false, -1, -1, -1);
    held.fall_pd = -2;
    held.idle_level = 0;
    held.edges_after_rise = 3;
    held.unstable = true;
    held.spread_percent = 12;
    bfp_decay_obs_t more[16];
    memcpy(more, o, (size_t) n * sizeof(*o));
    more[0] = held;
    CHECK(bfp_decay_classes(r, more, n, &QUICK_SWEEP) && r->have_decay && r->decay_scan.quick, "a quick sweep fills decay and says so");
    CHECK(bfp_format(r, out, 4096) > 0 && strstr(out, "\"cpu_mhz\":160") && strstr(out, "\"temp_dc\":null,\"decay\":{\"sweep\":\"quick\","
              "\"cap_us\":1000,\"pull_cap_us\":1000,\"watch_us\":0,\"trials\":1,\"order\":\"up\",\"method\":\"reg\","
              "\"input\":\"gpio_in\",\"polls\":64,\"poll_cyc\":null,\"floor_cyc\":1000,\"pins\":\"1=hnn0:-1,-2,-1,-1,3,0,12! 2=bnn-:")
              && !strstr(out, "scan\":"), "quick: clock, null temperature, a held pin keeps its codes and flags: %s", out);
    printf("RECORD %s\n", out);
    CHECK(bfp_decay_classes(r, o, n, &(bfp_decay_scan_t) {.cap_us = 20000, .pull_cap_us = 1000, .watch_us = 3000, .trials = 3,
                                                          .temp_dc = 243, .descending = true, .id = 2, .input = "dedic",
                                                          .poll_cycles = 150}), "the full sweep replaces it");
    CHECK(!strcmp(r->decay[2], "bmm") && !strcmp(r->decay[3], "bmn"), "full keeps m: %s %s", r->decay[2], r->decay[3]);
    CHECK(bfp_format(r, out, 4096) > 0 && strstr(out, "\"temp_dc\":243,\"decay\":{\"sweep\":\"full\",\"cap_us\":20000,")
              && strstr(out, "\"order\":\"down\",\"scan\":2,\"method\":\"reg\",\"input\":\"dedic\",\"polls\":64,"
                             "\"poll_cyc\":150,\"floor_cyc\":1000,\"pins\":\"1=buu-:1000,3855,999,35,0,0,-"),
          "full: sweep settings, scan id and the raw values: %s", out);
    printf("RECORD %s\n", out);
    r->cpu_mhz = 0;
    CHECK(bfp_format(r, out, 4096) == -1, "cycles without the clock are refused");
}

static void test_decay_quick(void)
{
    bfp_record_t *r = malloc(sizeof(*r));
    char *out = malloc(4096);
    bfp_record_init(r, "probe", BFP_ESP32S3, 0);
    bfp_decay_obs_t o[] = {
        OBS(1, false, 1000, 35, BFP_DECAY_CAP_US - 1), OBS(2, false, 1000, 1500, 1444), OBS(3, false, 1000, 12000, -1),
        OBS(4, false, 1000, 1, 1), OBS(5, false, 1000, 1, 1), OBS(6, false, 1000, 1, 1), OBS(7, false, 1000, 1, 1),
        OBS(8, false, 1000, 1, 1), OBS(9, true, 0, 0, 0),
    };
    int n = (int) (sizeof(o) / sizeof(o[0]));
    test_decay_record(r, out, o, n);
    r->decay_obs = s_decay_storage;
    CHECK(bfp_decay_classes(r, o, n, &QUICK_SWEEP), "the quick sweep again");
    CHECK(!strcmp(r->decay[1], "buu") && !strcmp(r->decay[2], "bnn") && !strcmp(r->decay[3], "bnn"),
          "u under the cap, n at it and above, never m: %s %s %s", r->decay[1], r->decay[2], r->decay[3]);
    CHECK(!strcmp(r->decay[9], "dnn"), "declined stays declined");
    free(out);
    free(r);
}

/* stdin: `run <name> <s3 0|1> <quick 0|1>`, then `<gpio> <declined> <rise_pu> <fall_us> <rise_us>` lines, then `end`.
 * Prints `CLASS <name> <gpio> <class>`: probe/test/test_fingerprint.py holds these to the recorded transcripts. */
static int replay(void)
{
    char line[160], name[96];
    int s3 = 0, quick = 0;
    bfp_record_t *r = malloc(sizeof(*r));
    bfp_decay_obs_t obs[BFP_GPIO_LIMIT];
    int n = 0;
    memset(obs, 0, sizeof(obs));
    while (fgets(line, sizeof(line), stdin)) {
        if (sscanf(line, "run %95s %d %d", name, &s3, &quick) == 3) {
            n = 0;
        } else if (!strncmp(line, "end", 3)) {
            bfp_record_init(r, "probe", s3 ? BFP_ESP32S3 : BFP_ESP32, 0);
            r->decay_obs = s_decay_storage;
            bfp_decay_classes(r, obs, n, quick ? &QUICK_SWEEP : &FULL_SWEEP);
            for (int i = 0; i < n; i++) {
                printf("CLASS %s %d %s\n", name, obs[i].gpio, r->decay[obs[i].gpio]);
            }
        } else if (n < BFP_GPIO_LIMIT) {
            int d;
            bfp_decay_obs_t *o = &obs[n];
            if (sscanf(line, "%d %d %d %d %d", &o->gpio, &d, &o->rise_pu, &o->fall_us, &o->rise_us) == 5) {
                o->declined = d;
                n++;
            }
        }
    }
    free(r);
    return 0;
}

/* The pins a chip's ADCs reach (adc_oneshot_io_to_channel), as GPIO bit masks: only these carry millivolts. */
static bool has_adc(bfp_chip_t chip, int gpio)
{
    static const uint64_t ADC[] = {
        [BFP_ESP32] = 0x00FF0E00F015ULL,   /* 0 2 4 12-15 25-27 32-39 */
        [BFP_ESP32S3] = 0x1FFFFEULL,        /* 1-20 */
        [BFP_ESP32C3] = 0x3FULL,            /* 0-5 */
        [BFP_ESP32P4] = 0x7E000000FF0000ULL,   /* 16-23 49-54 */
    };
    return chip <= BFP_ESP32P4 && gpio >= 0 && gpio < 64 && (ADC[chip] >> gpio & 1);
}

/* The longest values the default settings can produce: 1 ms pulled at 240 MHz, a 20 ms float ceiling, four-digit
 * millivolts and spread on every ADC pin, the longest calibration names. */
static void fill_max(bfp_record_t *r, bfp_chip_t chip, bool sections)
{
    bfp_record_init(r, "probe", chip, 0);
    strcpy(r->fw, "0123456789abcdef0123456789abcdef01234567");
    r->rev = 102;
    r->cores = 2;
    r->cpu_mhz = 240;
    r->blk = 104;
    r->strap = 0xFFFF;
    r->rst = 21;
    r->flash_bytes = 16u << 20;
    r->flash_mfr = 0xC8;
    r->flash_dev = 0x4018;
    r->psram_bytes = 8u << 20;
    r->psram_mode = "oct";
    r->psram_src = "efuse";
    r->have_pins = true;
    r->decay_obs = s_decay_storage;
    bfp_decay_obs_t all[BFP_GPIO_LIMIT];
    int n_all = 0;
    for (int g = 0; g < BFP_GPIO_LIMIT; g++) {
        if (!bfp_gpio_exists(chip, 0, g)) {
            continue;
        }
        bool res = bfp_pin_reserved(chip, 0, g);
        r->pins[g] = res ? (bfp_pin_t) {'R', -1, -1, -1, -1, -1, -1}
                   : has_adc(chip, g) ? (bfp_pin_t) {'A', 1, 0, 3299, 3299, 3299, 3299}
                                      : (bfp_pin_t) {'A', 1, 0, -1, -1, -1, -1};
        if (sections && !res && g < 49) {   /* the sweep covers GPIO 0-48 */
            all[n_all++] = (bfp_decay_obs_t) {.gpio = g, .rise_pu = 240000, .fall_pd = 240000, .rise_us = 19999,
                                              .fall_us = 19999, .edges_after_rise = 9999, .edges_after_fall = 9999,
                                              .spread_percent = 999, .idle_level = 1, .unstable = true};
        }
    }
    r->adc = (board_fingerprint_adc_t) {.scheme = {"line_fitting/unknown_efuse", "line_fitting/unknown_efuse"},
                                        .reference_gpio = 54, .pull_held = 0, .reference_up = 3299,
                                        .reference_down = 3299, .reference_both = 3299};
    if (n_all) {
        bfp_decay_scan_t scan = FULL_SWEEP;
        scan.poll_cycles = 99999;
        scan.id = 12;
        scan.temp_dc = -123;
        bfp_decay_classes(r, all, n_all, &scan);
    }
    if (sections) {
        uint8_t a[4] = {0x5d, 0x14, 0x38, 0x15};
        char id[4][8] = {"911", "911", "11", "b5"};
        for (int i = 0; i < BFP_I2C_MAX; i++) {
            bfp_add_i2c(r, 19, 45, a, (const char (*)[8]) id, 4, false);
        }
    }
}

static void test_budget(void)
{
    static const bfp_chip_t CHIPS[] = {BFP_ESP32, BFP_ESP32S3, BFP_ESP32C3, BFP_ESP32P4};
    bfp_record_t *r = malloc(sizeof(*r));
    char *out = malloc(4096);
    for (size_t i = 0; i < sizeof(CHIPS) / sizeof(CHIPS[0]); i++) {
        /* Every pin analog at 3.1 V with the longest decay entries there are. */
        fill_max(r, CHIPS[i], true);
        r->n_i2c = 0;
        int len = bfp_format(r, out, 4096);
        CHECK(len > 0 && len <= BFP_RECORD_MAX, "%s, all pins and decay: %d bytes", bfp_chip_name(CHIPS[i]), len);
        printf("  %s: %d bytes with every pin's longest decay entry\n", bfp_chip_name(CHIPS[i]), len);
        if (len > 0) {
            printf("RECORD %s\n", out);
        }
        /* And with every I2C slot full, which may not fit: then -1, never a cut line. */
        fill_max(r, CHIPS[i], true);
        int full = bfp_format(r, out, 4096);
        CHECK(full == -1 || (full <= BFP_RECORD_MAX && out[full - 1] == '}'), "over budget is refused whole");
        while (full < 0 && r->n_i2c > 0) {
            r->n_i2c--;
            full = bfp_format(r, out, 4096);
        }
        CHECK(full > 0, "it fits once empty pairs are shed");
        printf("RECORD %s\n", out);
        /* The panel's: silicon and pins only. */
        fill_max(r, CHIPS[i], false);
        r->src = "panel";
        len = bfp_format(r, out, 4096);
        CHECK(len > 0 && len <= BFP_RECORD_MAX, "the panel's record fits: %d", len);
        printf("RECORD %s\n", out);
    }
    /* A silicon-only record, nulls where nothing could be read. */
    bfp_record_init(r, "probe", BFP_ESP32C3, 0);
    strcpy(r->fw, "v1");
    r->flash_bytes = 4u << 20;
    CHECK(bfp_format(r, out, 4096) == -1, "cores is required");
    r->cores = 1;
    CHECK(bfp_format(r, out, 4096) > 0 && strstr(out, "\"blk\":null") && strstr(out, "\"mfr\":null")
          && strstr(out, "\"psram\":{\"mb\":null,\"mode\":null,\"vid\":null,\"src\":\"none\"}")
          && !strstr(out, "\"pins\""), "silicon only, with nulls: %s", out);
    printf("RECORD %s\n", out);
    CHECK(bfp_format(r, out, 40) == -1, "a short buffer refuses rather than cuts");
    r->chip = BFP_CHIP_UNKNOWN;
    CHECK(bfp_format(r, out, 4096) == -1, "no chip, no record");
    r->chip = BFP_ESP32C3;
    r->flash_bytes = 0;
    CHECK(bfp_format(r, out, 4096) == -1, "no flash size, no record");
    /* fw that would break the JSON is defused. */
    bfp_record_init(r, "probe", BFP_ESP32S3, 0);
    r->cores = 2;
    r->flash_bytes = 8u << 20;
    strcpy(r->fw, "a\"b\\c\n");
    bfp_format(r, out, 4096);
    CHECK(strstr(out, "\"fw\":\"a?b?c?\""), "fw escaped by replacement: %s", out);
    /* i2c addresses ascending whatever the scan order, ids only where read. */
    uint8_t a[2] = {0x5d, 0x14};
    char id[2][8] = {"911", ""};
    bfp_add_i2c(r, 19, 45, a, (const char (*)[8]) id, 2, false);
    bfp_format(r, out, 4096);
    CHECK(strstr(out, "\"i2c\":[{\"sda\":19,\"scl\":45,\"a\":[\"14\",\"5d\"],\"id\":{\"5d\":\"911\"}}]"),
          "i2c entry: %s", out);
    printf("RECORD %s\n", out);
    free(out);
    free(r);
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "replay")) {
        return replay();
    }
    if (argc > 1 && !strcmp(argv[1], "pull")) {
        return pull_vectors();
    }
    test_classes();
    test_reserved();
    test_collect();
    test_operating_points();
    test_straps();
    test_decay();
    test_decay_quick();
    test_budget();
    printf("test_fp: %s\n", fails ? "FAIL" : "ok");
    return fails ? 1 : 0;
}
