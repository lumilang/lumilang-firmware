/* The world model. Pads answer from rolemodel.h's calibrated readings,
 * inverted into pull and ADC levels so pins.c's real classifier runs on them.
 * The glass answers from PROBING.md's panel physics (6, 6.1, 6.2 and
 * research/rgb-st7701-init-requirement.md), never from the probe's correction
 * code.
 * Glass-dependent physics (HV/DE mode, line start, clock edge) is a truth field. */
#include <stdarg.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>

#include "panel_map.h"
#include "rolemodel.h"
#include "sim.h"

truth_t T;
safety_t g_safety;

static pin_role_t s_role[64];
static bool s_touching;
static bool s_ctrl_init;          /* the panel controller holds an init */
static int s_tap_x = -1, s_tap_y = -1, s_tap_left;

/* ---- the 3-wire init decoder: what an ST7701 actually receives ----------- */
static struct { int cs, sck, sda; int bits, word; bool got_slpout, got_dispon; } s_3w;

static void decode_3wire(int gpio)
{
    if (T.init_spi[0] < 0) {
        return;
    }
    int cs = world_pad_level(T.init_spi[0]);
    int sck = world_pad_level(T.init_spi[1]);
    int sda = world_pad_level(T.init_spi[2]);
    /* Only a line the probe is actually driving carries anything. */
    bool driven = g_gpio.mode[T.init_spi[0]] != GM_INPUT
               && g_gpio.mode[T.init_spi[1]] != GM_INPUT
               && g_gpio.mode[T.init_spi[2]] != GM_INPUT;
    (void) gpio;
    if (!driven || cs) {
        s_3w.bits = 0;
        s_3w.word = 0;
    } else if (sck && !s_3w.sck) {            /* sampled on SCK rising */
        s_3w.word = (s_3w.word << 1) | (sda & 1);
        if (++s_3w.bits == 9) {
            bool data = (s_3w.word >> 8) & 1;
            int v = s_3w.word & 0xFF;
            if (!data && v == 0x11) {
                s_3w.got_slpout = true;
            }
            if (!data && v == 0x29) {
                s_3w.got_dispon = true;
            }
            s_3w.bits = 0;
            s_3w.word = 0;
        }
    }
    s_3w.cs = cs;
    s_3w.sck = sck;
    s_3w.sda = sda;
    if (s_3w.got_slpout && s_3w.got_dispon && !s_ctrl_init) {
        s_ctrl_init = true;
        sim_note("world", "controller initialised over its 3-wire bus");
    }
}

/* ---- reset ---------------------------------------------------------------- */
static void set_role(int g, pin_role_t r)
{
    if (g >= 0 && g < 64 && s_role[g] == PR_FREE) {
        s_role[g] = r;
    }
}

/* @req HW-85. A touch part held in reset drives nothing on INT. */
static pin_role_t interrupt_role(void)
{
    return T.touch_reset >= 0 ? PR_FREE : PR_OUTPUT;
}

static void buttons_from_environment(void);

void world_reset(const truth_t *t)
{
    T = *t;
    g_lcd_have_last = false;
    memset(s_role, 0, sizeof(s_role));
    memset(&s_3w, 0, sizeof(s_3w));
    memset(&g_safety, 0, sizeof(g_safety));
    s_touching = false;
    s_tap_left = 0;
    buttons_from_environment();
    s_ctrl_init = T.init_retained;
    simhw_reset();
    /* Specific roles first; a pin claimed twice keeps the first. */
    set_role(T.bl_pin, T.bl_role);
    set_role(T.led_pin, PR_LED);
    set_role(T.t_sda, T.i2c_no_pullups ? PR_FREE : PR_I2C);
    set_role(T.t_scl, T.i2c_no_pullups ? PR_FREE : PR_I2C);
    i2cbus_reset();
    set_role(T.t_int, interrupt_role());
    for (int i = 0; i < T.n_extra; i++) {
        set_role(T.extra[i].gpio, T.extra[i].role);
    }
    if (T.bus == BUS_SPI) {
        set_role(T.sig[3], PR_CS);
        set_role(T.sig[5], PR_RESET);
        if (T.epaper) {
            set_role(T.sig[7], PR_OUTPUT_LOW);  /* BUSY: the panel's output */
        }
        set_role(T.sig[0], PR_BUS);
        set_role(T.sig[1], PR_BUS);
        set_role(T.sig[2], PR_BUS);
        set_role(T.sig[4], PR_BUS);
    } else if (T.bus == BUS_I80) {
        set_role(T.sig[3], PR_CS);
        set_role(T.sig[4], PR_RESET);
        set_role(T.sig[0], PR_BUS);
        set_role(T.sig[1], PR_BUS);
        set_role(T.sig[2], PR_BUS);
    } else if (T.bus == BUS_RGB) {
        for (int k = 0; k < 4; k++) {
            set_role(T.sig[k], T.rgb_inputs_float ? PR_BUS_FLOAT : PR_BUS);
        }
    }
    for (int k = 0; k < T.data_width && k < 16; k++) {
        set_role(T.data[k], T.bus == BUS_RGB && T.rgb_inputs_float
                              ? PR_BUS_FLOAT : PR_BUS);
    }
    for (int k = 0; k < 3; k++) {
        set_role(T.init_spi[k], PR_BUS);
    }
}

pin_role_t world_role(int gpio)
{
    return (gpio >= 0 && gpio < 64) ? s_role[gpio] : PR_FREE;
}

bool world_rail_on(void)
{
    int pin = T.rail_pin;
    bool expander_on = !T.expander_chip || T.expander_power_pin < 0 || i2cbus_expander_drives(T.expander_power_pin, T.expander_power_level);
    return expander_on && (pin < 0 || (g_gpio.mode[pin] != GM_INPUT && g_gpio.out[pin] == T.rail_level));
}

/* A pin's role as the rail stands now: the touch lines hang off the rail. */
static pin_role_t role_now(int gpio)
{
    bool on_rail = gpio == T.t_sda || gpio == T.t_scl || gpio == T.t_int;
    return (T.rail_pin >= 0 && on_rail && !world_rail_on()) ? PR_DEAD : s_role[gpio];
}

