/* @req HW-34
 * board_fp's portable half: the class table probe_pin_observe_ex() answers with, the collector's
 * R/O/B gating, the decay classes, the I2C entry and the serialiser's budget. Prints each sample
 * record as `RECORD <json>` for probe/test/test_fingerprint.py to validate against §1.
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
} script_t;

static int s_read_pull(void *ctx, int g, bool up, bool *moved)
{
    script_t *s = ctx;
    s->touched |= 1ULL << g;
    if (s->moved && moved) {
        *moved = true;
    }
    return up ? s->up : s->dn;
}

static int s_read_mv(void *ctx, int g)
{
    script_t *s = ctx;
    s->touched |= 1ULL << g;
    /* first call is under the pull-up, the second under the pull-down */
    static int calls;
    return calls++ % 2 == 0 ? s->mv_up : s->mv_dn;
}

static void s_release(void *ctx, int g)
{
    ((script_t *) ctx)->touched |= 1ULL << g;
}

static char classify(int up, int dn, int mv_up, int mv_dn, bool moved)
{
    script_t s = {up, dn, mv_up, mv_dn, moved, 0};
    bfp_hal_t hal = {.ctx = &s, .read_pull = s_read_pull, .read_mv = s_read_mv, .release = s_release};
    return bfp_observe(&hal, 5, NULL);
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
    script_t s = {1, 0, -1, -1, false, 0};
    bfp_hal_t hal = {.ctx = &s, .read_pull = s_read_pull, .read_mv = s_read_mv, .release = s_release};
    bfp_record_t *r = malloc(sizeof(*r));
    bfp_record_init(r, "panel", BFP_ESP32S3, 0);
    uint64_t owned = 1ULL << 4 | 1ULL << 45 | 1ULL << 26;   /* 26 is reserved: R wins */
    bfp_collect_pins(r, &hal, owned, false);
    CHECK(r->pins[4].cls == 'O' && r->pins[45].cls == 'O' && r->pins[26].cls == 'R', "O and R");
    CHECK(!(s.touched & (owned | 1ULL << 26 | 1ULL << 19 | 1ULL << 43)), "an owned or reserved pin is never touched");
    CHECK(r->pins[5].cls == 'F' && r->pins[22].cls == 0, "measured, and not on the chip");
    s.touched = 0;
    bfp_collect_pins(r, &hal, 0, true);
    CHECK(!s.touched && r->pins[5].cls == 'B' && r->pins[33].cls == 'R', "a driven panel: B, nothing touched");
    hal.reserved = no_hal_reserved;
    bfp_collect_pins(r, &hal, 0, false);
    CHECK(r->pins[19].cls == 'R' && r->pins[20].cls == 'F', "the caller's rule decides R (the probe's 19/20)");
    free(r);
}

static void test_decay(void)
{
    bfp_record_t *r = malloc(sizeof(*r));
    bfp_record_init(r, "probe", BFP_ESP32S3, 0);
    /* group <= 21 median 1000; group >= 26 median 3000 */
    bfp_decay_obs_t o[] = {
        {1, false, 1000, 500, 2000}, {2, false, 1040, -1, 900}, {3, false, 2900, 1000, -1},
        {4, false, 3000, 10, 10}, {5, false, -1, -1, -1}, {6, true, 0, 0, 0},
        {7, false, 1000, 1, 1}, {8, false, 1000, 1, 1}, {9, false, 1000, 1, 1},
        {38, false, 3000, 1, 1}, {39, false, 3100, 1, 1}, {40, false, 2900, 1, 1},
    };
    CHECK(bfp_decay_classes(r, o, (int) (sizeof(o) / sizeof(o[0])), false), "11 measured pins are enough");
    CHECK(!strcmp(r->decay[1], "bum") && !strcmp(r->decay[2], "bnu") && !strcmp(r->decay[3], "smn"),
          "b < 1.05x, s < 3x, fall and rise crossings: %s %s %s", r->decay[1], r->decay[2], r->decay[3]);
    CHECK(!strcmp(r->decay[4], "vuu") && !strcmp(r->decay[5], "hnn") && !strcmp(r->decay[6], "dnn"),
          "v >= 3x, held, declined: %s %s %s", r->decay[4], r->decay[5], r->decay[6]);
    CHECK(r->decay[38][0] == 'b' && r->decay[39][0] == 'b' && r->decay[40][0] == 'b',
          "the S3's upper pads against their own median");
    CHECK(r->have_decay && !r->decay_is_quick, "the full sweep fills decay as full");
    free(r);
}

