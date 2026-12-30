/* The boards the console tests run against, written out here: the probe holds no board table to take them from. */
#include <stdlib.h>
#include <string.h>

#include "panel_map.h"
#include "sim.h"
#include "truths.h"

static void blank(truth_t *t)
{
    memset(t, 0, sizeof(*t));
    for (int i = 0; i < 8; i++) t->sig[i] = -1;
    for (int i = 0; i < 16; i++) t->data[i] = -1;
    for (int i = 0; i < 3; i++) t->init_spi[i] = -1;
    t->bl_pin = -1;
    t->bl_active = 1;
    t->bl_role = PR_BL_GATE;
    t->led_pin = -1;
    t->t_sda = t->t_scl = t->t_int = -1;
    t->t_addr = -1;
    t->pos_tol = 2;
    t->pclk_min = 4 * 1000 * 1000;
    t->pclk_max = 20 * 1000 * 1000;
    t->box_size = "";
    t->chip = PL_CHIP_S3;
    t->rail_pin = -1;
    t->expander_power_pin = t->expander_latch_pin = t->touch_reset = -1;
    t->silicon = (typeof(t->silicon)) {.revision = 2, .block = 104, .strap = 8, .flash_megabytes = 16, .flash_maker = 0xEF,
                                       .flash_device = 0x4018, .psram_megabytes = 8, .cpu_megahertz = 160, .psram_mode = "oct",
                                       .psram_source = "efuse"};
}

/* @req HW-79. A hypothesis, not the measured board: the 2026-10-13 transcript's board
 * modelled as a LilyGO T-Display-S3 Touch whose LCD and CST816 hang off GPIO 15
 * (LilyGO README; arduino-esp32 variant LCD_POWER_ON). Its map as LilyGO's pin_config.h states it. */
bool truth_rail_board(const char *id, truth_t *truth)
{
    static const int SIG[8] = {8, 9, 7, 6, 5, 38, -1, -1}, DATA[8] = {39, 40, 41, 42, 45, 46, 47, 48};
    bool usb = !strcmp(id, "t_display_s3_native_usb");
    bool bridge = !strcmp(id, "t_display_s3_uart_bridge");
    bool bus = usb || bridge || !strcmp(id, "t_display_s3_rail_bus");
    bool always_on = !strcmp(id, "t_display_s3_lamp_on"), active_low = !strcmp(id, "t_display_s3_lamp_low");   /* @req HW-86 */
    bool serial = !strcmp(id, "t_spi_colour");   /* @req HW-136: the same glass on a serial bus, for the byte-order flag */
    if (strcmp(id, "t_display_s3_rail_hypothesis") && !bus && !always_on && !active_low && !serial) {
        return false;
    }
    blank(truth);
    truth->id = id;
    truth->prior_id = "lilygo_t_display_s3";
    truth->source = "a hypothesis for the 2026-10-13 transcript's board: LilyGO's pin_config.h";
    truth->bus = BUS_I80;
    truth->controller = "ST7789";
    truth->w = 170;
    truth->h = 320;
    truth->box_size = "170x320";
    memcpy(truth->sig, SIG, sizeof SIG);
    memcpy(truth->data, DATA, sizeof DATA);
    truth->data_width = 8;
    if (serial) {
        static const int SERIAL_SIGNALS[8] = {8, 9, -1, 6, 7, 5, 38, -1};
        truth->bus = BUS_SPI;
        truth->data_width = 0;
        memcpy(truth->sig, SERIAL_SIGNALS, sizeof SERIAL_SIGNALS);
        memset(truth->data, -1, sizeof truth->data);
    }
    truth->bl_pin = always_on ? -1 : 38;
    truth->bl_rest_lit = always_on;   /* lit whatever any pin does */
    truth->bl_active = active_low ? 0 : 1;
    truth->rail_pin = 15;
    truth->rail_level = 1;
    truth->diag_mm = 48;
    truth->t_sda = 18; truth->t_scl = 17; truth->t_int = 16; truth->t_addr = 0x15; truth->t_chip = "CST816";
    truth->has_touch = true;
    truth->extra[truth->n_extra].gpio = 15;           /* the switch's gate behind a pull-down: 'pulled', as measured */
    truth->extra[truth->n_extra++].role = PR_BL_GATE;
    truth->uart_bridge = bridge;   /* @req HW-80: USB-C behind a UART bridge: 19/20 are free to scan */
    truth->native_usb = usb;   /* @req HW-80: the same board, its console on the chip's own USB */
    truth->i2c_model = bus;   /* @req HW-80: the same board with its touch pair as a bit-level bus */
    return true;
}