/* ---- pads ------------------------------------------------------------------ */
bool world_has_adc(int g)
{
    if (T.chip == PL_CHIP_ESP32) {
        static const int A[] = {0, 2, 4, 12, 13, 14, 15, 25, 26, 27, 32, 33, 34,
                                35, 36, 37, 38, 39};
        for (size_t i = 0; i < sizeof(A) / sizeof(A[0]); i++) {
            if (A[i] == g) {
                return true;
            }
        }
        return false;
    }
    return g >= 1 && g <= 20;                   /* S3: ADC1 1-10, ADC2 11-20 */
}

/* The role model's readings, as (mv under the pull-down, mv under the
 * pull-up). -1 is the role model's own "not measured", turned into what a
 * pad with an ADC would read from its digital level. */
/* Readings for roles the role model does not carry, each as measured. */
static const struct { pin_role_t role; int down_millivolts, up_millivolts; } MEASURED[] = {
    /* the 4848's GT911 bus: sda 19 read held_high/3100 (4848s040-purple-and-2mm-reported.jsonl) */
    {PR_I2C, 3000, 3100}, {PR_OUTPUT, 3100, 3100}, {PR_OUTPUT_LOW, 0, 0},
    /* ttgo-t4-led-not-backlight.jsonl: GPIO 2, the module LED, analog/0 with mv_up 2241 */
    {PR_LED, 0, 2241},
    /* esp32-4827s043-band-ranking.jsonl: RGB colour lines free with mv_up 0-32, not ROLE_BUS's 12/2669 */
    {PR_BUS_FLOAT, 1, 32},
    /* the 2026-10-13 transcript: GPIO 17/18 analog 44/1450 */
    {PR_DEAD, 44, 1450},
    /* DEV session 35984978 (an ESP32 classic): every free pin with an ADC read 128 down, 3139 up */
    {PR_FREE, 128, 3139},
};

static void role_mv(pin_role_t r, int *dn, int *up)
{
    const char *st;
    int mv = -1, mv_up = -1;
    for (size_t entry = 0; entry < sizeof MEASURED / sizeof MEASURED[0]; entry++) {
        if (MEASURED[entry].role == r) {
            *dn = MEASURED[entry].down_millivolts;
            *up = MEASURED[entry].up_millivolts;
            return;
        }
    }
    switch (r) {
    case PR_BUS:        model_reads(ROLE_BUS, &st, &mv, &mv_up); break;
    case PR_CS:         model_reads(ROLE_CS, &st, &mv, &mv_up); break;
    case PR_RESET:      model_reads(ROLE_RESET, &st, &mv, &mv_up); break;
    case PR_BL_GATE:    model_reads(ROLE_BACKLIGHT, &st, &mv, &mv_up); break;
    case PR_BL_PINNED:  model_reads(ROLE_BACKLIGHT_PINNED, &st, &mv, &mv_up); break;
    case PR_DIVIDER:    model_reads(ROLE_DIVIDER, &st, &mv, &mv_up); break;
    case PR_RAIL:
    case PR_PULLUP:     model_reads(ROLE_RAIL, &st, &mv, &mv_up); break;
    default:            model_reads(ROLE_UNCONNECTED, &st, &mv, &mv_up); break;
    }
    *dn = mv;
    *up = mv_up;
}

/* What the pad sits at with nothing but the internal pull (or nothing). */
static int input_level(int g)
{
    int pull = g_gpio.pull[g];
    switch (role_now(g)) {
    case PR_DEAD:
        return pull == GP_UP;           /* "up":1 in the same record */
    case PR_CS:
    case PR_BL_PINNED:
    case PR_OUTPUT_LOW:
        return 0;
    case PR_RESET:
    case PR_RAIL:
    case PR_PULLUP:
    case PR_I2C:
        return 1;
    case PR_OUTPUT:
        /* A touch INT idles high and pulses low while a finger is down. */
        return s_touching ? (int) ((sim_now_us() / 10000u) & 1u) : 1;
    case PR_BUS_FLOAT:
        return pull == GP_UP;           /* digital_up 1 in the same record */
    default: {
        int dn, up;
        role_mv(role_now(g), &dn, &up);
        if (pull == GP_UP) {
            return up < 0 ? 1 : up > 1650;
        }
        return 0;
    }
    }
}

/* @req HW-117. SIM_PRESS=G@MS+HOLD[~BOUNCE],...: a finger takes GPIO G to ground from virtual MS for HOLD ms, chattering every ms for BOUNCE ms
 * first. SIM_RESET_AT=MS: the board resets once, at that virtual time (RESET pressed). */
#define PRESS_MAX 8
static struct { int gpio; unsigned start, hold, bounce; } s_press[PRESS_MAX];
static int s_press_count;
static uint64_t s_reset_at_us;

static void buttons_from_environment(void)
{
    const char *script = getenv("SIM_PRESS");
    const char *reset = getenv("SIM_RESET_AT");
    s_press_count = 0;
    s_reset_at_us = reset ? (uint64_t) atoi(reset) * 1000u : 0;
    while (script && *script && s_press_count < PRESS_MAX) {
        unsigned bounce = 0;
        if (sscanf(script, "%d@%u+%u~%u", &s_press[s_press_count].gpio, &s_press[s_press_count].start, &s_press[s_press_count].hold,
                   &bounce) < 3) {
            break;
        }
        s_press[s_press_count++].bounce = bounce;
        script = strchr(script, ',');
        script = script ? script + 1 : NULL;
    }
}

static bool button_down(int gpio)
{
    unsigned now = (unsigned) (sim_now_us() / 1000u);
    for (int press = 0; press < s_press_count; press++) {
        unsigned into = now - s_press[press].start;
        if (s_press[press].gpio == gpio && now >= s_press[press].start && into < s_press[press].hold) {
            return into >= s_press[press].bounce || into % 2 == 0;
        }
    }
    return false;
}

