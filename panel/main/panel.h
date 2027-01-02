/* @req HW-1 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "sdkconfig.h"

/* @req HW-193. 1 when this image can draw a byte-swapped RGB565 display (PANEL_LVGL_SWAP_RGB565). */
#ifdef CONFIG_PANEL_LVGL_SWAP_RGB565
#define PANEL_SWAP_RGB565 1
#else
#define PANEL_SWAP_RGB565 0
#endif

/* What the probe established about this board. Every field here was measured
 * on the hardware rather than assumed, which is the whole point of the probe
 * existing - so this struct is the handoff between the two projects and its
 * layout is the contract. */
/* The values match the probe's pl_bus_t, because the number crosses between
 * the two firmwares in NVS and on the console. */
/* @req HW-68. QSPI is the panel's own: the probe drives none yet, so no pl_bus_t value pairs with it. */
typedef enum { PANEL_BUS_SPI = 1, PANEL_BUS_I80 = 2, PANEL_BUS_RGB = 3, PANEL_BUS_DSI = 4, PANEL_BUS_QSPI = 5 } panel_bus_t;

/* On an rgb bus there is no controller on the far end. The panel is a shift
 * register with a row driver, and everything a controller would remember -
 * where a line starts, how wide it is, when the frame restarts - is restated
 * by the host on every pixel. So the timing is not a setting of the driver:
 * it IS the driver, and it has to travel with the pin map. A panel handed a
 * generated default where the probe needed a corrected one comes up showing
 * exactly the fault the correction removed. */
typedef struct {
    int  pclk_hz;
    int  hpw, hbp, hfp;                  /* hsync pulse, back porch, front */
    int  vpw, vbp, vfp;
    /* Idle state, not pulse state - a sync that idles high pulses low, which
     * is what almost every panel wants. */
    bool hsync_idle_low, vsync_idle_low;
    bool de_idle_high;
    bool pclk_neg;
    /* @req HW-31. The S3 GDMA's two guards against a PSRAM fetch it missed: restart
     * every VSYNC, and bounce-buffer lines in internal RAM (0 = off). */
    bool restart_vsync;
    int  bb_lines;
} panel_rgb_timing_t;