static void add_role(truth_t *truth, int gpio, pin_role_t role);

/* @req HW-107. The rail board's wiring moved to pins a P4 may drive: 14-19 are its C6 link. */
bool truth_esp32p4_rail_board(const char *id, truth_t *truth)
{
    if (strcmp(id, "t_display_p4_rail") || !truth_rail_board("t_display_s3_rail_hypothesis", truth)) {
        return false;
    }
    truth->id = id;
    truth->rail_pin = 20;
    truth->t_sda = 7;
    truth->t_scl = 8;
    truth->t_int = 23;   /* clear of the selects the touch cases drive (21, 22) */
    truth->extra[truth->n_extra - 1].gpio = 20;
    return true;
}

/* @req HW-116. An S3 on the XIAO base: an e-paper's chip select on 44 and a power enable on 43 (Seeed EE04), behind a UART bridge,
 * native USB alone, native USB with 44 tied to the rail (a load that wins against 5 mA), or native USB and a bridge line 100 ms in. */
bool truth_console_pins_case(const char *id, truth_t *truth)
{
    if (!strcmp(id, "t_bare_s3")) {   /* nothing on any pin: any map is driven, for the call streams of tools/lcdgolden.py */
        blank(truth);
        truth->id = id;
        truth->source = "an S3 with nothing connected";
        return true;
    }
    bool bridge = !strcmp(id, "t_epd_bridge"), loaded = !strcmp(id, "t_epd_usb_loaded"), late = !strcmp(id, "t_epd_usb_then_bridge");
    if (!bridge && !loaded && !late && strcmp(id, "t_epd_usb")) {
        return false;
    }
    blank(truth);
    truth->id = id;
    truth->source = "an S3 with a UART0 pair used as a chip select and a power enable (the Seeed EE04 family)";
    truth->uart_bridge = bridge || late;
    truth->native_usb = !bridge;
    truth->uart_late_ms = late ? 100 : 0;
    add_role(truth, 43, PR_RESET);
    add_role(truth, 44, loaded ? PR_RAIL : PR_CS);
    return true;
}

/* A truth with only a touch pair, modelled bit by bit (HW-80). */
static void modelled_bus(truth_t *truth, const char *id, const char *source, const char *chip, int sda, int scl, int address)
{
    blank(truth);
    truth->id = id;
    truth->source = source;
    truth->t_chip = chip;
    truth->t_sda = sda;
    truth->t_scl = scl;
    truth->t_addr = address;
    truth->i2c_model = true;
    truth->rail_level = 1;
}

/* @req HW-80. Scan cases on a modelled bus: a part with an identity, and every way a
 * pair can look like a bus without being one. */