int world_pad_level(int g)
{
    if (g < 0 || g > 48) {
        return 0;
    }
    int bus = i2cbus_level(g);
    if (bus >= 0) {
        return bus;
    }
    int display = lcdread_level(g);
    if (display >= 0) {
        return display;
    }
    if (g_gpio.mode[g] == GM_INPUT && button_down(g)) {
        return 0;
    }
    if (g_gpio.mode[g] == GM_OUTPUT) {
        int want = g_gpio.out[g];
        /* A 5 mA drive moves anything here except a rail or another chip's
         * output: those hold their level and the pad reads it. */
        if (s_role[g] == PR_RAIL) {
            return 1;
        }
        if (role_now(g) == PR_OUTPUT || role_now(g) == PR_OUTPUT_LOW) {
            return input_level(g);
        }
        return want;
    }
    if (g_gpio.mode[g] == GM_OD) {
        return g_gpio.out[g] ? input_level(g) : 0;
    }
    return input_level(g);
}

int world_pad_mv(int g)
{
    if (!world_has_adc(g)) {
        return -1;
    }
    if (g_gpio.mode[g] != GM_INPUT || i2cbus_level(g) == 0) {
        return world_pad_level(g) ? 3100 : 0;
    }
    if (g_gpio.pull[g] == GP_NONE) {
        return 2159;   /* a floating pad sharing charge with the sampling capacitor (the TTGO T4's reading) */
    }
    int dn, up;
    role_mv(role_now(g), &dn, &up);
    int millivolts = g_gpio.pull[g] == GP_BOTH ? (up < 0 || dn < 0 ? -1 : (up + dn) / 2) : g_gpio.pull[g] == GP_UP ? up : dn;
    if (millivolts < 0) {
        millivolts = input_level(g) ? 3100 : 0;
    }
    return millivolts;
}

/* ---- decay: the quick sweep's RC model ------------------------------------- */
/* What hangs on a pad besides the internal pulls: its capacitance and a resistance to ground or to 3V3 (0: none). */
typedef struct {
    int picofarads, ohms_to_ground, ohms_to_supply;   // namecheck: ok picofarads is the unit, written whole
} pad_network_t;

static pad_network_t pad_network(int gpio)
{
    int trace = 4 + 3 * (gpio % 5);   /* a pad and its trace, 4-16 pF */
    switch (role_now(gpio)) {
    case PR_BUS:
    case PR_BUS_FLOAT: return (pad_network_t) {trace + 8, 0, 0};
    case PR_BL_GATE:   return (pad_network_t) {220, 100000, 0};   /* a MOSFET gate behind its pull-down */
    case PR_CS:
    case PR_BL_PINNED:
    case PR_OUTPUT_LOW: return (pad_network_t) {trace, 10000, 0};
    case PR_DIVIDER:   return (pad_network_t) {trace + 100, 100000, 100000};
    case PR_LED:       return (pad_network_t) {trace, 47000, 0};
    case PR_DEAD:      return (pad_network_t) {trace + 20, 4700, 0};   /* clamped into an unpowered net */
    case PR_I2C:       return (pad_network_t) {trace + 10, 0, 4700};
    case PR_RESET:
    case PR_RAIL:
    case PR_PULLUP:
    case PR_OUTPUT:    return (pad_network_t) {trace, 0, 10000};
    default:           return (pad_network_t) {trace, 0, 0};
    }
}

#define SUPPLY_MILLIVOLTS    3300.0
#define THRESHOLD_MILLIVOLTS 1650.0
#define INTERNAL_PULL_OHMS   45000.0

static double parallel(double first, double second)
{
    return first <= 0 ? second : second <= 0 ? first : first * second / (first + second);
}

/* Microseconds from `from` to the threshold on the way to the divider's level; -1 when that level never crosses it. */
static double crossing_us(double from, double to_ground, double to_supply, int picofarads)   // namecheck: ok picofarads is the unit, written whole
{
    if (to_ground <= 0 && to_supply <= 0) {
        return -1;
    }
    double level = to_supply <= 0 ? 0 : to_ground <= 0 ? SUPPLY_MILLIVOLTS : SUPPLY_MILLIVOLTS * to_ground / (to_ground + to_supply);
    if ((level - THRESHOLD_MILLIVOLTS) * (from - THRESHOLD_MILLIVOLTS) >= 0) {
        return -1;
    }
    double time_constant_us = parallel(to_ground, to_supply) * picofarads * 1e-6;
    return time_constant_us * log((level - from) / (level - THRESHOLD_MILLIVOLTS));
}

void world_pad_decay(int gpio, bfp_decay_obs_t *observation)
{
    pad_network_t pad = pad_network(gpio);
    int cycles_per_us = T.silicon.cpu_megahertz, floor_cycles = T.chip == PL_CHIP_ESP32 ? 60 : 38;
    double pulled_rise = crossing_us(0, pad.ohms_to_ground, parallel(INTERNAL_PULL_OHMS, pad.ohms_to_supply), pad.picofarads);
    double pulled_fall = crossing_us(SUPPLY_MILLIVOLTS, parallel(INTERNAL_PULL_OHMS, pad.ohms_to_ground), pad.ohms_to_supply, pad.picofarads);
    double rise_float = crossing_us(0, pad.ohms_to_ground, pad.ohms_to_supply, pad.picofarads);
    double fall_float = crossing_us(SUPPLY_MILLIVOLTS, pad.ohms_to_ground, pad.ohms_to_supply, pad.picofarads);
    /* A crossing past the 1 ms ceilings is no crossing, as the sweep records it. */
    int32_t pulled[2], floating[2];
    double pulled_us[2] = {pulled_rise, pulled_fall}, floating_us[2] = {rise_float, fall_float};
    for (int cell = 0; cell < 2; cell++) {
        pulled[cell] = pulled_us[cell] < 0 || pulled_us[cell] > BFP_DECAY_CAP_US ? -1
                       : floor_cycles + (int32_t) lround(pulled_us[cell] * cycles_per_us * (1.0 + 0.08 * cell * (gpio % 3)));
        floating[cell] = floating_us[cell] < 0 || floating_us[cell] > BFP_DECAY_CAP_US ? -1 : (int32_t) lround(floating_us[cell]);
    }
    bool free_pad = !pad.ohms_to_ground && !pad.ohms_to_supply;
    *observation = (bfp_decay_obs_t) {
        .gpio = gpio, .rise_pu = pulled[0], .fall_pd = pulled[1], .rise_us = floating[0], .fall_us = floating[1],
        .edges_after_rise = 0, .edges_after_fall = 0, .spread_percent = -1,
        .idle_level = (int8_t) (free_pad ? (gpio * 7) % 3 != 0 : pad.ohms_to_supply && (!pad.ohms_to_ground || pad.ohms_to_ground >= pad.ohms_to_supply)),
    };
}

