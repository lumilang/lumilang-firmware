/* The boards the backtest runs against. Owned boards from their board files
 * (the two inert ones from their comments); corpus truths from a corpus map,
 * with what it does not state (porch, polarity) set to the probe's own seed -
 * blind to porch faults, which is why the porch mutants move the truth. */
#include <string.h>

#include "board_profiles.h"
#include "sim.h"
#include "tables.h"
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
}

/* Two off-map pins carrying a divider and a rail-like reading, chosen by
 * position as test_simulate.c's synthesize() does: a board with nothing else
 * on it is easier than any real one. The rail reading (held_high 3100/3100,
 * the 2.4" board's GPIO 25) is taken as a stiff pull-up, not a hard tie: the
 * role model cannot tell them apart, and a tie would make every trial that
 * drives it a short (the backtest's rail_tie variant shows that case). */
static void add_off_map(truth_t *t)
{
    int placed = 0;
    for (int p = 48; p >= 0 && placed < 2; p--) {
        if (pl_pin_reserved(t->chip, 0, p)) continue;
        bool used = p == t->bl_pin || p == t->t_sda || p == t->t_scl
                 || p == t->t_int || p == t->led_pin;
        for (int k = 0; k < 8; k++) used |= t->sig[k] == p;
        for (int k = 0; k < 16; k++) used |= t->data[k] == p;
        for (int k = 0; k < 3; k++) used |= t->init_spi[k] == p;
        for (int k = 0; k < t->n_extra; k++) used |= t->extra[k].gpio == p;
        if (used) continue;
        t->extra[t->n_extra].gpio = p;
        t->extra[t->n_extra].role = placed == 0 ? PR_DIVIDER : PR_PULLUP;
        t->n_extra++;
        placed++;
    }
}

static void rgb_seed_physics(truth_t *t)
{
    pl_rgb_timing_t s;
    if (pl_rgb_timing(t->w, t->h, &s) == PL_RGB_TIMING_NONE) {
        return;
    }
    /* HV mode (position follows the porches) only where there is evidence
     * for it: the ST7701 4848 shifted 2 mm. A pure TCON is taken to run in DE
     * mode, where the porches move nothing - a modelling choice, marked as
     * such in the report. */
    t->hv_mode = t->needs_init;
    t->hstart = s.hsync_pulse_width + s.hsync_back_porch;
    t->vstart = s.vsync_pulse_width + s.vsync_back_porch;
    t->hsync_idle_low = s.hsync_idle_low;
    t->vsync_idle_low = s.vsync_idle_low;
    t->de_idle_high = s.de_idle_high;
    t->pclk_neg = s.pclk_active_neg;
}

static char s_sizes[PROBE_CANDIDATE_COUNT + 16][24];
static int s_nsizes;

static const char *size_text(int w, int h)
{
    if (w <= 0 || h <= 0 || s_nsizes >= (int) (sizeof(s_sizes) / sizeof(s_sizes[0]))) {
        return "";
    }
    snprintf(s_sizes[s_nsizes], sizeof(s_sizes[0]), "%dx%d", w, h);
    return s_sizes[s_nsizes++];
}

/* With a UART bridge (assumed for every corpus board: one wired to 19/20
 * must have one) native USB's pins are ordinary GPIOs - pl_native_usb_relaxed. */
static bool s3_reserved(int p)
{
    return pl_pin_reserved(PL_CHIP_S3, 0, p) && !pl_native_usb_relaxed(PL_CHIP_S3, true, p);
}

