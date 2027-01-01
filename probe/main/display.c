/*
 * Panel and touch bring-up.
 *
 * Everything above this file reads registers. The panel cannot be read: the
 * display bus is write-only in the direction that matters, so "did it work"
 * is a question only a person looking at the glass can answer. That is the
 * one place this probe is entitled to ask.
 *
 * The questions are chosen so a wrong answer is diagnostic rather than a
 * failure. Solid blue where red was asked for names a BGR panel. A dark screen
 * names the backlight or the init sequence. A garbled one names the bus width
 * or the clock. Each is a different fix, and the operator does not have to
 * know any of that to answer "what colour is it".
 *
 * Pins come from the map the setup service sends (`lamp map`), never from a guess: a pin it leaves unknown is
 * never driven.
 */
/* @req HW-4 begin */
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
/* esp_gpio_is_reserved(): no public wrapper exists, and this header is in
 * esp_hw_support's public include directory - see rgb_panel_up(). */
#include "esp_private/esp_gpio_reserve.h"
#include "esp_lcd_panel_io.h"
#include "soc/soc_caps.h"
#if SOC_LCD_RGB_SUPPORTED || SOC_MIPI_DSI_SUPPORTED
#include "esp_heap_caps.h"
#endif
#if SOC_LCD_RGB_SUPPORTED
#include "esp_lcd_panel_rgb.h"
#endif
#include "esp_lcd_panel_ops.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "panel_map.h"
#include "logic.h"
#include "board_io_init_driver.h"
#include "probe.h"
#include "board_io_display.h"
#include "board_io_flush_cost.h"
#include "board_io_pad.h"
#include "board_io_letter.h"
#include "board_io_expander_lines.h"
#include "epd_colour.h"
#include "epd_panel.h"
#include "board_io_orient.h"
#include "board_io_st7701.h"
#include "board_io_touch_spi.h"
#include "board_io_i2c.h"
#include "board_io_touch.h"

#define STRIP_ROWS 20

#if SOC_LCD_I80_SUPPORTED
static esp_lcd_i80_bus_handle_t   s_i80;
#endif
static bool                       s_spi_bus_up;
#if SOC_MIPI_DSI_SUPPORTED
static bool                       s_dsi;     /* s_panel and s_io are board_io_dsi_open's, so its bus and LDO go back with them (HW-154) */
#endif
static const probe_board_t       *s_epd_board; /* set while the driver in use is an e-paper's: no backlight, its pins let go on the way down (HW-98) */
static esp_lcd_panel_io_handle_t  s_io;
static esp_lcd_panel_handle_t     s_panel;
static esp_lcd_touch_handle_t     s_touch;
static const probe_board_t       *s_up;      /* the board currently driven */
static board_io_flip_t            s_picture_flip; /* the touch is turned by the flips the picture took, never the map's (a DSI picture takes none) @req HW-194 */
static SemaphoreHandle_t          s_flushed; /* one give per finished transfer */
static const probe_board_t       *s_last;    /* survives panel_down, for reapply */

/* Colour faults that can only be fixed by rebuilding the bus or the panel.
 * Invert and gap are runtime ops and are not here. */
static bool s_bgr, s_swap_bytes;
static board_io_flip_t s_touch_flips;   /* the staged map's tswap_xy, tmirror_x, tmirror_y */
static int s_touch_mount;   /* its rotm */

/* @req HW-152. The staged map's expander lines (reset, power, backlight), set by the map and started with the panel. */
static board_io_expander_wiring_t s_expander_wiring;
_Static_assert(sizeof ((lamp_map_t *) 0)->expander_holds <= BOARD_IO_HOLD_TEXT && sizeof ((lamp_map_t *) 0)->expander_pins == sizeof s_expander_wiring.pins,
               "lamp_map_t's expander fields are board_io's");

/* On a 16-bit 8080 bus the ILI9488 takes commands and 8-bit parameters on
 * D15..D8 - the upper lanes - while esp_lcd puts them on the lower ones,
 * mapping data_gpio_nums[i] straight to LCD_DATA_OUT[i]. When those disagree
 * the panel never receives a valid command: init reports success because
 * nothing reads back, every transfer completes, and no pixel lands.
 *
 * LovyanGFX resolves it in its GPIO matrix setup, routing pins[i] to
 * LCD_DATA_OUT[i+8] and pins[i+8] to LCD_DATA_OUT[i]. We have no matrix to
 * edit, so we hand esp_lcd the halves the other way round, which is the same
 * thing by a different route. */
static bool s_swap_data_halves;

/* @req HW-8. What the panel is driven at (PL_AT_*), the clock its bus opened at, and per bring-up the pins that lost the read-back,
 * the ones nothing may read back, and the outputs the bring-up took. */
static pl_at_t s_at;
static int s_clock_hz;
static unsigned long long s_failed, s_untested, s_outputs;

int probe_panel_clock_hz(void) { return s_clock_hz; }

/* Pins no bring-up may drive this run, whatever map names them. @req HW-8 */
static unsigned long long s_never_drive;

void probe_panel_never_drive(unsigned long long mask)
{
    s_never_drive = mask;
}

bool probe_pin_never_drive(int gpio)
{
    return gpio >= 0 && gpio < 64 && (s_never_drive >> gpio & 1ULL);
}

/* Whether a draw lands synchronously.
 *
 * On SPI and i80 esp_lcd_panel_draw_bitmap *queues*: the DMA reads the buffer
 * after the call returns, which is why every draw here waits for one
 * on_color_trans_done per strip before freeing it. An rgb panel has no panel_io
 * and therefore no such callback - draw_bitmap is a memcpy into the frame
 * buffer the refresh DMA is already scanning, and it has finished when it
 * returns. Waiting for a semaphore nothing gives would cost a second per strip
 * and 24 seconds for one 800x480 fill. */
static bool s_sync_draw;

/* The timing the next rgb panel is built with. Set by the caller because it is
 * the thing the operator's description corrects, and correcting it means
 * building the bus again. */
static pl_rgb_timing_t s_rgb_timing;
static bool s_rgb_timing_set;
/* The timing a panel actually came up on, which is not the same object as the
 * one seeded above: the ladder corrects polarity, porches and the pixel clock
 * from what the operator describes, and it is the corrected copy that has to
 * reach the next firmware. On this bus the timing IS the driver - a panel
 * handed a generated default where a corrected one was needed shows the same
 * rolling band the correction was made to remove. */
static pl_rgb_timing_t s_rgb_used;
static bool s_rgb_used_set;

bool probe_panel_rgb_used(pl_rgb_timing_t *out)
{
    if (!s_rgb_used_set) {
        return false;
    }
    if (out) {
        *out = s_rgb_used;
    }
    return true;
}

/* Whether the next rgb bring-up is the four control pins alone.
 *
 * Not a different driver and not a different peripheral - the same
 * esp_lcd_new_rgb_panel, the same timing, the same frame buffer in the same
 * PSRAM, with -1 in the sixteen data_gpio_nums. The IDF driver guards every
 * data line with `>= 0` before it routes the signal to a pad, so the sixteen
 * simply never reach the outside; everything the panel needs in order to scan
 * is generated exactly as it would be in a full trial. That identity is the
 * point: a control set proved this way is proved for the trial that follows,
 * because nothing about the peripheral's configuration differs between them. */

/* @req HW-31. The 3-wire init bus of the candidate being driven, -1 for none. */
static signed char s_init_spi[3] = {-1, -1, -1};

/* The outputs the last bring-up took go back to floating inputs at their reset strength: IDF v6.1's gpio_config() reserves every
 * output pin (esp_driver_gpio/src/gpio.c:390) and only gpio_reset_pin() revokes (gpio.c:513), so without this the next init of the
 * same map read its own pins as taken and refused. @req HW-31 @req HW-8 @req HW-98 */
static void outputs_release(void)
{
    for (int gpio = 0; gpio < 64; gpio++) {
        if (s_outputs >> gpio & 1ULL) {
            probe_release_one(gpio);
        }
    }
    s_outputs = 0;
}

static bool s_init_sent;

void probe_panel_rgb_timing(const pl_rgb_timing_t *t)
{
    if (t) {
        s_rgb_timing = *t;
        s_rgb_timing_set = true;
    } else {
        s_rgb_timing_set = false;
    }
}

void probe_panel_swap_halves(bool on)
{
    s_swap_data_halves = on;
}

bool probe_panel_halves_swapped(void)
{
    return s_swap_data_halves;
}

/* Read back what the run settled on, so the final report does not have to be
 * told a second time what the panel already knows. */
bool probe_panel_bgr(void)         { return s_bgr; }
bool probe_panel_swap_bytes(void)  { return s_swap_bytes; }

void probe_panel_colour_opts(bool bgr, bool swap_bytes)
{
    s_bgr = bgr;
    s_swap_bytes = swap_bytes;
}

void probe_panel_invert(bool on)
{
    if (s_panel) {
        esp_lcd_panel_invert_color(s_panel, on);
    }
}

/* Kept, so a panel rebuilt later in the run keeps the window it was given. */
static int s_gap_x, s_gap_y;

void probe_panel_gap(int x, int y)
{
    s_gap_x = x;
    s_gap_y = y;
    if (s_panel && s_up && s_up->bus != BUS_RGB && s_up->bus != BUS_DSI) {
        esp_lcd_panel_set_gap(s_panel, x, y);
    }
}

/* draw_bitmap only *queues* on i80 - the DMA reads the buffer after the call
 * has returned. Freeing it at that point feeds the panel whatever the heap
 * does next, which looks exactly like a wiring fault and is not one. */
static bool on_trans_done(esp_lcd_panel_io_handle_t io,
                          esp_lcd_panel_io_event_data_t *ev, void *ctx)
{
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_flushed, &woken);
    return woken == pdTRUE;
}

/* esp_lcd spells "this line does not exist" as -1; the board files distinguish
 * that (PIN_NONE) from "nobody looked it up" (PIN_UNKNOWN), which must never
 * reach a driver. */
static int lcd_pin(int v) { return v == PIN_NONE ? -1 : v; }

/* Is this board file complete enough to drive from, on a bus this build has?
 * Must cover every bus this build can drive (SPI is the largest share of the corpus) -
 * a schematic-verified board file is the best evidence available and must
 * not be treated as less usable than a harvested candidate. PIN_NONE (-2)
 * is a fact - "sourced, not wired" - and passes to esp_lcd as -1. PIN_UNKNOWN
 * (-1) is an absence of evidence and must never be driven, so it is what
 * disqualifies a file here. */
bool probe_pins_known(const probe_board_t *b)
{
    if (!pl_bus_probe_draws((pl_bus_t) b->bus, probe_chip_kind())) {
        return false;
    }
    /* Slots 0-6 (the bus's own required roles) must all be sourced.
     * Slot 7 (busy) is deliberately excluded from this gate - it is
     * EPD-only, PIN_UNKNOWN on every LCD board by construction, and a
     * board file that never mentions it is not missing anything.
     * @req HW-23 */
    for (int i = 0; i < 7; i++) {
        if (b->sig[i] == PIN_UNKNOWN) {
            return false;
        }
    }
    /* sig[] is copied in full (0-7), including the unchecked busy slot -
     * pl_map_drivable()'s own degeneracy check reads all 8. */
    signed char sig[8], data[16];
    for (int i = 0; i < 8; i++) {
        sig[i] = (signed char) b->sig[i];
    }
    for (int i = 0; i < 16; i++) {
        if (b->bus == BUS_I80 && i < b->data_width && b->data[i] == PIN_UNKNOWN) {
            return false;
        }
        data[i] = (signed char) b->data[i];
    }
    return pl_map_drivable(sig, data, b->data_width, (pl_bus_t) b->bus);
}

/* The backlight is not at a fixed index: sig is packed per bus, so it is
 * slot 5 on i80 (wr rd dc cs rst bl) and slot 6 on SPI (sck mosi miso cs dc
 * rst bl). Reading slot 5 on an SPI board reads RST, which is how every SPI
 * candidate ended up toggling its reset line and never touching its
 * backlight. */
int probe_backlight_slot(const struct probe_board_s *b)
{
    return pl_backlight_slot((pl_bus_t) b->bus);
}

/* Which pin lights this panel, and at what level.
 *
 * A candidate map declares a backlight pin, and until this run has driven one
 * and been told the screen lit up, that declaration is the best available
 * guess. After it, it is not: the run has a measured lamp, and the next
 * candidate's file saying something different is not new evidence about this
 * board. Holding the map's pin anyway is what put the screen back into the
 * dark on the trial immediately after the search had found GPIO 27 - the
 * operator was then judging pin maps on an unlit panel, which is the exact
 * state the warning two stages earlier exists to prevent. */
static int backlight_pin(const probe_board_t *b, int *active)
{
    *active = b->backlight_active_low ? 0 : 1;
    return lcd_pin(b->sig[probe_backlight_slot(b)]);
}

/* @req HW-8. An output of the map at 5 mA, read back at the pad. QEMU has no pad to read, so its image takes the drive's word for it. */
static bool output_follows(int gpio, int level)
{
#if PROBE_QEMU
    probe_pad_output(gpio, level);
    return true;
#else
    return probe_drive_checked(gpio, level);
#endif
}

/* The map's backlight pin where the probe may drive it, or -1. */
static int backlight_drivable(const probe_board_t *b, int *active)
{
    int pin = backlight_pin(b, active);
    /* A board file's sig[] is transcribed, human-authored data, not data
     * this run's own elimination has vetted - unlike a suggested pin, which
     * never reaches here without already surviving probe_pin_is_dangerous().
     * Refuse rather than drive a claim that turned out to name flash, PSRAM,
     * the console, or native USB. */
    return pin < 0 || probe_pin_is_dangerous(pin) || probe_pin_never_drive(pin) ? -1 : pin;
}