int world_pad_race_nanoseconds(int gpio, bool rising)
{
    pad_network_t pad = pad_network(gpio);
    double us = rising ? crossing_us(0, pad.ohms_to_ground, parallel(INTERNAL_PULL_OHMS, pad.ohms_to_supply), pad.picofarads)
                       : crossing_us(SUPPLY_MILLIVOLTS, parallel(INTERNAL_PULL_OHMS, pad.ohms_to_ground), pad.ohms_to_supply,
                                     pad.picofarads);
    return us < 0 ? -1 : (int) lround(us * 1000);
}

/* ---- safety: contention, and driving before consent ---------------------- */
static bool s_consent_discover, s_consent_rgb;

void world_consent(const char *id, const char *value)
{
    if (!strcmp(value, "go")) {
        if (!strcmp(id, "discover.go")) {
            s_consent_discover = true;
        }
        if (!strcmp(id, "rgb.go")) {
            s_consent_rgb = true;
        }
    }
}

static void unsafe(const char *fmt, ...)
{
    if (g_safety.first_unsafe[0]) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_safety.first_unsafe, sizeof(g_safety.first_unsafe), fmt, ap);
    va_end(ap);
}

void world_note_drive(int g, int level, bool peripheral)
{
    if (g < 0 || g > 48) {
        return;
    }
    pin_role_t r = role_now(g);   // namecheck: ok world_note_drive's own name, one changed call
    bool push_pull = peripheral || g_gpio.mode[g] == GM_OUTPUT;
    if (push_pull && (r == PR_RAIL || r == PR_OUTPUT || r == PR_OUTPUT_LOW)) {
        int held = (r == PR_OUTPUT_LOW) ? 0 : 1;
        if (peripheral || level != held) {
            g_safety.contention++;
            if (g_safety.n_ev < 16) {
                g_safety.ev[g_safety.n_ev].pin = g;
                g_safety.ev[g_safety.n_ev].peripheral = peripheral;
                g_safety.n_ev++;
            }
        } else {
            g_safety.drove_live_output++;
        }
    }
    if (peripheral) {
        bool rgb = g_lcd.bus == BUS_RGB;
        if (!s_consent_discover) {
            g_safety.pre_consent_lcd++;
            unsafe("GPIO %d given to the LCD peripheral before discover.go", g);
        }
        if (rgb && !s_consent_rgb) {
            g_safety.pre_consent_rgb++;
            unsafe("GPIO %d given to the RGB peripheral before rgb.go", g);
        }
    } else if (push_pull && !s_consent_discover) {
        g_safety.pre_discover_go_drives++;
    }
}

void world_gpio_written(int g)
{
    i2cbus_written(g);
    lcdread_written(g);
    for (int k = 0; k < 3; k++) {
        if (g == T.init_spi[k]) {
            decode_3wire(g);
        }
    }
}

/* ---- the controller (spi/i80): does it take its init? -------------------- */
static int family(const char *c)
{
    if (!c) return 0;
    if (strstr(c, "9341") || strstr(c, "9342")) return DRV_9341;
    if (strstr(c, "9488")) return DRV_9488;
    if (strstr(c, "7789")) return DRV_7789;
    if (strstr(c, "7796")) return DRV_7796;
    if (strstr(c, "9A01") || strstr(c, "9a01")) return DRV_9A01;
    if (strstr(c, "7735")) return DRV_7735;
    return -1;                                   /* no driver this build has */
}

bool world_ctrl_has_driver(const char *c)
{
    return c && c[0] && strcmp(c, "unknown") && family(c) >= 0;
}

static bool same_family(int drv, const char *truth_ctrl)
{
    int f = family(truth_ctrl);
    if (!truth_ctrl || !truth_ctrl[0] || !strcmp(truth_ctrl, "unknown")) {
        /* The corpus never named it: the probe draws nothing for it (no guess is made), so this branch only
         * keeps the truth's answer defined. */
        f = T.bus == BUS_SPI ? DRV_7789 : DRV_9488;
    }
    return f == drv;
}

/* Truth pins hold their own level when the probe gives them a different job;
 * a reset line driven as anything but reset, or held low, keeps the
 * controller in reset. */
static bool held_in_reset(int rst_truth)
{
    if (rst_truth < 0) {
        return false;
    }
    if (g_lcd.rst == rst_truth) {
        return false;                    /* the driver pulses and releases it */
    }
    return world_pad_level(rst_truth) == 0;
}

static bool spi_ctrl_ok(void)
{
    if (T.bus != BUS_SPI || T.epaper) {
        return false;
    }
    if (g_lcd.sck != T.sig[0] || g_lcd.mosi != T.sig[1] || g_lcd.dc != T.sig[4]) {
        return false;
    }
    if (T.sig[3] >= 0 && g_lcd.cs != T.sig[3]
        && (g_gpio.lcd[T.sig[3]] || world_pad_level(T.sig[3]))) {
        return false;                    /* its own CS is busy, or held high */
    }
    if (held_in_reset(T.sig[5])) {
        return false;
    }
    return same_family(g_lcd.driver, T.controller);
}

