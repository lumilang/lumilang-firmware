/* @req HW-34 @req HW-37
 * A board's fingerprint record (probe/FINGERPRINT.md §1): v4 from the probe, v3 from the panel, shared by both.
 * This header and bfp_core.c are portable C: no ESP-IDF header, so a host test drives them.
 * bfp_esp.c reads the silicon and is the only part that touches a pin. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define BFP_RECORD_MAX  3584   /* serialised, every chip family, every section */  // namecheck: ok the component's existing prefix
#define BFP_GPIO_LIMIT  56     /* the largest universe: the P4's GPIO 0-54 */
#define BFP_I2C_MAX     8
#define BFP_I2C_ADDRS   4
#define BFP_NULL        (-1)   /* an int field that could not be read: `null` */
#define BFP_TEMP_NONE   (-32768)   /* no die temperature: a negative one is a real reading */

/* Quick decay float ceiling, us: recorded crossings sit at <= 35 us or >= 10 ms, with outliers at 1.4, 3.7 and 6.3 ms;
 * 1 ms is the full sweep's own u/m boundary, 28x above the low cluster and 1.4x below the nearest outlier. */
#define BFP_DECAY_CAP_US    1000
#define BFP_DECAY_MIN_PINS  8

typedef enum {
    BFP_CHIP_UNKNOWN, BFP_ESP32, BFP_ESP32S2, BFP_ESP32S3, BFP_ESP32C3,
    BFP_ESP32C5, BFP_ESP32C6, BFP_ESP32H2, BFP_ESP32P4,
} bfp_chip_t;

/* esp_efuse_get_pkg_ver() on a classic ESP32 whose flash sits on GPIO 16/17. */
#define BFP_PKG_ESP32D2WDQ5  2
#define BFP_PKG_ESP32PICOD4  4

/* The longest name the scheme below can spell, "ESP32-C61", with its terminator. */
#define BFP_CHIP_NAME_BYTES 10   // namecheck: ok the component's existing prefix

const char *bfp_chip_name(bfp_chip_t chip);           /* "ESP32-S3"; NULL when unknown */
/* @req HW-275. The chip's name from the target an image was built for ("esp32s3" -> "ESP32-S3"), written into `out`, which
 * holds BFP_CHIP_NAME_BYTES. False where the target is not of that scheme, so the caller says nothing rather than a word. */
bool bfp_chip_name_of_target(const char *target, char *out, size_t size);   // namecheck: ok the component's existing prefix
/* The chip key of a JSON line, `"chip":"ESP32-P4",`, written into `out` and returned; "" where the target has no name here. */
#define BFP_CHIP_KEY_BYTES (sizeof("\"chip\":\"\",") + BFP_CHIP_NAME_BYTES)   // namecheck: ok the component's existing prefix
const char *bfp_chip_key_json(const char *target, char *out, size_t size);   // namecheck: ok the component's existing prefix
/* Whether `gpio` exists on this chip and package; the record lists exactly these. */
bool bfp_gpio_exists(bfp_chip_t chip, unsigned pkg, int gpio);
/* Flash, PSRAM, console, not bonded, native USB 19/20 on S2/S3: never pulled or read.
 * The one rule the probe's pl_pin_reserved() and the panel both answer from. */
bool bfp_pin_reserved(bfp_chip_t chip, unsigned pkg, int gpio);
/* A typed console line: every byte printable. The probe's UART0 evidence rule. */
bool bfp_line_looks_typed(const char *line);

/* ---- one pin observed under both internal pulls ------------------------ */

#define BFP_DIVIDER_CEIL_MV 2900
/* Parked mid-rail by a divider: reads as a logic level and is not one. */
bool bfp_mv_says_analog(int mv_dn, int mv_up);

/* A change to how a millivolt is read is a new BOARD_FINGERPRINT_ADC_PATH (HW-12). */
#define BOARD_FINGERPRINT_ADC_PATH       1
#define BOARD_FINGERPRINT_ADC_ATTENUATION_DECIBELS   12
#define BOARD_FINGERPRINT_ADC_SETTLE_US  500    /* 11 time constants of 1 nF behind the 45k pull */
#define BOARD_FINGERPRINT_ADC_SAMPLES    16
/* No supply these parts run on reaches it: a conversion above it is not a pad voltage. */
#define BOARD_FINGERPRINT_CEILING_MILLIVOLTS 3600
/* A calibrated reading, or -1 when it was never taken or is above every rail. */
int board_fingerprint_rail_checked(int millivolts);
/* A pull's level as the input buffer's thresholds see it, 3/4 and 1/4 of a nominal 3.3 V. */
#define BOARD_FINGERPRINT_HIGH_MILLIVOLTS 2475
#define BOARD_FINGERPRINT_LOW_MILLIVOLTS  825