/* @req HW-8. The backlight pin read back at both levels and let go, so that no other output is at the panel's strength before it has passed too. */
static bool backlight_follows(const probe_board_t *b)
{
    int active = 1, pin = backlight_drivable(b, &active);
    if (pin < 0 || (s_expander_wiring.chip[0] && s_expander_wiring.pins[BOARD_IO_EXPANDER_BACKLIGHT] >= 0)) {
        return true;
    }
    bool follows = output_follows(pin, active) && output_follows(pin, !active);
    s_failed |= follows ? 0 : 1ULL << pin;
    probe_release_one(pin);
    return follows;
}

static void backlight(const probe_board_t *b, bool on)
{
    if (board_io_expander_lines_role(BOARD_IO_EXPANDER_BACKLIGHT, on)) {   /* as the panel: an expander backlight wins over sig */
        return;
    }
    int active = 1, pin = backlight_drivable(b, &active);
    if (pin < 0) {
        return;
    }
    if (!output_follows(pin, on ? active : !active)) {
        s_failed |= 1ULL << pin;
        return;
    }
    probe_pad_strength(pin, s_at != PL_AT_FIRMWARE);
}

bool probe_panel_is_up(void)
{
    return s_panel != NULL;
}

/* A map names a controller when it says something other than "unknown". */
static bool controller_named(const char *controller)
{
    return controller && controller[0] && strcmp(controller, "unknown");
}

/* @req HW-97. The row of board_io's table for the family board_io_panel_kind() reads off the part number, on this bus;
 * NULL is none. A named controller without one gets none: any other init table is a guess that can write to the wrong
 * chip (an SSD1683 e-paper takes ST7789's INVOFF as master activation), unless the map says borrow (HW-164) and board_io
 * calls the name a fallthrough. A map naming nothing gets none either, the same answer board_io_line_check gives
 * (BOARD_IO_REJECT_NO_DRIVER): a guess is never sent. */
static const board_io_panel_driver_t *choose_driver(const char *controller, probe_bus_t bus, int busy_pin, bool borrow,
                                                    char *why, size_t why_size)
{
    bool named = controller_named(controller), lent = false;
    board_io_panel_kind_t kind = board_io_panel_kind(controller);
    const board_io_panel_driver_t *driver = board_io_panel_driver(kind);
    driver = board_io_init_or(controller, driver);   /* @req HW-288 */
    if (!driver && named && borrow && board_io_lcd_choose(controller, &kind) == BOARD_IO_LCD_FALLTHROUGH) {   /* @req HW-164: the panel's own choice, only on the map's say */
        driver = board_io_panel_driver(kind);
        lent = driver != NULL;
    }
    unsigned wanted = bus == BUS_SPI ? BOARD_IO_BUS_SPI | BOARD_IO_BUS_EPD : bus == BUS_QSPI ? BOARD_IO_BUS_QSPI : BOARD_IO_BUS_I80;
    if (!driver || !(driver->buses & wanted)) {
        snprintf(why, why_size, "no driver for %s", named ? controller : busy_pin >= 0 ? "a map wired as e-paper"
                                                                                    : "a map naming no controller");
        return NULL;
    }
    if ((driver->buses & BOARD_IO_BUS_EPD) && busy_pin < 0) {
        snprintf(why, why_size, "%s needs a BUSY pin and the map names none", controller);
        return NULL;
    }
    snprintf(why, why_size, lent ? "init borrowed: ILI9341 for %s" : "the controller this map declares", controller);
    return driver;
}

/* @req HW-98. The map's controller is an SSD1683, UC8179 or IT8951: it draws one refreshed picture and has no lamp. */
bool probe_epaper_map(const lamp_map_t *map)
{
    const board_io_panel_driver_t *driver = board_io_panel_driver(board_io_panel_kind(map->controller));
    return driver && (driver->buses & BOARD_IO_BUS_EPD);
}

static void driver_say(const char *controller, const board_io_panel_driver_t *driver, const char *why)
{
    probe_emitf("{\"t\":\"driver\",\"controller\":\"%s\",\"using\":\"%s\",\"why\":\"%s\"%s}",
                controller ? controller : "unknown", driver ? board_io_panel_name(driver->kind) : "none", why,
                driver ? "" : ",\"drove\":[]");
}

/* RGB panels carry their own init (rgb_send_init), none when the controller needs none; every other bus needs a row of board_io's table. */
bool probe_driver_check(const lamp_map_t *map)
{
    char why[64];
    if (map->bus == PL_BUS_DSI) {   /* @req HW-154 */
        bool known = board_io_dsi_controller(board_io_panel_kind(map->controller));
        snprintf(why, sizeof why, known ? "the controller this map declares" : "no DSI driver for %s", map->controller);
        probe_emitf("{\"t\":\"driver\",\"controller\":\"%s\",\"using\":\"%s\",\"why\":\"%s\"%s}", map->controller, known ? "dsi" : "none", why,
                    known ? "" : ",\"drove\":[]");
        return known;
    }
    if (map->bus == PL_BUS_RGB) {
        bool missing = panel_init_unavailable(map->controller);
        if (missing) {
            snprintf(why, sizeof why, "no init sequence for %s", map->controller);
            driver_say(map->controller, NULL, why);
        }
        return !missing;
    }
    const board_io_panel_driver_t *driver = choose_driver(map->controller, (probe_bus_t) map->bus, map->signals[7], map->borrow,
                                                          why, sizeof why);
    if (!driver) {
        driver_say(map->controller, driver, why);
    }
    return driver != NULL;
}

void probe_panel_down(void)
{
    /* Hand the backlight back as an input rather than leaving it driven; a
     * probe that mutates pins has to be able to undo it.
     *
     * Except the one the run has proved. That pin is the session's lamp, and
     * dropping it between trials means every trial after the first starts on
     * a dark screen and the operator is asked what they can see on it. So a
     * verdict pin stays held, and only a map's own guess is handed back. */
    if (s_up) {
        int bl = lcd_pin(s_up->sig[probe_backlight_slot(s_up)]);
        if (bl >= 0) {
            /* Through probe_release_one(), not a bare input config: the
             * backlight was a GPIO_MODE_OUTPUT a moment ago and that
             * reservation has to be handed back with it. */
            probe_release_one(bl);
        }
    }
    s_sync_draw = false;
#if SOC_MIPI_DSI_SUPPORTED
    if (s_dsi)   { board_io_dsi_close(s_panel, s_io); s_panel = NULL; s_io = NULL; s_dsi = false; }
#endif
    if (s_panel) { esp_lcd_panel_del(s_panel); s_panel = NULL; }
    if (s_io)    { esp_lcd_panel_io_del(s_io);  s_io = NULL; }
#if SOC_LCD_I80_SUPPORTED
    if (s_i80)   { esp_lcd_del_i80_bus(s_i80);  s_i80 = NULL; }
#endif
    if (s_spi_bus_up) { board_io_spi_bus_close(); s_spi_bus_up = false; }
    if (s_epd_board) {
        probe_release_one(lcd_pin(s_epd_board->sig[7]));   /* its BUSY, an input the driver pulled */
        s_epd_board = NULL;
    }
    outputs_release();
    const board_io_expander_wiring_t *lines = board_io_expander_lines_wiring();
    if (lines) {   /* a map that names a bus pin as its own output had it let go just above */
        probe_i2c_pads(lines->bus[0], lines->bus[1]);
    }
    board_io_expander_lines_stop();   /* last: the panel is told to stop scanning before its power goes */
    s_up = NULL;
}

/* ---- rgb: the host holds the geometry ------------------------------------
 *
 * LCD_CAM restates the whole frame from a PSRAM buffer on every pixel, so
 * ESP_OK means the pins were accepted, not that a panel answered (an ST7701
 * gets its init first, HW-31; GC9503 is refused earlier, HW-24). Errors are
 * visible except a wrong pixel clock, which looks like a wrong map. Costs
 * 750 kB of PSRAM at 800x480 and ~21 pins, so the caller asks first.
 */
/* The three things every bus does once its panel is actually up, and the map's flips its picture took. */
static void panel_now_up(const probe_board_t *board, board_io_flip_t taken)
{
    if (board->bus != BUS_RGB && board->bus != BUS_DSI && (s_gap_x || s_gap_y)) {
        esp_lcd_panel_set_gap(s_panel, s_gap_x, s_gap_y);
    }
    if (!s_epd_board) {
        backlight(board, true);
    }
    s_up = board;
    s_picture_flip = taken;
    s_last = board;
}

#if SOC_LCD_RGB_SUPPORTED
/* What came up, as data a viewer can draw and a transcript can be read back
 * from. Separated from the bring-up itself because it is pure reporting: three
 * lines about pins, timing and the panel, and nothing that can fail. */
static void rgb_report_up(const probe_board_t *b, const pl_rgb_timing_t *tp,
                          size_t fb)
{
    char data_list[96];
    pl_join_ints(data_list, sizeof(data_list), b->data, 16);
    probe_emitf("{\"t\":\"roles\",\"bus\":\"rgb\",\"de\":%d,\"vsync\":%d,"
                "\"hsync\":%d,\"pclk\":%d,\"backlight\":%d,\"data\":[%s]}",
                b->sig[0], b->sig[1], b->sig[2], b->sig[3], b->sig[4], data_list);
    probe_emitf("{\"t\":\"rgb_timing\",\"pclk_hz\":%d,\"h_res\":%d,\"v_res\":%d,"
                "\"hpw\":%d,\"hbp\":%d,\"hfp\":%d,\"vpw\":%d,\"vbp\":%d,"
                "\"vfp\":%d,\"hsync_idle_low\":%s,\"vsync_idle_low\":%s,"
                "\"de_idle_high\":%s,\"pclk_neg\":%s,\"fb_bytes\":%u}",
                tp->pclk_hz, tp->h_res, tp->v_res, tp->hsync_pulse_width,
                tp->hsync_back_porch, tp->hsync_front_porch, tp->vsync_pulse_width,
                tp->vsync_back_porch, tp->vsync_front_porch,
                tp->hsync_idle_low ? "true" : "false",
                tp->vsync_idle_low ? "true" : "false",
                tp->de_idle_high ? "true" : "false",
                tp->pclk_active_neg ? "true" : "false", (unsigned) fb);
    probe_emitf("{\"t\":\"panel\",\"board\":\"%s\",\"controller\":\"%s\","
                "\"bus\":\"%s\",\"size\":\"%dx%d\",\"up\":true,"
                "\"note\":\"%s\"}",
                b->id, b->controller,
                "rgb-16", tp->h_res, tp->v_res,
                s_init_sent ? "the controller's init was sent first, then the timing and the pins"
                            : "no init sequence was sent - this is the timing and the pins alone, which is the whole "
                              "test only for a panel whose controller needs no init");
}

/* @req HW-31. An ST7701 scans nothing until its init arrives; false (and
 * said) when its init bus cannot be driven. */
static bool rgb_send_init(const probe_board_t *b)
{
    s_init_sent = false;
    if (!pl_panel_init_sendable(b->controller)) {
        return true;
    }
    const st7701_port_t *port = board_io_expander_lines_init_port();   /* @req HW-152: as the panel, expander pins first */
    if (port) {
        int steps = board_io_st7701_send_init(port, b->id, s_bgr);
        s_init_sent = true;
        probe_emitf("{\"t\":\"init\",\"id\":\"%s\",\"controller\":\"%s\",\"via\":\"expander\",\"ops\":%d}",
                    b->id, b->controller, steps);
        return true;
    }
    if (!pl_panel_init_pins_usable(s_init_spi)) {
        return true;
    }
    int ip[3] = {s_init_spi[0], s_init_spi[1], s_init_spi[2]};
    uint64_t m = (1ULL << ip[0]) | (1ULL << ip[1]) | (1ULL << ip[2]);
    if (esp_gpio_is_reserved(m) || board_io_st7701_init(ip, b->id, s_bgr) != ESP_OK) {
        probe_emitf("{\"t\":\"refused\",\"id\":\"%s\",\"bus\":\"rgb\","
                    "\"msg\":\"the %s init bus (cs %d, sck %d, sda %d) "
                    "could not be driven, so this map is not tried\"}",
                    b->id, b->controller, ip[0], ip[1], ip[2]);
        return false;
    }
    s_init_sent = true;
    size_t size = 0;
    const uint8_t *sequence = board_io_st7701_sequence(b->id, &size);
    int steps = board_io_steps_count(sequence, size) + s_bgr;
    probe_emitf("{\"t\":\"init\",\"id\":\"%s\",\"controller\":\"%s\","
                "\"via\":\"gpio\",\"cs\":%d,\"sck\":%d,\"sda\":%d,\"ops\":%d}",
                b->id, b->controller, ip[0], ip[1], ip[2], steps);
    return true;
}

/*
 * Can this trial actually be driven? Asked before anything is claimed.
 *
 * Its own function because the answer is the operator-facing guarantee, not a
 * detail of bring-up: a trial that could not be driven must never be
 * presented as a trial. Returns false having said which pins and why.
 */