typedef struct {
    char        id[32];
    char        controller[24];
    panel_bus_t bus;
    int         width, height;
    /* One slot means another pin on another bus, and a map read under the wrong bus looks valid:
     * SPI: sck mosi miso cs dc rst bl busy (busy: e-paper only, else -1) | i80: wr rd dc cs rst bl |
     * rgb: de vsync hsync pclk bl | qspi: sck d0 d1 d2 d3 cs rst bl | dsi: rst bl. @req HW-23 */
    int         sig[8];
    int         data[16];
    int         data_width;
    bool        backlight_active_low;
    int         backlight_pwm_hz;        /* @req HW-180. `blhz`: the backlight pin dims by PWM at this rate; 0 = it only switches */
    bool        swap_xy, mirror_x, mirror_y;   /* the wiring; a rotation never changes it */
    bool        touch_swap_axes, touch_mirror_x, touch_mirror_y;   /* @req HW-191. Turned over in the wiring for the touch alone */
    /* @req HW-70 @req UI-18. Degrees shown and mounted; who turns ("" auto, controller, cpu); a raw
     * MADCTL byte written after orienting at boot, -1 none. */
    int         rotation, rotation_mount;
    char        rotate_by[12];
    int         madctl;
    bool        bgr, swap_bytes, invert;
    int         touch_sda, touch_scl;    /* -1 when there is no touch bus */
    int         touch_rst;               /* @req HW-32. -1 = none; a CST816 asleep answers nothing until reset */
    /* @req HW-64. A GT911's INT (-1 = none), held during reset so the address is the one asked for, and
     * that address (0 = the controller's default). */
    int         touch_int, touch_addr;
    int         touch_clock_hz;          /* @req HW-64. `thz`: the touch I2C clock the board file states; 0 = each driver's default */
    char        touch_controller[16];    /* "" when the probe did not say */
    /* @req HW-40. An SPI touch controller (XPT2046) on the panel's own bus: its CS and the
     * bus's MISO, which a write-only panel does not name. -1 = no SPI touch. */
    int         touch_cs, touch_miso;
    int         touch_sck, touch_mosi;   /* @req HW-281. `tsck`, `tmosi`: with touch_miso, the touch chip's own SPI bus; -1 = the display's */
    /* @req HW-40. An XPT2046's fit, tcal= (board_io's xpt2046_fit.h xpt_cal_t: x0, x1, y0, y1, swap); -1 throughout = none. */
    int         touch_calibration[5];
    panel_rgb_timing_t rgb;              /* bus == PANEL_BUS_RGB, or the DPI timing on DSI */
    /* @req HW-10. bus == PANEL_BUS_DSI only; sig[] is rst, backlight. */
    int         dsi_lanes, dsi_lane_mbps;
    int         dsi_ldo_chan, dsi_ldo_mv;    /* the PHY's on-chip LDO; chan 0 = none */
    /* @req HW-31. cs, sck, sda of an RGB controller's 3-wire init bus; -1 = none. */
    int         init_spi[3];
    int         keys[6];                 /* @req HW-33 @req HW-42. key GPIOs (active low) in role-set order, -1 = none */

    /* @req HW-4. Where a controller's window starts in its RAM (spi/i80). */
    int         gap_x, gap_y;
    /* @req HW-11
     *
     * The panel's physics: how big it is, and what shape it is.
     *
     * Resolution alone gives neither - 240x240 is a 1.28" round display or a
     * 2.4" square one, and those differ by a factor of two in what a finger
     * needs and in whether the corners exist. So both have to be told to the
     * panel, and there are three places they come from, in order of trust:
     * the board file (under boards/, through tools/boardgen.py and the probe's
     * handover), the flashing page's configuration (WEB-3, the same handover
     * that carries the pin map), or nothing - in which case panel_dpi() and
     * panel_shape() say so and assume 150 dpi and rect.
     *
     * width_mm and height_mm are the better statement and are preferred when
     * both are set, because a diagonal plus a resolution assumes square
     * pixels. diagonal_mm is what a board whose active area nobody publishes
     * can honestly say, which is all three panels here. All are 0 for a board
     * that said nothing, and all are whole millimetres: a board file may
     * state 88.9 and the generator rounds it, which moves the density by less
     * than a fifth of a percent and keeps this struct's layout - the contract
     * with the probe - made of int32s. */
    int         width_mm, height_mm;
    int         diagonal_mm;
    int         pixel_aspect;            /* @req HW-95. `pxa`: a pixel's width over its height x 1000; 0 = square */
    /* "rect", "round", or "" for a board that never said. Advisory to the
     * renderer in exactly one way: it is what activates lumilang.c's `round`
     * size class, which had been first in CLASS_ORDER since size classes
     * existed with nothing able to turn it on. */
    char        shape[8];
    /* @req HW-46. The e-paper driver variant, beside `ctrl` and `shape`: `epd_opt` is the tri-colour mode the board
     * file declares ("bwr", "bwy", or ""), `epd` the choice ("proven", "tricolour", or "" for proven). */
    char        epd[10];
    char        epd_opt[4];
    /* @req HW-67. An IO expander behind the panel: chip ("" none), 7-bit address, bus (sda, scl), and per
     * board_io_expander_role_t (backlight, lcd reset, lcd power, touch reset, the init bus's cs, sck, sda) its pin,
     * -1 for none; expander_low has a bit per role that is active low, and one per role released to the
     * chip's pull-up instead of driven (expander_pull_up); expander_holds the line's exhold= ("0x44:0:1", "" none), charge_holds its chg= (HW-67). */
    char        expander[16];
    int         expander_address;
    int         expander_bus[2];
    int         expander_pins[7];
    int         expander_low;
    int         expander_pull_up;
    char        expander_holds[40];
    char        charge_holds[40];
    /* @req HW-88. The coprocessor's SDIO pins: clk, cmd, d0-d3, reset; the image compiles in none, so any -1 means no link. */
    int         coprocessor_pins[7];
    /* @req DEV-70. A co-processor's COBS UART on this chip's side, tx and rx (`colink=`); -1 none. */
    int         coprocessor_uart[2];
    /* @req HW-132. The cell: ADC pin, divider in hundredths, enable pin, chemistry code (power_battery.h); -1 no pin, 0 no divider. */
    int         battery[4];
    /* @req HW-83. Power enables held from display start, as the line carries them ("15:1,16:0"; "" none). */
    char        power_enable[20];
    /* @req HW-172. Relays and the RGB LED, as the line's `out=` carries them (board_io_out.h; "" none). */
    char        outputs[96];
    /* @req HW-173. What may wake the panel, as the line's `wake=` carries it (wake_line.h; "" none: the keys wake deep sleep). */
    char        wake[97];
    /* @req HW-172 @req PWR-8 @req DEV-43. I2C parts, as the line's `part=` carries them (board_io_part.h; "" none). */
    char        parts[105];
    /* @req HW-183. How the board reads charging, external power and a fitted cell, as the line's `bsense=` carries it
     * (board_io_power.h; "" it reads none). */
    char        battery_sense[39];
    /* @req DEV-69. A light sensor on an ADC pin, as the line's `light=` carries it (adc_light.h): pin, kind, load and pull-up
     * ohms, power pin and the level that powers it; -1 for what the board lacks. */
    int         light_sensor[6];
    bool        power_refused;           /* a stored pwr that did not parse: nothing of it is driven */
    bool        from_nvs;                /* false: nothing stored */
    const char *unset_why;               /* @req HW-1. Set (a literal) when no board is known: nothing is driven, and this says what is missing */
    /* @req DEV-28. Who wrote it: "serial" (a setup line), "page" (the page's
     * NVS image), "mqtt" (dn/setup/line), "" (the probe, or an older image). */
    char        src[8];
    /* @req HW-95. `pxby`: how a non-square pixel is corrected, "" auto, off or stretch. */
    char        pixel_by[8];
    /* @req HW-93. `dsicopy`: who copies a DSI flush into the framebuffer, "" auto, ppa or cpu. */
    char        dsi_copy[8];
} panel_config_t;

/* Which slot of sig[] carries the EPD busy pin - the one new role HW-23
 * added. -1 on i80/rgb: i80 addresses a parallel LCD controller, not an
 * SPI-only EPD one, and rgb has no controller at all, so neither bus can
 * have an e-paper panel on it. Same shared-accessor shape as
 * panel_backlight_slot() below, for the same stated reason: a slot number
 * inlined at more than one call site is a slot number that goes stale at
 * one of them. @req HW-23 */
int panel_busy_slot(panel_bus_t bus);
/* True once panel_display_start() brought up an EPD controller. The theme
 * and the motion model read the display class this decides. @req UI-35 */
bool panel_display_is_epd(void);
/* The colour e-paper's palette ("bwr", "bwy"); NULL on a black/white one and off e-paper. @req HW-46 */
const char *panel_display_epd_palette(void);
/* @req HW-133. A copy of the e-paper's bring-up check; false on a display that is not e-paper. */
struct epd_check;   /* epd_check.h, which only its readers include */
bool panel_display_epd_check(struct epd_check *out);
/* E-paper: the next frame is a full refresh, never a partial; elsewhere nothing. @req HW-39 */
void panel_display_full_next(void);
/* Milliseconds since the glass last finished a refresh; 0 while one is out. Elsewhere always long. @req PWR-2 */
uint32_t panel_display_quiet_ms(void);
/* E-paper: the controller off and its panel rail left as is, before deep sleep; elsewhere nothing. @req PWR-2 */
void panel_display_power_down(void);
/* E-paper: render again what a waking panel did not send while its screen came in; elsewhere nothing. LVGL task. @req PWR-2 */
void panel_display_release(void);

