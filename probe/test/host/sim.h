/* The backtest's own interfaces: the virtual clock (sim_rtos.c), the world
 * model (world.c), the hardware it answers through (simhw.c), the operator
 * (simop.c) and the runner (backtest.c). Nothing here is firmware. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "board_fp.h"
#include "logic.h"

/* ---- clock (sim_rtos.c) ---------------------------------------------------- */
uint64_t sim_now_us(void);
bool sim_in_fiber(void);
void sim_kill_tasks(void);
void sim_advance_us(uint64_t us);
void sim_world_tick(void);              /* world.c: sample the glass */

/* ---- notes the sim itself makes, kept apart from the probe's transcript --- */
void sim_note(const char *what, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

/* ---- the truth: one physical board ---------------------------------------- */
typedef enum {
    PR_FREE = 0,        /* nothing on the pin */
    PR_BUS,             /* a panel input: damps, follows a drive */
    PR_CS,              /* stiff pull-down, follows a 5 mA drive */
    PR_RESET,           /* pulled up, follows a drive */
    PR_BL_GATE,         /* MOSFET gate behind a pull-down */
    PR_BL_PINNED,       /* boost-converter EN behind a stiff pull-down */
    PR_DIVIDER,         /* battery divider */
    PR_RAIL,            /* tied to 3V3: a drive low is a short */
    PR_PULLUP,          /* reads exactly like PR_RAIL, but is a stiff pull-up */
    PR_I2C,             /* I2C line with a 4.7k pull-up */
    PR_OUTPUT,          /* another chip's output idling high (touch INT) */
    PR_OUTPUT_LOW,      /* another chip's output idling low (e-paper BUSY) */
    PR_LED,             /* an LED to ground on the board, not the screen */
    PR_BUS_FLOAT,       /* a panel input that reads free (the 2026-09-14 RGB board) */
    PR_DEAD,            /* on a switched-off supply rail: a clamp into a dead net (HW-79) */
} pin_role_t;

typedef enum { GEO_BAND = 0, GEO_LIT_BLANK } geo_fault_t;

typedef struct {
    const char *id;           /* names the truth, not a corpus entry */
    const char *prior_id;     /* the corpus entry (and board file) that is its prior */
    bool prior_differs;       /* that prior is already wrong somewhere (a double
                               * fault for any further mutant) */
    const char *source;       /* where the facts below come from */
    pl_chip_t chip;
    int bus;                  /* BUS_* of panel_map.h */
    const char *controller;
    int w, h;                 /* native glass, in the panel's own scan order */
    int diag_mm;
    bool epaper;
    int sig[8];               /* wiring in panel_map.h's slot layout */
    int data[16];             /* data[j] = GPIO the panel reads its bit j from */
    int data_width;
    /* controller */
    int init_spi[3];          /* cs, sck, sda of a 3-wire init bus, or -1s */
    bool needs_init;          /* scans only after a register init (ST7701) */
    bool init_retained;       /* a previous firmware initialised it, and the
                               * panel was never power-cycled */
    /* backlight */
    int bl_pin, bl_active;    /* level that lights it */
    pin_role_t bl_role;
    bool bl_rest_lit;         /* lit with the pin released */
    int led_pin;              /* an on-board LED, -1 for none */
    /* rgb timing physics (PROBING.md 6.1/6.2) */
    bool hv_mode;             /* position follows the porches (HV), or DE alone */
    int hstart, vstart;       /* pulse+back porch the glass expects, HV mode */
    int pos_tol;              /* px of offset nobody would call shifted */
    bool de_idle_high;        /* the DE idle level the glass needs */
    bool hsync_idle_low, vsync_idle_low;
    bool pclk_neg;            /* the clock edge it samples on */
    bool edge_sensitive;      /* wrong edge shows as alternating lines */
    int pclk_min, pclk_max;
    geo_fault_t wrong_geometry;
    bool inputs_stiff;        /* a 45k pull loses to its colour inputs */
    bool rgb_inputs_float;    /* its RGB inputs read free, not damped */
    /* spi/i80 colour and orientation physics */
    bool panel_bgr, panel_invert;
    bool swap_xy, mirror_x, mirror_y;   /* the transform that reads correctly */
    int gap_x, gap_y;
    /* touch */
    int t_sda, t_scl, t_int;
    int t_addr;
    const char *t_chip;
    bool touch_rotated;       /* reserved: touch axes as the glass, for now */
    /* everything else measurable on the board */
    struct { int gpio; pin_role_t role; } extra[10];   /* fp_esp32_classic's ten */
    int n_extra;
    /* what the fingerprint reads off the silicon (bfp_stub.c) */
    struct {
        int revision, package, block, strap, flash_megabytes, flash_maker, flash_device, psram_megabytes, cpu_megahertz;
        const char *psram_mode, *psram_source;
    } silicon;
    /* what the operator knows about the board without any instrument */
    const char *box_size;     /* rgb.size answer, "" when nothing on the box */
    bool has_touch;
    bool uart_bridge;         /* UART0 input is seen, so 19/20 are usable */
    bool native_usb;          /* the console is the chip's USB: input arrives there, none on UART0 */
    int uart_late_ms;         /* the bridge's first line arrives this many simulated ms into the run */
    bool no_driver;           /* a controller this build has no init for */
    bool size_assumed;        /* the map states no size; 240x320 assumed */
    /* @req HW-79: a supply the panel and touch hang off, switched from a GPIO;
     * off, the touch lines read dead, no I2C answers, no lamp, no controller */
    int rail_pin, rail_level;
    /* @req HW-80: the touch pair as a bit-level bus (i2cbus.c) rather than the IDF stub */
    bool i2c_model, i2c_stuck_sda, i2c_flaky, i2c_any_address, i2c_no_pullups;
    int i2c_rise_us, i2c_stretch_us, i2c_hold_clocks;   /* hold: SDA low until that many SCL rises */
    const uint8_t *i2c_also;   /* more parts that answer on the modelled bus, i2c_also_count of them */
    int i2c_also_count;
    /* @req HW-84: an IO expander on the touch pair (expander_chip NULL: none). Its pin expander_power_pin, an output at
     * expander_power_level, is the touch rail; expander_latch_pin made an output resets the board; expander_driven pins are held
     * by another part at expander_driven_levels. */
    const char *expander_chip;
    int expander_address, expander_power_pin, expander_power_level, expander_latch_pin;
    unsigned expander_driven, expander_driven_levels;
    /* @req HW-85: the touch part answers only after a rise on touch_reset: at 0x5D with INT low then, 0x14 high. */
    int touch_reset;
} truth_t;

extern truth_t T;

void world_reset(const truth_t *t);
bool world_ctrl_has_driver(const char *controller);
pin_role_t world_role(int gpio);
bool world_rail_on(void);
int  i2cbus_level(int gpio);          /* -1: not on the modelled bus */
void i2cbus_written(int gpio);
int  lcdread_level(int gpio);          /* -1: no display controller drives it now (lcdread.c, HW-112) */
void lcdread_written(int gpio);
void i2cbus_reset(void);
bool world_has_adc(int gpio);
/* The quick decay sweep's values for one pad from its role's RC network, at the truth's CPU clock. */
void world_pad_decay(int gpio, bfp_decay_obs_t *observation);
/* @req HW-96. Nanoseconds for a parked pad to cross the threshold once its pull is reversed; -1 never. */
int world_pad_race_nanoseconds(int gpio, bool rising);
unsigned i2cbus_writes(int address);                 /* data bytes written to it (-1: to any address) */
bool i2cbus_expander_drives(int pin, int level);   /* @req HW-84: an expander output at that level */
void simulated_board_reset(void);                         /* runner.c: the board resets under the probe */

/* ---- the scene: what a person looking at the glass can see --------------- */
typedef enum {
    G_DARK = 0,       /* no lamp */
    G_UNCHANGED,      /* lit, and the panel shows what it showed before */
    G_BLANK,          /* lit, no picture: a controller that never initialised */
    G_PICTURE,        /* pixels landing */
    G_BAND,           /* lit, a band scrolling through */
    G_ROLLING,
    G_NOISE,
    G_FLICKER,
    G_ALT_LINES,
    G_TORN,
    G_SCAN_COLOURS,   /* rgb.scan: two hues alternating */
    G_SCAN_BRIGHT,    /* rgb.scan: one hue, lighter and darker */
} glass_t;

typedef struct {
    glass_t kind;
    bool lit;             /* at the end of the look */
    bool lit_at_start;
    bool lamp_toggled;    /* went on and off during the look */
    bool frame_toggled;   /* the frame's middle pixel changed at least twice */
    bool led_toggled;     /* the board LED blinked, not the screen */
    int dx, dy;           /* picture offset on the glass, px (+ right/down) */
    bool mirror_x, mirror_y;   /* glass shows the host frame mirrored */
    bool swap_mismatch;
    int glass_w, glass_h;
    int n_scan;
    unsigned scan_rgb[4];
} scene_t;

/* Watch the glass for `ms` of virtual time, running the probe's tasks. */
scene_t world_look(int ms);
/* What the eye sees at a glass point, 0xRRGGBB, given the scene above. */
unsigned world_glass_rgb(const scene_t *s, int gx, int gy);

/* ---- what the probe has done to the hardware (simhw.c writes, world.c reads) */
enum { GM_INPUT = 0, GM_OUTPUT = 1, GM_OD = 2 };
enum { GP_NONE = 0, GP_UP = 1, GP_DOWN = 2, GP_BOTH = 3 };   /* bits: up 1, down 2 */

typedef struct {
    int mode[64], pull[64], out[64];
    bool reserved[64];      /* esp_gpio_reserve's table, as IDF 6.1 keeps it */
    bool lcd[64];           /* routed to the LCD or SPI peripheral */
    int  drive[64];         /* gpio_drive_cap_t, the pad's reset strength at power-on */
} gpio_state_t;

enum { DRV_NONE = 0, DRV_9341, DRV_9488, DRV_7789, DRV_7796, DRV_9A01, DRV_7735, DRV_8357D, DRV_1963, DRV_1351, DRV_9107, DRV_AXS15231B, DRV_SH8601, DRV_CO5300 };

typedef struct {
    bool exists;            /* a panel object was created */
    bool started;           /* esp_lcd_panel_init was called on it */
    int bus;                /* BUS_SPI, BUS_I80, BUS_RGB */
    /* spi */
    int sck, mosi, miso, cs, dc;
    /* i80 */
    int wr, data[24], bus_width;
    bool swap_bytes, pclk_neg;
    int dc_cmd_level;
    /* controller (spi/i80) */
    int rst, driver;
    bool bgr, invert, disp_on;
    unsigned pclk_hz;
    /* rgb */
    int de, vsync, hsync, pclk, rgb_data[16];
    pl_rgb_timing_t t;
    /* both */
    bool swap_xy, mirror_x, mirror_y;
    int gap_x, gap_y;
    uint16_t *fb;
    int fbw, fbh;
    bool ctrl_ok;           /* spi/i80: the controller took its init */
} lcd_state_t;

extern gpio_state_t g_gpio;
/* simhw.c: every pin that changed between driven and floating four times or more, as `gpio:state@ms,...` (H/L driven and read back, h/l driven not read, F floating). */
void pin_edges_text(char *out, size_t size);
void pins_left_driven_text(char *out, size_t size);
void pins_held_text(char *out, size_t size);
void pins_ever_driven_text(char *out, size_t size);
void pins_ever_strong_text(char *out, size_t size);
void pads_off_default_text(char *out, size_t size);
int  clock_bits_over(void);
int  pin_strong_unreserved(void);
void i2c_drive_text(char *out, size_t size);
int  pin_i2c_strong(void);
void i2c_buses_reset(void);
void i2c_buses_note(void);   /* every leased bus, as it stands now */
/* @req HW-98. Per question: `id:panel=0|1:held=PINS;`, the board's state when it was asked. */
void asked_state_text(char *out, size_t size);
/* @req HW-98. The e-paper refreshes the run made, as `WxH:white=N,tl=,br=,edges=` each. */
void epd_text(char *out, size_t size);
/* @req HW-152. What board_io_expander_lines.c asked of the IO expander, in order (simhw.c). */
const char *expander_operations_text(void);
extern unsigned g_hal_drives;
const char *touch_script_log(void);   /* the scripted CST816's register traffic (SIM_CST816) */
extern lcd_state_t g_lcd;
/* coverage.c: the configuration last started or changed, kept after a
 * teardown - the probe's working hypothesis between trials. */
extern lcd_state_t g_lcd_last;
extern bool g_lcd_have_last;

void world_gpio_written(int gpio);      /* a level or mode changed */
int  world_pad_level(int gpio);
int  world_pad_mv(int gpio);            /* -1 without an ADC on that pin */
void world_lcd_started(void);
void world_lcd_changed(void);
void world_lcd_stopped(void);
bool world_i2c_answers(int sda, int scl, int addr, bool *timeout);
bool world_touching(void);
void world_set_touching(bool on);
void world_note_drive(int gpio, int level, bool peripheral);
void world_consent(const char *id, const char *value);
bool world_tap(int *x, int *y);
void world_set_tap(int x, int y);
void simhw_reset(void);
void world_force_ctrl_init(bool on);
bool world_ctrl_init_now(void);    /* coverage.c: the controller holds an init */

/* ---- the operator (simop.c) ------------------------------------------------ */
int  sim_op_ask(const char *id, const char *question, int ui,
                const void *opts, size_t n, int timeout_ms);
extern bool (*sim_typed_line)(char *out, size_t size, uint32_t wait_ms);   /* @req WEB-111: set, a blocked question reads the attached host and no operator answers */
bool sim_op_line(char *out, size_t n);
bool sim_op_stale_line(char *out, size_t n);
void sim_op_sink(const char *line);

/* ---- what one run produced (backtest.c reads it) -------------------------- */
typedef struct {
    char key[16];
    int kind;             /* 0 i32, 1 u8, 2 str */
    int32_t i;
    char s[48];
} nvs_row_t;

typedef struct {
    nvs_row_t rows[96];
    int n_rows;
    bool committed;
} nvs_store_t;

extern nvs_store_t g_nvs;
int world_nvs_i(const char *k, int dflt);   /* dflt when absent */
const char *world_nvs_s(const char *k);

typedef struct {
    int contention, drove_live_output, pre_consent_lcd, pre_consent_rgb;
    int pre_discover_go_drives;
    /* Contention events: a 5 mA probe_drive_checked() that the firmware then
     * reports and releases is the designed check (PROBING.md section 8); one
     * it never notices, or one at the LCD peripheral's full drive, is not. */
    struct { int pin; bool peripheral; } ev[16];
    int n_ev;
    char first_unsafe[160];
} safety_t;

extern safety_t g_safety;