/* The internal pull is a datasheet typical: the range is its tolerance, never a measurement. */
#define BOARD_FINGERPRINT_PULL_OHMS       45000
#define BOARD_FINGERPRINT_PULL_OHMS_LOW   30000
#define BOARD_FINGERPRINT_PULL_OHMS_HIGH  80000
#define BOARD_FINGERPRINT_RAIL_MARGIN_MILLIVOLTS  30

typedef struct {
    int ohms, low, high;   /* at the nominal pull and at its two ends; -1 no answer */
} board_fingerprint_ohms_t;

/* @req HW-12. Twinned in the board-fingerprint package: change both and vectors/external_pull.json. */
board_fingerprint_ohms_t board_fingerprint_external_pull_ohms(int millivolts, int top_millivolts, bool pulled_up);

typedef struct {
    int  digital_up, digital_dn;   /* the level under each pull; -1 not read */
    int  mv_up, mv_dn;             /* ADC under each pull; -1 no channel or no reading */
    bool moved;                    /* changed while a pull was held */
} bfp_reading_t;

/* What the collector may do to a pin, and nothing else. Every call names the pin it touches,
 * which is what lets a host test prove an owned pin is never touched. */
typedef struct {
    void *ctx;
    bool (*reserved)(void *ctx, int gpio);   /* NULL: bfp_pin_reserved(); the probe's relaxes 19/20 */
    int  (*read_pull)(void *ctx, int gpio, bool up, bool *moved);  /* -1: unusable */
    int  (*read_millivolts)(void *context, int gpio, bool up, bool down);   /* under these pulls; -1: no ADC reading */
    void (*release)(void *ctx, int gpio);                          /* plain input, no pull */
    const char *(*adc_scheme)(void *context, int unit);            /* NULL member, or NULL: no calibration opened */
} bfp_hal_t;

/* Measures one pin through `hal` (pull-up, ADC, pull-down, ADC, release) and returns its class:
 * 'F' free 'H' held_high 'L' held_low 'A' analog 'X' active 'U' unstable, 'N' no reading.
 * Exactly the probe's probe_pin_observe_ex() verdicts, because that function calls this. */
char bfp_observe(const bfp_hal_t *hal, int gpio, bfp_reading_t *out);   // namecheck: ok the component's existing prefix

/* ---- the record ------------------------------------------------------- */

/* One pin's decay outcome. The cells hold the least number over the trials, else the first trial's code:
 * -1 no crossing, -2 could not start, -3 declined. */
typedef struct {
    int     gpio;
    bool    declined;            /* kept out of the sweep */
    int32_t rise_pu;             /* pulled rise, CPU cycles */
    int32_t fall_pd;             /* pulled fall, CPU cycles */
    int32_t rise_us, fall_us;    /* floating first crossings, us */
    int16_t edges_after_rise, edges_after_fall;   /* -1 not counted */
    int16_t spread_percent;      /* the floating times' largest disagreement between trials; -1 none comparable */
    int8_t  idle_level;          /* with no pull applied: 0, 1, -1 not read */
    bool    unstable;
} bfp_decay_obs_t;

/* The sweep that ran, as the record states it. */
#define BOARD_FINGERPRINT_POLLS 64   /* polls the sweep times with no flip, for the poll period */

typedef struct {
    bool    quick;
    bool    descending;
    int     cap_us, pull_cap_us, watch_us, trials;
    int     temp_dc;             /* when the sweep began; BFP_TEMP_NONE no sensor */
    int     id;                  /* the fpscan lines' sid; 0 none */
    const char *input;           /* how the pulled phases read the pad: "dedic" or "gpio_in" */
    int32_t poll_cycles;         /* BOARD_FINGERPRINT_POLLS polls with no flip, cycles; -1 unread */
    int32_t floor_cycles;        /* the least pulled rise of the sweep; -1 none crossed */
} bfp_decay_scan_t;

/* ---- the pin race (HW-96): which pins flip first, never when ------------ */

#define BOARD_FINGERPRINT_RACE_REPEATS 8
enum { BOARD_FINGERPRINT_RISE, BOARD_FINGERPRINT_FALL };

/* rank[direction][repeat][pin index]: dense from 1 in flip order, one rank per sample; 0 did not flip. */
typedef struct {
    int     count;
    int8_t  gpio[BFP_GPIO_LIMIT];   /* ascending */
    uint8_t rank[2][BOARD_FINGERPRINT_RACE_REPEATS][BFP_GPIO_LIMIT];
} board_fingerprint_race_t;