/* @req DEV-28. How the running backend drives the glass, fixed once the
 * display is up; the strings are static. Zeroed before the display starts. */
typedef struct {
    const char *ctrl, *bus;     /* bus: spi, i80, rgb, dsi, virtual */
    const char *wire;           /* what the controller is sent: rgb565, bw */
    const char *buf, *buf_mem;  /* LVGL render mode; where the draw buffers are */
    int bits, bufs, buf_lines;
    int epd_partials;           /* e-paper: partial refreshes between full ones */
    int rgb_bb;                 /* rgb: bounce-buffer lines the driver was given */
    const char *pixel_by;       /* @req HW-95. off, stretch or ppa as it runs; pixel_why: why not what the line asked, or NULL */
    const char *pixel_why;
    const char *dsi_copy;       /* @req HW-93. ppa or cpu as the DSI flush runs it; NULL: not a DSI panel */
} panel_display_desc_t;
void panel_display_describe(panel_display_desc_t *out);

/* Which slot of sig[] carries the backlight on this bus. Read from a constant
 * in three places before this existed, and wrong in one of them. */
int panel_backlight_slot(panel_bus_t bus);

/* Pixels per inch, from the geometry and whichever physical size the board
 * stated. Returns 150 - and says so once, in the log - for a board whose
 * physical size is unknown, because a default nobody can see is a measurement
 * nobody can question. This is what LumiLang converts "7mm" with. @req HW-11 */
int panel_dpi(const panel_config_t *c);

/* "rect" or "round", and never NULL. A board that never said gets "rect" and
 * one line in the log saying it was assumed - the same bargain panel_dpi()
 * makes, for the same reason: rect is right for almost every panel and wrong
 * in a way nothing downstream can detect. @req HW-11 */
const char *panel_shape(const panel_config_t *c);

/* @req HW-69. Boot and `setup` judge a configuration by this one function. sig[0] is a clock or strobe on every bus
 * but DSI, whose sig[0] is a reset that may sit behind the expander or not exist. */
static inline bool panel_config_describes_panel(const panel_config_t *config)
{
    return config->width > 0 && config->height > 0 && (config->sig[0] >= 0 || config->bus == PANEL_BUS_DSI);
}

/* @req HW-191. The swap the touch reads by, the picture's wiring with the touch-only key turned over: the axis maxima's frame. */
static inline bool panel_touch_swapped(const panel_config_t *config)
{
    return config->swap_xy != config->touch_swap_axes;
}

/* @req DEV-21. NVS up, once, before anything reads it: never aborts; an error leaves NVS down and the panel running. */
esp_err_t panel_nvs_start(void);
esp_err_t panel_nvs_error(void);   /* ESP_OK, or why panel_nvs_start() failed */
/* An unreported erase's answer (ESP_OK: none), and whether Wi-Fi and identity were written back. */
esp_err_t panel_nvs_erased(bool *kept);
/* Says once, through `send`, that a boot erased NVS; kept until `send` accepts it. */
void      panel_nvs_publish(bool (*send)(const char *line));

/* No board is compiled in: when nothing usable is stored this fails and `out` is blank (no id, every pin -1) with unset_why set. */
esp_err_t panel_config_load(panel_config_t *out);
/* @req HW-172. The board file's `part=` text for board `id`, "" for a board that states none. */
const char *panel_config_board_parts(const char *id);
/* @req DEV-44. Boot, ESP only (motion_sensor_esp.c): the declared motion sensor, if any, wakes the idle screen. */
void motion_sensor_open(const panel_config_t *config);
/* @req DEV-71. Boot, ESP only, in an image with CONFIG_PANEL_SENSOR_PRESENCE (presence_sensor_esp.c): the wake= line's presence sensor. */
void presence_sensor_open(const panel_config_t *config);
/* @req HW-260. ESP only, in an image built with CONFIG_BOARD_IO_TOUCH_BAR (touch_bar_esp.c): the declared IQS323 bar started, and
 * how many keys its zones make (3), or 0; then, once per key clock, the bar read when it has news, and whether key `key` is held. */
int  touch_bar_open(const panel_config_t *config);
void touch_bar_poll(uint32_t now_milliseconds);
bool touch_bar_held(int key);
/* @req DEV-46. A configuration still stored key by key moves into its blob, and its keys are erased once this image
 * is confirmed: panel_config_load() runs it once per boot, panel_ota_confirm() again. */
void      panel_config_settle(void);
void      panel_config_report(const panel_config_t *c);

/* @req WEB-3
 * The other direction. A merged image erases NVS on its way in, so the
 * configuration arrives from the browser over the console after the flash
 * rather than being found already on the board. Written whole; a half-updated
 * configuration is worse than none, because the reader cannot tell which half
 * is stale. */
esp_err_t panel_config_store(const panel_config_t *c);
esp_err_t panel_config_forget(void);

/* @req HW-46. The stored `epd` choice read back, with the declared mode in `opt`; tri-colour unconfirmed on glass.
 * Set is the same validation and key `setup epd=` uses; a change applies at the next boot. A stuck colour refresh
 * adds a strike, the last returns the board to the proven driver. */
bool      panel_epd_tri(char *opt, size_t n);
esp_err_t panel_epd_set(const char *choice);
void      panel_epd_strike(bool completed);

/* @req DEV-29 @req HW-73. The configuration a setup line replaces is kept ("panelprev") so `setup restore` and a
 * revert can put it back. keep_previous() before a store; restore() swaps the two (a second restore undoes the first),
 * names the one now in force in `id` ("" = not set up), and is ESP_ERR_NOT_FOUND when nothing was ever kept.
 * screen_confirm.h's panel_settings_propose() is the one caller that changes a board setting. */
esp_err_t panel_config_keep_previous(void);
esp_err_t panel_config_restore(char *id, size_t n);
/* "panelprev" read back (ESP_ERR_NOT_FOUND: none), and emptied, so a revert ends not set up. */
esp_err_t panel_config_previous(panel_config_t *out);
esp_err_t panel_config_forget_previous(void);