bool truth_from_candidate(const probe_candidate_t *c, pin_role_t bl_role,
                          truth_t *t)
{
    blank(t);
    t->id = c->id;
    t->prior_id = c->id;
    t->source = "corpus map, taken as the board";
    t->uart_bridge = true;        /* a map using 19/20 needs one; assumed for all */
    bool ok_s3 = true, ok_32 = true;
    for (int k = 0; k < 8; k++) {
        if (c->sig[k] < 0) continue;
        ok_s3 &= !s3_reserved(c->sig[k]);
        ok_32 &= !pl_pin_reserved(PL_CHIP_ESP32, 0, c->sig[k]);
    }
    for (int k = 0; k < c->data_width; k++) {
        if (c->data[k] < 0) continue;
        ok_s3 &= !s3_reserved(c->data[k]);
        ok_32 &= !pl_pin_reserved(PL_CHIP_ESP32, 0, c->data[k]);
    }
    if (!ok_s3 && !ok_32) {
        return false;
    }
    t->chip = ok_s3 ? PL_CHIP_S3 : PL_CHIP_ESP32;
    if (!pl_bus_drivable((pl_bus_t) c->bus, t->chip)
        || !pl_map_drivable(c->sig, c->data, c->data_width, (pl_bus_t) c->bus)) {
        return false;
    }
    t->bus = c->bus;
    t->controller = c->controller;
    t->w = c->width;
    t->h = c->height;
    if (t->bus != BUS_RGB && (t->w <= 0 || t->h <= 0)) {
        t->w = 240;
        t->h = 320;
        t->size_assumed = true;
    }
    t->no_driver = t->bus != BUS_RGB && !world_ctrl_has_driver(c->controller);
    for (int k = 0; k < 8; k++) t->sig[k] = c->sig[k];
    for (int k = 0; k < 16; k++) t->data[k] = c->data[k];
    t->data_width = c->data_width;
    for (int k = 0; k < 3; k++) t->init_spi[k] = c->init_spi[k];
    t->needs_init = pl_panel_init_kind(c->controller) == PL_PANEL_INIT_SPI3;
    t->bl_pin = c->sig[pl_backlight_slot((pl_bus_t) c->bus)];
    if (t->bl_pin < 0) {
        t->bl_pin = -1;
        t->bl_rest_lit = true;        /* no lamp control: always on */
    }
    t->bl_role = bl_role;
    t->swap_xy = c->swap_xy;
    t->mirror_x = c->mirror_x;
    t->mirror_y = c->mirror_y;
    if (t->bus == BUS_RGB) {
        rgb_seed_physics(t);
    }
    t->box_size = t->size_assumed ? "" : size_text(t->w, t->h);
    add_off_map(t);
    return true;
}

static void copy_board(truth_t *t, const char *id)
{
    const probe_candidate_t *c = rom_candidate(id);
    if (c) {
        (void) truth_from_candidate(c, PR_BL_GATE, t);
    }
}

