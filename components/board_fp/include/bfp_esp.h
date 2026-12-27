/* @req HW-34 @req HW-37
 * The record's ESP-IDF half: the silicon read, and the only code that touches a pin for it. */
#pragma once

#include "board_fp.h"
#include "esp_adc/adc_oneshot.h"

bfp_chip_t bfp_esp_chip(void);

/* bfp_record_init() plus step 1 (§1.5): chip, revision, package, eFuse block revision, strap
 * word, reset reason, flash JEDEC id and physical size, PSRAM from eFuse or the mode register.
 * Nothing here is read from the build. `con` is the caller's: only its console reader knows. */
void bfp_esp_silicon(bfp_record_t *r, const char *src);

/* Three of its fields alone, for the probe's `board` line. */
void bfp_esp_flash_id(int *mfr, int *dev);   /* JEDEC bytes, BFP_NULL when the id read failed */
int  bfp_esp_strap(void);                    /* the strap word latched at reset */
int  bfp_esp_reset_reason(void);             /* ROM reset reason of core 0 */

/* The pin primitives, shared with the probe's own observer (probe/main/pins.c). The level
 * under the pulls asked for (both off: floating), watched 24 ms for movement; -1 unusable. */
int  bfp_esp_read_level(int gpio, bool up, bool down, bool *moved);
int  bfp_esp_read_pull(int gpio, bool up, bool *moved);   /* one pull, the other off */
void bfp_esp_release(int gpio);

/* An ADC unit handle, from whoever owns the units in this firmware. */
typedef bool (*bfp_adc_unit_fn)(adc_unit_t unit, adc_oneshot_unit_handle_t *out);

/* @req HW-12. The one ADC read path, the pull held during conversion; -1 unread or above every rail. */
int board_fingerprint_read_millivolts(int gpio, bool up, bool down, bfp_adc_unit_fn unit_of);
/* The calibration a unit (0, 1) was read with, NULL before its first reading. */
const char *board_fingerprint_adc_scheme(int unit);

typedef struct {
    bool seen;
    int  raw, millivolts;
} board_fingerprint_above_rail_t;
/* The last conversion a unit refused for coming back above any supply, so a caller can say it once. */
bool board_fingerprint_adc_above_rail(int unit, board_fingerprint_above_rail_t *out);

/* The firmware's one owner of the ADC unit handles: a second adc_oneshot_new_unit() is refused
 * by the driver. False when the unit could not be acquired (not retried). @req HW-12 */
bool bfp_adc_unit(adc_unit_t unit, adc_oneshot_unit_handle_t *out);

/* A HAL over the primitives above; bfp_esp_hal_done() gives the ADC units back. */
const bfp_hal_t *bfp_esp_hal(void);
void bfp_esp_hal_done(void);