static bool rgb_pins_available(const probe_board_t *board, const board_io_rgb_t *config)
{
    /* esp_lcd_new_rgb_panel() returns ESP_OK whether or not it got the pins
     * it asked for - an unavailable pin is an ESP_LOGW and nothing the return
     * value carries (esp_lcd/rgb/esp_lcd_panel_rgb.c, IDF v6.1), which is how
     * a trial with sixteen refused colour lines still reached an operator. So
     * the reservation table is read here instead. esp_gpio_is_reserved() has
     * no public wrapper; its esp_private/ header is in a public include
     * directory, so this needs no build change. @req HW-4 */
    int need[20], n_need = 0;
    need[n_need++] = config->de;
    need[n_need++] = config->vsync;
    need[n_need++] = config->hsync;
    need[n_need++] = config->pclk;
    for (int i = 0; i < 16; i++) {
        need[n_need++] = config->data[i];
    }
    uint64_t reserved = 0;
    for (int i = 0; i < n_need; i++) {
        if (need[i] >= 0 && need[i] < 64
            && esp_gpio_is_reserved(1ULL << need[i])) {
            reserved |= 1ULL << need[i];
        }
    }
    int blocked[20];
    int n_blocked = pl_unusable_pins(need, n_need, reserved, blocked,
                                     (int) (sizeof blocked / sizeof blocked[0]));
    if (n_blocked > 0) {
        char list[96];
        pl_join_ints(list, sizeof(list), blocked, n_blocked);
        probe_emitf("{\"t\":\"refused\",\"id\":\"%s\",\"bus\":\"rgb\","
                    "\"blocked\":[%s],\"msg\":\"%d of this map's pins are "
                    "already reserved on this chip, so the rgb peripheral "
                    "cannot route them and nothing this trial drove would "
                    "reach the panel. Refused rather than run: an experiment "
                    "that cannot happen must not be put to an operator as one, "
                    "and what they saw during it says nothing about this pin "
                    "map\"}", board->id, list, n_blocked);
        return false;
    }
    return rgb_send_init(board);           /* and the controller's init, if any */
}

static bool rgb_panel_up(const probe_board_t *b)
{
    pl_rgb_timing_t t;
    /* A timing set by the caller belongs to one candidate. Checking that its
     * resolution is still this board's is what stops a correction made for the
     * 800x480 map three trials ago being clocked into a 480x272 one - which
     * would tear, and the operator would describe the tearing, and the ladder
     * would start correcting a timing that was never seeded for this panel. */
    if (s_rgb_timing_set && s_rgb_timing.h_res == b->width
        && s_rgb_timing.v_res == b->height) {
        t = s_rgb_timing;
    } else if (s_rgb_timing_set && b->width <= 0 && b->height <= 0) {
        t = s_rgb_timing;
    } else if (pl_rgb_timing(b->width, b->height, &t) == PL_RGB_TIMING_NONE) {
        /* Nothing on this bus reads a size back off the glass, so a corpus
         * entry with no resolution cannot be driven - and driving 240x240 into
         * an 800x480 shift register and asking what happened would be worse
         * than saying so. */
        probe_emitf("{\"t\":\"refused\",\"id\":\"%s\",\"bus\":\"rgb\","
                    "\"msg\":\"this map states no panel resolution, and nothing "
                    "on this bus reads one back off the glass - the timing IS "
                    "the driver, so there is nothing to send\"}", b->id);
        return false;
    }

    s_clock_hz = t.pclk_hz = pl_picture_clock_hz(s_at, t.pclk_hz, pl_rgb_frame_clocks(&t));
    /* @req HW-152. The panel is board_io's (board_io_rgb_panel_new, the code the panel runs); the probe takes one frame buffer,
     * not two: it draws a pattern in strips, and with two each strip would land in whichever is the back one, so the
     * operator would be asked to describe a picture that never existed whole. */
    int data[16];
    for (int i = 0; i < 16; i++) {
        data[i] = lcd_pin(b->data[i]);
    }
    board_io_rgb_t rgb = {
        .controller = b->controller,
        .width = t.h_res, .height = t.v_res,
        .pclk_hz = t.pclk_hz,
        .sync = {t.hsync_pulse_width, t.hsync_back_porch, t.hsync_front_porch,
                 t.vsync_pulse_width, t.vsync_back_porch, t.vsync_front_porch},
        .hsync_idle_low = t.hsync_idle_low, .vsync_idle_low = t.vsync_idle_low,
        .de_idle_high = t.de_idle_high, .pclk_neg = t.pclk_active_neg,
        .de = lcd_pin(b->sig[0]), .vsync = lcd_pin(b->sig[1]), .hsync = lcd_pin(b->sig[2]), .pclk = lcd_pin(b->sig[3]),
        .data = data,
        .board = b->id,
        .single_buffer = true,
    };

    /* The frame buffer needs PSRAM, and a sentence beats ESP_ERR_NO_MEM out of the driver. */
    size_t frame_bytes, psram;
    if (!board_io_rgb_memory(&rgb, &frame_bytes, &psram)) {
        probe_emitf("{\"t\":\"refused\",\"id\":\"%s\",\"bus\":\"rgb\","
                    "\"fb_bytes\":%u,\"psram_free\":%u,\"msg\":\"an rgb frame "
                    "buffer is the whole panel at once - %ux%u at 16bpp is %u "
                    "bytes - and this board has %u bytes of usable PSRAM. There "
                    "is nowhere to put it, which is a fact about the board and "
                    "not about the pin map\"}",
                    b->id, (unsigned) frame_bytes, (unsigned) psram,
                    (unsigned) t.h_res, (unsigned) t.v_res, (unsigned) frame_bytes,
                    (unsigned) psram);
        return false;
    }

    if (!rgb_pins_available(b, &rgb)) {
        return false;                       /* refused, and said which pins */
    }

    esp_err_t opened = board_io_rgb_panel_new(&rgb, &s_panel);
    if (opened != ESP_OK) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"the rgb peripheral refused these "
                    "pins or this timing, or would not start refreshing\",\"esp_err\":%d,\"id\":\"%s\"}",
                    (int) opened, b->id);
        s_panel = NULL;
        return false;
    }
    /* Recorded here rather than where t was chosen: this is the first point at
     * which the peripheral has accepted it, and a timing the hardware refused
     * is not one to hand on. */
    s_rgb_used = t;
    s_rgb_used_set = true;
    /* Mirrors are a software transform on this bus and cost a full-frame copy
     * per draw, so a refusal is worth reporting rather than hiding - but it is
     * not a reason to stop, because an upside-down picture still answers the
     * question this stage is asking. */
    if (b->swap_xy || b->mirror_x || b->mirror_y) {
        esp_err_t r = esp_lcd_panel_swap_xy(s_panel, b->swap_xy);
        esp_err_t m = esp_lcd_panel_mirror(s_panel, b->mirror_x, b->mirror_y);
        if (r != ESP_OK || m != ESP_OK) {
            probe_emitf("{\"t\":\"note\",\"msg\":\"this rgb panel will not "
                        "rotate or mirror in the driver - the picture may be "
                        "flipped, which does not change whether pixels are "
                        "landing\"}");
        }
    }
    s_sync_draw = true;
    panel_now_up(b, (board_io_flip_t) {b->swap_xy, b->mirror_x, b->mirror_y});

    rgb_report_up(b, &t, frame_bytes);
    return true;
}
#else
static bool rgb_panel_up(const probe_board_t *b)
{
    /* Unreachable: pl_bus_probe_draws already refused, above, with a sentence
     * about this die. Present so the two builds compile the same call. */
    (void) b;
    return false;
}
#endif

/* @req HW-154. ---- MIPI-DSI (ESP32-P4): board_io's call, as the panel makes it ------------------------------
 *
 * The reset is the expander's (the lines are up before this), the revision is told apart on the touch bus the
 * expander shares, and DPI scans two PSRAM frames from the moment the panel is up, so the draw is synchronous as on rgb.
 */
#if SOC_MIPI_DSI_SUPPORTED
/* The revision the bus confirms replaces the map's controller, lane rate and timing, as the panel's pick_revision does (HW-90). */
static void dsi_pick_revision(const probe_board_t *board, board_io_dsi_t *dsi)
{
    const board_io_revisions_t *table = board_io_revisions(board->id);
    const board_io_expander_wiring_t *lines = board_io_expander_lines_wiring();
    i2c_master_bus_handle_t bus = table && lines ? board_io_i2c_lease(lines->bus[0], lines->bus[1], BOARD_IO_I2C_UNFILTERED) : NULL;
    if (!bus) {
        return;
    }
    vTaskDelay(pdMS_TO_TICKS(table->settle_ms));
    board_io_revision_bus_t asker = board_io_i2c_revision_asker(bus);
    const board_io_revision_t *found = board_io_revision_pick(table, &asker);
    board_io_i2c_release(bus);   /* the expander still holds its lease; the pair frees when it lets go */
    if (!found) {
        probe_emitf("{\"t\":\"revision\",\"id\":\"%s\",\"picked\":null,\"msg\":\"none of its %d panel revisions answered on sda %d scl %d - "
                    "the map's own %s is driven\"}", board->id, table->count, lines->bus[0], lines->bus[1], board->controller);
        return;
    }
    dsi->controller = found->controller;
    dsi->lane_mbps = found->lane_mbps;
    dsi->pclk_hz = found->pclk_hz;
    dsi->sync = (board_io_sync_t) {found->hsync_pulse, found->hsync_back, found->hsync_front, found->vsync_pulse, found->vsync_back, found->vsync_front};
    probe_emitf("{\"t\":\"revision\",\"id\":\"%s\",\"picked\":\"%s\",\"controller\":\"%s\",\"lane_mbps\":%d,\"pclk_hz\":%d}", board->id, found->name,
                found->controller, found->lane_mbps, found->pclk_hz);
}

static bool dsi_panel_up(const probe_board_t *board)
{
    pl_rgb_timing_t timing = s_rgb_timing;
    board_io_dsi_t dsi = {
        .controller = board->controller, .board = board->id, .width = board->width, .height = board->height,
        .lanes = board->dsi[0], .lane_mbps = board->dsi[1], .ldo_channel = board->dsi[2], .ldo_millivolts = board->dsi[3],
        .pclk_hz = timing.pclk_hz,
        .sync = {timing.hsync_pulse_width, timing.hsync_back_porch, timing.hsync_front_porch, timing.vsync_pulse_width, timing.vsync_back_porch, timing.vsync_front_porch},
        .reset_gpio = lcd_pin(board->sig[0]), .bgr = s_bgr,
    };
    dsi_pick_revision(board, &dsi);
    size_t frames = 2 * (size_t) dsi.width * dsi.height * 2;   /* DPI scans two RGB565 frames out of PSRAM */
    size_t psram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    if (psram < frames) {
        probe_emitf("{\"t\":\"refused\",\"id\":\"%s\",\"bus\":\"dsi\",\"fb_bytes\":%u,\"psram_free\":%u,\"msg\":\"a DSI panel scans two frames from PSRAM - "
                    "%dx%d at 16bpp is %u bytes - and this board has %u bytes of usable PSRAM, which is a fact about the board and not the pin map\"}",
                    board->id, (unsigned) frames, (unsigned) psram, dsi.width, dsi.height, (unsigned) frames, (unsigned) psram);
        return false;
    }
    esp_err_t error = board_io_dsi_open(&dsi, &s_panel, &s_io);
    if (error != ESP_OK) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"the %s panel did not come up over MIPI-DSI\",\"esp_err\":%d,\"id\":\"%s\"}", dsi.controller, (int) error, board->id);
        s_panel = NULL;
        s_io = NULL;
        return false;
    }
    dsi.controller = board_io_dsi_driven_controller();   /* HW-90: the glass's own where it named another */
    s_dsi = true;
    s_clock_hz = dsi.pclk_hz;   /* the lanes are a PHY with no drive setting, so their clock is the same at every setting */
    s_sync_draw = true;
    panel_now_up(board, (board_io_flip_t) {0});   /* board_io_dsi_open takes no flip: the marks stay in the glass's own frame */
    probe_emitf("{\"t\":\"roles\",\"bus\":\"dsi\",\"reset\":%d,\"backlight\":%d}", board->sig[0], board->sig[1]);
    probe_emitf("{\"t\":\"dsi\",\"controller\":\"%s\",\"lanes\":%d,\"lane_mbps\":%d,\"ldo_channel\":%d,\"ldo_mv\":%d,\"pclk_hz\":%d,\"fb_bytes\":%u}",
                dsi.controller, dsi.lanes, dsi.lane_mbps, dsi.ldo_channel, dsi.ldo_millivolts, dsi.pclk_hz, (unsigned) frames);
    probe_emitf("{\"t\":\"panel\",\"board\":\"%s\",\"controller\":\"%s\",\"bus\":\"dsi\",\"size\":\"%dx%d\",\"up\":true}", board->id, dsi.controller, board->width, board->height);
    return true;
}
#else
static bool dsi_panel_up(const probe_board_t *board)
{
    (void) board;   /* pl_bus_probe_draws refused a DSI map on this die before it got here */
    return false;
}
#endif

/* One output of a map, and the level it rests at while the others are tried: a select, a read strobe and a reset rest high. */
typedef struct {
    int gpio;
    bool rests_high, clock;
} output_pin_t;

/* @req HW-251 @req HW-8. The other controller's select of a two-controller colour e-paper: in board_io's table by the board, not in the map. */
static int second_select(const probe_board_t *board)
{
    int select = -1;
#if CONFIG_BOARD_IO_DRIVER_EPD_COLOUR
    if (board->bus == BUS_SPI) {
        epd_colour_profile(board->id, board->controller, &select);
    }
#endif
    return select;
}

/* The map names no chip select, so its controller hears every clock edge. */
static bool always_selected(const probe_board_t *board)
{
    int select = board->bus == BUS_SPI || board->bus == BUS_I80 ? board->sig[3] : board->bus == BUS_QSPI ? board->sig[5] : -1;
    return select < 0 || probe_pin_is_dangerous(select);
}