int truths_owned(truth_t *out, int max)
{
    int n = 0;
    truth_t t;

    /* the dlc35010r board file: i80 ILI9488, wr 18 rd 48 dc 45, cs and rst tied,
     * backlight 46 high (low-side NMOS, 10k gate resistor), rgb_order bgr,
     * swap_xy true mirror_y true; FT6236 at 0x38 on 38/39, int not wired;
     * GPIO 17 a battery divider; console uart0. */
    blank(&t);
    copy_board(&t, "dlc35010r");
    t.id = "dlc35010r";
    t.source = "the dlc35010r board file";
    t.diag_mm = 89;
    t.panel_bgr = true;
    t.t_sda = 38; t.t_scl = 39; t.t_addr = 0x38; t.t_chip = "FT6236";
    t.has_touch = true;
    t.uart_bridge = true;
    t.n_extra = 0;
    t.extra[t.n_extra].gpio = 17; t.extra[t.n_extra++].role = PR_DIVIDER;
    t.box_size = "480x320";
    if (n < max) out[n++] = t;

    /* the esp32-4848s040c board file: rgb ST7701 480x480, de 18 vsync 17
     * hsync 16 pclk 21, lamp 38 high, init 39/48/47, GT911 on 19/45, UART
     * bridge. Line start 45 = the file's 8+50 less the 13 px (2 mm) the
     * recorded runs saw; HV mode, because that shift is the evidence. */
    blank(&t);
    copy_board(&t, "esp32-4848s040c");
    t.id = "esp32-4848s040c";
    t.source = "the esp32-4848s040c board file + the 2 mm in the recorded run";
    t.diag_mm = 102;
    t.hstart = 8 + 50 - 13;
    t.vstart = 8 + 20;
    t.t_sda = 19; t.t_scl = 45; t.t_addr = 0x5D; t.t_chip = "GT911";
    t.has_touch = true;
    t.uart_bridge = true;
    t.box_size = "480x480";
    if (n < max) out[n++] = t;

    /* the m5dial board file: spi GC9A01 240x240 round, sck 6 mosi 5 cs 7 dc 4
     * rst 8 backlight 9 high; FT3267 0x38 on 11/12 int 14; native USB only. */
    blank(&t);
    copy_board(&t, "m5dial");
    t.id = "m5dial";
    t.uart_bridge = false;        /* console: usb_serial_jtag */
    t.source = "the m5dial board file";
    t.w = 240; t.h = 240;
    t.diag_mm = 45;
    t.t_sda = 11; t.t_scl = 12; t.t_int = 14; t.t_addr = 0x38; t.t_chip = "FT3267";
    t.has_touch = true;
    t.box_size = "240x240";
    if (n < max) out[n++] = t;

    /* the nm-epd-420 board file: e-paper SSD1683 400x300 on spi, sck 2 mosi 1
     * cs 46 dc 4 rst 5 busy 6, no lamp; native USB only. */
    blank(&t);
    copy_board(&t, "nm-epd-420");
    t.id = "nm-epd-420";
    t.uart_bridge = false;
    t.source = "the nm-epd-420 board file";
    t.epaper = true;
    t.bl_pin = -1; t.bl_rest_lit = false;
    t.w = 400; t.h = 300;
    t.diag_mm = 107;
    t.box_size = "";
    if (n < max) out[n++] = t;

    /* the trmnl-og-75 board file: e-paper UC8179 800x480, sck 7 mosi 9 cs 44 dc 10
     * rst 38 busy 4; native USB only. */
    blank(&t);
    copy_board(&t, "trmnl-og-75");
    t.id = "trmnl-og-75";
    t.uart_bridge = false;
    t.source = "the trmnl-og-75 board file";
    t.epaper = true;
    t.bl_pin = -1; t.bl_rest_lit = false;
    t.w = 800; t.h = 480;
    t.box_size = "";
    if (n < max) out[n++] = t;

    /* the dis08070h board file (inert, read from its comments): rgb 800x480 TCON,
     * pclk 0 de 41 vsync 40 hsync 39, data [15,7,6,5,4,9,46,3,8,16,1,14,21,47,
     * 48,45], backlight 2 high - "100R into an MT9201 boost EN", measured
     * held_low/0/0 (rolemodel.h ROLE_BACKLIGHT_PINNED); timing pclk 15 MHz
     * hfp 40 hpw 48 hbp 40, vfp 1 vpw 31 vbp 13, syncs active low (idle high),
     * pclk falling; GT911 0x5D on 19/20; uart0. */
    blank(&t);
    t.id = "dis08070h";
    t.prior_id = "esp32_8048s070c";
    t.prior_differs = true;       /* the corpus says pclk 42; the board is 0 */
    t.source = "the dis08070h board file (inert file, comments)";
    t.bus = BUS_RGB;
    t.controller = "EK9716BD3";
    t.w = 800; t.h = 480;
    t.diag_mm = 178;
    int sig08[8] = {41, 40, 39, 0, 2, -1, -1, -1};
    int d08[16] = {15, 7, 6, 5, 4, 9, 46, 3, 8, 16, 1, 14, 21, 47, 48, 45};
    memcpy(t.sig, sig08, sizeof(sig08));
    memcpy(t.data, d08, sizeof(d08));
    t.data_width = 16;
    t.bl_pin = 2; t.bl_role = PR_BL_PINNED;
    t.hv_mode = false;            /* a pure TCON: DE mode (see rgb_seed_physics) */
    t.hstart = 48 + 40; t.vstart = 31 + 13;
    t.pos_tol = 8;
    t.hsync_idle_low = false; t.vsync_idle_low = false;
    t.pclk_neg = true;
    t.t_sda = 19; t.t_scl = 20; t.t_addr = 0x5D; t.t_chip = "GT911";
    t.has_touch = true;
    t.uart_bridge = true;
    t.box_size = "800x480";
    if (n < max) out[n++] = t;

    /* the dis03024h board file (inert, comments): spi ILI9341V 240x320, sck 14
     * mosi 13 cs 15 dc 2 rst tied, backlight 27 high (2N7002, 10k pull-down);
     * XPT2046 resistive on spi - no I2C part; classic ESP32; uart0. */
    blank(&t);
    t.id = "dis03024h";
    t.prior_id = "esp32_2432s024";
    t.source = "the dis03024h board file (inert file, comments)";
    t.chip = PL_CHIP_ESP32;
    t.bus = BUS_SPI;
    t.controller = "ILI9341V";
    t.w = 240; t.h = 320;
    t.diag_mm = 61;
    int sig03[8] = {14, 13, -2, 15, 2, -2, 27, -1};
    memcpy(t.sig, sig03, sizeof(sig03));
    t.bl_pin = 27; t.bl_role = PR_BL_GATE;
    t.uart_bridge = true;
    t.has_touch = true;
    t.box_size = "240x320";
    add_off_map(&t);
    if (n < max) out[n++] = t;
    return n;
}