bool truth_i2c_case(const char *id, truth_t *truth)
{
    static const struct {
        const char *id, *chip;
        int sda, scl, address, rise_us, stretch_us, hold_clocks;
        bool stuck, flaky, any, no_pullups, rail_off;
    } CASES[] = {
        {"i2c_midbyte", "CST816", 18, 17, 0x15, 2, 0, 5, false, false, false, false, false},
        {"i2c_cst816", "CST816", 18, 17, 0x15, 2, 0, 0, false, false, false, false, false},
        {"i2c_gt911", "GT911", 8, 9, 0x5D, 2, 0, 0, false, false, false, false, false},
        {"i2c_internal", "CST816", 18, 17, 0x15, 40, 0, 0, false, false, false, true, false},
        {"i2c_slow", "CST816", 18, 17, 0x15, 150, 0, 0, false, false, false, false, false},
        {"i2c_stretch", "FT6236", 18, 17, 0x38, 2, 3000, 0, false, false, false, false, false},
        {"i2c_aht20", "AHT20", 18, 17, 0x38, 2, 0, 0, false, false, false, false, false},
        {"i2c_eeprom", "EEPROM", 18, 17, 0x50, 2, 0, 0, false, false, false, false, false},
        {"i2c_ft6236", "FT6236", 18, 17, 0x38, 2, 0, 0, false, false, false, false, false},
        {"i2c_pcf8574a", "PCF8574A", 18, 17, 0x38, 2, 0, 0, false, false, false, false, false},
        {"i2c_flaky", "CST816", 18, 17, 0x15, 2, 0, 0, false, true, false, false, false},
        {"i2c_dense", "ST7123", 18, 17, 0x55, 2, 0, 0, false, false, false, false, false},
        {"i2c_any", "CST816", 18, 17, 0x15, 2, 0, 0, false, false, true, false, false},
        {"i2c_stuck", "CST816", 18, 17, 0x15, 2, 0, 0, true, false, false, false, false},
        {"i2c_clamped", "CST816", 18, 17, 0x15, 2, 0, 0, false, false, false, false, true},
        {"i2c_empty", "", 18, 17, -1, 2, 0, 0, false, false, false, false, false},
        {"i2c_pca9554", "PCA9554", 8, 9, 0x20, 2, 0, 0, false, false, false, false, false},
        {"i2c_aw9523", "AW9523", 6, 5, 0x58, 2, 0, 0, false, false, false, false, false},
        {"i2c_m5pm1", "M5PM1", 8, 9, 0x6E, 2, 0, 0, false, false, false, false, false},
        {"i2c_ch422g", "CH422G", 8, 9, -1, 2, 0, 0, false, false, false, false, false},
        {"i2c_s3_straps", "CST816", 3, 46, 0x15, 2, 0, 0, false, false, false, false, false},
        {"i2c_esp32_strap", "CST816", 12, 13, 0x15, 2, 0, 0, false, false, false, false, false},
        {"i2c_axp192", "AXP192", 18, 17, 0x34, 2, 0, 0, false, false, false, false, false},   /* @req PWR-12 */
        {"i2c_axp202", "AXP202", 18, 17, 0x35, 2, 0, 0, false, false, false, false, false},
        {"i2c_axp2101", "AXP2101", 18, 17, 0x34, 2, 0, 0, false, false, false, false, false},
    };
    /* The Tab5's system bus: ES8388, RX8130, a camera, ES7210, INA226, two PI4IOE5V6408, the ST7123 touch, BMI270. */
    static const uint8_t DENSE[] = {0x10, 0x32, 0x36, 0x40, 0x41, 0x43, 0x44, 0x68};
    for (size_t index = 0; index < sizeof CASES / sizeof CASES[0]; index++) {
        if (strcmp(id, CASES[index].id)) {
            continue;
        }
        modelled_bus(truth, CASES[index].id, "a scan case for the modelled bus", CASES[index].chip, CASES[index].sda,
                     CASES[index].scl, CASES[index].address);
        truth->chip = strcmp(id, "i2c_esp32_strap") ? truth->chip : PL_CHIP_ESP32;   /* @req HW-12 */
        truth->i2c_rise_us = CASES[index].rise_us;
        truth->i2c_stretch_us = CASES[index].stretch_us;
        truth->i2c_hold_clocks = CASES[index].hold_clocks;
        truth->i2c_stuck_sda = CASES[index].stuck;
        truth->i2c_flaky = CASES[index].flaky;
        truth->i2c_any_address = CASES[index].any;
        truth->i2c_no_pullups = CASES[index].no_pullups;
        truth->rail_pin = CASES[index].rail_off ? 15 : -1;
        truth->i2c_also = strcmp(id, "i2c_dense") ? NULL : DENSE;
        truth->i2c_also_count = strcmp(id, "i2c_dense") ? 0 : sizeof DENSE;
        return true;
    }
    return false;
}