#define OUTPUT_PINS_MAX 28   /* an RGB map: 3 init lines, 3 selects and strobes, 3 syncs and a spare, 16 data, clock, reset */

/* Every pin a map makes an output but the backlight, which is backlight()'s; SPI MISO and an e-paper's BUSY are inputs. In the order the
 * read-back takes them: the select first, so a clock edge reaches no controller, the clock near last, the reset last. */
static int output_pins(const probe_board_t *board, output_pin_t pins[OUTPUT_PINS_MAX])
{
    static const struct {
        signed char select, read, others[4], clock, reset;   /* sig slots, -1 none */
    } SLOTS[] = {
        [BUS_SPI]  = {3, -1, {1, 4, -1, -1}, 0, 5},
        [BUS_QSPI] = {5, -1, {1, 2, 3, 4}, 0, 6},
        [BUS_I80]  = {3, 1, {2, -1, -1, -1}, 0, 4},
        [BUS_RGB]  = {-1, -1, {0, 1, 2, -1}, 3, -1},
        [BUS_DSI]  = {-1, -1, {-1, -1, -1, -1}, -1, 0},
    };
    int count = 0;
    for (int line = 0; board->bus == BUS_RGB && line < 3; line++) {   /* the three-wire init's cs, sck, sda: board_io sends the reset before them */
        pins[count++] = (output_pin_t) {.gpio = s_init_spi[line], .rests_high = line == 0};
    }
#define SLOT_PIN(slot) ((slot) < 0 ? -1 : board->sig[slot])
    pins[count++] = (output_pin_t) {.gpio = SLOT_PIN(SLOTS[board->bus].select), .rests_high = true};
    pins[count++] = (output_pin_t) {.gpio = second_select(board), .rests_high = true};
    pins[count++] = (output_pin_t) {.gpio = SLOT_PIN(SLOTS[board->bus].read), .rests_high = true};
    for (int other = 0; other < 4; other++) {
        pins[count++] = (output_pin_t) {.gpio = SLOT_PIN(SLOTS[board->bus].others[other])};
    }
    for (int line = 0; (board->bus == BUS_RGB || board->bus == BUS_I80) && line < 16; line++) {
        pins[count++] = (output_pin_t) {.gpio = board->data[line]};
    }
    pins[count++] = (output_pin_t) {.gpio = SLOT_PIN(SLOTS[board->bus].clock), .clock = true};
    pins[count++] = (output_pin_t) {.gpio = SLOT_PIN(SLOTS[board->bus].reset), .rests_high = true};
#undef SLOT_PIN
    return count;
}

/* The first pin this bring-up would drive that s_never_drive holds, or -1. */
static int never_driven_hit(const probe_board_t *b)
{
    output_pin_t pins[OUTPUT_PINS_MAX];
    int count = output_pins(b, pins);
    for (int index = 0; index < count; index++) {
        if (probe_pin_never_drive(pins[index].gpio)) {
            return pins[index].gpio;
        }
    }
    return -1;
}

/* One output driven to its rest, then to its other level and back `edges` times, all at the weakest strength: whether the pad followed; if not,
 * said and kept. The rest comes first, so a line that floated high makes no edge of its own. */
static bool output_tried(const probe_board_t *board, const output_pin_t *pin, int edges)
{
    bool followed = output_follows(pin->gpio, pin->rests_high);
    for (int edge = 0; followed && edge < edges; edge++) {
        followed = output_follows(pin->gpio, !pin->rests_high) && output_follows(pin->gpio, pin->rests_high);
    }
    if (!followed) {
        s_failed |= 1ULL << pin->gpio;
        probe_emitf("{\"t\":\"refused\",\"id\":\"%s\",\"pin\":%d,\"msg\":\"GPIO %d did not follow a gentle drive, so something else "
                    "holds it and nothing is drawn on this map\"}", board->id, pin->gpio, pin->gpio);
    }
    return followed;
}

/* The clock of a panel that hears every edge stays driven low until the bus driver takes it: a floating line could add an edge. Its reservation
 * goes back, so the driver finds it free; outputs_release() lets go of it whatever comes next. */
static void clock_parked(int gpio)
{
    esp_gpio_revoke(1ULL << gpio);
    s_outputs |= 1ULL << gpio;
}

/* @req HW-8. Every output tried before a peripheral has it, up to the first that does not follow. All are let go again, so the peripheral
 * finds them unreserved. A controller that hears the clock gets eight edges with every other line low: one whole 0x00, which is NOP, and no
 * bit left over. */
static bool outputs_follow(const probe_board_t *board, const output_pin_t *pins, int count)
{
    bool held = true;
    int tried = 0;
    bool heard = always_selected(board);
    for (; tried < count && held; tried++) {
        if (pins[tried].gpio >= 0 && probe_pin_is_dangerous(pins[tried].gpio)) {
            s_untested |= 1ULL << pins[tried].gpio;   /* the chip's own table keeps it, so it is never read back - nor driven at the panel's strength */
        } else if (pins[tried].gpio >= 0) {
            held = output_tried(board, &pins[tried], pins[tried].clock && heard ? 8 : 1);
        }
    }
    while (tried-- > 0) {
        int gpio = pins[tried].gpio;
        if (gpio < 0 || s_untested >> gpio & 1ULL) {
            continue;
        }
        if (pins[tried].clock && heard && held) {
            clock_parked(gpio);
        } else {
            probe_release_one(gpio);
        }
    }
    return held;
}

/* @req HW-8. The first output another chip switches while the probe lets go of it, or -1: a second look before full strength, since the
 * read-back misses a driver of some 100 ohms. Held low or high says nothing here: a real select and a real backlight read held low (PROBING 3).
 * A clock its panel always hears is left out, as the pulls would clock it. */
static int switched_by_another(const probe_board_t *board, const output_pin_t *pins, int count)
{
    for (int index = 0; index < count; index++) {
        if (pins[index].gpio >= 0 && !(pins[index].clock && always_selected(board)) && !strcmp(probe_pin_observe(pins[index].gpio, NULL), "active")) {
            return pins[index].gpio;
        }
    }
    return -1;
}

/* The outputs of a bring-up at one strength, and theirs to give back when it comes down. */
static void outputs_take(const output_pin_t *pins, int count, bool gentle)
{
    for (int index = 0; index < count; index++) {
        if (pins[index].gpio >= 0) {
            probe_pad_strength(pins[index].gpio, gentle);
            s_outputs |= 1ULL << pins[index].gpio;
        }
    }
}

/* What the pads hold now, read back from the chip, in mA; the backlight among them. */
static void drive_report(const probe_board_t *board)
{
    output_pin_t pins[OUTPUT_PINS_MAX];
    int count = output_pins(board, pins);
    static const int MILLIAMPS[] = {5, 10, 20, 40};   /* gpio_drive_cap_t */
    unsigned long long by_strength[4] = {0}, all = 0;
    for (int index = 0; index < count; index++) {
        all |= pins[index].gpio >= 0 ? 1ULL << pins[index].gpio : 0;
    }
    int active, light = backlight_drivable(board, &active);
    all |= light >= 0 && !s_epd_board && !(s_failed >> light & 1ULL) ? 1ULL << light : 0;
    for (int gpio = 0; gpio < 64; gpio++) {
        gpio_drive_cap_t strength;
        if (all >> gpio & 1ULL && gpio_get_drive_capability(gpio, &strength) == ESP_OK) {
            by_strength[strength] |= 1ULL << gpio;
        }
    }
    char pads[180] = "", list[128];
    for (int strength = 0; strength < 4; strength++) {
        if (by_strength[strength]) {
            size_t used = strlen(pads);
            pl_join_bits(list, sizeof list, by_strength[strength]);
            snprintf(pads + used, sizeof pads - used, "%s\"%d\":[%s]", used ? "," : "", MILLIAMPS[strength], list);
        }
    }
    pl_join_bits(list, sizeof list, s_untested);
    probe_emitf("{\"t\":\"driving\",\"map\":\"%s\",\"at\":\"%s\",\"bus\":\"%s\",\"pclk_hz\":%d,\"pads\":{%s},\"untested\":[%s]}", board->id,
                pl_at_name(s_at), pl_bus_name((pl_bus_t) board->bus), s_clock_hz, pads, list);
}

/* The last checks before real pins move, so they live here and not only in
 * the callers. The bus first: without it an RGB map would have its DE driven
 * as an i80 write strobe and VSYNC as a chip select - nothing errors, it is
 * just wrong; a classic ESP32 (no LCD_CAM) still refuses and names why. Then
 * any pin another chip's output holds (HW-8). True having said why. */
static bool bring_up_refused(const probe_board_t *b)
{
    if (!pl_bus_probe_draws((pl_bus_t) b->bus, probe_chip_kind())) {
        probe_emitf("{\"t\":\"refused\",\"id\":\"%s\",\"bus\":\"%s\","
                    "\"msg\":\"this is a %s panel and %s. Its pins mean "
                    "different things on that bus, so driving them would be a "
                    "guess dressed as a test\"}",
                    b->id, pl_bus_name((pl_bus_t) b->bus),
                    pl_bus_name((pl_bus_t) b->bus),
                    pl_bus_probe_cannot_draw_why((pl_bus_t) b->bus, probe_chip_kind()));
        return true;
    }
    int hit = never_driven_hit(b);
    if (hit >= 0) {
        probe_emitf("{\"t\":\"refused\",\"id\":\"%s\",\"pin\":%d,\"msg\":\"this "
                    "map would drive GPIO %d, which this run holds as another "
                    "chip's output - a BUSY or touch INT a board file names, or a "
                    "pin measured being driven. Two outputs on one pin is a short, "
                    "so the map is not tried\"}", b->id, hit, hit);
        return true;
    }
    return false;
}

/* @req HW-251 @req HW-8. The clock the panel firmware runs this SPI map at (a colour e-paper's vendor clock: the Inkplate 6COLOR's UC8159
 * runs at 2 MHz), and at most a gentle one until the person confirmed the screen. */
static int spi_clock_hz(const probe_board_t *board)
{
    int pclk_hz = BOARD_IO_SPI_PCLK_HZ;
    if (s_epd_board) {
        pclk_hz = BOARD_IO_EPD_PCLK_HZ;
#if CONFIG_BOARD_IO_DRIVER_EPD_COLOUR
        pclk_hz = epd_colour_clock_hz(board->id, board->controller, pclk_hz);
#endif
    }
    return pl_picture_clock_hz(s_at, pclk_hz, 0);
}

/* The controller's driver on s_io, reset, initialised, oriented and lit. The swap goes in
 * before any pixel: addressing a portrait-native window as landscape puts every column past
 * its end, which looks like a dead data bus and is not one. False, said, with the bus down. */
static bool driver_up(const probe_board_t *board, const board_io_panel_driver_t *driver, int reset_gpio)
{
#if PROBE_QEMU
    /* QEMU's SPI and LCD_CAM never complete a panel transaction, so the init would stall the console: the bus is open and its pads are
     * set, which qemu_drive.py reads (HW-8), and nothing is sent. */
    drive_report(board);
    vTaskDelay(pdMS_TO_TICKS(3000));   /* as long as a person would look, for the reader outside */
    probe_emitf("{\"t\":\"refused\",\"id\":\"%s\",\"msg\":\"a QEMU image draws on no panel\"}", board->id);
    return false;
#endif
    board_io_panel_args_t args = {.io = s_io, .reset_gpio = reset_gpio, .bgr = s_bgr, .busy_gpio = lcd_pin(board->sig[7]), .quad = board->bus == BUS_QSPI,
                                  .width = board->width, .height = board->height};
#if CONFIG_BOARD_IO_DRIVER_EPD_COLOUR   /* @req HW-251 */
    args.board = board->id;
    args.controller = board->controller;
    args.cs_gpio = board->bus == BUS_SPI ? lcd_pin(board->sig[3]) : -1;
    args.dc_gpio = board->bus == BUS_SPI ? lcd_pin(board->sig[4]) : -1;
    args.pclk_hz = spi_clock_hz(board);
#endif
#if BOARD_IO_WITH_SSD1677
    args.ssd1677_part = board_io_ssd1677_part(board->controller);
#endif
    if (driver->create(&args, &s_panel) != ESP_OK) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"panel driver init failed\"}");
        probe_panel_down();
        return false;
    }
    const board_io_screen_start_t start = {.set_swap_axes = true, .swap_axes = board->swap_xy,
                                           .set_mirror = true, .mirror_x = board->mirror_x, .mirror_y = board->mirror_y};
    board_io_screen_start(s_panel, &start);   /* a driver that lacks a step is lit all the same */
    panel_now_up(board, (board_io_flip_t) {board->swap_xy, board->mirror_x, board->mirror_y});
    return true;
}