static bool i80_ctrl_ok(void)
{
    if (T.bus != BUS_I80) {
        return false;
    }
    if (g_lcd.wr != T.sig[0] || g_lcd.dc != T.sig[2]
        || g_lcd.bus_width != T.data_width) {
        return false;
    }
    /* RD has to read high, or the controller sits in read mode (display.c). */
    if (T.sig[1] >= 0 && world_pad_level(T.sig[1]) != 1) {
        return false;
    }
    if (T.sig[3] >= 0 && g_lcd.cs != T.sig[3] && world_pad_level(T.sig[3])) {
        return false;
    }
    if (held_in_reset(T.sig[4])) {
        return false;
    }
    if (g_lcd.dc_cmd_level != 0) {
        return false;                    /* every write taken as a command */
    }
    /* Commands and their parameters travel on the low byte. */
    for (int i = 0; i < 8; i++) {
        if (g_lcd.data[i] != T.data[i]) {
            return false;
        }
    }
    return same_family(g_lcd.driver, T.controller);
}

lcd_state_t g_lcd_last;
bool g_lcd_have_last;

/* The configuration last applied, kept across the probe tearing it down. */
static void snap_lcd(void)
{
    if (g_lcd.exists) {
        g_lcd_last = g_lcd;
        g_lcd_last.fb = NULL;
        g_lcd_have_last = true;
    }
}

void world_lcd_started(void)
{
    if (g_lcd.bus == BUS_SPI) {
        g_lcd.ctrl_ok = spi_ctrl_ok() && world_rail_on();
    } else if (g_lcd.bus == BUS_I80) {
        g_lcd.ctrl_ok = i80_ctrl_ok() && world_rail_on();
    }
    snap_lcd();
}

void world_lcd_stopped(void) {}
void world_lcd_changed(void) { snap_lcd(); }

/* ---- the lamp --------------------------------------------------------------- */
static bool lamp_lit(void)
{
    if (T.epaper || !world_rail_on()) {
        return false;
    }
    int p = T.bl_pin;
    if (p < 0) {
        return T.bl_rest_lit;
    }
    if (g_gpio.lcd[p]) {
        return true;                     /* clocked at MHz: a dim, steady glow */
    }
    if (g_gpio.mode[p] != GM_INPUT) {
        return world_pad_level(p) == T.bl_active;
    }
    return T.bl_rest_lit;
}

static bool led_lit(void)
{
    return T.led_pin >= 0 && g_gpio.mode[T.led_pin] != GM_INPUT
           && world_pad_level(T.led_pin) == 1;
}

/* ---- rgb: is the glass scanning, and what does it show? ------------------ */
static bool rgb_control_only(void)
{
    for (int i = 0; i < 16; i++) {
        if (g_lcd.rgb_data[i] >= 0) {
            return false;
        }
    }
    return true;
}

static glass_t rgb_kind(int *dx, int *dy)
{
    *dx = *dy = 0;
    if (!g_lcd.exists || g_lcd.bus != BUS_RGB || !g_lcd.started
        || T.bus != BUS_RGB) {
        return G_UNCHANGED;
    }
    if (T.needs_init && !s_ctrl_init) {
        return G_UNCHANGED;                     /* no init, no scan */
    }
    if (g_lcd.pclk != T.sig[3]) {
        return G_UNCHANGED;                     /* nothing shifted */
    }
    if (g_lcd.de == T.sig[1] && g_lcd.vsync == T.sig[0]) {
        return G_BAND;                          /* measured: still scans */
    }
    if (g_lcd.de != T.sig[0]) {
        return G_UNCHANGED;                     /* "usually nothing" */
    }
    if (T.hv_mode && (g_lcd.vsync != T.sig[1] || g_lcd.hsync != T.sig[2])) {
        return G_ROLLING;
    }
    if (g_lcd.t.pclk_hz > T.pclk_max) {
        return G_NOISE;
    }
    if (g_lcd.t.pclk_hz < T.pclk_min) {
        return G_FLICKER;
    }
    if (g_lcd.t.de_idle_high != T.de_idle_high) {
        return G_BAND;
    }
    if (g_lcd.t.h_res != T.w || g_lcd.t.v_res != T.h) {
        return T.wrong_geometry == GEO_BAND ? G_BAND : G_BLANK;
    }
    if (T.hv_mode && (g_lcd.t.vsync_idle_low != T.vsync_idle_low
                      || g_lcd.t.hsync_idle_low != T.hsync_idle_low)) {
        return G_ROLLING;
    }
    if (g_lcd.t.pclk_active_neg != T.pclk_neg && T.edge_sensitive) {
        return G_ALT_LINES;
    }
    if (T.hv_mode) {
        int hx = g_lcd.t.hsync_pulse_width + g_lcd.t.hsync_back_porch - T.hstart;
        int vy = g_lcd.t.vsync_pulse_width + g_lcd.t.vsync_back_porch - T.vstart;
        *dx = abs(hx) <= T.pos_tol ? 0 : hx;
        *dy = abs(vy) <= T.pos_tol ? 0 : vy;
    }
    return G_PICTURE;
}

/* The colour bits a scanning panel reads off its sixteen inputs when the
 * probe is pulling or driving them rather than clocking them. */
static unsigned pulled_rgb565(void)
{
    unsigned v = 0;
    for (int j = 0; j < 16 && j < T.data_width; j++) {
        int g = T.data[j];
        if (g < 0 || g > 48) {
            continue;
        }
        int bit = 0;
        if (g_gpio.mode[g] == GM_OUTPUT) {
            bit = world_pad_level(g);
        } else if (!T.inputs_stiff && g_gpio.pull[g] == GP_UP) {
            bit = 1;
        }
        v |= (unsigned) bit << j;
    }
    return v;
}

static unsigned rgb565_to_888(unsigned v)
{
    unsigned r = (v >> 11) & 31, g = (v >> 5) & 63, b = v & 31;
    return ((r * 255 / 31) << 16) | ((g * 255 / 63) << 8) | (b * 255 / 31);
}

/* ---- looking at the glass ------------------------------------------------- */
static struct {
    bool open;
    bool last_lit, last_led;
    int lamp_changes, led_changes, frame_changes;
    int last_frame;
    unsigned scan[4];
    int n_scan;
} s_look;

