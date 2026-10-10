/* @req HW-34 @req HW-37
 * A board's fingerprint record v1 (probe/FINGERPRINT.md §1), shared by probe/ and panel/.
 * This header and bfp_core.c are portable C: no ESP-IDF header, so a host test drives them.
 * bfp_esp.c reads the silicon and is the only part that touches a pin. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define BFP_RECORD_MAX  1536   /* serialised, every chip family, every section */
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

const char *bfp_chip_name(bfp_chip_t chip);           /* "ESP32-S3"; NULL when unknown */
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
    int  (*read_mv)(void *ctx, int gpio);                          /* -1: no ADC reading */
    void (*release)(void *ctx, int gpio);                          /* plain input, no pull */
} bfp_hal_t;

/* Measures one pin through `hal` (pull-up, ADC, pull-down, ADC, release) and returns its class:
 * 'F' free 'H' held_high 'L' held_low 'A' analog 'X' active 'U' unstable, 'N' no reading.
 * Exactly the probe's probe_pin_observe_ex() verdicts, because that function calls this. */
char bfp_observe(const bfp_hal_t *hal, int gpio, bfp_reading_t *out);

/* ---- the record ------------------------------------------------------- */

typedef struct {
    char   cls;                  /* 0: not on this chip; else F H L A X U O R B N */
    int8_t up, dn;               /* 0/1, -1 not read */
    int8_t mvu, mvd;             /* hundreds of mV 0..31, -1 none */
} bfp_pin_t;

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
    bool        decay_is_quick;              /* decay holds the quick sweep's classes (u and n only) */
    bool        have_decay_quick;            /* decay is the full sweep and decay_quick the same boot's quick one */
    int         temp_dc, temp_dc_quick;      /* die temperature, tenths of a degree, when each sweep began */
    int         scan;                        /* the fpscan lines' sid this decay was taken in; 0 none */
    bfp_pin_t   pins[BFP_GPIO_LIMIT];
    char        decay[BFP_GPIO_LIMIT][4];   /* pull fall rise, "" not measured */
    char        decay_quick[BFP_GPIO_LIMIT][4];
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

/* Step 3's classes from the decay sweep's per-pin outcome (§1.3). `quick` writes the quick sweep's: u/n against
 * BFP_DECAY_CAP_US. The full sweep goes to decay, with m; the quick one to decay_quick when decay already holds a
 * full sweep, else to decay with decay_is_quick. Fewer than BFP_DECAY_MIN_PINS measured pins write nothing and
 * return false. */
typedef struct {
    int     gpio;
    bool    declined;            /* a strap hazard kept it out */
    int32_t rise_pu;             /* least pulled-rise count over the trials; < 0 never rose */
    int32_t fall_us, rise_us;    /* least floating crossing over the trials; < 0 none */
} bfp_decay_obs_t;
bool bfp_decay_classes(bfp_record_t *r, const bfp_decay_obs_t *obs, int n, bool quick);

/* One I2C pair's entry; false when the record already holds BFP_I2C_MAX. */
bool bfp_add_i2c(bfp_record_t *r, int sda, int scl, const uint8_t *addr, const char (*id)[8],
                 int n, bool from_driver);

/* The record as one JSON line (no newline), `{"t":"fp","v":1,...}`. Returns its length, or -1
 * when it would not fit min(n - 1, BFP_RECORD_MAX): never a truncated record. */
int bfp_format(const bfp_record_t *r, char *out, size_t n);

/* The pins string alone (§1.2), for the pins test and the panel's owned check. */
int bfp_format_pins(const bfp_record_t *r, char *out, size_t n);