/* @req HW-79. A hypothesis, not the measured board: the 2026-10-13 transcript's board
 * modelled as a LilyGO T-Display-S3 Touch whose LCD and CST816 hang off GPIO 15
 * (LilyGO README; arduino-esp32 variant LCD_POWER_ON). The transcript itself is
 * mixed evidence for this (38-48 read held high); the owner has not confirmed the board. */
bool truth_rail_board(const char *id, truth_t *truth)
{
    const probe_candidate_t *candidate = rom_candidate("lilygo_t_display_s3");
    bool bus = !strcmp(id, "t_display_s3_rail_bus");
    if ((strcmp(id, "t_display_s3_rail_hypothesis") && !bus) || !candidate || !truth_from_candidate(candidate, PR_BL_GATE, truth)) {
        return false;
    }
    truth->id = id;
    truth->source = "a hypothesis for the 2026-10-13 transcript's board: corpus pins, LilyGO's pin_config.h";
    truth->rail_pin = 15;
    truth->rail_level = 1;
    truth->diag_mm = 48;
    truth->t_sda = 18; truth->t_scl = 17; truth->t_int = 16; truth->t_addr = 0x15; truth->t_chip = "CST816";
    truth->has_touch = true;
    truth->uart_bridge = false;
    truth->n_extra = 0;
    truth->extra[truth->n_extra].gpio = 15;           /* the switch's gate behind a pull-down: 'pulled', as measured */
    truth->extra[truth->n_extra++].role = PR_BL_GATE;
    truth->i2c_model = bus;   /* @req HW-80: the same board with its touch pair as a bit-level bus */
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
        {"i2c_flaky", "CST816", 18, 17, 0x15, 2, 0, 0, false, true, false, false, false},
        {"i2c_any", "CST816", 18, 17, 0x15, 2, 0, 0, false, false, true, false, false},
        {"i2c_stuck", "CST816", 18, 17, 0x15, 2, 0, 0, true, false, false, false, false},
        {"i2c_clamped", "CST816", 18, 17, 0x15, 2, 0, 0, false, false, false, false, true},
        {"i2c_empty", "", 18, 17, -1, 2, 0, 0, false, false, false, false, false},
        {"i2c_pca9554", "PCA9554", 8, 9, 0x20, 2, 0, 0, false, false, false, false, false},
        {"i2c_aw9523", "AW9523", 6, 5, 0x58, 2, 0, 0, false, false, false, false, false},
        {"i2c_ch422g", "CH422G", 8, 9, -1, 2, 0, 0, false, false, false, false, false},
    };
    for (size_t index = 0; index < sizeof CASES / sizeof CASES[0]; index++) {
        if (strcmp(id, CASES[index].id)) {
            continue;
        }
        modelled_bus(truth, CASES[index].id, "a scan case for the modelled bus", CASES[index].chip, CASES[index].sda,
                     CASES[index].scl, CASES[index].address);
        truth->i2c_rise_us = CASES[index].rise_us;
        truth->i2c_stretch_us = CASES[index].stretch_us;
        truth->i2c_hold_clocks = CASES[index].hold_clocks;
        truth->i2c_stuck_sda = CASES[index].stuck;
        truth->i2c_flaky = CASES[index].flaky;
        truth->i2c_any_address = CASES[index].any;
        truth->i2c_no_pullups = CASES[index].no_pullups;
        truth->rail_pin = CASES[index].rail_off ? 15 : -1;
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
        {"exp_ch422g", "CH422G", "CST816", -1, 0x15, 3, -1, -1, 0, 0},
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

const char *truths_skipped_owned(void)
{
    return "waveshare-p4-7b (ESP32-P4, MIPI-DSI: no bus the probe drives, HW-29)";
}