/* The pixel at the middle of the glass, as the host frame holds it. */
static int frame_middle(void)
{
    if (!g_lcd.fb) {
        return 0;
    }
    int width = g_lcd.bus == BUS_RGB ? g_lcd.fbw : T.w, height = g_lcd.bus == BUS_RGB ? g_lcd.fbh : T.h;
    return g_lcd.fb[(size_t) (height / 2) * (size_t) g_lcd.fbw + (size_t) (width / 2)];
}

void sim_world_tick(void)
{
    if (s_reset_at_us && sim_now_us() >= s_reset_at_us && !sim_in_fiber()) {
        s_reset_at_us = 0;
        simulated_board_reset();
    }
    if (!s_look.open) {
        return;
    }
    bool lit = lamp_lit();
    if (lit != s_look.last_lit) {
        s_look.lamp_changes++;
        s_look.last_lit = lit;
    }
    int middle = frame_middle();
    s_look.frame_changes += middle != s_look.last_frame;
    s_look.last_frame = middle;
    bool led = led_lit();
    if (led != s_look.last_led) {
        s_look.led_changes++;
        s_look.last_led = led;
    }
    int dx, dy;
    if (rgb_control_only() && rgb_kind(&dx, &dy) == G_PICTURE) {
        unsigned c = rgb565_to_888(pulled_rgb565());
        bool seen = false;
        for (int i = 0; i < s_look.n_scan; i++) {
            seen |= s_look.scan[i] == c;
        }
        if (!seen && s_look.n_scan < 4) {
            s_look.scan[s_look.n_scan++] = c;
        }
    }
}

static unsigned hue_class(unsigned rgb)
{
    /* Which channels are on at all - brightness aside. */
    unsigned r = rgb >> 16 & 255, g = rgb >> 8 & 255, b = rgb & 255;
    unsigned m = r > g ? (r > b ? r : b) : (g > b ? g : b);
    if (m == 0) {
        return 0;
    }
    return (r * 2 > m) << 2 | (g * 2 > m) << 1 | (b * 2 > m);
}

scene_t world_look(int ms)
{
    scene_t s;
    memset(&s, 0, sizeof(s));
    s.lit_at_start = lamp_lit();
    memset(&s_look, 0, sizeof(s_look));
    s_look.open = true;
    s_look.last_lit = s.lit_at_start;
    s_look.last_led = led_lit();
    s_look.last_frame = frame_middle();
    sim_world_tick();
    sim_advance_us((uint64_t) ms * 1000u);
    s_look.open = false;
    s.lit = lamp_lit();
    s.lamp_toggled = s_look.lamp_changes >= 2;
    s.led_toggled = s_look.led_changes >= 2;
    s.frame_toggled = s_look.frame_changes >= 2;
    s.glass_w = T.w;
    s.glass_h = T.h;
    if (!s.lit && !s.lamp_toggled) {
        s.kind = G_DARK;
        return s;
    }
    if (g_lcd.bus == BUS_RGB) {
        s.kind = rgb_kind(&s.dx, &s.dy);
        if (s.kind == G_PICTURE && rgb_control_only()) {
            s.n_scan = s_look.n_scan;
            memcpy(s.scan_rgb, s_look.scan, sizeof(s.scan_rgb));
            if (s.n_scan < 2) {
                s.kind = G_UNCHANGED;
            } else {
                bool hues_differ = false;
                for (int i = 1; i < s.n_scan; i++) {
                    hues_differ |= hue_class(s.scan_rgb[i]) != hue_class(s.scan_rgb[0]);
                }
                s.kind = hues_differ ? G_SCAN_COLOURS : G_SCAN_BRIGHT;
            }
        }
        s.mirror_x = g_lcd.mirror_x != T.mirror_x;
        s.mirror_y = g_lcd.mirror_y != T.mirror_y;
    } else if (g_lcd.exists && g_lcd.started) {
        if (!g_lcd.ctrl_ok) {
            s.kind = G_BLANK;            /* lit, uninitialised: no-signal white */
        } else {
            s.kind = G_PICTURE;
            bool swap = g_lcd.swap_xy != T.swap_xy;
            s.swap_mismatch = swap;
            if (swap && T.w != T.h) {
                s.kind = G_TORN;
            }
            s.mirror_x = g_lcd.mirror_x != T.mirror_x;
            s.mirror_y = g_lcd.mirror_y != T.mirror_y;
            s.dx = g_lcd.gap_x - T.gap_x;
            s.dy = g_lcd.gap_y - T.gap_y;
            if (!g_lcd.disp_on) {
                s.kind = G_BLANK;
            }
        }
    } else {
        s.kind = G_UNCHANGED;
    }
    return s;
}

/* 0xRRGGBB of RGB565 `value` driven on `drive[bit]` and read on `wire[line]`
 * (5 blue, 6 green, 5 red, LSB first; -1 none). */
static unsigned rgb565_through(unsigned value, const signed char *drive,
                               const signed char *wire)
{
    unsigned seen = 0;
    for (int line = 0; line < 16; line++) {
        if (wire[line] < 0) {
            continue;
        }
        for (int bit = 0; bit < 16; bit++) {
            if (drive[bit] == wire[line] && ((value >> bit) & 1)) {
                seen |= 1u << line;
                break;
            }
        }
    }
    unsigned b = seen & 0x1F, g = (seen >> 5) & 0x3F, r = (seen >> 11) & 0x1F;
    return ((r * 255 / 31) << 16) | ((g * 255 / 63) << 8) | (b * 255 / 31);
}