/* A person's choices live here, never in "panelcfg", which the probe erases whole on every re-measure. */
#define PREFS_NS "prefs"   // namecheck: ok moved from panel_config.c unchanged; the panel directory's rename pass takes it

/* The navigation mode a person chose - "gesture", "buttons" or "edge"
 * (navbar.h) - kept apart from the probe's measurements so a re-flash of the
 * panel configuration cannot take it away. "gesture" when nothing is stored.
 * Strings rather than an enum so this header does not have to know what the
 * navigation bar is. */
void      panel_pref_nav_load(char *out, size_t n);
esp_err_t panel_pref_nav_store(const char *mode);

/* How long the panel waits before it dims, and before it goes off. @req UI-13
 *
 * Seconds, and 0 for never - an always-on panel is a legitimate answer and is
 * what a picture frame wants, where a light switch by the door wants the
 * opposite. Kept in the same preferences namespace as the navigation mode and
 * for the same reason: a re-flash of the panel configuration must not take a
 * person's settings with it.
 *
 * Loading never fails. A board with nothing stored gets the defaults, and a
 * pair stored the wrong way round - dim at or after off, which would make the
 * dim state unreachable - is corrected to no dim at all rather than obeyed
 * into a state nobody can observe. */
void      panel_pref_timeout_load(int *dim_s, int *off_s);
esp_err_t panel_pref_timeout_store(int dim_s, int off_s);

/* Whether the debug FPS chart overlay is on - fps_overlay.c draws it,
 * ui_settings.c's row flips it. Same "prefs" namespace and the same reason
 * as the two pairs above: a re-probe must not take a person's choice with
 * it. Off when nothing is stored, which is also the shipped default.
 * @req UI-33 */
void      panel_pref_fps_load(bool *out);
esp_err_t panel_pref_fps_store(bool on);

/* @req UI-194. The theme choice a person made, as theme_choice_write() wrote it, into `prefs/theme`. */
esp_err_t panel_preference_theme_store(const char *line);

/* @req UI-120. The backlight level a person chose, in the same namespace: 0 when nothing is stored. */
int       panel_preference_backlight_load(void);
esp_err_t panel_preference_backlight_store(int level);

/* @req UI-18 @req HW-70. The rotation on the glass, in degrees; panel_rotation.c, every backend.
 * The swap/mirror triple is wiring and no turn changes it. Touch reads upright at the mounting rotation.
 * Live-capable: false before a panel is up and where nothing can turn it (the bench's direct framebuffer). */
bool      panel_orient_live_capable(void);
/* What is on the glass now, not what storage holds; false, *out untouched, where no panel is up. */
struct board_io_orientation;   /* board_io_orient.h's, kept out of this header's includes */
bool      panel_orient_state(struct board_io_orientation *out);
/* The path choice as stored ("auto" for none), and in `out` the choices this backend takes as themselves,
 * comma-joined, "auto" first ("" before a panel is up); up/device's rotate_set and rotate_modes. */
const char *panel_orient_choice(void);
void      panel_orient_modes(char *out, size_t size);
/* "bus", "ppa" or "controller" where the choice stored runs as another path, else NULL; up/device's rotate_why. */
const char *panel_orient_why(void);
/* Turns the glass, the touch and LVGL's resolution live; -1 and NULL keep the degrees and the path.
 * Not stored: the confirm seam (apply, then commit or apply the previous). ESP_ERR_INVALID_ARG for
 * any rotation but 0/90/180/270 or a path but auto/controller/cpu/ppa, counted in panel_orient_refusals(). */
esp_err_t panel_orient_apply(int degrees, const char *rotate_by);
/* Stores what panel_orient_apply() applied. */
esp_err_t panel_orient_commit(void);
/* Requests panel_orient_apply() refused since boot. */
int       panel_orient_refusals(void);
/* Writes `value` to the controller's register 0x36 raw and logs it: a glass test of whether it obeys MADCTL.
 * ESP_ERR_NOT_SUPPORTED where there is no command channel. */
esp_err_t panel_orient_madctl(uint8_t value);

/* What "off" costs this panel: whether the glass goes dark, or the image just
 * stops being updated. @req UI-13
 *
 * The seam #41's `emission` axis lands in. Until it exists the answer is
 * derived from the one physical fact the board data already carries - a
 * backlight pin - because a panel with a light to switch off is a panel whose
 * off is dark, and a panel with none can only stop drawing. That is a
 * narrower question than emission and it is answered here alone, so when a
 * board can state what it emits, this function reads that field and every
 * caller stays as it is. */
bool      panel_darkens(const panel_config_t *c);

/* @req HW-33 @req UI-100. The board's keys as a keypad (panel_keys.c); the scheme follows from how many keys
 * there are (keyscheme.h). Nothing without a first key (keys[0] < 0). */
esp_err_t panel_keys_start(const panel_config_t *c);
/* Whether the keys drive a focus ring (any scheme but a touch board's one system key): the nav bar is then the buttons. */
bool panel_keys_navigate(void);
/* The input devices registered: whether one is a touch pointer, and how many are keypads or encoders. */
void panel_input_devices(bool *pointer, int *keypads);

/* The console that receives it, and says what this board is. */
/* @req HW-131. `config` is read for the UART0 pins it uses, unless it is blank (`unset_why`). */
void panel_setup_start(const panel_config_t *config);
void panel_setup_announce(const panel_config_t *cfg);
/* One console line, when its first word is a door command; false, untouched,
 * otherwise. For a reader that owns the UART (sim_control.c). @req WEB-16 */
bool panel_setup_feed(const char *line);

/* Whether a typed line arrived on UART0 / native USB this boot (the fingerprint's con). */
void panel_setup_console_seen(bool *u0, bool *usj);