typedef struct {
    char    cls;                 /* 0: not on this chip; else F H L A X U O R B N */
    int8_t  up, dn;              /* 0/1, -1 not read */
    int16_t millivolts_up, millivolts_down, millivolts_both;   /* -1 none */
    int16_t millivolts_spread;   /* the largest disagreement of two repeats; -1 none */
} bfp_pin_t;

/* How the pins' millivolts were read: the record's `adc` block. */
typedef struct {
    const char *scheme[2];       /* per ADC unit; NULL no calibration opened */
    int8_t  reference_gpio;      /* the first free pin with readings under both pulls; -1 none */
    int8_t  pull_held;           /* its readings sit beyond both thresholds: 1, 0, -1 no reference */
    int16_t reference_up, reference_down, reference_both;
} board_fingerprint_adc_t;

typedef struct {
    int8_t  sda, scl;
    uint8_t n;                   /* addresses that answered, ascending */
    uint8_t addr[BFP_I2C_ADDRS];
    char    id[BFP_I2C_ADDRS][8];   /* printable ID string or 2-hex byte; "" not read */
    bool    from_driver;         /* panel: a device its own driver talks to, never a scan */
} bfp_i2c_t;

typedef struct {
    const char *src;             /* "probe" | "panel" */
    char        fw[41];
    bfp_chip_t  chip;
    unsigned    pkg;
    int         rev, cores;
    int         blk, strap, rst; /* BFP_NULL: unread */
    uint32_t    flash_bytes;     /* physical; 0 unread */
    int         flash_mfr, flash_dev;   /* JEDEC bytes, BFP_NULL unread */
    uint32_t    psram_bytes;     /* 0 with psram_mode NULL: unknown */
    const char *psram_mode;      /* "oct" "quad" "hex" "none", or NULL */
    int         psram_vid;       /* BFP_NULL unread */
    const char *psram_src;       /* "efuse" "mr" "none" */
    bool        con_u0, con_usj;
    bool        have_pins, have_decay, have_i2c;
    int         cpu_mhz;                     /* 0 unread */
    bfp_decay_scan_t decay_scan;             /* the sweep that wrote decay */
    bfp_decay_obs_t *decay_obs;              /* raw values by GPIO, the caller's storage; valid where decay[gpio][0] is set */
    const board_fingerprint_race_t *race;    /* the probe's, the caller's storage; NULL or no pins: none */
    bfp_pin_t   pins[BFP_GPIO_LIMIT];
    board_fingerprint_adc_t adc;             /* with have_pins */
    char        decay[BFP_GPIO_LIMIT][4];   /* pull fall rise, "" not measured */
    int         n_i2c;
    bfp_i2c_t   i2c[BFP_I2C_MAX];
} bfp_record_t;

void bfp_record_init(bfp_record_t *r, const char *src, bfp_chip_t chip, unsigned pkg);

/* The panel's and the probe's step 2. `owned` is a 64-bit mask of pins the caller's board config
 * or a capability claims (O); `busy` marks every unreserved, unowned pin B (a panel is driven).
 * Owned and reserved pins are never passed to `hal`. */
void bfp_collect_pins(bfp_record_t *r, const bfp_hal_t *hal, uint64_t owned, bool busy);

/* A capability that drives or reads a GPIO claims it from its init(), before the panel collects
 * its record (after every plugin started): the panel reports it O and never touches it. */
void     bfp_claim(int gpio);
uint64_t bfp_claimed(void);

/* Step 3's classes from the decay sweep's per-pin outcome (§1.3): the sweep written to decay is the one passed, its raw values
 * go to decay_obs and its least pulled rise to the floor. The classes are u/n against BFP_DECAY_CAP_US for the quick sweep,
 * u/m/n for the full one. Fewer than BFP_DECAY_MIN_PINS measured pins write nothing and return false. */
bool bfp_decay_classes(bfp_record_t *r, const bfp_decay_obs_t *obs, int n, const bfp_decay_scan_t *scan);

/* One I2C pair's entry; false when the record already holds BFP_I2C_MAX. */
bool bfp_add_i2c(bfp_record_t *r, int sda, int scl, const uint8_t *addr, const char (*id)[8],
                 int n, bool from_driver);

/* The record as one JSON line (no newline), `{"t":"fp","v":4,...}` (src "panel": v3). Returns its length, or -1
 * when it would not fit min(n - 1, BFP_RECORD_MAX): never a truncated record. */
int bfp_format(const bfp_record_t *r, char *out, size_t n);

/* The pins string alone (§1.2), for the pins test and the panel's owned check. */
int bfp_format_pins(const bfp_record_t *r, char *out, size_t n);