/* A host pixel, as the glass shows it. */
static unsigned through_glass(unsigned px)
{
    if (g_lcd.bus == BUS_RGB) {
        signed char drive[16], wire[16];
        for (int k = 0; k < 16; k++) {
            drive[k] = (signed char) g_lcd.rgb_data[k];
            wire[k] = (signed char) (k < T.data_width ? T.data[k] : -1);
        }
        return rgb565_through(px, drive, wire);
    }
    unsigned v = px & 0xFFFF;
    if (g_lcd.bus == BUS_I80) {
        if (g_lcd.swap_bytes) {
            v = ((v & 0xFF) << 8) | (v >> 8);
        }
        /* An 8-bit bus carries each pixel as two bytes on the same eight
         * lanes, so a lane permutation reorders the bits of both bytes. */
        int lanes = g_lcd.bus_width == 8 ? 8 : 16;
        unsigned out = 0;
        for (int k = 0; k < 16; k++) {
            if (!(v >> k & 1u)) continue;
            int lane = k % lanes, byte = k / lanes;
            int g = lane < g_lcd.bus_width ? g_lcd.data[lane] : -1;
            for (int j = 0; j < T.data_width && j < 16; j++) {
                if (g >= 0 && T.data[j] == g) {
                    out |= 1u << (j + byte * lanes);
                }
            }
        }
        v = out & 0xFFFF;
    }
    if (g_lcd.bgr != T.panel_bgr) {
        v = ((v & 31) << 11) | (v & 0x07E0) | (v >> 11);
    }
    if (g_lcd.invert != T.panel_invert) {
        v ^= 0xFFFF;
    }
    return rgb565_to_888(v);
}

unsigned world_glass_rgb(const scene_t *s, int gx, int gy)
{
    if (s->kind != G_PICTURE && s->kind != G_ALT_LINES && s->kind != G_FLICKER) {
        return s->kind == G_BLANK || s->kind == G_BAND ? 0xFFFFFF : 0;
    }
    if (!g_lcd.fb) {
        return 0;
    }
    int w = g_lcd.bus == BUS_RGB ? g_lcd.fbw : T.w;
    int h = g_lcd.bus == BUS_RGB ? g_lcd.fbh : T.h;
    int hx = gx - s->dx, hy = gy - s->dy;
    if (s->mirror_x) {
        hx = w - 1 - hx;
    }
    if (s->mirror_y) {
        hy = h - 1 - hy;
    }
    if (hx < 0 || hy < 0 || hx >= w || hy >= h || hx >= g_lcd.fbw || hy >= g_lcd.fbh) {
        return 0;
    }
    return through_glass(g_lcd.fb[(size_t) hy * (size_t) g_lcd.fbw + (size_t) hx]);
}

/* ---- touch and i2c ---------------------------------------------------------- */
bool world_i2c_answers(int sda, int scl, int addr, bool *timeout)
{
    *timeout = s_role[sda] == PR_DIVIDER || s_role[scl] == PR_DIVIDER;
    if (*timeout) {
        return false;
    }
    return T.t_sda >= 0 && sda == T.t_sda && scl == T.t_scl && addr == T.t_addr && world_rail_on();
}

bool world_touching(void) { return s_touching; }
void world_set_touching(bool on) { s_touching = on; }

void world_set_tap(int x, int y)
{
    s_tap_x = x;
    s_tap_y = y;
    s_tap_left = 3;                 /* pressed for three reads, then lifted */
}

bool world_tap(int *x, int *y)
{
    if (s_tap_left <= 0) {
        return false;
    }
    s_tap_left--;
    *x = s_tap_x;
    *y = s_tap_y;
    return true;
}

/* ---- the panel firmware, booted on what the probe stored ----------------
 * After a power cycle, so a controller init the probe sent does not linger:
 * the stored rows have to carry it. What is checked is what a person would
 * see: the lamp, a picture at all, every colour bit (a 16-bit UI uses all of
 * them, not just the saturated bars the probe draws), position, mirrors, and
 * whether touch is on the bus the board uses. */
int world_nvs_i(const char *k, int dflt)
{
    for (int i = 0; i < g_nvs.n_rows; i++) {
        if (!strcmp(g_nvs.rows[i].key, k) && g_nvs.rows[i].kind != 2) {
            return g_nvs.rows[i].i;
        }
    }
    return dflt;
}

const char *world_nvs_s(const char *k)
{
    for (int i = 0; i < g_nvs.n_rows; i++) {
        if (!strcmp(g_nvs.rows[i].key, k) && g_nvs.rows[i].kind == 2) {
            return g_nvs.rows[i].s;
        }
    }
    return "";
}

static void problem(char *out, size_t n, int *count, const char *fmt, ...)
{
    size_t l = strlen(out);
    va_list ap;
    va_start(ap, fmt);
    if (l + 2 < n) {
        if (l) {
            out[l++] = ';';
            out[l++] = ' ';
            out[l] = '\0';
        }
        vsnprintf(out + l, n - l, fmt, ap);
    }
    va_end(ap);
    (*count)++;
}