#if SOC_LCD_I80_SUPPORTED
static bool i80_panel_up(const probe_board_t *board, const board_io_panel_driver_t *driver)
{
    /* RD is not part of esp_lcd_i80_bus_config_t - IDF has no concept of it,
     * because its i80 driver only ever writes. But an 8080 panel samples RD
     * too, and a floating RD can read low, which puts the controller in read
     * mode and makes it ignore every write. Commands appear to succeed, init
     * reports complete, and not one pixel lands.
     *
     * LovyanGFX keeps pin_rd in its own config and drives it by hand for the
     * same reason. Hold it high for the whole session. */
    int rd = lcd_pin(board->sig[1]);
    if (rd >= 0 && !probe_pin_is_dangerous(rd)) {
        if (!output_follows(rd, 1)) {
            s_failed |= 1ULL << rd;
            return false;
        }
        probe_pad_strength(rd, s_at != PL_AT_FIRMWARE);
    }

    int dw = board->data_width;
    int data_pins[16];
    for (int i = 0; i < dw; i++) {
        int src = i;
        if (s_swap_data_halves && dw == 16) {
            src = (i < 8) ? i + 8 : i - 8;
        }
        data_pins[i] = board->data[src];
    }
    board_io_i80_bus_t bus_cfg = {
        .wr = lcd_pin(board->sig[0]),
        .dc = lcd_pin(board->sig[2]),
        .data = data_pins,
        .data_width = dw,
        .max_transfer = (size_t) board->width * STRIP_ROWS * sizeof(uint16_t),
    };
    if (board_io_i80_bus_open(&bus_cfg, &s_i80) != ESP_OK) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"i80 bus refused these pins\"}");
        return false;
    }

    int pclk_hz = BOARD_IO_I80_PCLK_HZ;
    s_clock_hz = pl_picture_clock_hz(s_at, board_io_init_clock_hz(board->controller, pclk_hz), 0);
    board_io_i80_io_t io_cfg = {
        .cs = lcd_pin(board->sig[3]),
        .pclk_hz = s_clock_hz,
        .queue_depth = 4,
        .swap_bytes = s_swap_bytes,
        .on_done = on_trans_done,
    };
    if (!s_flushed) {
        s_flushed = xSemaphoreCreateCounting(16, 0);
    }
    if (board_io_i80_io_open(s_i80, &io_cfg, &s_io) != ESP_OK) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"i80 panel io failed\"}");
        probe_panel_down();
        return false;
    }

    if (!driver_up(board, driver, lcd_pin(board->sig[4]))) {
        return false;
    }
    /* The roles this map assigns, as data - a viewer can label the pins with
     * it, and it is the clearest statement of what is being assumed. */
    char i80_data[96];
    pl_join_ints(i80_data, sizeof(i80_data), board->data, 16);
    probe_emitf("{\"t\":\"roles\",\"bus\":\"i80\",\"wr\":%d,\"rd\":%d,\"dc\":%d,"
                "\"cs\":%d,\"rst\":%d,\"backlight\":%d,\"data\":[%s]}",
                board->sig[0], board->sig[1], board->sig[2], board->sig[3], board->sig[4], board->sig[5],
                i80_data);
    probe_emitf("{\"t\":\"panel\",\"board\":\"%s\",\"controller\":\"%s\","
                "\"bus\":\"i80-%d\",\"rd\":%d,\"halves\":\"%s\","
                "\"size\":\"%dx%d\",\"up\":true}",
                board->id, board->controller, dw, rd,
                s_swap_data_halves ? "swapped" : "as-listed", board->width, board->height);
    return true;
}
#else
static bool i80_panel_up(const probe_board_t *board, const board_io_panel_driver_t *driver)
{
    (void) board;
    (void) driver;
    return false;   /* bring_up_refused already said why: this die has no i80 unit */
}
#endif

/* @req HW-97. QSPI as the panel opens it (board_io_screen.c): sig is sclk, d0-d3, cs, rst, backlight; SPI2's bus is freed with the SPI one. */
static bool qspi_panel_up(const probe_board_t *board, const board_io_panel_driver_t *driver)
{
    board_io_qspi_bus_t bus = {
        .sclk = lcd_pin(board->sig[0]),
        .data = {lcd_pin(board->sig[1]), lcd_pin(board->sig[2]), lcd_pin(board->sig[3]), lcd_pin(board->sig[4])},
        .max_transfer = (size_t) board->width * STRIP_ROWS * sizeof(uint16_t),
    };
    if (board_io_qspi_bus_open(&bus) != ESP_OK) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"qspi bus refused these pins\"}");
        return false;
    }
    s_spi_bus_up = true;
    int pclk_hz = BOARD_IO_QSPI_PCLK_HZ;
    s_clock_hz = pl_picture_clock_hz(s_at, board_io_init_clock_hz(board->controller, pclk_hz), 0);
    board_io_qspi_io_t io_config = {
        .cs = lcd_pin(board->sig[5]),
        .pclk_hz = s_clock_hz,
        .spi_mode = board_io_qspi_mode(driver->kind),
        .queue_depth = 4,
    };
    board_io_init_identify(board->controller, &io_config, lcd_pin(board->sig[6]));   /* @req HW-288 */
    if (!s_flushed) {
        s_flushed = xSemaphoreCreateCounting(16, 0);
    }
    const esp_lcd_panel_io_callbacks_t callbacks = {.on_color_trans_done = on_trans_done};   /* the panel registers its own the same way */
    if (board_io_qspi_io_open(&io_config, &s_io) != ESP_OK || esp_lcd_panel_io_register_event_callbacks(s_io, &callbacks, NULL) != ESP_OK) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"qspi panel io failed\"}");
        probe_panel_down();
        return false;
    }
    if (!driver_up(board, driver, lcd_pin(board->sig[6]))) {
        return false;
    }
    probe_emitf("{\"t\":\"roles\",\"bus\":\"qspi\",\"sclk\":%d,\"d0\":%d,\"d1\":%d,\"d2\":%d,\"d3\":%d,"
                "\"cs\":%d,\"rst\":%d,\"backlight\":%d}",
                board->sig[0], board->sig[1], board->sig[2], board->sig[3], board->sig[4], board->sig[5], board->sig[6], board->sig[7]);
    probe_emitf("{\"t\":\"panel\",\"board\":\"%s\",\"controller\":\"%s\",\"bus\":\"qspi\",\"size\":\"%dx%d\",\"up\":true}",
                board->id, board->controller, board->width, board->height);
    return true;
}

/* The map may be driven: its expander is up, its outputs read back and at the strength s_at names. False having said why. */
static bool outputs_ready(const probe_board_t *b)
{
    output_pin_t pins[OUTPUT_PINS_MAX];
    int count = output_pins(b, pins);
    if (bring_up_refused(b)) {
        return false;
    }

    if (s_expander_wiring.chip[0]) {
        probe_i2c_pads(s_expander_wiring.bus[0], s_expander_wiring.bus[1]);
    }
    if (board_io_expander_lines_start(&s_expander_wiring) != ESP_OK) {   /* the panel's order: expander first, then the bus */
        probe_emitf("{\"t\":\"err\",\"msg\":\"io expander %s at 0x%02x on sda %d scl %d did not start - the panel behind it is not driven\"}",
                    s_expander_wiring.chip, s_expander_wiring.address, s_expander_wiring.bus[0], s_expander_wiring.bus[1]);
        return false;
    }
    int switched = s_at == PL_AT_FIRMWARE ? switched_by_another(b, pins, count) : -1;
    if (switched >= 0) {
        probe_emitf("{\"t\":\"refused\",\"id\":\"%s\",\"pin\":%d,\"msg\":\"GPIO %d moves while the probe lets go of it, so another chip drives it and "
                    "it is not driven at the panel's strength\"}", b->id, switched, switched);
        return false;
    }
    if (!outputs_follow(b, pins, count)) {   /* after the expander, so the panel has its supply and a line it holds shows */
        return false;
    }
    if (s_at == PL_AT_FIRMWARE && s_untested) {
        probe_emitf("{\"t\":\"refused\",\"id\":\"%s\",\"msg\":\"this map has a pin the chip keeps for itself, which cannot be read back, so it is "
                    "not driven at the panel's strength\"}", b->id);
        return false;
    }
    if (s_at == PL_AT_FIRMWARE && !backlight_follows(b)) {
        return false;
    }
    outputs_take(pins, count, s_at != PL_AT_FIRMWARE);
    return true;
}

static bool spi_panel_up(const probe_board_t *b, const board_io_panel_driver_t *driver)
{
    /* sig is sck, mosi, miso, cs, dc, rst, backlight */
    board_io_spi_bus_t sp = {
        .sclk = lcd_pin(b->sig[0]),
        .mosi = lcd_pin(b->sig[1]),
        .miso = lcd_pin(b->sig[2]),
        .max_transfer = (size_t) b->width * STRIP_ROWS * sizeof(uint16_t),
    };
    if (board_io_spi_bus_open(&sp) != ESP_OK) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"spi bus refused these pins\"}");
        return false;
    }
    s_spi_bus_up = true;
    s_clock_hz = board_io_init_clock_hz(b->controller, spi_clock_hz(b));
    board_io_spi_io_t io_cfg = {
        .cs = lcd_pin(b->sig[3]),
        .dc = lcd_pin(b->sig[4]),
        .pclk_hz = s_clock_hz,
        .queue_depth = 4,
#if BOARD_IO_WITH_IT8951
        .command_bits = board_io_spi_command_bits(driver->kind),   /* @req HW-241 */
#endif
        .on_done = on_trans_done,
#if BOARD_IO_WITH_SSD1677
        .read_back = board_io_spi_io_reads_back(driver->kind, b->controller),
#endif
    };
    if (!s_flushed) {
        s_flushed = xSemaphoreCreateCounting(16, 0);
    }
    if (board_io_spi_io_open(&io_cfg, &s_io) != ESP_OK) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"spi panel io failed\"}");
        probe_panel_down();
        return false;
    }
    if (!driver_up(b, driver, lcd_pin(b->sig[5]))) {
        return false;
    }
    probe_emitf("{\"t\":\"roles\",\"bus\":\"spi\",\"sck\":%d,\"mosi\":%d,"
                "\"miso\":%d,\"cs\":%d,\"dc\":%d,\"rst\":%d,\"backlight\":%d}",
                b->sig[0], b->sig[1], b->sig[2], b->sig[3], b->sig[4],
                b->sig[5], b->sig[6]);
    probe_emitf("{\"t\":\"panel\",\"board\":\"%s\",\"controller\":\"%s\","
                "\"bus\":\"spi\",\"size\":\"%dx%d\",\"up\":true}",
                b->id, b->controller, b->width, b->height);
    return true;
}

/* The panel on its bus. Whatever a refusal leaves behind is the caller's to take down. */
static bool panel_open(const probe_board_t *b)
{
    if (!outputs_ready(b)) {
        return false;
    }
    if (b->bus == BUS_RGB) {
        return rgb_panel_up(b);
    }
    if (b->bus == BUS_DSI) {
        return dsi_panel_up(b);
    }

    char why[64];
    const board_io_panel_driver_t *driver = choose_driver(b->controller, b->bus, b->sig[7], b->borrow, why, sizeof why);
    driver_say(b->controller, driver, why);
    if (!driver) {
        return false;
    }
    s_epd_board = (driver->buses & BOARD_IO_BUS_EPD) ? b : NULL;

    if (b->bus == BUS_SPI) {
        return spi_panel_up(b, driver);
    }
    if (b->bus == BUS_QSPI) {
        return qspi_panel_up(b, driver);
    }

    return i80_panel_up(b, driver);
}

bool probe_panel_up(const probe_board_t *b)
{
    probe_panel_down();
    s_clock_hz = 0;
    s_failed = s_untested = 0;
    if (!panel_open(b) || (s_at == PL_AT_FIRMWARE && s_failed)) {   /* a backlight that lost its read-back is as good a reason */
        probe_panel_down();
        return false;
    }
    drive_report(b);
    return true;
}

/* Every draw reads s_up's size. A rebuild that failed leaves no panel, and
 * a later stage drawing on it was a NULL read (F11): refuse, having said so,
 * instead. */
static bool panel_drawable(void)
{
    if (s_panel && s_up) {
        return true;
    }
    probe_emitf("{\"t\":\"err\",\"msg\":\"no panel is up to draw on - "
                "the last rebuild did not come back\"}");
    return false;
}

/* Fill in strips: a whole 480x320 frame is 300 kB and there is no PSRAM. */
/* @req HW-26
 * A draw has landed on the bus. What the operator can see lags that - by two
 * frames of whatever timing is actually up, plus a console and browser round
 * trip nothing here has measured - so the next question waits rather than
 * collecting an answer about the frame before this one. Marked here, at the
 * one place that knows a draw finished, rather than in each stage that asks.
 */
static void draw_done(void)
{
    bool rgb = s_up && (s_up->bus == BUS_RGB || s_up->bus == BUS_DSI) && s_rgb_timing_set;
    probe_ask_settle_after(pl_settle_ms(rgb ? &s_rgb_timing : NULL));
}

/* @req HW-136 SPI has no peripheral swap (i80's io flag does it), so swap_bytes=1 swaps here, as the panel's LVGL format does. */
static void strip_swap(uint16_t *buf)
{
    for (size_t pixel_index = 0; s_swap_bytes && s_up->bus == BUS_SPI && pixel_index < (size_t) s_up->width * STRIP_ROWS; pixel_index++) {
        buf[pixel_index] = __builtin_bswap16(buf[pixel_index]);
    }
}

/* Clock a full-width strip down the whole panel, then free it: the one prepared strip each time, or what `paint` writes
 * into it for rows top to top + rows - 1. `sent` is reported so a refusal can say how far it got. */
static bool draw_strips(uint16_t *buf, int *sent_out, void (*paint)(uint16_t *strip, int top, int rows))
{
    int sent = 0;
    esp_err_t err = ESP_OK;
    if (!paint) {
        strip_swap(buf);
    }
    for (int y = 0; y < s_up->height && err == ESP_OK; y += STRIP_ROWS) {
        int h = (y + STRIP_ROWS > s_up->height) ? s_up->height - y : STRIP_ROWS;
        if (paint) {
            paint(buf, y, h);
            strip_swap(buf);
        }
        err = esp_lcd_panel_draw_bitmap(s_panel, 0, y, s_up->width, y + h, buf);
        if (err == ESP_OK) {
            sent++;
        }
        if (err == ESP_OK && paint && !s_sync_draw) {   /* the next paint would overwrite a strip still on its way out */
            xSemaphoreTake(s_flushed, pdMS_TO_TICKS(1000));
        }
    }
    /* A synchronous draw has no callback to wait for: this would be `sent` full timeouts of doing nothing. */
    for (int strip = paint ? sent : 0; !s_sync_draw && strip < sent; strip++) {
        xSemaphoreTake(s_flushed, pdMS_TO_TICKS(1000));
    }
    free(buf);
    if (sent_out) {
        *sent_out = sent;
    }
    if (err != ESP_OK) {
        return false;
    }
    draw_done();
    return true;
}