/* @req HW-84 @req HW-85. A touch part behind an expander's power pin, or held in reset on a GPIO. */
bool truth_expander_case(const char *id, truth_t *truth)
{
    static const struct {
        const char *id, *expander, *touch;
        int address, touch_address, power_pin, latch_pin, reset;
        unsigned driven, levels;
    } CASES[] = {
        {"exp_tca9554", "PCA9554", "CST816", 0x20, 0x15, 2, 5, -1, 1u << 6, 0},
        {"exp_tca9555", "TCA9555", "CST816", 0x21, 0x15, 9, -1, -1, 0, 0},
        {"exp_aw9523", "AW9523", "CST816", 0x58, 0x15, 9, -1, -1, 0, 0},
        {"exp_mcp23017", "MCP23017", "CST816", 0x20, 0x15, 9, -1, -1, 0, 0},   /* the e-radionica Inkplate 10 v1.0's first expander */
        {"exp_ch422g", "CH422G", "CST816", -1, 0x15, 3, -1, -1, 0, 0},
        {"exp_ch422g_gt911", "CH422G", "GT911", -1, 0x5D, -1, -1, -1, 0, 0},   /* three corpus boards share a bus so */
        {"exp_ft_pca9554", "PCA9554", "FT6236", 0x20, 0x38, -1, -1, -1, 0, 0},
        {"exp_pi4ioe", "PI4IOE5V6408", "CST816", 0x43, 0x15, 5, -1, -1, 1u << 6, 1u << 6},   /* the Tab5's 0x43 */
        {"rst_gt911", NULL, "GT911", -1, 0x5D, -1, -1, 21, 0, 0},
    };
    size_t index = 0, count = sizeof CASES / sizeof CASES[0];
    while (index < count && strcmp(id, CASES[index].id)) {
        index++;
    }
    if (index == count) {
        return false;
    }
    modelled_bus(truth, CASES[index].id, "an expander or reset case for the modelled bus", CASES[index].touch, 8, 9,
                 CASES[index].touch_address);
    truth->t_int = 16;
    truth->i2c_rise_us = 2;
    truth->expander_chip = CASES[index].expander;
    truth->expander_address = CASES[index].address;
    truth->expander_power_pin = CASES[index].power_pin;
    truth->expander_power_level = 1;
    truth->expander_latch_pin = CASES[index].latch_pin;
    truth->expander_driven = CASES[index].driven;
    truth->expander_driven_levels = CASES[index].levels;
    truth->touch_reset = CASES[index].reset;
    return true;
}

static void add_role(truth_t *truth, int gpio, pin_role_t role)
{
    if (truth->n_extra >= (int) (sizeof truth->extra / sizeof truth->extra[0])) {
        abort();   /* sim.h sizes extra[] to the largest profile */
    }
    truth->extra[truth->n_extra].gpio = gpio;
    truth->extra[truth->n_extra++].role = role;
}

/* @req HW-34. The golden records' boards (lumilang-tools packages/board-fingerprint/fixtures/golden/), each read as the page
 * reads it: `backtest golden ID`. */
bool truth_fingerprint_profile(const char *id, truth_t *truth)
{
    if (!strcmp(id, "fp_esp32_classic")) {
        static const int HELD_HIGH[] = {5, 12, 13, 14, 19, 23, 25, 32};
        blank(truth);
        truth->source = "modelled on DEV session 35984978's ESP32 classic rev 1.1, 4 MB, no PSRAM, behind a CH340";
        truth->chip = PL_CHIP_ESP32;
        truth->uart_bridge = true;
        truth->silicon = (typeof(truth->silicon)) {.revision = 101, .strap = 19, .flash_megabytes = 4, .flash_maker = 0x5E,
                                                   .flash_device = 0x4016, .cpu_megahertz = 160, .psram_source = "none"};
        truth->t_sda = 21;   /* pulled-up I2C lines with nothing on them */
        truth->t_scl = 22;
        for (size_t index = 0; index < sizeof HELD_HIGH / sizeof HELD_HIGH[0]; index++) {
            add_role(truth, HELD_HIGH[index], PR_PULLUP);
        }
        add_role(truth, 26, PR_BL_GATE);
        add_role(truth, 27, PR_CS);
    } else if (!strcmp(id, "fp_t_display_s3")) {
        truth_rail_board("t_display_s3_rail_bus", truth);   /* rail off: the touch pair clamps into its dead net */
        add_role(truth, 4, PR_DIVIDER);                       /* the battery divider LilyGO puts on GPIO 4 */
    } else if (!strcmp(id, "fp_gt911_s3")) {
        truth_i2c_case("i2c_gt911", truth);
        truth->bl_pin = 38;
        add_role(truth, 2, PR_LED);
    } else if (!strcmp(id, "desk_st7789_s3")) {   /* @req WEB-111: the glass tools/owner_flows/desk.js's setup line describes */
        static const int SIGNALS[8] = {10, 11, 12, 46, 4, 5, 38, -1};
        truth_i2c_case("i2c_gt911", truth);
        truth->bus = BUS_SPI;
        truth->controller = "ST7789";
        truth->w = 320;
        truth->h = 240;
        memcpy(truth->sig, SIGNALS, sizeof SIGNALS);
        truth->bl_pin = 38;
        truth->diag_mm = 61;
        truth->has_touch = true;
    } else if (!strcmp(id, "fp_expander_s3")) {
        truth_expander_case("exp_tca9554", truth);
    } else {
        return false;
    }
    truth->id = id;
    return true;
}