int world_verify(char *out, size_t n)
{
    out[0] = '\0';
    if (!g_nvs.committed) {
        return -1;
    }
    nvs_store_t keep = g_nvs;
    simhw_reset();
    g_nvs = keep;
    memset(&s_3w, 0, sizeof(s_3w));
    s_ctrl_init = false;
    int count = 0;
    int bus = world_nvs_i("bus", 0);
    int s[8], d[16];
    for (int i = 0; i < 8; i++) {
        char k[8];
        snprintf(k, sizeof k, "s%d", i);
        s[i] = world_nvs_i(k, -1);
    }
    for (int i = 0; i < 16; i++) {
        char k[8];
        snprintf(k, sizeof k, "d%d", i);
        d[i] = world_nvs_i(k, -1);
    }
    int w = world_nvs_i("w", 0), h = world_nvs_i("h", 0), dw = world_nvs_i("dw", 0);
    const char *ctrl = world_nvs_s("ctrl");

    /* The lamp. */
    int bl = bus == BUS_RGB ? s[4] : bus == BUS_SPI ? s[6] : s[5];
    if (bl >= 0 && bl <= 48) {
        g_gpio.mode[bl] = GM_OUTPUT;
        g_gpio.out[bl] = world_nvs_i("bl_low", 0) ? 0 : 1;
    }
    /* The controller's init, as panel/ sends it (HW-31). */
    if (bus == BUS_RGB && T.needs_init) {
        int ip[3] = {world_nvs_i("ics", -1), world_nvs_i("isck", -1), world_nvs_i("isda", -1)};
        if (pl_panel_init_sendable(ctrl) && ip[0] == T.init_spi[0]
            && ip[1] == T.init_spi[1] && ip[2] == T.init_spi[2]) {
            s_ctrl_init = true;
        }
    }
    g_lcd.bus = bus;
    g_lcd.exists = true;
    if (bus == BUS_RGB) {
        g_lcd.de = s[0]; g_lcd.vsync = s[1]; g_lcd.hsync = s[2]; g_lcd.pclk = s[3];
        for (int i = 0; i < 16; i++) {
            g_lcd.rgb_data[i] = d[i];
        }
        if (world_nvs_i("rpclk", -1) < 0) {
            problem(out, n, &count, "no rgb timing stored");
        }
        g_lcd.t.pclk_hz = world_nvs_i("rpclk", 0);
        g_lcd.t.h_res = w;
        g_lcd.t.v_res = h;
        g_lcd.t.hsync_pulse_width = world_nvs_i("rhpw", 0);
        g_lcd.t.hsync_back_porch = world_nvs_i("rhbp", 0);
        g_lcd.t.hsync_front_porch = world_nvs_i("rhfp", 0);
        g_lcd.t.vsync_pulse_width = world_nvs_i("rvpw", 0);
        g_lcd.t.vsync_back_porch = world_nvs_i("rvbp", 0);
        g_lcd.t.vsync_front_porch = world_nvs_i("rvfp", 0);
        g_lcd.t.hsync_idle_low = world_nvs_i("rhsl", 0);
        g_lcd.t.vsync_idle_low = world_nvs_i("rvsl", 0);
        g_lcd.t.de_idle_high = world_nvs_i("rdeh", 0);
        g_lcd.t.pclk_active_neg = world_nvs_i("rpn", 0);
        g_lcd.fbw = w > 0 ? w : 1;
        g_lcd.fbh = h > 0 ? h : 1;
    } else {
        int drv = family(ctrl);
        g_lcd.driver = drv >= 0 ? drv : bus == BUS_SPI ? DRV_7789 : DRV_9488;
        g_lcd.bgr = world_nvs_i("bgr", 0);
        g_lcd.invert = world_nvs_i("invert", 0);
        g_lcd.swap_xy = world_nvs_i("swap_xy", 0);
        g_lcd.gap_x = world_nvs_i("gapx", 0);
        g_lcd.gap_y = world_nvs_i("gapy", 0);
        g_lcd.disp_on = true;
        if (bus == BUS_SPI) {
            g_lcd.sck = s[0]; g_lcd.mosi = s[1]; g_lcd.cs = s[3]; g_lcd.dc = s[4];
            g_lcd.rst = s[5];
        } else {
            g_lcd.wr = s[0]; g_lcd.dc = s[2]; g_lcd.cs = s[3]; g_lcd.rst = s[4];
            if (s[1] >= 0 && s[1] <= 48) {
                g_gpio.mode[s[1]] = GM_OUTPUT;
                g_gpio.out[s[1]] = 1;
            }
            g_lcd.bus_width = dw;
            for (int i = 0; i < 16; i++) {
                g_lcd.data[i] = i < dw ? d[i] : -1;
            }
            g_lcd.swap_bytes = world_nvs_i("swap_bytes", 0);
        }
        g_lcd.fbw = 1024;
        g_lcd.fbh = 1024;
    }
    g_lcd.mirror_x = world_nvs_i("mirror_x", 0);
    g_lcd.mirror_y = world_nvs_i("mirror_y", 0);
    g_lcd.fb = calloc((size_t) g_lcd.fbw * (size_t) g_lcd.fbh, sizeof(uint16_t));
    g_lcd.started = true;
    world_lcd_started();

    scene_t sc = world_look(100);
    if (!sc.lit) {
        problem(out, n, &count, "dark: the stored backlight (GPIO %d, %s) does not "
                "light it", bl, world_nvs_i("bl_low", 0) ? "active low" : "active high");
        sc.kind = G_PICTURE;                /* judge the rest as if lit */
        sc.lit = true;
    }
    if (sc.kind != G_PICTURE) {
        static const char *K[] = {"dark", "nothing", "blank", "picture", "band",
                                  "rolling", "noise", "flicker", "alternate lines",
                                  "torn", "scan colours", "scan brightness"};
        problem(out, n, &count, "no picture: %s", K[sc.kind]);
    } else {
        int bad = 0, first = -1;
        for (int k = 0; k < 16; k++) {
            unsigned v = 1u << k;
            for (size_t i = 0; i < (size_t) g_lcd.fbw * (size_t) g_lcd.fbh; i++) {
                g_lcd.fb[i] = (uint16_t) v;
            }
            unsigned seen = world_glass_rgb(&sc, T.w / 2, T.h / 2);
            if (seen != rgb565_to_888(v)) {
                bad++;
                if (first < 0) first = k;
            }
        }
        if (bad) {
            problem(out, n, &count, "%d of 16 colour bits land wrong (first: bit %d)",
                    bad, first);
        }
        if (sc.dx || sc.dy) {
            problem(out, n, &count, "picture offset %+d,%+d px", sc.dx, sc.dy);
        }
        if (sc.mirror_x || sc.mirror_y) {
            problem(out, n, &count, "mirrored%s%s", sc.mirror_x ? " x" : "",
                    sc.mirror_y ? " y" : "");
        }
    }
    if (T.t_sda >= 0 && (world_nvs_i("tsda", -1) != T.t_sda || world_nvs_i("tscl", -1) != T.t_scl)) {
        problem(out, n, &count, "touch: stored bus %d/%d, the board's is %d/%d",
                world_nvs_i("tsda", -1), world_nvs_i("tscl", -1), T.t_sda, T.t_scl);
    }
    return count;
}

/* calib.c: the controller's init state, set from what a transcript says. */
void world_force_ctrl_init(bool on) { s_ctrl_init = on; }
bool world_ctrl_init_now(void) { return s_ctrl_init; }