bool probe_fill(uint16_t colour)
{
    if (!panel_drawable()) {
        return false;
    }
    size_t px = (size_t) s_up->width * STRIP_ROWS;
    uint16_t *buf = heap_caps_malloc(px * sizeof(uint16_t), MALLOC_CAP_DMA);
    if (!buf) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"no DMA memory for a draw strip\"}");
        return false;
    }
    for (size_t i = 0; i < px; i++) {
        buf[i] = colour;
    }
    int sent = 0;
    if (draw_strips(buf, &sent, NULL)) {
        return true;
    }
    probe_emitf("{\"t\":\"err\",\"msg\":\"the panel refused a draw\","
                "\"strips_sent\":%d}", sent);
    return false;
}

/* Solid colours cannot tell "no data arrived" from "wrong data arrived": both
 * can look like one flat colour. Vertical bars can - their presence proves
 * pixels are landing where they were addressed, and their order proves the
 * data lines are in the right order. */
bool probe_bars(void)
{
    static const uint16_t BAR[] = {0xF800, 0x07E0, 0x001F, 0xFFFF};  /* R G B W */
    if (!panel_drawable()) {
        return false;
    }
    size_t px = (size_t) s_up->width * STRIP_ROWS;
    uint16_t *buf = heap_caps_malloc(px * sizeof(uint16_t), MALLOC_CAP_DMA);
    if (!buf) {
        return false;
    }
    for (int row = 0; row < STRIP_ROWS; row++) {
        for (int x = 0; x < s_up->width; x++) {
            buf[row * s_up->width + x] = BAR[(x * 4) / s_up->width];
        }
    }
    return draw_strips(buf, NULL, NULL);
}

/* @req HW-163 begin */
/* A white F on black, from rectangles, each drawn in strips of at most STRIP_ROWS rows through the bitmap path the corner square takes. */
bool probe_letter(void)
{
    if (!panel_drawable() || !probe_fill(0x0000)) {
        return false;
    }
    board_io_letter_rect_t rects[BOARD_IO_LETTER_RECTS];
    board_io_letter_rects(s_up->width, s_up->height, rects);
    uint16_t *strip = heap_caps_malloc((size_t) rects[1].width * STRIP_ROWS * sizeof(uint16_t), MALLOC_CAP_DMA);   // namecheck: ok the widest rectangle is the top arm
    if (!strip) {
        return false;
    }
    bool drawn = true;
    for (int index = 0; index < BOARD_IO_LETTER_RECTS && drawn; index++) {
        for (int top = 0; top < rects[index].height && drawn; top += STRIP_ROWS) {
            int rows = rects[index].height - top < STRIP_ROWS ? rects[index].height - top : STRIP_ROWS;
            for (int pixel = 0; pixel < rects[index].width * rows; pixel++) {
                strip[pixel] = 0xFFFF;
            }
            drawn = esp_lcd_panel_draw_bitmap(s_panel, rects[index].x, rects[index].y + top, rects[index].x + rects[index].width,
                                              rects[index].y + top + rows, strip) == ESP_OK;
            if (drawn && !s_sync_draw) {
                xSemaphoreTake(s_flushed, pdMS_TO_TICKS(1000));
            }
        }
    }
    free(strip);
    return drawn;
}

/* @req HW-8. A strip under the F that changes every data line at every clock (pl_band_pixel), all together above and neighbours against each
 * other below: what a picture of flat areas never asks of the lines at the panel's clock. A controller sent 18 bits a pixel gets nearly that. */
bool probe_letter_band(void)
{
    board_io_letter_rect_t rects[BOARD_IO_LETTER_RECTS];
    board_io_letter_rects(s_up->width, s_up->height, rects);
    int left = rects[0].x, top = rects[0].y + rects[0].height, width = rects[0].width + rects[1].width;
    int rows = rects[1].height / 2 < STRIP_ROWS ? rects[1].height / 2 : STRIP_ROWS;
    uint16_t *strip = heap_caps_malloc((size_t) width * rows * sizeof(uint16_t), MALLOC_CAP_DMA);
    if (!strip) {
        return false;
    }
    int lines = s_up->bus == BUS_SPI ? 1 : s_up->bus == BUS_QSPI ? 4 : s_up->bus == BUS_I80 ? s_up->data_width : 16;
    for (int pixel = 0; pixel < width * rows; pixel++) {
        strip[pixel] = pl_band_pixel(lines, pixel / width >= rows / 2, pixel % width);
    }
    int gap = rows / 2;   /* clear of the stem, so the F keeps its foot */
    bool drawn = esp_lcd_panel_draw_bitmap(s_panel, left, top + gap, left + width, top + gap + rows, strip) == ESP_OK;
    if (drawn && !s_sync_draw) {
        xSemaphoreTake(s_flushed, pdMS_TO_TICKS(1000));
    }
    free(strip);
    return drawn;
}

/* @req end */

/* ---- primitives the guided flow drives -------------------------------- */

/* Rotation is a runtime property of the panel, not a build-time one, so a
 * wrong guess is a thing to correct in the session rather than a defect to
 * report and send someone away to fix. */
void probe_set_rotation(bool swap_xy, bool mirror_x, bool mirror_y)
{
    if (!s_panel) {
        return;
    }
    esp_lcd_panel_swap_xy(s_panel, swap_xy);
    esp_lcd_panel_mirror(s_panel, mirror_x, mirror_y);
}

/* A square in one known corner. Asymmetric on purpose: a centred mark tells
 * you nothing about which way up the panel is, and four corners resolve
 * every mirror in a single question. */
/* @req HW-280. The cross: 5 px of white around a 1 px black line, 28 px long. Black and white stay each other's opposite under every colour setting
 * (inverted, bytes swapped, red and blue exchanged), so one of the two stands out of the square whatever colour that shows. */
#define CROSS_REACH 14
#define CROSS_WHITE 2

static uint16_t aim_pixel(int x, int y, uint16_t colour)
{
    int across = abs(x - TOUCH_SQUARE_HALF), down = abs(y - TOUCH_SQUARE_HALF);
    int along = across > down ? across : down, beside = across > down ? down : across;
    return along > CROSS_REACH || beside > CROSS_WHITE ? colour : beside ? 0xFFFF : 0x0000;
}

static bool mark_drawn(int corner, uint16_t colour, bool aim)
{
    if (!panel_drawable()) {
        return false;
    }
    const int S = 48;
    uint16_t *sq = heap_caps_malloc(S * S * sizeof(uint16_t), MALLOC_CAP_DMA);
    if (!sq) {
        return false;
    }
    /* The square is drawn as the fills are (strip_swap()): the colour correction the screen test found holds for every later test. */
    uint16_t pixel = s_swap_bytes && s_up->bus == BUS_SPI ? __builtin_bswap16(colour) : colour;
    for (int i = 0; i < S * S; i++) {
        sq[i] = aim ? aim_pixel(i % S, i / S, pixel) : pixel;   /* black and white read the same in either byte order */
    }
    int x, y;
    touch_mark_centre(corner, s_up->width, s_up->height, probe_panel_round(), &x, &y);
    x -= TOUCH_SQUARE_HALF;
    y -= TOUCH_SQUARE_HALF;
    esp_err_t err = esp_lcd_panel_draw_bitmap(s_panel, x, y, x + S, y + S, sq);
    if (err == ESP_OK && !s_sync_draw) {
        xSemaphoreTake(s_flushed, pdMS_TO_TICKS(1000));
    }
    free(sq);
    return err == ESP_OK;
}

bool probe_mark_corner(int corner, uint16_t colour) { return mark_drawn(corner, colour, false); }
bool probe_mark_aim(int corner, uint16_t colour) { return mark_drawn(corner, colour, true); }

int probe_panel_width(void)  { return s_up ? s_up->width  : 0; }
int probe_panel_height(void) { return s_up ? s_up->height : 0; }
const probe_board_t *probe_panel_board(void) { return s_up; }
bool probe_panel_round(void) { return s_up && s_up->shape && !strcmp(s_up->shape, "round"); }

/* ---- touch, opened with an explicit transform -------------------------- */

/* @req HW-159. The touch test's own bus ignores pulses of up to 7 clocks; a pair already open keeps its opener's filter. */
#define PROBE_TOUCH_PULSE_FILTER 7

static i2c_master_bus_handle_t s_tbus;
static bool s_touch_bus_shared;   /* the expander's pair: a CH422G on it owns 0x38 */
static esp_lcd_panel_io_handle_t s_tio;

/* @req HW-8. The output the open touch part has of its own, its reset or its chip select: read back at both levels, then its driver's at 5 mA until
 * the part closes. */
static int s_touch_output = -1;

static bool touch_output_ready(int gpio)
{
    if (gpio < 0) {
        return true;
    }
    if (!output_follows(gpio, 1) || !output_follows(gpio, 0) || !output_follows(gpio, 1)) {
        return false;
    }
    probe_release_one(gpio);
    probe_pad_strength(gpio, true);
    s_touch_output = gpio;
    return true;
}

void probe_touch_close(void)
{
    if (s_touch) { esp_lcd_touch_del(s_touch); s_touch = NULL; }
    if (s_tio)   { esp_lcd_panel_io_del(s_tio); s_tio = NULL; }
    if (s_tbus)  { board_io_i2c_release(s_tbus); }
    s_tbus = NULL;
    s_touch_bus_shared = false;
    probe_release_one(s_touch_output);
    s_touch_output = -1;
}

static int s_touch_chip_id = -1, s_touch_identified = -1;

int probe_touch_chip_id(int *identified)
{
    *identified = s_touch_identified;
    return s_touch_chip_id;
}

/* @req HW-152 @req HW-159. The touch bus leased, false when it cannot be, or when the expander that shares the
 * pair takes the address the touch part answers on (a CH422G takes 0x38 as its output byte). */
static bool touch_bus_leased(const probe_touch_part_t *part, board_io_touch_kind_t kind)
{
    const board_io_expander_wiring_t *lines = board_io_expander_lines_wiring();
    s_touch_bus_shared = lines && lines->bus[0] == part->sda && lines->bus[1] == part->scl;
    probe_i2c_pads(part->sda, part->scl);
    s_tbus = board_io_i2c_lease(part->sda, part->scl, PROBE_TOUCH_PULSE_FILTER);   /* the expander's own pair gives the same bus; its lease is the expander's, this one the touch's */
    if (!s_tbus) {
        s_touch_bus_shared = false;
        return false;
    }
    uint16_t address = part->address ? (uint16_t) part->address : board_io_touch_address(kind);
    if (s_touch_bus_shared && board_io_expander_claims(board_io_expander_kind(lines->chip)) == address) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"touch not tried: 0x%02x belongs to the %s on this bus\"}", (unsigned) address, lines->chip);
        probe_touch_close();
        return false;
    }
    return true;
}

/* @req HW-107. The flips the picture took, which the touch is read through. */
board_io_flip_t probe_picture_flip(void) { return s_picture_flip; }
board_io_flip_t probe_touch_flips(void) { return s_touch_flips; }
int probe_touch_mount(void) { return s_touch_mount; }

/* @req HW-194 */
/* Taps in the frame the probe draws in, by board_io's triple and maxima, the panel's own. */
static board_io_touch_t touch_config_for(const probe_touch_part_t *part)
{
    board_io_flip_t flip = board_io_touch_flip(s_picture_flip, s_touch_flips, 0, 0);
    bool across = board_io_touch_across(s_picture_flip.swap_xy != s_touch_flips.swap_xy, 0);
    return (board_io_touch_t) {
        .x_max = across ? s_up->height : s_up->width,
        .y_max = across ? s_up->width  : s_up->height,
        .swap_xy = flip.swap_xy, .mirror_x = flip.mirror_x, .mirror_y = flip.mirror_y,
        .reset_gpio = part->reset,
        .interrupt_gpio = -1,   /* polled: a CST816's INT is a strap on some boards and costs nothing to leave alone */
        .address = (uint16_t) part->address,
    };
}

probe_touch_open_t probe_touch_open(const probe_touch_part_t *part)
{
    probe_touch_close();
    s_touch_chip_id = s_touch_identified = -1;
    board_io_touch_kind_t kind = part->controller[0] ? board_io_touch_kind(part->controller) : BOARD_IO_TOUCH_FT5X06;
    if (!s_up || part->sda < 0 || part->scl < 0 || !board_io_touch_is_i2c(kind)) {
        return PROBE_TOUCH_UNUSABLE;
    }
    if (!touch_bus_leased(part, kind)) {
        return PROBE_TOUCH_UNUSABLE;
    }
    if (!touch_output_ready(part->reset)) {
        probe_touch_close();
        return PROBE_TOUCH_UNUSABLE;
    }
    board_io_touch_t touch = touch_config_for(part);
    if (board_io_touch_open_kind(s_tbus, kind, &touch, &s_touch, &s_tio) != ESP_OK) {
        bool idle = gpio_get_level(part->sda) && gpio_get_level(part->scl);
        probe_touch_close();
        return idle ? PROBE_TOUCH_SILENT : PROBE_TOUCH_UNUSABLE;
    }
    s_touch_chip_id = board_io_touch_identity(kind, s_tio, part->controller, &s_touch_identified);
    return PROBE_TOUCH_OPENED;
}