/* Nine floating pins on a fresh S3 record. */
static void quick_record(bfp_record_t *r)
{
    bfp_record_init(r, "probe", BFP_ESP32S3, 0);
    r->have_pins = true;
    for (int g = 1; g < 10; g++) {
        r->pins[g] = (bfp_pin_t) {'F', 1, 0, -1, -1};
    }
}

/* HW-12: the quick form is u/n against BFP_DECAY_CAP_US, sits beside a full sweep or alone, and needs 8 pins. */
static void test_decay_beside(bfp_record_t *r, char *out, const bfp_decay_obs_t *o, int n)
{
    quick_record(r);
    CHECK(bfp_decay_classes(r, o, n, false), "the full sweep first");
    CHECK(!strcmp(r->decay[2], "bmm") && !strcmp(r->decay[3], "bmn"), "full keeps m: %s %s", r->decay[2], r->decay[3]);
    CHECK(bfp_decay_classes(r, o, n, true) && r->have_decay_quick && !r->decay_is_quick, "the quick one lands beside it");
    CHECK(!strcmp(r->decay_quick[1], "buu") && !strcmp(r->decay_quick[2], "bnn") && !strcmp(r->decay_quick[3], "bnn"),
          "u under the cap, n at it and above, never m: %s %s %s", r->decay_quick[1], r->decay_quick[2], r->decay_quick[3]);
    CHECK(!strcmp(r->decay_quick[9], "dnn"), "declined stays declined");
    r->temp_dc = 243;
    r->temp_dc_quick = 245;
    r->scan = 2;
    r->flash_bytes = 16u << 20;
    r->cores = 2;
    strcpy(r->fw, "x");
    CHECK(bfp_format(r, out, 4096) > 0 && strstr(out, "\"decay_mode\":\"full\",\"decay_quick\":\"1=buu")
              && strstr(out, "\"temp_dc\":243,\"temp_dc_quick\":245,\"scan\":2"), "both sections, temperatures and scan id: %s", out);
    printf("RECORD %s\n", out);
}

static void test_decay_alone(bfp_record_t *r, char *out, const bfp_decay_obs_t *o, int n)
{
    quick_record(r);
    r->flash_bytes = 16u << 20;
    r->cores = 2;
    strcpy(r->fw, "x");
    CHECK(!bfp_decay_classes(r, o, 7, true) && !r->have_decay, "7 pins write no section");
    CHECK(bfp_decay_classes(r, o, n, true) && r->have_decay && r->decay_is_quick && !r->have_decay_quick,
          "a quick sweep alone fills decay and says so");
    r->temp_dc = BFP_TEMP_NONE;
    CHECK(bfp_format(r, out, 4096) > 0 && strstr(out, "\"decay_mode\":\"quick\"") && !strstr(out, "temp_dc")
              && !strstr(out, "decay_quick"), "mode quick, no temperature where the chip has no sensor: %s", out);
    printf("RECORD %s\n", out);
}