/* @req HW-37. The pins this configuration and its board's holds claim, as a mask. */
uint64_t panel_lumip_owned(const panel_config_t *c);
/* @req HW-131. True when the owned-pin mask holds either of the chip's UART0 pins. */
static inline bool panel_uart0_pins_used(uint64_t owned, int tx_gpio, int rx_gpio)
{
    return ((owned >> tx_gpio) | (owned >> rx_gpio)) & 1;
}
/* After every plugin started (a capability claims its pins in init()), from the task that
 * brought LVGL up: collects and prints the fingerprint once on a task of its own. The bench owns no pin. */
void panel_lumip_start(void);
/* The record, or NULL until collected. cap_control_fingerprint() hands it to a transport. */
const char *ctrl_fingerprint(void);

/* @req DEV-29. A setup line's fields (or "restore") from dn/setup/, already
 * gated by panel_setup_mqtt.c: Wi-Fi refused, a new strap pin refused, every
 * answer also handed to `say`, the configuration put on trial. Restarts when
 * it stores; returns when it refused. */
void panel_setup_remote(char *fields, void (*say)(const char *line));   /* cuts `fields` up in place */
/* @req HW-1. Blocks for ever, saying `why` as a needcfg line now and every 5 s; returns only when a setup line is stored
 * and the panel restarts. A board with none is never started on a timeout. */
void panel_setup_wait(const char *why);

/* @req HW-1. The boot's steps up to the board's pins, as a table so a test can watch each. */
typedef struct {
    esp_err_t (*load)(panel_config_t *config);
    void      (*console)(const panel_config_t *config);
    void      (*wait_for_setup)(const char *why);
    esp_err_t (*display)(const panel_config_t *config);
    bool      (*coprocessor)(const panel_config_t *config);
    void      (*outputs)(const panel_config_t *config);   /* @req DEV-42: optional; each output in its boot state before the display */
    void      (*dark)(const panel_config_t *config);      /* a display that draws nothing, when `display` failed */
} panel_boot_steps_t;
/* The only road to a board's pins: false, with display and coprocessor untouched, when no board is known. */
bool panel_boot_board(const panel_boot_steps_t *steps, panel_config_t *config);
/* @req OTA-4. Starts the display. One that fails is tried again over three starts; then, on an image not yet confirmed, or
 * where the setting names what this image cannot drive, the panel runs on with `dark`, so it stays reachable and updatable. */
void panel_display_boot(esp_err_t (*start)(const panel_config_t *config), void (*dark)(const panel_config_t *config),
                        const panel_config_t *config);
/* True when this start runs without its display: an unconfirmed image is not kept then. */
bool panel_display_dark(void);
/* The display loop starts on its first screen, watched and part of the display's try, and has finished its first pass. */
void panel_boot_draws(void);
void panel_boot_done(void);
/* Restarts as crash_report_restart() does, counted as a try of the display that failed. */
void panel_boot_failed(const char *cause) __attribute__((noreturn));
/* The start guard ran out: counted the same way only while the display was starting or on its first screen. */
void panel_boot_overdue(void) __attribute__((noreturn));
/* @req HW-88. Calls `link` with the seven stated SDIO pins; with any unstated it calls nothing and returns false with `why` set. */
bool panel_coprocessor_bring_up(const panel_config_t *config, bool (*link)(const int pins[7]), const char **why);

/* Brings the panel up and binds it to LVGL. After this, LVGL owns the screen
 * and everything else in this app talks to LVGL rather than to esp_lcd. */
esp_err_t panel_display_start(const panel_config_t *c);
/* LVGL with a display of the panel's size and no buffer, so it lays out and draws nothing; after panel_display_start() failed. */
void      panel_display_none(const panel_config_t *c);
void      panel_display_backlight(bool on);
void      panel_display_light(bool lit);   /* @req HW-176: the light for presence on/off; a flagged board's controller is blanked too */
/* @req HW-180. The light shown while on, 1-100; whether this board dims at all (the bench says so when built to). */
void      panel_display_backlight_level(int level);
bool      panel_display_dims(void);

/* UI-17's watermarks, for a reader that is not holding the board. @req UI-21
 *
 * The numbers already existed; the way out did not. panel_display.c samples
 * all four and prints them on one ESP_LOGI from inside the touch task, only
 * when a watermark has moved and only while somebody is touching the panel -
 * so a board with nobody's finger on it is silent by design, and a board a
 * long way away is silent in practice, because nothing subscribes to its
 * UART. There was no verb. A panel could measure its own redraw and had no
 * way to say what it measured, which is the gap this closes: the same four
 * counters, on the line the fleet already reads.
 *
 * A snapshot, not a stream. Every field is a monotonic high-water mark or a
 * monotonic count, so two reads a scroll apart are a difference and that
 * difference is the measurement - the same shape as `heap_min` on the line
 * this joins. Nothing here resets them: an instrument whose reader can zero
 * it is an instrument where the second reader gets a different answer from
 * the first, and this line has more than one reader by construction (the
 * HEALTH verb, the retained health topic, and the console timer).
 *
 * Which of these a board can actually answer depends on the backend, and the
 * `target` field already on the line is what says which backend it is:
 *
 *  - panel_display.c fills all four.
 *  - board_qemu.c fills refr_ms and flushes - a refresh is LVGL's own bracket
 *    and a present is a real transfer - and leaves the two touch gaps at zero,
 *    because the bench has no touch controller to poll and no task polling it.
 *    A zero there is "this backend does not sample a finger", not "the finger
 *    was sampled perfectly".
 *
 * `flushes` is the one field whose ZERO is the finding rather than the
 * absence of one: on a board that is visibly drawing, it means the
 * transfer-complete callback never arrived and the display is running on
 * flush()'s immediate-answer fallback. panel_display.c says so where it
 * registers the callback. */
typedef struct {
    uint32_t refr_ms;      /* longest single refresh cycle, start to finish */
    uint32_t poll_gap_ms;  /* longest a finger went unsampled */
    uint32_t read_gap_ms;  /* longest LVGL went without asking for a sample */
    uint32_t flushes;      /* transfers the hardware has reported finished */
} panel_perf_t;