/* @req HW-66 @req HW-107. The SPI part through board_io on the bus the staged map opened, in the frame the probe draws in. */
probe_touch_open_t probe_touch_open_spi(int chip_select, bool *carried)
{
    probe_touch_close();
    s_touch_chip_id = s_touch_identified = -1;
    *carried = true;
    if (!s_up || s_up->bus != BUS_SPI || chip_select < 0 || !touch_output_ready(chip_select)) {
        return PROBE_TOUCH_UNUSABLE;
    }
    board_io_touch_t frame = touch_config_for(&(probe_touch_part_t) {.reset = -1});
    board_io_touch_spi_t spi = {.chip_select = chip_select, .x_max = frame.x_max, .y_max = frame.y_max,
                                .swap_xy = frame.swap_xy, .mirror_x = frame.mirror_x, .mirror_y = frame.mirror_y};
    esp_err_t error = board_io_touch_open_spi(BOARD_IO_TOUCH_STMPE610, &spi, &s_touch, &s_tio);
    *carried = error != ESP_ERR_NOT_SUPPORTED;
    if (error != ESP_OK) {
        probe_touch_close();
    }
    return error == ESP_OK ? PROBE_TOUCH_OPENED : PROBE_TOUCH_UNUSABLE;
}

/* One touch, debounced by waiting for release. Returns false on timeout. */
bool probe_touch_wait(int *out_x, int *out_y, int timeout_ms)
{
    TickType_t end = xTaskGetTickCount() + pdMS_TO_TICKS(timeout_ms);
    while (xTaskGetTickCount() < end && !probe_console_line_waiting()) {   /* @req HW-107 */
        esp_lcd_touch_point_data_t pt[1];
        uint8_t cnt = 0;
        esp_lcd_touch_read_data(s_touch);
        if (esp_lcd_touch_get_data(s_touch, pt, &cnt, 1) == ESP_OK && cnt) {
            *out_x = pt[0].x;
            *out_y = pt[0].y;
            /* Let go before we accept another, or one press reads as twenty. */
            while (xTaskGetTickCount() < end) {
                esp_lcd_touch_read_data(s_touch);
                if (esp_lcd_touch_get_data(s_touch, pt, &cnt, 1) != ESP_OK || !cnt) {
                    break;
                }
                vTaskDelay(pdMS_TO_TICKS(20));
            }
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    return false;
}


/* ---- driving a candidate map from the reference set -------------------- */

static bool s_rgb_asked, s_rgb_allowed;

/* Asked once a run, before any rgb pin moves: twenty pins at a pixel clock is the probe's biggest commitment. */
bool probe_rgb_consent(void)
{
    static const probe_option_t GO[] = {
        {"go", "Yes - drive the RGB pins"},
        {"stop", "No - skip the RGB maps"},
    };
    if (!s_rgb_asked) {
        s_rgb_asked = true;
        s_rgb_allowed = probe_ask("rgb.go", "This map is an RGB panel: about 20 pins are driven at a pixel clock. Pins the "
                                  "chip reserves and pins something else drives are already excluded; boot-strap pins may be driven. Drive them?",
                                  PROBE_UI_BUTTONS, GO, 2, 120000) == 0;
    }
    return s_rgb_allowed;
}

/* Checked where the pins move: a path that forgot to ask must not drive twenty pins on a timeout. */
static bool rgb_consent_given(const char *id)
{
    if (s_rgb_asked && s_rgb_allowed) {
        return true;
    }
    probe_emitf("{\"t\":\"refused\",\"id\":\"%s\",\"bus\":\"rgb\","
                "\"msg\":\"rgb.go was not answered yes, so no rgb pin is "
                "driven - a timeout or a decline is not consent\"}", id);
    return false;
}

/* probe_panel_up keeps the pointer it is given, so the scratch board a
 * candidate is unpacked into has to outlive the call. */
static probe_board_t s_scratch;


/* The staged map as the board a bring-up or an id read drives. */
static void scratch_from_map(const lamp_map_t *map)
{
    memset(&s_scratch, 0, sizeof(s_scratch));
    s_scratch.id = map->id[0] ? map->id : "sent";
    s_scratch.name = "a map the server sent";
    s_scratch.controller = map->controller;
    s_scratch.bus = (probe_bus_t) map->bus;
    s_scratch.shape = map->round ? "round" : NULL;
    s_scratch.width = map->width ? map->width : 240;
    s_scratch.height = map->height ? map->height : 240;
    s_scratch.width_mm = map->width_millimetres;
    s_scratch.diagonal_mm = map->diagonal_millimetres;
    for (int index = 0; index < 8; index++) { s_scratch.sig[index] = map->signals[index]; }
    for (int index = 0; index < 16; index++) { s_scratch.data[index] = map->data[index]; }
    s_scratch.data_width = map->data_width;
    s_scratch.backlight_active_low = map->backlight_active_low;
    s_scratch.swap_xy = map->swap_xy;
    s_scratch.borrow = map->borrow;
    s_scratch.mirror_x = map->mirror_x;
    s_scratch.mirror_y = map->mirror_y;
    for (int index = 0; index < 3; index++) { s_init_spi[index] = (signed char) map->init_spi[index]; }
    for (int index = 0; index < 4; index++) { s_scratch.touch[index] = PIN_UNKNOWN; }
    for (int index = 0; index < 4; index++) { s_scratch.dsi[index] = map->dsi_link[index]; }
    s_scratch.touch_controller = "unknown";
    s_scratch.touch_addr = "0x00";
}

/* @req HW-86. A map the server sent; its power enables are the caller's (lamp.c). */
bool probe_panel_up_map(const lamp_map_t *map, pl_at_t at, unsigned long long *failed)
{
    if (map->bus == PL_BUS_RGB && !rgb_consent_given(map->id)) {
        return false;
    }
    scratch_from_map(map);
    pl_rgb_timing_t timing = map->rgb;
    timing.h_res = s_scratch.width;
    timing.v_res = s_scratch.height;
    probe_panel_rgb_timing(map->rgb_set ? &timing : NULL);
    probe_panel_colour_opts(map->bgr, map->swap_bytes);
    s_touch_flips = (board_io_flip_t) {map->touch_swap_xy, map->touch_mirror_x, map->touch_mirror_y};
    s_touch_mount = map->mount > 0 ? map->mount : 0;
    probe_panel_gap(map->gap[0], map->gap[1]);
    s_expander_wiring = (board_io_expander_wiring_t) {.address = map->expander_address, .bus = {map->expander_bus[0], map->expander_bus[1]},
        .low = map->expander_low < 0 ? BOARD_IO_EXPANDER_LOW_DEFAULT : map->expander_low, .pull_up = map->expander_pull_up,
        .touch_interrupt = -1};
#if BOARD_IO_ST7701_MIXED_BUS
    memcpy(s_expander_wiring.init_gpio, map->init_spi, sizeof s_expander_wiring.init_gpio);   /* @req HW-201 */
#endif
    strlcpy(s_expander_wiring.chip, map->expander, sizeof s_expander_wiring.chip);
    memcpy(s_expander_wiring.pins, map->expander_pins, sizeof s_expander_wiring.pins);
    strlcpy(s_expander_wiring.holds, map->expander_holds, sizeof s_expander_wiring.holds);
    s_at = at;
    bool up = probe_panel_up(&s_scratch);
    *failed |= s_failed;
    if (!up) {
        return false;
    }
    probe_panel_invert(map->invert);
    return true;
}

/* Rebuild the panel that is up, with whatever colour options are now set. */
bool probe_panel_reapply(void)
{
    return s_last ? probe_panel_up(s_last) : false;
}


/* @req WEB-106 begin */
static void ramps_paint(uint16_t *strip, int top, int rows)
{
    for (int row = 0; row < rows; row++) {
        for (int x = 0; x < s_up->width; x++) {
            strip[row * s_up->width + x] = pl_ramps_pixel(s_up->width, s_up->height, x, top + row);
        }
    }
}

/* Red, green and blue ramps from a labelled black end (pl_ramps_pixel): inverted glass starts them white, a red/blue swap shows R blue,
 * and a stuck or swapped data line breaks a ramp into steps or bands. */
bool probe_ramps(void)
{
    if (!panel_drawable()) {
        return false;
    }
    uint16_t *buf = heap_caps_malloc((size_t) s_up->width * STRIP_ROWS * sizeof(uint16_t), MALLOC_CAP_DMA);
    return buf && draw_strips(buf, NULL, ramps_paint);
}
/* @req end */

/* ---- display_id: the controller's id, read on the staged map before any picture ------------------------------ */
/* @req HW-112 begin */

#define ID_BYTES      4      /* read after the dummy clock: the id at offset 0, or at 1 behind a dummy byte */
#define ID_RESET_US   5000   /* each SWRESET row's datasheet: 5 ms before the next command */

typedef struct {
    const char *family;      /* a prefix of the map's controller */
    uint8_t command;         /* RDDID 0x04 or RDID4 0xD3 */
    uint8_t id[3];
    bool sda_read;           /* the serial SDA is bidirectional, so a map without MISO reads on it */
    bool software_reset;     /* SWRESET 0x01 is documented */
    const char *source;      /* where each fact of the row is printed */
} display_id_row_t;

static const display_id_row_t ID_ROWS[] = {
    {"ST7789", 0x04, {0x85, 0x85, 0x52}, true, true,
     "Sitronix ST7789V datasheet V1.3 2014/03: 9.1.3 RDDID p.165; 6 pin description (SDA in/out with IM3 low) p.32; "
     "8.4.5 4-line serial read p.60; 9.1.2 SWRESET 5 ms p.163"},
    {"ILI9341", 0xD3, {0x00, 0x93, 0x41}, true, true,
     "ILITEK ILI9341 datasheet V1.11: 8.3.23 RDID4 p.187; SDA serial in/out with IM[3] low p.11; "
     "4-line serial read with a dummy clock p.38; 8.2.2 SWRESET 5 ms p.90"},
    {"ST7796", 0xD3, {0x00, 0x77, 0x96}, true, true,
     "Sitronix ST7796S datasheet V1.0 2014/11: 9.3.17 RDID4 p.233; SDA I/O p.43; SDA shifted out on the falling SCL edge p.91; "
     "9.2.2 SWRESET 5 ms p.141"},
    {"GC9A01", 0x04, {0x00, 0x9A, 0x01}, true, false,
     "GalaxyCore GC9A01A datasheet V1.0 preliminary (LCD-DST-3014): 6.2.1 RDDID p.97; SDA in/out with IM[3] low p.11; "
     "SDA tri-stated by the host after the command p.31"},
    {"GC9107", 0x04, {0x00, 0x91, 0x07}, true, false,
     "GalaxyCore GC9107 datasheet V1.2 2021-01-22: 6.2.1 RDDID p.65 (OTP disabled); D0/SDA serial in/out p.10; "
     "SDA tri-stated by the host after the command p.26"},
};
#define ID_ROW_COUNT ((int) (sizeof ID_ROWS / sizeof ID_ROWS[0]))
static const uint8_t ID_COMMANDS[] = {0x04, 0xD3};

int probe_display_id_sources(const char **sources, int max)
{
    for (int row = 0; row < ID_ROW_COUNT && row < max; row++) {
        sources[row] = ID_ROWS[row].source;
    }
    return ID_ROW_COUNT;
}

/* The row whose family names `controller`, or NULL. */
static const display_id_row_t *row_of(const char *controller)
{
    for (int row = 0; controller && row < ID_ROW_COUNT; row++) {
        if (!strncasecmp(controller, ID_ROWS[row].family, strlen(ID_ROWS[row].family))) {
            return &ID_ROWS[row];
        }
    }
    return NULL;
}

/* The row `bytes`, read after `command`, name, or NULL. */
static const display_id_row_t *row_named(uint8_t command, const uint8_t bytes[ID_BYTES])
{
    for (int row = 0; row < ID_ROW_COUNT; row++) {
        for (int offset = 0; ID_ROWS[row].command == command && offset < 2; offset++) {
            if (!memcmp(bytes + offset, ID_ROWS[row].id, 3)) {
                return &ID_ROWS[row];
            }
        }
    }
    return NULL;
}

typedef enum { ID_PATH_NONE, ID_PATH_MISO, ID_PATH_SDA, ID_PATH_RD } id_path_t;
static const char *const ID_PATH_NAMES[] = {"none", "miso", "sda", "rd"};

/* signals: sck mosi miso cs dc rst on SPI, wr rd dc cs rst on i80. A serial read needs DC: 9-bit 3-wire is not read. */
static id_path_t read_path(const lamp_map_t *map, const display_id_row_t *row)
{
    const int *signals = map->signals;
    if (map->bus == PL_BUS_SPI && signals[0] >= 0 && signals[1] >= 0 && signals[4] >= 0) {
        return signals[2] >= 0 ? ID_PATH_MISO : row && row->sda_read ? ID_PATH_SDA : ID_PATH_NONE;
    }
    bool data = map->data_width >= 8;
    for (int line = 0; data && line < 8; line++) {
        data = map->data[line] >= 0;
    }
    return map->bus == PL_BUS_I80 && data && signals[0] >= 0 && signals[1] >= 0 && signals[2] >= 0 ? ID_PATH_RD : ID_PATH_NONE;
}

static void id_output(int gpio, int level)
{
    if (gpio >= 0) {
        probe_pad_output(gpio, level);
    }
}

/* Pulled up, so a line nothing drives reads 0xFF: no answer, never an id. */
static void id_input(int gpio)
{
    bool pull = !pin_read_only(probe_chip_kind(), gpio);
    gpio_config_t input = {.pin_bit_mask = 1ULL << gpio, .mode = GPIO_MODE_INPUT,
                           .pull_up_en = pull ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE};
    gpio_config(&input);
}

static void id_level(int gpio, int level)
{
    if (gpio >= 0) {
        gpio_set_level(gpio, level);
    }
}

static int id_pins(const lamp_map_t *map, int pins[13])
{
    int count = 0;
    for (int slot = 0; slot < (map->bus == PL_BUS_SPI ? 6 : 5); slot++) {
        pins[count++] = map->signals[slot];
    }
    for (int line = 0; map->bus == PL_BUS_I80 && line < 8; line++) {
        pins[count++] = map->data[line];
    }
    return count;
}

/* On SDA the host lets go before the last bit's falling edge, where the panel starts driving (GC9A01A p.31). */
static void serial_command(const lamp_map_t *map, id_path_t path, uint8_t command)
{
    const int *signals = map->signals;
    id_level(signals[3], 0);
    gpio_set_level(signals[4], 0);
    for (int bit = 7; bit >= 0; bit--) {
        gpio_set_level(signals[1], command >> bit & 1);
        esp_rom_delay_us(1);
        gpio_set_level(signals[0], 1);
        esp_rom_delay_us(1);
        if (bit == 0 && path == ID_PATH_SDA && command != 0x01) {
            id_input(signals[1]);
        }
        gpio_set_level(signals[0], 0);
    }
    gpio_set_level(signals[4], 1);
}

static void parallel_command(const lamp_map_t *map, uint8_t command)
{
    const int *signals = map->signals;
    for (int line = 0; line < 8; line++) {
        id_output(map->data[line], command >> line & 1);
    }
    id_level(signals[3], 0);
    gpio_set_level(signals[2], 0);
    gpio_set_level(signals[0], 0);
    esp_rom_delay_us(1);
    gpio_set_level(signals[0], 1);   /* latched on WR's rising edge */
    gpio_set_level(signals[2], 1);
}

/* One read: the command, the dummy (a clock in serial, a whole RD cycle in parallel), then ID_BYTES bytes. */
static void id_read(const lamp_map_t *map, id_path_t path, uint8_t command, uint8_t bytes[ID_BYTES])
{
    const int *signals = map->signals;
    memset(bytes, 0, ID_BYTES);
    if (path == ID_PATH_RD) {
        parallel_command(map, command);
        for (int line = 0; line < 8; line++) {
            id_input(map->data[line]);
        }
        for (int cycle = -1; cycle < ID_BYTES; cycle++) {
            gpio_set_level(signals[1], 0);
            esp_rom_delay_us(1);
            for (int line = 0; cycle >= 0 && line < 8; line++) {
                bytes[cycle] |= (uint8_t) (gpio_get_level(map->data[line]) << line);
            }
            gpio_set_level(signals[1], 1);
            esp_rom_delay_us(1);
        }
    } else {
        serial_command(map, path, command);
        int line = path == ID_PATH_SDA ? signals[1] : signals[2];
        for (int bit = -1; bit < ID_BYTES * 8; bit++) {
            esp_rom_delay_us(1);
            gpio_set_level(signals[0], 1);
            if (bit >= 0) {
                bytes[bit / 8] |= (uint8_t) (gpio_get_level(line) << (7 - bit % 8));
            }
            esp_rom_delay_us(1);
            gpio_set_level(signals[0], 0);
        }
        if (path == ID_PATH_SDA) {
            id_output(signals[1], 0);
        }
    }
    id_level(signals[3], 1);
}

/* The bus idle, the panel out of hardware reset, and a software reset where the row documents one. */
static void id_bus_open(const lamp_map_t *map, id_path_t path, const display_id_row_t *own)
{
    const int *signals = map->signals;
    if (path == ID_PATH_RD) {
        id_output(signals[0], 1);
        id_output(signals[1], 1);
        id_output(signals[2], 0);
        id_output(signals[3], 1);
        id_output(signals[4], 1);
    } else {
        id_output(signals[0], 0);
        id_output(signals[1], 0);
        id_output(signals[3], 1);
        id_output(signals[4], 0);
        id_output(signals[5], 1);
        if (path == ID_PATH_MISO) {
            id_input(signals[2]);
        }
    }
    esp_rom_delay_us(ID_RESET_US);
    if (own && own->software_reset) {
        if (path == ID_PATH_RD) {
            parallel_command(map, 0x01);
        } else {
            serial_command(map, path, 0x01);
        }
        id_level(signals[3], 1);
        esp_rom_delay_us(ID_RESET_US);
    }
}

/* Both id commands read; the row they name, the map's own first, and the bytes as `"04":"..","d3":".."` in `read`. */
static const display_id_row_t *id_read_all(const lamp_map_t *map, id_path_t path, const display_id_row_t *own, char *read, size_t size)
{
    const display_id_row_t *found = NULL;
    int pins[13], count = id_pins(map, pins);
    id_bus_open(map, path, own);
    for (size_t index = 0; index < sizeof ID_COMMANDS; index++) {
        uint8_t bytes[ID_BYTES];
        char hex[ID_BYTES * 2 + 1];
        id_read(map, path, ID_COMMANDS[index], bytes);
        const display_id_row_t *named = row_named(ID_COMMANDS[index], bytes);
        found = named && (!found || named == own) ? named : found;
        pl_hex(hex, bytes, ID_BYTES);
        snprintf(read + strlen(read), size - strlen(read), "%s\"%02x\":\"%s\"", index ? "," : "", ID_COMMANDS[index], hex);
    }
    for (int index = 0; index < count; index++) {
        if (pins[index] >= 0) {
            probe_release_one(pins[index]);
        }
    }
    return found;
}

/* @req HW-112. A read naming nothing is no_read, never a rejection: a stated MISO may be another chip's line.
 * Never on e-paper: 0x04 is a UC8179's power-on. */
void probe_display_id(const lamp_map_t *map)
{
    int64_t started = esp_timer_get_time();
    bool declared = controller_named(map->controller);
    const display_id_row_t *own = declared ? row_of(map->controller) : NULL, *found = NULL;
    id_path_t path = read_path(map, own);
    char read[32] = "";   /* "04":"8 hex","d3":"8 hex" */
    const char *why = probe_epaper_map(map) ? "epaper" : path == ID_PATH_NONE ? "no_read_path" : NULL;
    scratch_from_map(map);
    if (!why && bring_up_refused(&s_scratch)) {
        why = "refused";
    }
    output_pin_t pins[OUTPUT_PINS_MAX];
    s_failed = s_untested = 0;
    if (!why && !outputs_follow(&s_scratch, pins, output_pins(&s_scratch, pins))) {   /* @req HW-8 */
        why = "contention";
    }
    if (!why) {
        found = id_read_all(map, path, own, read, sizeof read);
    }
    outputs_release();   /* a parked clock */
    const char *result = !found ? "no_read" : !declared || found == own ? "confirm" : "reject";
    char found_text[12] = "null", why_text[16] = "null";
    if (found) {
        snprintf(found_text, sizeof found_text, "\"%s\"", found->family);
    }
    if (why) {
        snprintf(why_text, sizeof why_text, "\"%s\"", why);
    }
    probe_emitf("{\"t\":\"tid\",\"tech\":\"display_id\",\"map\":\"%s\",\"controller\":\"%s\",\"fired\":%s,\"path\":\"%s\","
                "\"found\":%s,\"result\":\"%s\",\"read\":{%s},\"why\":%s,\"ms\":%d}",
                map->id, map->controller, why ? "false" : "true", ID_PATH_NAMES[path], found_text, result, read, why_text,
                (int) ((esp_timer_get_time() - started) / 1000));
}
/* @req end */

/* @req HW-98. ---- e-paper: one picture, one refresh ---- */
#define EPD_REFRESH_MAX 3
#define EPD_SQUARE      48        /* probe_mark_corner()'s */
#define EPD_WAIT_MARGIN_MS 2000   /* past the driver's BUSY cap, which hands the frame back itself */

static int s_epd_refreshes;
static SemaphoreHandle_t s_epd_done;

int probe_epd_refreshes(void)
{
    return s_epd_refreshes;
}

/* False, having said why, before any pin moves: a picture an e-paper cannot show in black and white, or a fourth refresh. */
bool probe_epd_may_draw(const char *id, const char *pattern)
{
    bool known = !strcmp(pattern, "corner") || !strcmp(pattern, "corners") || !strcmp(pattern, "bars") || !strcmp(pattern, "stripes") || !strcmp(pattern, "letter");
    const char *why = !known ? "an e-paper draws corner, corners, bars, stripes or letter in black and white (bars in every ink on a colour glass)"
                             : s_epd_refreshes >= EPD_REFRESH_MAX ? "this session's 3 e-paper refreshes are spent: each wears the glass" : NULL;
    if (why) {
        probe_emitf("{\"t\":\"refused\",\"id\":\"%s\",\"refreshes\":%d,\"msg\":\"%s\"}", id, s_epd_refreshes, why);
    }
    return !why;
}

/* 1 = white. A square sits on black at the top left, corners adds the bottom right; bars and stripes alternate from black. */
static bool epd_white(const char *pattern, int x, int y, int width, int height)
{
    if (!strcmp(pattern, "bars")) {
        return (x * 4 / width) & 1;
    }
    if (!strcmp(pattern, "stripes")) {
        return (x * 16 / width) & 1;
    }
    if (!strcmp(pattern, "letter")) {
        return board_io_letter_covers(width, height, x, y);
    }
    bool top_left = x < EPD_SQUARE && y < EPD_SQUARE;
    return top_left || (!strcmp(pattern, "corners") && x >= width - EPD_SQUARE && y >= height - EPD_SQUARE);
}

/* @req HW-251. A colour glass's ink at a pixel: bars run through every ink it shows, left to right; the rest is black on white. */
static uint8_t epd_ink(const char *pattern, unsigned inks, int x, int y, int width, int height)
{
    if (strcmp(pattern, "bars")) {
        return epd_white(pattern, x, y, width, height) ? EPD_COLOUR_WHITE : EPD_COLOUR_BLACK;
    }
    int count = __builtin_popcount(inks), bar = x * count / width;
    for (int ink = 0; ink < EPD_COLOUR_INKS; ink++) {
        if ((inks >> ink & 1) && bar-- == 0) {
            return (uint8_t) ink;
        }
    }
    return EPD_COLOUR_WHITE;
}

/* 1 or 2 bits a pixel, a white pixel's low bit set, MSB first; or 4 bpp inks, left pixel high (HW-251). */
static void epd_fill(uint8_t *frame, size_t bytes, const char *pattern, unsigned inks, int bits, int width, int height)
{
    size_t row_bytes = (size_t) width * (size_t) bits / 8;
    memset(frame, 0, bytes);
    for (int y = 0; y < height; y++) {
        for (int x = 0; x < width; x++) {
            if (inks) {
                frame[(size_t) y * row_bytes + (size_t) (x / 2)] |= (uint8_t) (epd_ink(pattern, inks, x, y, width, height) << (x % 2 ? 0 : 4));
            } else {
                int bit = x * bits;
                frame[(size_t) y * row_bytes + (size_t) (bit / 8)] |= (uint8_t) (epd_white(pattern, x, y, width, height) << (7 - bit % 8 - (bits - 1)));
            }
        }
    }
}

static void epd_done(void *context)
{
    (void) context;
    xSemaphoreGive(s_epd_done);
}

/* The panel is up. One frame, one full refresh, BUSY waited out for at most the driver's cap and a margin, then the controller to sleep. */
probe_epd_t probe_epd_draw(const char *pattern)
{
    if (!panel_drawable()) {
        return PROBE_EPD_NONE;
    }
    int width = s_up->width, height = s_up->height;
    unsigned inks = epd_panel_inks(s_panel);
    int bits = inks ? 4 : epd_panel_pixel_bits(s_panel);   /* @req HW-228: 2 on a four-colour JD79676, white 01 and black 00 */
    size_t bytes = (size_t) width * (size_t) bits / 8 * (size_t) height;
    uint8_t *frame = heap_caps_malloc(bytes, MALLOC_CAP_8BIT);
    if (!frame) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"no memory for the %u-byte e-paper frame\",\"largest_free\":%u}", (unsigned) bytes,
                    (unsigned) heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
        return PROBE_EPD_NONE;
    }
    epd_fill(frame, bytes, pattern, inks, bits, width, height);
    s_epd_done = s_epd_done ? s_epd_done : xSemaphoreCreateBinary();
    if (!s_epd_done) {
        free(frame);
        return PROBE_EPD_NONE;
    }
    while (xSemaphoreTake(s_epd_done, 0) == pdTRUE) {}   /* a give left by an earlier refresh that outlived its wait */
    epd_panel_on_done(s_panel, epd_done, NULL);
    s_epd_refreshes++;
    bool settled = esp_lcd_panel_draw_bitmap(s_panel, 0, 0, width, height, frame) == ESP_OK
                   && xSemaphoreTake(s_epd_done, pdMS_TO_TICKS(epd_panel_cap_ms(s_panel) + EPD_WAIT_MARGIN_MS)) == pdTRUE && !epd_panel_busy(s_panel);
    free(frame);
    if (settled) {
        esp_lcd_panel_disp_on_off(s_panel, false);
    }
    return settled ? PROBE_EPD_DRAWN : PROBE_EPD_STUCK;
}