static void test_decay_quick(void)
{
    bfp_record_t *r = malloc(sizeof(*r));
    char *out = malloc(4096);
    bfp_record_init(r, "probe", BFP_ESP32S3, 0);
    bfp_decay_obs_t o[] = {
        {1, false, 1000, 35, BFP_DECAY_CAP_US - 1}, {2, false, 1000, 1500, 1444}, {3, false, 1000, 12000, -1},
        {4, false, 1000, 1, 1}, {5, false, 1000, 1, 1}, {6, false, 1000, 1, 1}, {7, false, 1000, 1, 1},
        {8, false, 1000, 1, 1}, {9, true, 0, 0, 0},
    };
    int n = (int) (sizeof(o) / sizeof(o[0]));
    test_decay_beside(r, out, o, n);
    test_decay_alone(r, out, o, n);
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
    while (fgets(line, sizeof(line), stdin)) {
        if (sscanf(line, "run %95s %d %d", name, &s3, &quick) == 3) {
            n = 0;
        } else if (!strncmp(line, "end", 3)) {
            bfp_record_init(r, "probe", s3 ? BFP_ESP32S3 : BFP_ESP32, 0);
            bfp_decay_classes(r, obs, n, quick);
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

static void fill_max(bfp_record_t *r, bfp_chip_t chip, bool sections, bool quick)
{
    bfp_record_init(r, "probe", chip, 0);
    strcpy(r->fw, "0123456789abcdef0123456789abcdef01234567");
    r->rev = 102;
    r->cores = 2;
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
    for (int g = 0; g < BFP_GPIO_LIMIT; g++) {
        if (!bfp_gpio_exists(chip, 0, g)) {
            continue;
        }
        bool res = bfp_pin_reserved(chip, 0, g);
        r->pins[g] = res ? (bfp_pin_t) {'R', -1, -1, -1, -1} : (bfp_pin_t) {'A', 1, 0, 31, 31};
        if (sections && !res) {
            strcpy(r->decay[g], "vmm");
            strcpy(r->decay_quick[g], "vnn");
            r->have_decay = true;
            r->have_decay_quick = quick;
            r->temp_dc = r->temp_dc_quick = -123;
            r->scan = 12;
        }
    }
    if (sections) {
        uint8_t a[4] = {0x5d, 0x14, 0x38, 0x15};
        char id[4][8] = {"911", "911", "11", "b5"};
        for (int i = 0; i < BFP_I2C_MAX; i++) {
            bfp_add_i2c(r, 19, 45, a, (const char (*)[8]) id, 4, false);
        }
    }
}

/* Both decay sections on every pin: whole or refused, and whole once decay_quick is shed (fingerprint.c does that). */
static void test_budget_quick(bfp_record_t *r, char *out, bfp_chip_t chip)
{
    fill_max(r, chip, true, true);
    r->n_i2c = 0;
    int len = bfp_format(r, out, 4096);
    CHECK(len == -1 || (len <= BFP_RECORD_MAX && out[len - 1] == '}'), "both decay sections: whole or refused");
    printf("  %s, every pin in both decay sections: %s\n", bfp_chip_name(chip), len > 0 ? "fits" : "refused (fingerprint.c sheds decay_quick)");
    r->have_decay_quick = false;
    CHECK(bfp_format(r, out, 4096) > 0, "and fits once decay_quick is shed");
}

static void test_budget(void)
{
    static const bfp_chip_t CHIPS[] = {BFP_ESP32, BFP_ESP32S3, BFP_ESP32C3, BFP_ESP32P4};
    bfp_record_t *r = malloc(sizeof(*r));
    char *out = malloc(4096);
    for (size_t i = 0; i < sizeof(CHIPS) / sizeof(CHIPS[0]); i++) {
        /* Every pin analog at 3.1 V with decay: the longest pins and decay strings there are. */
        fill_max(r, CHIPS[i], true, false);
        r->n_i2c = 0;
        int len = bfp_format(r, out, 4096);
        CHECK(len > 0 && len <= BFP_RECORD_MAX, "%s, all pins and decay: %d bytes", bfp_chip_name(CHIPS[i]), len);
        if (len > 0) {
            printf("RECORD %s\n", out);
        }
        /* And with every I2C slot full, which may not fit: then -1, never a cut line. */
        fill_max(r, CHIPS[i], true, false);
        int full = bfp_format(r, out, 4096);
        CHECK(full == -1 || (full <= BFP_RECORD_MAX && out[full - 1] == '}'), "over budget is refused whole");
        while (full < 0 && r->n_i2c > 0) {
            r->n_i2c--;
            full = bfp_format(r, out, 4096);
        }
        CHECK(full > 0, "it fits once empty pairs are shed");
        printf("RECORD %s\n", out);
        /* The panel's: silicon and pins only. */
        test_budget_quick(r, out, CHIPS[i]);
        fill_max(r, CHIPS[i], false, false);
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
    test_classes();
    test_reserved();
    test_collect();
    test_decay();
    test_decay_quick();
    test_budget();
    printf("test_fp: %s\n", fails ? "FAIL" : "ok");
    return fails ? 1 : 0;
}