/* Never fails and never blocks: four aligned word loads out of BSS, safe to
 * call from the control channel's reader task while the LVGL task is writing
 * them. A torn read would cost one stale watermark and this is a watermark
 * that only ever grows. */
void panel_perf_read(panel_perf_t *out);

/* @req HW-75. The last touch sample in the controller's own frame (the configured mirror and swap undone) and its
 * strength (-1: not reported); false where this backend has none. Samples answered and reads failed, since boot. */
bool panel_touch_raw(int *x, int *y, int *strength);
void panel_touch_counts(uint32_t *samples, uint32_t *errors);
/* @req HW-40. Four presses at the points shown (x, y) that read raw counts (raw_x, raw_y): an XPT2046's fit, applied
 * at once and written to `fit` (tcal's five numbers); false where no resistive controller is driven or they do not fit. */
bool panel_touch_calibrate(const int *x, const int *y, const int *raw_x, const int *raw_y, int fit[5]);

/* How far the glass trails a drag, and how evenly the finger is watched.
 * @req UI-90
 *
 * Windows, not watermarks, so on `up/input` and not UI-21's health line,
 * whose fields only grow. Recomputed on the LVGL task every 30 s. lat_*: the
 * last `lat_n` (at most 64) moves that reached the glass; cost_*: the last
 * 64 drag writes; gaps: the last 30 s; stage means and drag counters: the
 * last 30 s that had a drag. All 0, "not measured", with no finger to sample
 * (board_qemu.c, the host). */
typedef struct {
    uint16_t lat_n;                      /* moves in the latency window */
    uint16_t lat_p50, lat_p95, lat_max;  /* ms, touch sample to the last transfer of the refresh that drew it */
    uint16_t st_read, st_write, st_wait, st_draw;   /* ms, mean: sample->read, read->written, written->refresh start, refresh start->done */
    uint16_t poll_p50, poll_p95;         /* ms between touch samples */
    uint16_t read_p50, read_p95;         /* ms between LVGL's reads */
    uint16_t moves_s, writes_s;          /* drag writes that moved a value, and all drag writes, per second of drag */
    uint16_t drag_refr, drag_shown;      /* refreshes drawn during drags, and those that drew a new drag value */
    uint16_t cost_p50, cost_p95;         /* us per drag write: the local table and its repaint */
    uint16_t stk_touch, stk_ui;          /* bytes of stack never touched: the touch task, the LVGL task */
} panel_input_t;

/* The last report's figures, and the two tasks' stack high-water marks read
 * now. LVGL task (it is where the figures are written). */
void panel_input_read(panel_input_t *out);

/* Recomputes the figures from the windows. LVGL task, every 30 s
 * (ctrl_service's health timer); a no-op on a backend with no finger. */
void panel_input_report(void);

/* Wi-Fi that only asks once. Returns immediately; the callback fires on the
 * LVGL task when the link comes up, which may be seconds later or never. A radio that does not start is said by
 * panel_wifi_unavailable(), and the panel runs on without it. */
typedef void (*panel_wifi_cb_t)(bool connected);
esp_err_t panel_wifi_start(panel_wifi_cb_t on_change);
/* @req HW-88. A radio-less chip's coprocessor link, up before any Wi-Fi call; false (and said) when it is not, and
 * panel_wifi_start() then starts nothing. */
bool      panel_wifi_coprocessor(const panel_config_t *config);
/* @req HW-88. Why Wi-Fi is not available this boot (a literal), or NULL. */
const char *panel_wifi_unavailable(void);
bool      panel_wifi_is_connected(void);
void      panel_wifi_ssid(char *out, size_t n);
void      panel_wifi_forget(void);
/* Whether this board already knows a network. Reads NVS, so it answers before
 * the radio has started and can decide which screen a boot comes up on. */
bool      panel_wifi_have_creds(void);

/* Asking on the glass rather than through a phone. A board with a touchscreen
 * has an input device attached to it already, so the access point and its one
 * page are the fallback for a board whose touch does not work - not the only
 * way in. Both write the same two keys and restart the same way. */
typedef struct {
    char   ssid[33];
    int8_t rssi;                         /* the strongest access point of this name */
    bool   open;                         /* every access point of this name is open */
    bool   security_differs;             /* some of them open, some secured */
} panel_wifi_ap_t;
/* Starts a scan on its own task and returns at once; a scan takes seconds and
 * must not run where a widget is drawn. Poll _busy(), then _take() hands over
 * the heap rows (one per name, strongest first) for the caller to free. @req PROV-3 */
bool      panel_wifi_scan_start(void);
bool      panel_wifi_scan_busy(void);
int       panel_wifi_scan_take(panel_wifi_ap_t **rows);
/* Stores the credentials and restarts into them; returns only when they could not be stored. */
esp_err_t panel_wifi_provision(const char *ssid, const char *pass);
/* Stores them in NVS `wifi` and nothing else; the next boot joins. */
esp_err_t panel_wifi_store(const char *ssid, const char *pass);

/* Pulls a new firmware image from a static URL and reboots into it. Safe to
 * call from a button handler - it runs on its own task and reports progress
 * through the callback. */
typedef void (*panel_ota_cb_t)(int percent, const char *state);
void      panel_ota_start(panel_ota_cb_t progress);

/* Chain-loading on a 4 MB board (panel_chain.c; weak no-ops in panel_ota.c for an image or tier without it). @req OTA-11 */
bool panel_chain_table(void);                                       /* this flash has `loader` and `app` slots */
bool panel_chain_install(const char *version, const char *url);     /* store-channel install: order + handover; false if refused */
bool panel_chain_verb(const char *args, const char *self, char *out, size_t n);   /* CHAIN; true: restart */
void panel_chain_restart(void);
void panel_chain_boot(void);                                        /* the loader's last outcome, said once */
/* @req OTA-15: what the loader slot holds ("empty" when no image); false off a chain table. */
bool panel_chain_loader(char project[32], char version[32]);
void panel_loader_verb(const char *args, const char *self, char *out, size_t out_size);   /* LOADER: starts the install */
/* Checks the manifest a minute after the network comes up, then hourly (OTA-3), and installs anything newer, unattended.
 * Safe only because the fetch is TLS-verified, OTA-2 signing refuses another
 * key's image, and a new image is on probation until its origin answers. */
