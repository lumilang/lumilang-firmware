/* @req DEV-29
 *
 * GPIOs a setup line may not give the panel, per chip; pure, for the host test.
 * Reserved: the chip's own flash/PSRAM pins and numbers it lacks (driving one
 * stalls the CPU on its next cache miss: a boot loop). A strap is refused only
 * over MQTT and only when the stored configuration did not drive it already:
 * real boards wire panels to straps (dlc35010r dc on 45, 4848S040 pclk on 0).
 */
#pragma once

#include <stdbool.h>

typedef enum { SETUP_CHIP_NONE, SETUP_CHIP_ESP32, SETUP_CHIP_S2, SETUP_CHIP_S3, SETUP_CHIP_C3,
               SETUP_CHIP_P4 } setup_chip_t;

typedef struct {
    int max;                 /* highest GPIO; -1: no table (host) */
    int gap_lo, gap_hi;      /* numbers not bonded out */
    int bus_lo, bus_hi;      /* the flash (and PSRAM) bus */
    int ext_lo, ext_hi;      /* more of it: octal on S3, PSRAM on a classic ESP32 */
    unsigned long long strap;
} setup_chip_pins_t;

static inline setup_chip_pins_t setup_chip_pins(setup_chip_t chip)
{
    static const setup_chip_pins_t T[] = {
        [SETUP_CHIP_NONE]  = {-1, -1, -1, -1, -1, -1, -1, 0},
        [SETUP_CHIP_ESP32] = {39, -1, -1, 6, 11, 16, 17, 1ULL << 0 | 1ULL << 2 | 1ULL << 5 | 1ULL << 12 | 1ULL << 15},
        [SETUP_CHIP_S2]    = {46, 22, 25, 26, 32, -1, -1, 1ULL << 0 | 1ULL << 3 | 1ULL << 45 | 1ULL << 46},
        [SETUP_CHIP_S3]    = {48, 22, 25, 26, 32, 33, 37, 1ULL << 0 | 1ULL << 3 | 1ULL << 45 | 1ULL << 46},
        [SETUP_CHIP_C3]    = {21, -1, -1, 12, 17, -1, -1, 1ULL << 2 | 1ULL << 8 | 1ULL << 9},
        [SETUP_CHIP_P4]    = {54, -1, -1, -1, -1, -1, -1, 0x1FULL << 34},
    };
    return T[chip];
}

/* Why `gpio` is not the panel's, or NULL. `ext`: the octal (S3) or PSRAM (ESP32) half is in use. */
static inline const char *setup_pin_reserved(setup_chip_t chip, bool ext, int gpio)
{
    setup_chip_pins_t p = setup_chip_pins(chip);
    if (p.max < 0) {
        return NULL;
    }
    if (gpio > p.max || (gpio >= p.gap_lo && gpio <= p.gap_hi)) {
        return "not a GPIO on this chip";
    }
    if (gpio >= p.bus_lo && gpio <= p.bus_hi) {
        return "the chip's own flash bus";
    }
    return ext && gpio >= p.ext_lo && gpio <= p.ext_hi ? "the chip's own PSRAM bus" : NULL;
}

static inline bool setup_pin_strap(setup_chip_t chip, int gpio)
{
    return gpio >= 0 && gpio < 64 && (setup_chip_pins(chip).strap >> gpio & 1);
}
