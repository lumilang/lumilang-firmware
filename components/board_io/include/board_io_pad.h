/* @req HW-8. The drive strength a pad has at reset, which the panel firmware runs every output at because it never sets one:
 * the probe goes back to these after its gentle drive. As IDF's gpio_drive_cap_t (0 to 3: about 5, 10, 20, 40 mA, nominal: an ESP32's pads on
 * VDD_SDIO, GPIO6-11, 16 and 17, source half as much at the strongest setting, 20 mA for 40, table 5-3).
 * Sources: ESP32 datasheet 5.3 table IO_MUX, ESP32-S3 2.2 note 5, ESP32-C3 2.5 note 4, ESP32-P4 0.7 (pre-release) note 3. No ESP-IDF call here. */
#pragma once

#define BOARD_IO_PAD_GENTLE 0
#define BOARD_IO_PAD_I2C 1   /* the probe's I2C lines, 10 mA: room for a part that needs a low under 0.4 V */

static inline int board_io_pad_default(int gpio)
{
#if CONFIG_IDF_TARGET_ESP32S3
    return gpio == 17 || gpio == 18 ? 1 : gpio == 19 || gpio == 20 ? 3 : 2;
#elif CONFIG_IDF_TARGET_ESP32C3
    return gpio >= 2 && gpio <= 5 ? 1 : gpio == 18 || gpio == 19 ? 3 : 2;
#elif CONFIG_IDF_TARGET_ESP32P4
    return gpio == 24 || gpio == 25 ? 3 : 2;
#else
    (void) gpio;
    return 2;
#endif
}