void      panel_ota_watch_start(void);
bool      panel_ota_in_progress(void);
/* Take and give back the exclusive right to write the update partition.
 * panel_ota_claim() returns false when something already holds it - the watch
 * task, a button-driven check, or another push. The test-and-set is the point:
 * panel_ota_in_progress() answers a question, this pair takes the thing.
 * @req DEV-14 */
bool      panel_ota_claim(void);
void      panel_ota_release(void);
const char *panel_ota_running_version(void);
/* Hex digest prefix of the key this image accepts updates from; NULL if it checks none. */
const char *panel_ota_key(void);
/* True while the running image is on probation: the bootloader marked its
 * slot pending-verify and nothing has cancelled the rollback yet, so the next
 * reset - any reset, from any cause - boots the slot this image replaced.
 * @req OTA-4 @req OTA-6
 *
 * Public because a reset is no longer something only this file causes. The
 * control channel's RESTART verb has to know that a reboot it was asked for
 * would be a rollback nobody asked for, and asking here rather than reading
 * the partition state a second time keeps one answer to "is this board about
 * to be rolled back". */
bool      panel_ota_unconfirmed(void);
/* Cancels the rollback when the image is on probation; a no-op otherwise. */
void      panel_ota_confirm(void);
/* OTA-23's receive-only boot; CMakeLists.txt sets 0 on a chain-load table, where the loader downloads (OTA-11). */
#ifndef PANEL_OTA_RECEIVE
#define PANEL_OTA_RECEIVE 1
#endif
#if PANEL_OTA_RECEIVE
/* True in a boot that starts no app and only receives an update. @req OTA-23 */
bool      panel_ota_receive_only(void);
/* After a transfer of `version` failed, which the apps' RAM may have caused: restarts into that boot. Returns in one, on
 * probation, on a sleeper and once the version has had its restarts (ota_probation.h). @req OTA-23 */
void      panel_ota_receive_restart(const char *version, const char *why);
/* Ends that boot: a restart into the one that starts every app. */
void      panel_ota_leave_receive_only(void);
#else
static inline bool panel_ota_receive_only(void) { return false; }
static inline void panel_ota_receive_restart(const char *version, const char *why) { (void) version, (void) why; }
static inline void panel_ota_leave_receive_only(void) {}
#endif
/* A person's word, from the cable or the user's broker account: confirms an image on probation. `reply` gets "confirmed <version>" or "already confirmed". @req OTA-20 */
void      panel_ota_confirm_by_hand(char *reply, size_t size);
/* @req OTA-20 @req OTA-21 */
void      panel_ota_keep_handover(void);
void      panel_ota_ran_stable(void);
void      panel_ota_crash_boot(void);
bool      panel_ota_crash_loop(void);
const char *panel_ota_rolled_back_why(void);
/* Raises the build floor in NVS to the running image's number before a chain handover: the loader holds its image to it. @req OTA-2 */
void      panel_ota_floor_raise(void);
/* A panel that sleeps (PWR-5). One unattended check now, run by the watch task; false when it cannot start. */
bool      panel_ota_wake_check(void);
/* The followed channel changed: forget its ETag and check it now. */
void      panel_ota_channel_changed(void);
#if PANEL_UPDATE_CHANNEL
/* @req OTA-18. The channel followed: "stable" or "dev", "pinned" while a console `follow <url>` wins over both. */
const char *panel_ota_channel(void);
/* Starts a switch to the channel `name`: NULL once it is under way, else why it was refused here and now. The OTA task
 * stores the channel only after the new manifest names an image for this panel; the note says how it ended. */
const char *panel_ota_channel_ask(const char *name);
/* Starts the switch from the pinned address (`ota/url`) to Production: NULL once under way, else why not. The pin is
 * erased only when Production's manifest names an image for this panel. Only the settings sheet's confirm calls it. */
const char *panel_ota_unpin(void);
/* Why the last switch found no image to follow ("" when it did, or none was made this boot), and a count that moves when it ends. */
const char *panel_ota_channel_note(void);
uint32_t  panel_ota_channel_serial(void);
#endif
/* Steps the transfer has reported this boot: a count that stops moving is a stalled transfer. */
uint32_t  panel_ota_progress_count(void);
/* The running image never confirmed: boot the image before it; the install's try count decides a refusal. Returns only where there is none. */
void      panel_ota_rollback(void);
/* The version the bootloader left behind at this boot; "" until the watch task has looked it up (it verifies the image), and when none. */
const char *panel_ota_rolled_back(void);
/* True once a manifest fetch this boot got a 200 and parseable JSON from the followed origin. @req OTA-4 */
bool      panel_ota_origin_answered(void);
#if PANEL_SIM
/* True when NVS names a channel to follow (`ota/url`): the bench watches only then. */
bool      panel_ota_follows_named(void);
#endif
/* Seconds since the manifest was last actually fetched this boot -
 * successfully or not - or -1 if it has not been fetched yet (before the
 * first Wi-Fi connection, since panel_ota_watch_start()'s task only begins
 * once the network first comes up). A plain elapsed-time read rather than a
 * capability enum: OTA checking is a repeating action that either has run at
 * least once or hasn't, and every run updates the same one answer, which a
 * timestamp captures directly. */
int64_t   panel_ota_seconds_since_check(void);
/* How that check, or the install it started, ended: a literal, "" before the first. `*again`: the cause may pass by itself
 * and the panel asks again unattended. @req OTA-3 */
const char *panel_ota_outcome(bool *again);
/* The manifest this panel is following - the compiled-in one, or whatever was
 * stored over it. Public because the store needs to be able to say what is
 * being followed, and two copies of "where do I look" is how a panel ends up
 * reporting one channel and updating from another. */
void      panel_ota_manifest_url(char *out, size_t n);
/* The hold on the watch. A hand build - version ending `.dev` - holds by
 * default and is never replaced by the store's image; FOLLOW HOLD and FOLLOW
 * RELEASE on the control channel move it at runtime, and nothing stores it,
 * so a reboot returns to the rule. @req OTA-5 */
bool      panel_ota_held(void);
void      panel_ota_hold(bool hold);
/* @req OTA-3. Where updates come from: the firmware site (lumilang.ai, the default; OTA-18's channel picks its
 * manifest), the server's signed offer (OTA-24), or nowhere unattended (a person's Check still asks the site). Stored
 * as NVS ota/src; names "lumilang", "server", "off". Managed: a server said it manages this panel (OTA-24). */
typedef enum { UPDATE_SOURCE_SITE, UPDATE_SOURCE_SERVER, UPDATE_SOURCE_OFF, UPDATE_SOURCE_COUNT } update_source_t;
update_source_t panel_ota_source(void);
void      panel_ota_source_set(update_source_t source);
const char *panel_ota_source_name(void);
bool      panel_ota_source_named(const char *name, update_source_t *source);
bool      panel_ota_managed(void);

/* @req PLG-1
 * The store. "Installing a plugin" is switching which manifest this panel
 * tracks: a plugin set is composed into an image on a build machine, and the
 * image arrives down the update path above. Nothing here downloads anything.
 * See panel/main/panel_store.c. */
const char *panel_store_origin(void);

/* Start publishing this panel's log to the debug broker, if one was compiled
 * in. Inert otherwise, and safe to call on an image that has no broker - which
 * is every image that was not deliberately built for debugging. Call it once
 * the network is up: it needs a route, and nothing before that point could be
 * published anyway. See panel_mqtt_log.c for why the transport is plaintext.
 *
 * Also subscribes to this device's own dn/ota topic: a message there runs
 * exactly one panel_ota_start() cycle - the same check-and-install the watch
 * task already runs on its own timer, just now instead of within the next
 * minute. What it reaches is said on the log and drawn by the update screen,
 * which every path shares. @req DEV-12 */
void panel_mqtt_log_start(void);
void      panel_store_channel(char *out, size_t n);
bool      panel_store_following_store(void);
/* The set identifier out of the running version string (PLG-5), or false for a
 * firmware that was not composed - which is this application today. */
bool      panel_store_set(char *out, size_t n);
esp_err_t panel_store_follow(const char *url, char *why, size_t whyn);
esp_err_t panel_store_unfollow(void);

/* The panel's own screens are the boot screen, the network picker and the server join; otherwise the home app shows. A later render
 * deletes a screen, so hold no pointer into one (CAP-1). On the LVGL task only. @req UI-10 @req UI-213 */
void  panel_home(void);   /* the home app, or the view that says there is none */
/* The boot screen, ESP_OK when it is up or has given way; `service` runs each pass of the UI loop, `end` hands the glass
 * to the app, `event` takes the tap that opens settings. @req UI-210 */
esp_err_t ui_boot_show(void);
bool  ui_boot_up(void);
void  ui_boot_service(void);
void  ui_boot_end(void);
bool  ui_boot_event(const char *verb);
bool  ui_german(void);   /* the panel's language setting; false, so English, in an image without one */
void  ui_wifi_show(void);
bool  ui_wifi_text(const char *verb, const char *text);   /* the picker's name or password field: true when taken; a password restarts into the network */
/* The join of a panel with no server (PROV-2): main.c's loop offers it once online, Settings while it is open. */
bool  ui_server_available(void);
bool  ui_server_forgettable(void);
void  ui_server_service(void);         /* each pass of the UI loop: a finished pairing leaves the glass by itself */
bool  ui_server_forget_asking(void);   /* Forget server was tapped: Settings shows its confirm */
bool  ui_server_verb(const char *verb, const char *text);   /* sys.server and its children, a typed address in `text` */
/* Handles the `sys.` verbs the picker emits, and returns whether the verb was
 * one of them - the same shape as ui_settings_event() below, and chained
 * beside it in main.c's on_emit(). */
bool  ui_wifi_event(const char *verb);

/* Device settings, pulled down from the top edge. @req UI-3
 *
 * Panel-owned rather than a plugin, and for the same reason the gestures are:
 * it has to be in every image, including one with no set composed into it.
 * Unlike the screens above it draws onto the display's top layer, so it can be
 * pulled down over whatever an app is showing without disturbing it. */
void ui_settings_show(void);
/* A screen that found no memory: the glass says so for a few seconds, then home. UI task. @req DEV-72 */
void panel_no_room(void);
void ui_settings_hide(void);
bool ui_settings_visible(void);
/* Handles a `sys.` verb from its own sheet. Returns whether it was one. */
bool ui_settings_event(const char *verb);
/* The rotation field's pick, as text with its verb: true when taken (applied on the next LVGL pass). @req UI-115 */
#define SETTINGS_VERB_ROTATE "sys.rotate"
bool ui_settings_text(const char *verb, const char *pick);
/* @req UI-120. A number a sheet control emits (the backlight slider), applied at once; false when `verb` takes none. */
#define SETTINGS_VERB_BRIGHTNESS "sys.brightness"
bool ui_settings_value(const char *verb, double value);
/* The turn on the glass changed (a pick, an undone trial): an open sheet or Display screen says the turn it is in now. */
void ui_settings_turned(void);
void ui_settings_service(void);   /* a check or a channel switch has ended: the open sheet says how (OTA-3, OTA-18) */
/* Whether one of the panel's own screens the person opened (provisioning) holds the whole screen. The plugin set is
 * still the active app while that is true, so the gestures ask before deciding there is nowhere to go, and no view of
 * its is rendered. */
bool ui_settings_handed_off(void);
void ui_settings_hand_off(void);
void ui_settings_took_back(void);
