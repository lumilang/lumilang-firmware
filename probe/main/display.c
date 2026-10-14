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
 * Pins come from the board file via board_profiles.h, never from a guess: a
 * profile with unknown pins is refused rather than driven.
 */
/* @req HW-4 begin */
#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
/* esp_gpio_is_reserved(): no public wrapper exists, and this header is in
 * esp_hw_support's public include directory - see rgb_panel_up(). */
#include "esp_private/esp_gpio_reserve.h"
#include "esp_lcd_panel_io.h"
#include "soc/soc_caps.h"
#if SOC_LCD_RGB_SUPPORTED
#include "esp_heap_caps.h"
#include "esp_lcd_panel_rgb.h"
#endif
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_touch_ft5x06.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "board_profiles.h"
#include "logic.h"
#include "probe.h"
#include "board_io_display.h"
#include "board_io_orient.h"
#include "board_io_st7701.h"
#include "board_io_touch.h"

#define STRIP_ROWS 20

#if SOC_LCD_I80_SUPPORTED
static esp_lcd_i80_bus_handle_t   s_i80;
#endif
static bool                       s_spi_bus_up;
static esp_lcd_panel_io_handle_t  s_io;
static esp_lcd_panel_handle_t     s_panel;
static esp_lcd_touch_handle_t     s_touch;
static const probe_board_t       *s_up;      /* the board currently driven */
static SemaphoreHandle_t          s_flushed; /* one give per finished transfer */
static const probe_board_t       *s_last;    /* survives panel_down, for reapply */

/* Colour faults that can only be fixed by rebuilding the bus or the panel.
 * Invert and gap are runtime ops and are not here. */
static bool s_bgr, s_swap_bytes;

/* Bus timing and shape. Each is a documented cause of "commands land, pixels
 * do not", and each needs the bus rebuilt to change. */
static int  s_pclk_hz = 10 * 1000 * 1000;
static bool s_pclk_neg;
static bool s_dc_data_low;
static int  s_width_override;      /* 0 = use the candidate's own width */
static int  s_driver_override;     /* 0 = the candidate's, 1 = 9341, 2 = 9488 */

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
static bool s_rgb_control_only;

/* @req HW-31. The 3-wire init bus of the candidate being driven, -1 for none. */
static signed char s_init_spi[3] = {-1, -1, -1};

/* The init pins this firmware made outputs, and so reserved: IDF v6.1's
 * gpio_config() reserves every output pin (esp_driver_gpio/src/gpio.c:390,
 * esp_gpio_reserve) and only gpio_reset_pin() revokes (gpio.c:513), so
 * without handing them back the next init of the same map read its own pins
 * as taken and refused. Released whenever the panel comes down. @req HW-31 */
static uint64_t s_init_owned;

static void release_init_pins(void)
{
    for (int p = 0; p < 64; p++) {
        if (s_init_owned >> p & 1ULL) {
            probe_release_one(p);
        }
    }
    s_init_owned = 0;
}

static bool s_init_sent;

bool probe_panel_init_spi(int out[3])
{
    for (int i = 0; i < 3; i++) {
        out[i] = s_init_sent ? s_init_spi[i] : -1;
    }
    return s_init_sent;
}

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

void probe_panel_driver_override(int which)
{
    s_driver_override = which;
}

void probe_panel_bus_opts(int pclk_hz, bool pclk_neg, bool dc_data_low,
                          int width_override)
{
    s_pclk_hz = pclk_hz;
    s_pclk_neg = pclk_neg;
    s_dc_data_low = dc_data_low;
    s_width_override = width_override;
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
    if (s_panel && s_up && s_up->bus != BUS_RGB) {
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

static const probe_board_t *board_by_id(const char *id)
{
    for (size_t i = 0; i < PROBE_BOARD_COUNT; i++) {
        if (strcmp(PROBE_BOARDS[i].id, id) == 0) {
            return &PROBE_BOARDS[i];
        }
    }
    return NULL;
}

/* Is this board file complete enough to drive from, on a bus this build has?
 * Must cover every bus this build can drive (62.5% of the corpus is SPI) -
 * a schematic-verified board file is the best evidence available and must
 * not be treated as less usable than a harvested candidate. PIN_NONE (-2)
 * is a fact - "sourced, not wired" - and passes to esp_lcd as -1. PIN_UNKNOWN
 * (-1) is an absence of evidence and must never be driven, so it is what
 * disqualifies a file here. */
bool probe_pins_known(const probe_board_t *b)
{
    if (!pl_bus_drivable((pl_bus_t) b->bus, probe_chip_kind())) {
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
    int known_pin = -1, known_level = 1;
    if (probe_backlight_verdict(&known_pin, &known_level)) {
        *active = known_level;
        return known_pin;
    }
    *active = b->backlight_active_low ? 0 : 1;
    return lcd_pin(b->sig[probe_backlight_slot(b)]);
}

static void backlight(const probe_board_t *b, bool on)
{
    int active = 1;
    int pin = backlight_pin(b, &active);
    /* A board file's sig[] is transcribed, human-authored data, not data
     * this run's own elimination has vetted - unlike a suggested pin, which
     * never reaches here without already surviving probe_pin_is_dangerous().
     * Refuse rather than drive a claim that turned out to name flash, PSRAM,
     * the console, or native USB. */
    if (pin < 0 || probe_pin_is_dangerous(pin) || probe_pin_never_drive(pin)) {
        return;
    }
    /* Latch the level *before* enabling the driver. Enabling first drives
     * whatever the output register happened to hold - a momentary push-pull
     * of unknown polarity into circuitry we have not identified. M5Unified
     * orders it this way for the same reason and says so in a comment. */
    int level = on ? active : !active;
    gpio_set_level(pin, level);
    gpio_config_t cfg = {
        .pin_bit_mask = 1ULL << pin,
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&cfg);
    gpio_set_level(pin, level);
}

bool probe_panel_is_up(void)
{
    return s_panel != NULL;
}

/*
 * Which init sequence to send.
 *
 * The corpus has 48 distinct controllers. Until now this build could
 * instantiate three drivers - ILI9488, its IPS variant, and ILI9341 - and,
 * short of the one substring test for "9341", it initialised everything as an
 * ILI9488. That is the defect that made a whole class of answer meaningless:
 * on the 7" run, six candidates declaring ST7789, GC9A01 and ILI9341 were all
 * driven with an ILI9488 init table, so "nothing appeared" could equally mean
 * the pin map was wrong or that an ST7789 had been handed the wrong sequence.
 * A test whose negative result has two unrelated causes is not a test.
 *
 * So the candidate's declared controller now chooses the driver. ST7789 first
 * because it is the single largest gap - 58 of 259 boards, and it needs no
 * managed dependency at all, being part of ESP-IDF's own esp_lcd component -
 * then ST7796 (16) and GC9A01 (15).
 *
 * The rescue ladder still tries a *different* controller on purpose, and that
 * stays: a pin map can be right while the corpus is wrong about the part. The
 * change is that trying the wrong one is now a deliberate rescue rather than
 * the only thing the probe knows how to do.
 */
typedef enum {
    DRV_AUTO = 0, DRV_ILI9341, DRV_ILI9488, DRV_ILI9488_IPS,
    DRV_ST7789, DRV_ST7796, DRV_GC9A01,
} drv_t;

static const char *drv_name(drv_t d)
{
    switch (d) {
        case DRV_ILI9341:     return "ili9341";
        case DRV_ILI9488:     return "ili9488";
        case DRV_ILI9488_IPS: return "ili9488_ips";
        case DRV_ST7789:      return "st7789";
        case DRV_ST7796:      return "st7796";
        case DRV_GC9A01:      return "gc9a01";
        default:              return "auto";
    }
}

/* The family board_io_panel_kind() reads off the part number (HW-64), on the
 * drivers the rescue ladder can name. */
static drv_t drv_for_controller(const char *c, probe_bus_t bus)
{
    switch (board_io_panel_kind(c)) {
        case BOARD_IO_PANEL_ST7789:  return DRV_ST7789;
        case BOARD_IO_PANEL_ST7796:  return DRV_ST7796;
        case BOARD_IO_PANEL_GC9A01:  return DRV_GC9A01;
        case BOARD_IO_PANEL_ILI9341: return DRV_ILI9341;
        case BOARD_IO_PANEL_ILI9488: return DRV_ILI9488;
        default:                     break;
    }
    /* Nothing named. The default has to be *some* controller, so pick the one
     * the corpus makes most likely for that bus rather than the one this
     * firmware happened to be written against first: ST7789 leads the SPI
     * boards 58 to 37, and the parallel boards are ILI9488-shaped. It is a
     * guess either way, which is why it is announced as one. */
    return (bus == BUS_SPI) ? DRV_ST7789 : DRV_ILI9488;
}

static esp_err_t new_panel_for(const char *controller, probe_bus_t bus, int reset_gpio,
                               esp_lcd_panel_handle_t *out)
{
    drv_t d = (drv_t) s_driver_override;
    const char *why = "asked for by the rescue ladder";
    if (d == DRV_AUTO) {
        d = drv_for_controller(controller, bus);
        why = (controller && controller[0] && strcmp(controller, "unknown"))
              ? "the controller this map declares"
              : "no controller declared - the commonest one on this bus";
    }
    probe_emitf("{\"t\":\"driver\",\"controller\":\"%s\",\"using\":\"%s\","
                "\"why\":\"%s\"}",
                controller ? controller : "unknown", drv_name(d), why);
    board_io_panel_args_t args = {.io = s_io, .reset_gpio = reset_gpio, .bgr = s_bgr};
    switch (d) {
        case DRV_ILI9341:     return board_io_create_ili9341(&args, out);
        case DRV_ST7789:      return board_io_create_st7789(&args, out);
        case DRV_ST7796:      return board_io_create_st7796(&args, out);
        case DRV_GC9A01:      return board_io_create_gc9a01(&args, out);
        case DRV_ILI9488_IPS: return board_io_create_ili9488_ips(&args, out);
        default:              return board_io_create_ili9488(&args, out);
    }
}

/* @req HW-78. A candidate map's power enable: the bring-up of `s_power_for` drives it, the next teardown lets it go. */
static const probe_board_t *s_power_for;
static int s_power_want[2] = {-1, -1};
static int s_power_driven = -1;

static void power_enable_apply(const probe_board_t *board)
{
    int pin = s_power_want[0], level = s_power_want[1] < 0 ? 1 : s_power_want[1];
    if (board != s_power_for || pin < 0 || probe_pin_never_drive(pin) || !probe_drive_checked(pin, level)) {
        return;
    }
    s_power_driven = pin;
    probe_emitf("{\"t\":\"holding\",\"pins\":[%d],\"level\":%d,\"ma\":5,\"why\":\"power enable\","
                "\"msg\":\"%s names GPIO %d as its panel supply switch, so it is held %s while this map is up\"}",
                pin, level, board->id, pin, level ? "high" : "low");
    vTaskDelay(pdMS_TO_TICKS(50));   /* the switched rail's soft start */
}

int probe_panel_power_driven(int *level)
{
    *level = s_power_want[1] < 0 ? 1 : s_power_want[1];
    return s_power_driven;
}

void probe_panel_down(void)
{
    if (s_power_driven >= 0) {
        probe_release_one(s_power_driven);
        probe_emitf("{\"t\":\"released\",\"what\":\"power enable\",\"pins\":[%d]}", s_power_driven);
        s_power_driven = -1;
    }
    /* Hand the backlight back as an input rather than leaving it driven; a
     * probe that mutates pins has to be able to undo it.
     *
     * Except the one the run has proved. That pin is the session's lamp, and
     * dropping it between trials means every trial after the first starts on
     * a dark screen and the operator is asked what they can see on it. So a
     * verdict pin stays held, and only a map's own guess is handed back. */
    if (s_up) {
        int known_pin = -1;
        bool have = probe_backlight_verdict(&known_pin, NULL);
        int bl = lcd_pin(s_up->sig[probe_backlight_slot(s_up)]);
        if (bl >= 0 && !(have && bl == known_pin)) {
            /* Through probe_release_one(), not a bare input config: the
             * backlight was a GPIO_MODE_OUTPUT a moment ago and that
             * reservation has to be handed back with it. */
            probe_release_one(bl);
        }
    }
    s_sync_draw = false;
    release_init_pins();
    if (s_panel) { esp_lcd_panel_del(s_panel); s_panel = NULL; }
    if (s_io)    { esp_lcd_panel_io_del(s_io);  s_io = NULL; }
#if SOC_LCD_I80_SUPPORTED
    if (s_i80)   { esp_lcd_del_i80_bus(s_i80);  s_i80 = NULL; }
#endif
    if (s_spi_bus_up) { board_io_spi_bus_close(); s_spi_bus_up = false; }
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
/* The three things every bus does once its panel is actually up. */
static void panel_now_up(const probe_board_t *b)
{
    if (b->bus != BUS_RGB && (s_gap_x || s_gap_y)) {
        esp_lcd_panel_set_gap(s_panel, s_gap_x, s_gap_y);
    }
    backlight(b, true);
    s_up = b;
    s_last = b;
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
                s_rgb_control_only ? "rgb-control" : "rgb-16",
                tp->h_res, tp->v_res,
                s_rgb_control_only
                  ? "the four control pins only. Sixteen data_gpio_nums are -1, "
                    "which the rgb driver skips rather than routes, so the "
                    "peripheral clocks and syncs exactly as it would in a full "
                    "trial and no colour line reaches a pad"
                  : s_init_sent
                    ? "the controller's init was sent first, then the timing "
                      "and the pins"
                    : "no init sequence was sent - this is the timing and the "
                      "pins alone, which is the whole test only for a panel "
                      "whose controller needs no init");
}

/* @req HW-31. An ST7701 scans nothing until its init arrives; false (and
 * said) when its init bus cannot be driven. */
static bool rgb_send_init(const probe_board_t *b)
{
    s_init_sent = false;
    if (!pl_panel_init_sendable(b->controller)
        || !pl_panel_init_pins_usable(s_init_spi)) {
        return true;
    }
    int ip[3] = {s_init_spi[0], s_init_spi[1], s_init_spi[2]};
    uint64_t m = (1ULL << ip[0]) | (1ULL << ip[1]) | (1ULL << ip[2]);
    if (esp_gpio_is_reserved(m) || board_io_st7701_init(ip, b->id) != ESP_OK) {
        probe_emitf("{\"t\":\"refused\",\"id\":\"%s\",\"bus\":\"rgb\","
                    "\"msg\":\"the %s init bus (cs %d, sck %d, sda %d) "
                    "could not be driven, so this map is not tried\"}",
                    b->id, b->controller, ip[0], ip[1], ip[2]);
        return false;
    }
    s_init_sent = true;
    s_init_owned |= m;
    int steps = 0;
    board_io_st7701_sequence(b->id, &steps);
    probe_emitf("{\"t\":\"init\",\"id\":\"%s\",\"controller\":\"%s\","
                "\"cs\":%d,\"sck\":%d,\"sda\":%d,\"ops\":%d}",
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
static bool rgb_pins_available(const probe_board_t *b,
                               const esp_lcd_rgb_panel_config_t *cfgp)
{
    /* esp_lcd_new_rgb_panel() returns ESP_OK whether or not it got the pins
     * it asked for - an unavailable pin is an ESP_LOGW and nothing the return
     * value carries (esp_lcd/rgb/esp_lcd_panel_rgb.c, IDF v6.1), which is how
     * a trial with sixteen refused colour lines still reached an operator. So
     * the reservation table is read here instead. esp_gpio_is_reserved() has
     * no public wrapper; its esp_private/ header is in a public include
     * directory, so this needs no build change. @req HW-4 */
    int need[20], n_need = 0;
    need[n_need++] = cfgp->de_gpio_num;
    need[n_need++] = cfgp->vsync_gpio_num;
    need[n_need++] = cfgp->hsync_gpio_num;
    need[n_need++] = cfgp->pclk_gpio_num;
    for (int i = 0; i < 16; i++) {
        need[n_need++] = cfgp->data_gpio_nums[i];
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
                    "map\"}", b->id, list, n_blocked);
        return false;
    }
    return rgb_send_init(b);           /* and the controller's init, if any */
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

    /* The frame buffer, and where it has to live.
     *
     * 800x480 at 16 bpp is 750 kB. There is no version of that in the S3's
     * 512 kB of internal SRAM, so this path exists only where PSRAM does, and
     * checking here rather than reading ESP_ERR_NO_MEM out of the driver is
     * the difference between a sentence and an error code. */
    size_t fb = (size_t) t.h_res * t.v_res * 2;
    size_t psram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    if (psram < fb) {
        probe_emitf("{\"t\":\"refused\",\"id\":\"%s\",\"bus\":\"rgb\","
                    "\"fb_bytes\":%u,\"psram_free\":%u,\"msg\":\"an rgb frame "
                    "buffer is the whole panel at once - %ux%u at 16bpp is %u "
                    "bytes - and this board has %u bytes of usable PSRAM. There "
                    "is nowhere to put it, which is a fact about the board and "
                    "not about the pin map\"}",
                    b->id, (unsigned) fb, (unsigned) psram,
                    (unsigned) t.h_res, (unsigned) t.v_res, (unsigned) fb,
                    (unsigned) psram);
        return false;
    }

    esp_lcd_rgb_panel_config_t cfg = {
        .clk_src = LCD_CLK_SRC_DEFAULT,
        .timings = {
            .pclk_hz = (uint32_t) t.pclk_hz,
            .h_res = (uint32_t) t.h_res,
            .v_res = (uint32_t) t.v_res,
            .hsync_pulse_width = (uint32_t) t.hsync_pulse_width,
            .hsync_back_porch = (uint32_t) t.hsync_back_porch,
            .hsync_front_porch = (uint32_t) t.hsync_front_porch,
            .vsync_pulse_width = (uint32_t) t.vsync_pulse_width,
            .vsync_back_porch = (uint32_t) t.vsync_back_porch,
            .vsync_front_porch = (uint32_t) t.vsync_front_porch,
            .flags = {
                .hsync_idle_low = t.hsync_idle_low,
                .vsync_idle_low = t.vsync_idle_low,
                .de_idle_high = t.de_idle_high,
                .pclk_active_neg = t.pclk_active_neg,
            },
        },
        .data_width = 16,
        /* ESP-IDF 6.0 replaced bits_per_pixel with a color format the
         * driver can also read the byte order from; RGB565 is still what
         * this bus carries and .out_color_format is the frame buffer's
         * own depth, which .in_color_format defaults to when they match. */
        .in_color_format = ESP_COLOR_FOURCC_RGB16,
        .out_color_format = ESP_COLOR_FOURCC_RGB16,
        /* One buffer, not two.
         *
         * Two would be 1.5 MB, which an 8 MB part has - the reason for one is
         * not the memory. The probe draws static test patterns in horizontal
         * strips, and with two buffers each draw_bitmap lands in whichever is
         * the back one and is then swapped in; a pattern written as 24 strips
         * would arrive as 24 half-frames alternating between two buffers, so
         * the operator would be asked to describe a picture that never
         * existed whole. Tearing is what double buffering is for, and nothing
         * here moves. */
        .num_fbs = 1,
        .hsync_gpio_num = lcd_pin(b->sig[2]),
        .vsync_gpio_num = lcd_pin(b->sig[1]),
        .de_gpio_num = lcd_pin(b->sig[0]),
        .pclk_gpio_num = lcd_pin(b->sig[3]),
        .disp_gpio_num = -1,
        .flags = { .fb_in_psram = 1 },
    };
    for (int i = 0; i < 16; i++) {
        cfg.data_gpio_nums[i] = lcd_pin(b->data[i]);
    }

    if (!rgb_pins_available(b, &cfg)) {
        return false;                       /* refused, and said which pins */
    }

    esp_err_t err = esp_lcd_new_rgb_panel(&cfg, &s_panel);
    if (err != ESP_OK) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"the rgb peripheral refused these "
                    "pins or this timing\",\"esp_err\":%d,\"id\":\"%s\"}",
                    (int) err, b->id);
        s_panel = NULL;
        return false;
    }
    /* reset and init on an rgb panel start the refresh; there is no command
     * sequence behind either, so a failure here is the peripheral and not the
     * glass. */
    esp_lcd_panel_reset(s_panel);
    if (esp_lcd_panel_init(s_panel) != ESP_OK) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"the rgb panel would not start "
                    "refreshing\",\"id\":\"%s\"}", b->id);
        probe_panel_down();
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
    panel_now_up(b);

    rgb_report_up(b, &t, fb);
    return true;
}
#else
static bool rgb_panel_up(const probe_board_t *b)
{
    /* Unreachable: pl_bus_drivable already refused, above, with a sentence
     * about this die. Present so the two builds compile the same call. */
    (void) b;
    return false;
}
#endif

/* The first pin this bring-up would give full drive that s_never_drive holds,
 * or -1. Only driven roles count: SPI MISO and an EPD's own BUSY slot are
 * inputs here and are never configured as outputs. */
static int never_driven_hit(const probe_board_t *b)
{
    int p[32], n = 0;
    if (b->bus == BUS_SPI) {
        static const int SPI_OUT[] = {0, 1, 3, 4, 5};   /* sck mosi cs dc rst */
        for (int i = 0; i < 5; i++) {
            p[n++] = b->sig[SPI_OUT[i]];
        }
    } else {
        int ns = (b->bus == BUS_RGB) ? 4 : 5;   /* rgb de..pclk; i80 wr..rst */
        for (int i = 0; i < ns; i++) {
            p[n++] = b->sig[i];
        }
        for (int i = 0; i < 16; i++) {
            p[n++] = b->data[i];
        }
        if (b->bus == BUS_RGB) {
            for (int i = 0; i < 3; i++) {
                p[n++] = s_init_spi[i];
            }
        }
    }
    for (int i = 0; i < n; i++) {
        if (probe_pin_never_drive(p[i])) {
            return p[i];
        }
    }
    return -1;
}

/* The last checks before real pins move, so they live here and not only in
 * the callers. The bus first: without it an RGB map would have its DE driven
 * as an i80 write strobe and VSYNC as a chip select - nothing errors, it is
 * just wrong; a classic ESP32 (no LCD_CAM) still refuses and names why. Then
 * any pin another chip's output holds (HW-8). True having said why. */
static bool bring_up_refused(const probe_board_t *b)
{
    if (!pl_bus_drivable((pl_bus_t) b->bus, probe_chip_kind())) {
        probe_emitf("{\"t\":\"refused\",\"id\":\"%s\",\"bus\":\"%s\","
                    "\"msg\":\"this is a %s panel and %s. Its pins mean "
                    "different things on that bus, so driving them would be a "
                    "guess dressed as a test\"}",
                    b->id, pl_bus_name((pl_bus_t) b->bus),
                    pl_bus_name((pl_bus_t) b->bus),
                    pl_bus_undrivable_why((pl_bus_t) b->bus, probe_chip_kind()));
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

/* The controller's driver on s_io, reset, initialised, oriented and lit. The swap goes in
 * before any pixel: addressing a portrait-native window as landscape puts every column past
 * its end, which looks like a dead data bus and is not one. False, said, with the bus down. */
static bool driver_up(const probe_board_t *b, int reset_gpio)
{
    if (new_panel_for(b->controller, b->bus, reset_gpio, &s_panel) != ESP_OK) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"panel driver init failed\"}");
        probe_panel_down();
        return false;
    }
    esp_lcd_panel_reset(s_panel);
    esp_lcd_panel_init(s_panel);
    esp_lcd_panel_swap_xy(s_panel, b->swap_xy);
    esp_lcd_panel_mirror(s_panel, b->mirror_x, b->mirror_y);
    esp_lcd_panel_disp_on_off(s_panel, true);
    panel_now_up(b);
    return true;
}

#if SOC_LCD_I80_SUPPORTED
static bool i80_panel_up(const probe_board_t *board)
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
        gpio_set_level(rd, 1);
        gpio_config_t rdc = {.pin_bit_mask = 1ULL << rd, .mode = GPIO_MODE_OUTPUT};
        gpio_config(&rdc);
        gpio_set_level(rd, 1);
    }

    int dw = s_width_override ? s_width_override : board->data_width;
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

    board_io_i80_io_t io_cfg = {
        .cs = lcd_pin(board->sig[3]),
        .pclk_hz = s_pclk_hz,
        .queue_depth = 4,
        .dc_data_low = s_dc_data_low,
        .pclk_neg = s_pclk_neg,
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

    if (!driver_up(board, lcd_pin(board->sig[4]))) {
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
static bool i80_panel_up(const probe_board_t *b)
{
    (void) b;
    return false;   /* bring_up_refused already said why: this die has no i80 unit */
}
#endif

bool probe_panel_up(const probe_board_t *b)
{
    probe_panel_down();
#if PROBE_QEMU
    /* QEMU's SPI and LCD_CAM never complete a panel transaction, so a bring-up would stall the console. */
    probe_emitf("{\"t\":\"refused\",\"id\":\"%s\",\"msg\":\"a QEMU image draws on no panel\"}", b->id);
    return false;
#endif
    if (bring_up_refused(b)) {
        return false;
    }
    power_enable_apply(b);

    /* Whatever happens next, these are the pins this run is about to drive -
     * which is the field "the backlight just came on" looks in. Recorded here
     * rather than in the caller because this is where the driving happens, and
     * every path to a lit pin comes through it. */
    probe_backlight_note_driven(b);

    if (b->bus == BUS_RGB) {
        return rgb_panel_up(b);
    }

    if (b->bus == BUS_SPI) {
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
        board_io_spi_io_t io_cfg = {
            .cs = lcd_pin(b->sig[3]),
            .dc = lcd_pin(b->sig[4]),
            .pclk_hz = s_pclk_hz,
            .queue_depth = 4,
            .on_done = on_trans_done,
        };
        if (!s_flushed) {
            s_flushed = xSemaphoreCreateCounting(16, 0);
        }
        if (board_io_spi_io_open(&io_cfg, &s_io) != ESP_OK) {
            probe_emitf("{\"t\":\"err\",\"msg\":\"spi panel io failed\"}");
            probe_panel_down();
            return false;
        }
        if (!driver_up(b, lcd_pin(b->sig[5]))) {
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

    return i80_panel_up(b);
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
    bool rgb = s_up && s_up->bus == BUS_RGB && s_rgb_timing_set;
    probe_ask_settle_after(pl_settle_ms(rgb ? &s_rgb_timing : NULL));
}

/* Clock one prepared strip down the whole panel, then let it go. The strip
 * itself is the only thing the two callers below disagree about, and they had
 * a line-for-line copy of everything after it. `sent` is reported so a refusal
 * can say how far it got. */
static bool draw_strips(uint16_t *buf, int *sent_out)
{
    int sent = 0;
    esp_err_t err = ESP_OK;
    for (int y = 0; y < s_up->height && err == ESP_OK; y += STRIP_ROWS) {
        int h = (y + STRIP_ROWS > s_up->height) ? s_up->height - y : STRIP_ROWS;
        err = esp_lcd_panel_draw_bitmap(s_panel, 0, y, s_up->width, y + h, buf);
        if (err == ESP_OK) {
            sent++;
        }
    }
    /* Wait for every queued transfer before the buffer goes away - unless the
     * draws were synchronous, in which case there is no callback to wait for
     * and this would be `sent` full timeouts of doing nothing. */
    for (int i = 0; !s_sync_draw && i < sent; i++) {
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
    if (draw_strips(buf, &sent)) {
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
    return draw_strips(buf, NULL);
}

/* The one question the hardware cannot answer for itself. Every answer other
 * than "red" is a different, named fault - which is the point of asking. */
/* HW-23: screen CLASS from the transition's BEHAVIOUR, asked before and
 * independent of ask_what_colour()'s result-only diagnosis. LCD: instant,
 * once. EPD: flashes/flickers before settling. No change: a third outcome
 * (dead bus, or a BUSY wait cut short) - never read as either of the other
 * two. Diagnostic, not face-value: a contradiction against the board
 * profile is reported, per HW-5. @req HW-23 */
static int ask_transition_behaviour(const probe_board_t *b)
{
    static const probe_option_t OPTS[] = {
        {"instant", "Changed instantly, once, and stayed that way"},
        {"flash",   "Flashed / flickered a few times before settling"},
        {"none",    "No visible change at all, even after a few seconds"},
    };
    int i = probe_ask("panel.transition",
                      "How did the screen behave just now, during and "
                      "right after the write?",
                      PROBE_UI_BUTTONS, OPTS, 3, 120000);
    bool claims_busy = b && b->sig[7] != PIN_UNKNOWN;
    if (i == 1) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"flash/flicker before "
                    "settling is the EPD full-refresh signature - this "
                    "looks like a write-only, BUSY-gated panel, not a "
                    "continuous-tone LCD\"}");
        if (!claims_busy) {
            probe_emitf("{\"t\":\"note\",\"msg\":\"the board profile "
                        "names no busy pin, so this cannot be corroborated "
                        "against a known one - it stands on the operator's "
                        "observation alone\"}");
        }
    } else if (i == 0 && claims_busy) {
        probe_emitf("{\"t\":\"contradiction\",\"msg\":\"the board "
                    "profile names a busy pin (BUSY-gated EPD), but the "
                    "operator reports an instant, one-time change (LCD "
                    "signature) - reporting the contradiction rather than "
                    "picking a side\",\"id\":\"%s\"}", b->id);
    } else if (i == 2) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"no visible change does "
                    "not by itself mean a dead bus - it is also what a "
                    "BUSY-gated panel looks like if its wait was cut short. "
                    "Re-ask or extend the wait before concluding either "
                    "way\"}");
    }
    return i;
}

/* @req HW-23. Where ask_transition_behaviour()'s "flash" branch hands off -
 * not ask_what_colour()'s vocabulary, built around a continuous RGB565 range
 * (BGR swap, colour bars) this panel class lacks. Waits out the real
 * BUSY-gated refresh rather than assuming instant. Sends a packed 1bpp
 * top/bottom split (not probe_fill()'s RGB565 buffer, which draw_bitmap()
 * here does not interpret as colour) - exact bit polarity is unverified
 * until real hardware confirms it, so the question asks about the split
 * being present and correctly oriented, not which half is which colour. */
static void probe_epd_pattern(const probe_board_t *b)
{
    int w = s_up->width, h = s_up->height;
    size_t stride = ((size_t) w + 7) / 8;
    size_t buf_bytes = stride * (size_t) h;
    uint8_t *buf = heap_caps_malloc(buf_bytes, MALLOC_CAP_8BIT);
    if (!buf) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"no memory for the epaper test "
                    "pattern (%u bytes)\"}", (unsigned) buf_bytes);
        return;
    }
    memset(buf, 0x00, stride * (size_t) (h / 2));
    memset(buf + stride * (size_t) (h / 2), 0xFF,
          buf_bytes - stride * (size_t) (h / 2));
    esp_err_t err = esp_lcd_panel_draw_bitmap(s_panel, 0, 0, w, h, buf);
    free(buf);
    if (err != ESP_OK) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"the panel refused the epaper "
                    "test pattern\",\"esp_err\":%d}", (int) err);
        return;
    }
    int busy_gpio = (b && b->sig[7] != PIN_UNKNOWN) ? b->sig[7] : -1;
    if (busy_gpio >= 0) {
        /* HIGH while a refresh is in progress, per RockBase's own README
         * for the one board this is verified against - requirements/HW-23.md
         * cites the real measured hold time this cap is margined over. */
        probe_wait_busy_deassert(busy_gpio, true);
    } else {
        /* No busy pin known - the profile said "flash/flicker" without one,
         * or this is a fully unknown board. Wait the same real-measured
         * order of magnitude blind rather than ask immediately into a
         * refresh that has not settled. */
        vTaskDelay(pdMS_TO_TICKS(3000));
    }

    static const probe_option_t OPTS[] = {
        {"split",   "Top half one colour, bottom half the other - a clean split"},
        {"inverted","A split, but the halves are swapped top/bottom"},
        {"solid",   "One colour, no visible split"},
        {"garbled", "Noise, partial pattern, or streaking"},
        {"none",    "No visible change at all"},
    };
    int i = probe_ask("panel.epd_pattern",
                      "A test pattern was sent and the panel given time to "
                      "refresh. What does the panel show now?",
                      PROBE_UI_BUTTONS, OPTS, 5, 120000);
    const char *v = (i >= 0 && i < 5) ? OPTS[i].value : "none";
    if (!strcmp(v, "split")) {
        probe_emitf("{\"t\":\"verdict\",\"panel\":\"ok\",\"note\":\"a clean "
                    "top/bottom split - the pin map, bus and BUSY wait are "
                    "all correct for this panel\"}");
    } else if (!strcmp(v, "inverted")) {
        probe_emitf("{\"t\":\"verdict\",\"panel\":\"epd_row_order\",\"note\":"
                    "\"the split is present but the halves are swapped - "
                    "suspect the panel's row-scan direction (mirror_y) "
                    "rather than the pin map, which a swapped colour order "
                    "cannot explain here (there is no colour order)\"}");
    } else if (!strcmp(v, "solid")) {
        probe_emitf("{\"t\":\"verdict\",\"panel\":\"epd_no_pixels\",\"note\":"
                    "\"no split reached the glass - command writes may be "
                    "landing while pixel data is not; suspect the bus width "
                    "or DC timing rather than the pin map\"}");
    } else if (!strcmp(v, "garbled")) {
        probe_emitf("{\"t\":\"verdict\",\"panel\":\"garbled\",\"note\":"
                    "\"pixels are reaching the glass in the wrong places - "
                    "suspect bus width or SPI clock rate\"}");
    } else {
        probe_emitf("{\"t\":\"verdict\",\"panel\":\"epd_no_change\",\"note\":"
                    "\"no visible change after the wait - this is either a "
                    "dead bus or a BUSY wait cut short before the refresh "
                    "settled; re-ask with a longer wait before concluding "
                    "either way, per ask_transition_behaviour's own "
                    "caveat\"}");
    }
}

static void ask_what_colour(void)
{
    static const probe_option_t OPTS[] = {
        {"red",     "Solid red"},
        {"blue",    "Solid blue"},
        {"white",   "Solid white"},
        {"dark",    "Nothing / black"},
        {"garbled", "Noise or stripes"},
        {"other",   "Some other colour"},
        /* Last, and offered only while the lamp is unknown, so every index
         * above it is unchanged. Every other option here describes a colour,
         * and a dark panel has none - so without this the honest answer is not
         * on offer and gets folded into "Nothing / black", which reads as a
         * fact about the bus. */
        {"backlight", "The BACKLIGHT just came on - the screen lit up"},
    };
    int i = -1;
    /* Twice at most. The standing backlight option is the only answer that
     * comes back here, and the retry is bounded to once a run, so this cannot
     * spin - but a second pass is the whole point: the first answer was about
     * a panel with nothing lighting it. */
    for (int round = 0; round < 2; round++) {
        i = probe_ask("panel.colour",
                      round ? "The backlight has been found and the panel "
                              "filled with RED again. What is on it now?"
                            : "The panel was filled with RED. What is on it?",
                      PROBE_UI_BUTTONS, OPTS, probe_backlight_settled() ? 6 : 7,
                      120000);
        if (i != 6) {
            break;
        }
        /* The retry puts the panel back up before it returns, so all this
         * needs is the fill and the question again. */
        if (!probe_backlight_retry("the operator reported the backlight coming "
                                   "on during the colour test", -1)
            || !probe_fill(0xF800)) {
            return;
        }
    }
    if (i < 0 || i == 6) {
        return;
    }
    const char *v = OPTS[i].value;
    if (!strcmp(v, "red")) {
        probe_emitf("{\"t\":\"verdict\",\"panel\":\"ok\",\"note\":\"pin map, bus "
                    "width and colour order are all correct\"}");
    } else if (!strcmp(v, "blue")) {
        probe_emitf("{\"t\":\"verdict\",\"panel\":\"bgr\",\"note\":\"red and blue "
                    "are swapped - the panel is BGR; set rgb_ele_order to BGR in "
                    "the board file rather than changing the pin map\"}");
    } else if (!strcmp(v, "white")) {
        /* White is the ambiguous answer: it is both "every data line high" and
         * "nothing reached GRAM at all", and a solid fill cannot separate them.
         * Bars can, so draw them and ask again rather than guessing. */
        probe_emitf("{\"t\":\"note\",\"msg\":\"white is ambiguous - it means "
                    "either every data line is high or no pixel data reached the "
                    "panel. Drawing four vertical bars, which only appear if "
                    "pixels are landing where they were addressed.\"}");
        if (!probe_bars()) {
            return;
        }
        static const probe_option_t BARS[] = {
            {"rgbw",  "Four bars: red green blue white"},
            {"bars",  "Four bars, but not those colours"},
            {"white", "Still solid white"},
            {"other", "Something else"},
        };
        int j = probe_ask("panel.bars", "Left to right, what is on the panel now?",
                          PROBE_UI_BUTTONS, BARS, 4, 120000);
        if (j == 0) {
            probe_emitf("{\"t\":\"verdict\",\"panel\":\"ok\",\"note\":\"bars in the "
                        "right order - the bus and the data line order are both "
                        "correct, and the earlier white was the fill, not the "
                        "wiring\"}");
        } else if (j == 1) {
            probe_emitf("{\"t\":\"verdict\",\"panel\":\"data_order\",\"note\":\"bars "
                        "appear, so addressing works and pixels land - the data "
                        "lines are mis-ordered rather than stuck\"}");
        } else if (j == 2) {
            probe_emitf("{\"t\":\"verdict\",\"panel\":\"no_pixels\",\"note\":\"nothing "
                        "reaches GRAM. The panel initialised, so command writes "
                        "are landing and pixel writes are not - suspect the bus "
                        "width or WR timing rather than the pin map\"}");
        } else {
            probe_emitf("{\"t\":\"verdict\",\"panel\":\"unexpected\"}");
        }
    } else if (!strcmp(v, "dark")) {
        /* Inferred rather than volunteered. A dark panel with no backlight
         * verdict is not a statement about the bus - the bus reported no
         * errors - so go back to the lamp with the pins this map named, which
         * is the same mechanism the volunteered answer above uses. */
        if (!probe_backlight_known()
            && probe_backlight_retry("the colour test reports a dark screen "
                                     "and no backlight was ever found, so that "
                                     "answer is about the lamp rather than the "
                                     "pin map", -1)) {
            return;
        }
        /* Name the pin that is actually being held, which is the run's own
         * verdict where there is one and the map's declaration only where
         * there is not - the same rule the driving follows. Pointing at a
         * map's declared pin while a different one is holding the lamp sends
         * the operator to measure the wrong thing. */
        int lit = 1;
        int pin = backlight_pin(s_up, &lit);
        probe_emitf("{\"t\":\"verdict\",\"panel\":\"dark\",\"note\":\"the bus was "
                    "driven without error, so suspect the backlight pin (%d, "
                    "active %s) or the init sequence - not the data pins\"}",
                    pin, lit ? "high" : "low");
    } else if (!strcmp(v, "garbled")) {
        probe_emitf("{\"t\":\"verdict\",\"panel\":\"garbled\",\"note\":\"pixels are "
                    "reaching the glass, so the pin map is close - suspect bus "
                    "width, pclk or the WR polarity\"}");
    } else {
        probe_emitf("{\"t\":\"verdict\",\"panel\":\"unexpected\",\"note\":\"a solid "
                    "wrong colour suggests the data lines are mis-ordered rather "
                    "than absent\"}");
    }
}

/* @req HW-23. Both bring-up call sites route through here so the
 * transition-behaviour question and its two result diagnostics stay one
 * decision, not a second paste. */
static void probe_screen_diagnostic(const probe_board_t *b)
{
    int transition = ask_transition_behaviour(b);
    if (transition == 1) {
        probe_epd_pattern(b);
    } else {
        ask_what_colour();
    }
}

void probe_panel_test(const char *board_id)
{
    const probe_board_t *b = NULL;

    if (board_id && board_id[0]) {
        b = board_by_id(board_id);
        if (!b) {
            probe_emitf("{\"t\":\"err\",\"msg\":\"no such board\",\"id\":\"%s\"}", board_id);
            return;
        }
    } else {
        /* A real fork: several boards could be the one on the desk, and only a
         * person knows which. One candidate is not a question. */
        probe_option_t opts[PROBE_BOARD_COUNT];
        const probe_board_t *cand[PROBE_BOARD_COUNT];
        size_t n = 0;
        for (size_t i = 0; i < PROBE_BOARD_COUNT; i++) {
            if (probe_pins_known(&PROBE_BOARDS[i])) {
                cand[n] = &PROBE_BOARDS[i];
                opts[n].value = PROBE_BOARDS[i].id;
                opts[n].label = PROBE_BOARDS[i].name;
                n++;
            }
        }
        if (n == 0) {
            probe_emitf("{\"t\":\"err\",\"msg\":\"no board file has a complete i80 "
                        "pin map - refusing to drive pins on a guess\"}");
            return;
        }
        if (n == 1) {
            b = cand[0];
        } else {
            int i = probe_ask("panel.board", "Which board is this?",
                              PROBE_UI_SELECT, opts, n, 120000);
            if (i < 0) {
                return;
            }
            b = cand[i];
        }
    }

    if (!probe_pins_known(b)) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"this board file has no complete i80 "
                    "pin map (or is not an i80 panel) - refusing to guess\","
                    "\"id\":\"%s\"}", b->id);
        return;
    }
    if (!probe_panel_up(b) || !probe_fill(0xF800 /* red, RGB565 */)) {
        return;
    }
    probe_screen_diagnostic(b);
}

void probe_touch_test(int seconds)
{
    if (!s_up) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"bring a panel up first: panel\"}");
        return;
    }
    if (s_up->touch[0] == PIN_UNKNOWN || s_up->touch[1] == PIN_UNKNOWN) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"no touch pins in this board file\"}");
        return;
    }

    if (!probe_touch_open(s_up->touch[0], s_up->touch[1], s_up->swap_xy, s_up->mirror_x, s_up->mirror_y)) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"the touch controller did not open on these pins\"}");
        return;
    }

    /* Draw a target in a corner we know, so the reported coordinates can be
     * checked against where it was actually drawn rather than described. */
    uint16_t *sq = heap_caps_malloc(40 * 40 * sizeof(uint16_t), MALLOC_CAP_DMA);
    if (sq) {
        for (int i = 0; i < 40 * 40; i++) {
            sq[i] = 0xFFFF;
        }
        esp_lcd_panel_draw_bitmap(s_panel, 0, 0, 40, 40, sq);
        free(sq);
    }
    probe_emitf("{\"t\":\"touch\",\"note\":\"a white square is at the panel's own "
                "(0,0)-(40,40), top-left unless the board is mounted turned. Tap it. Coordinates "
                "near 0,0 mean the axes are right; anything else names the swap or mirror.\","
                "\"mounted\":%d,\"listening_s\":%d}", s_up->rotation, seconds);

    TickType_t end = xTaskGetTickCount() + pdMS_TO_TICKS(seconds * 1000);
    int reported = 0;
    while (xTaskGetTickCount() < end) {
        esp_lcd_touch_point_data_t pt[1];
        uint8_t cnt = 0;
        esp_lcd_touch_read_data(s_touch);
        if (esp_lcd_touch_get_data(s_touch, pt, &cnt, 1) == ESP_OK && cnt) {
            uint16_t tx = pt[0].x, ty = pt[0].y;
            const char *verdict =
                  (tx < 60 && ty < 60)                        ? "matches the target"
                : (tx > s_up->width - 60 && ty < 60)          ? "mirrored in X"
                : (tx < 60 && ty > s_up->height - 60)         ? "mirrored in Y"
                : (tx > s_up->width - 60 && ty > s_up->height - 60) ? "mirrored in both"
                                                              : "far from the target - suspect an axis swap";
            probe_emitf("{\"t\":\"tap\",\"x\":%u,\"y\":%u,\"verdict\":\"%s\"}",
                        tx, ty, verdict);
            reported++;
            vTaskDelay(pdMS_TO_TICKS(250));
        } else {
            vTaskDelay(pdMS_TO_TICKS(30));
        }
    }
    if (!reported) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"no taps seen - the controller "
                    "answered on I2C but reported no touches\"}");
    }
    probe_touch_close();
}
/* @req end */

/*
 * The whole point of the probe is to get a panel lit, so it goes there by
 * itself rather than waiting to be asked. Which board is on the desk is the
 * one thing it cannot work out - driving a guessed pin map is the one action
 * with a real cost - so that is the question, and it is the first one asked.
 */
void probe_panel_offer(void)
{
    probe_option_t opts[PROBE_BOARD_COUNT + 1];
    const probe_board_t *cand[PROBE_BOARD_COUNT];
    size_t n = 0;

    for (size_t i = 0; i < PROBE_BOARD_COUNT; i++) {
        if (probe_pins_known(&PROBE_BOARDS[i])) {
            cand[n] = &PROBE_BOARDS[i];
            opts[n].value = PROBE_BOARDS[i].id;
            opts[n].label = PROBE_BOARDS[i].name;
            n++;
        }
    }
    if (n == 0) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"no board file has a complete pin map "
                    "for a bus this build can drive, so there is no panel to "
                    "offer. Use: pins <role> to work one out.\"}");
        return;
    }
    opts[n].value = "skip";
    opts[n].label = "Not now";

    int i = probe_ask("panel.board",
                      "Ready to light the panel. Which board is this? "
                      "(its pins will be driven)",
                      n + 1 > 4 ? PROBE_UI_SELECT : PROBE_UI_BUTTONS,
                      opts, n + 1, 180000);
    if (i < 0 || (size_t) i == n) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"no panel driven. Type panel to come "
                    "back to this, or help for everything else.\"}");
        return;
    }

    const probe_board_t *b = cand[i];
    probe_emitf("{\"t\":\"note\",\"msg\":\"driving %s on %s\",\"controller\":\"%s\"}",
                b->controller, b->id, b->controller);
    if (!probe_panel_up(b) || !probe_fill(0xF800 /* red, RGB565 */)) {
        return;
    }
    probe_screen_diagnostic(b);

    static const probe_option_t YN[] = {
        {"yes", "Yes, test touch"},
        {"no",  "No, stop here"},
    };
    if (probe_ask("touch.go", "Check the touch panel too?",
                  PROBE_UI_BUTTONS, YN, 2, 120000) == 0) {
        probe_touch_test(20);
    }
}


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
bool probe_mark_corner(int corner, uint16_t colour)
{
    if (!panel_drawable()) {
        return false;
    }
    const int S = 48;
    uint16_t *sq = heap_caps_malloc(S * S * sizeof(uint16_t), MALLOC_CAP_DMA);
    if (!sq) {
        return false;
    }
    for (int i = 0; i < S * S; i++) {
        sq[i] = colour;
    }
    int x = (corner == 1 || corner == 3) ? s_up->width - S : 0;
    int y = (corner >= 2) ? s_up->height - S : 0;
    esp_err_t err = esp_lcd_panel_draw_bitmap(s_panel, x, y, x + S, y + S, sq);
    if (err == ESP_OK && !s_sync_draw) {
        xSemaphoreTake(s_flushed, pdMS_TO_TICKS(1000));
    }
    free(sq);
    return err == ESP_OK;
}

int probe_panel_width(void)  { return s_up ? s_up->width  : 0; }
int probe_panel_height(void) { return s_up ? s_up->height : 0; }
const probe_board_t *probe_panel_board(void) { return s_up; }

/* ---- touch, opened with an explicit transform -------------------------- */

static i2c_master_bus_handle_t s_tbus;
static esp_lcd_panel_io_handle_t s_tio;

void probe_touch_close(void)
{
    if (s_touch) { esp_lcd_touch_del(s_touch); s_touch = NULL; }
    if (s_tio)   { esp_lcd_panel_io_del(s_tio); s_tio = NULL; }
    if (s_tbus)  { i2c_del_master_bus(s_tbus);  s_tbus = NULL; }
}

bool probe_touch_open(int sda, int scl, bool swap_xy, bool mirror_x, bool mirror_y)
{
    probe_touch_close();
    if (!s_up || sda < 0 || scl < 0) {
        return false;
    }
    i2c_master_bus_config_t bcfg = {
        .i2c_port = -1,
        .sda_io_num = sda,
        .scl_io_num = scl,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    if (i2c_new_master_bus(&bcfg, &s_tbus) != ESP_OK) {
        return false;
    }
    /* @req HW-70. Taps in the frame the probe draws in: touch reads upright at the mounting rotation, so it
     * turns by that, against maxima of its own upright frame. */
    board_io_flip_t flip = board_io_flip_turned((board_io_flip_t) {swap_xy, mirror_x, mirror_y}, s_up->rotation);
    bool across = swap_xy != (s_up->rotation % 180 != 0);
    board_io_touch_t touch = {
        .x_max = across ? s_up->height : s_up->width,
        .y_max = across ? s_up->width  : s_up->height,
        .swap_xy = flip.swap_xy, .mirror_x = flip.mirror_x, .mirror_y = flip.mirror_y,
        .reset_gpio = lcd_pin(s_up->touch[3]),
        .interrupt_gpio = lcd_pin(s_up->touch[2]),
    };
    if (board_io_touch_attach(s_tbus, (esp_lcd_panel_io_i2c_config_t) ESP_LCD_TOUCH_IO_I2C_FT5x06_CONFIG(),
                              esp_lcd_touch_new_i2c_ft5x06, &touch, &s_touch, &s_tio) != ESP_OK) {
        probe_touch_close();
        return false;
    }
    return true;
}

/* One touch, debounced by waiting for release. Returns false on timeout. */
bool probe_touch_wait(int *out_x, int *out_y, int timeout_ms)
{
    TickType_t end = xTaskGetTickCount() + pdMS_TO_TICKS(timeout_ms);
    while (xTaskGetTickCount() < end) {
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

/* The discovery paths drive an rgb map only on a yes to rgb.go. Checked here,
 * where the pins move, because a path that forgot to ask - the end-of-list
 * rescue did - must not be able to drive twenty pins on a timeout. */
static bool rgb_consent_given(const char *id)
{
    if (probe_rgb_consented()) {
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

/* Four pins, and nothing else.
 *
 * `sig` is the candidate layout - de, vsync, hsync, pclk - and the run's proved
 * backlight comes from backlight_pin() like every other bring-up, so this
 * inherits the lamp rather than restating it. The sixteen data entries are
 * PIN_UNKNOWN, which lcd_pin turns into the -1 the driver skips.
 *
 * Everything else about the panel is the same object a full trial builds: the
 * caller has already set the timing with probe_panel_rgb_timing(), the frame
 * buffer is the same size in the same PSRAM and the DMA reads it the same way.
 * That is deliberate. A cheaper bring-up - no frame buffer, a bounce buffer in
 * internal RAM - would put different pressure on the memory the pixel clock is
 * bounded by, and then "it scanned during the four-pin test" would not carry
 * over to the trial that follows it. */
/* The controller and init bus of the candidate whose tuple the four-pin
 * scan is testing, or none for a bare corpus tuple. An ST7701 scans nothing
 * until its init arrives, so a scan without it answered "nothing" for every
 * clock and dropped the right map before the full trial. @req HW-31 */
static const char *s_ctl_controller;
static signed char s_ctl_init[3] = {-1, -1, -1};

void probe_panel_rgb_control_init(const char *controller,
                                  const signed char *init_spi)
{
    s_ctl_controller = controller;
    for (int i = 0; i < 3; i++) {
        s_ctl_init[i] = init_spi ? init_spi[i] : -1;
    }
}

bool probe_panel_rgb_control(const char *id, const signed char *sig,
                             int width, int height)
{
    if (!rgb_consent_given(id)) {
        return false;
    }
    memset(&s_scratch, 0, sizeof(s_scratch));
    s_scratch.id = id;
    s_scratch.name = "control pins only";
    s_scratch.controller = s_ctl_controller ? s_ctl_controller
                                            : "unknown - a four-pin test names no panel";
    s_scratch.bus = BUS_RGB;
    s_scratch.width = (int16_t) width;
    s_scratch.height = (int16_t) height;
    for (int i = 0; i < 8; i++)  { s_scratch.sig[i] = PIN_UNKNOWN; }
    for (int i = 0; i < 4; i++)  { s_scratch.sig[i] = sig[i]; }
    for (int i = 0; i < 16; i++) { s_scratch.data[i] = PIN_UNKNOWN; }
    s_scratch.data_width = 0;
    for (int i = 0; i < 4; i++)  { s_scratch.touch[i] = PIN_UNKNOWN; }
    s_scratch.touch_controller = "unknown";
    s_scratch.touch_addr = "0x00";
    for (int i = 0; i < 3; i++) {
        s_init_spi[i] = s_ctl_init[i];
    }
    s_rgb_control_only = true;
    bool ok = probe_panel_up(&s_scratch);
    s_rgb_control_only = false;
    return ok;
}

bool probe_panel_up_candidate(const probe_candidate_t *c)
{
    if (c->bus == BUS_RGB && !rgb_consent_given(c->id)) {
        return false;
    }
    memset(&s_scratch, 0, sizeof(s_scratch));
    s_power_for = &s_scratch;
    s_power_want[0] = c->power_enable[0];
    s_power_want[1] = c->power_enable[1];
    s_scratch.id = c->id;
    s_scratch.name = c->aliases;
    s_scratch.controller = c->controller;
    s_scratch.bus = (probe_bus_t) c->bus;
    /* Many corpus entries never state a resolution. Drawing a small block is
     * correct on every panel at least that big, so an unknown size costs a
     * smaller test pattern rather than a failed test. */
    s_scratch.width  = c->width  ? c->width  : 240;
    s_scratch.height = c->height ? c->height : 240;
    for (int i = 0; i < 8; i++)  { s_scratch.sig[i] = c->sig[i]; }
    for (int i = 0; i < 16; i++) { s_scratch.data[i] = c->data[i]; }
    s_scratch.data_width = c->data_width;
    /* The rotation a board file states is part of its pin map, not a
     * decoration on top of it. Losing it here brought the panel up unrotated,
     * which made the corner corrections chase an axis that was not the one
     * being mirrored, and made the touch maxima wrong enough to underflow. */
    s_scratch.swap_xy = c->swap_xy;
    s_scratch.mirror_x = c->mirror_x;
    s_scratch.mirror_y = c->mirror_y;
    for (int i = 0; i < 3; i++)  { s_init_spi[i] = c->init_spi[i]; }
    for (int i = 0; i < 4; i++)  { s_scratch.touch[i] = PIN_UNKNOWN; }
    s_scratch.touch_controller = "unknown";
    s_scratch.touch_addr = "0x00";
    return probe_panel_up(&s_scratch);
}

/* @req HW-86. A map the server sent; its power enables are the caller's (lamp.c), so none is held here. */
bool probe_panel_up_map(const lamp_map_t *map)
{
    if (map->bus == PL_BUS_RGB && !rgb_consent_given(map->id)) {
        return false;
    }
    memset(&s_scratch, 0, sizeof(s_scratch));
    s_power_for = NULL;
    s_scratch.id = map->id[0] ? map->id : "sent";
    s_scratch.name = "a map the server sent";
    s_scratch.controller = map->controller;
    s_scratch.bus = (probe_bus_t) map->bus;
    s_scratch.width = map->width ? map->width : 240;
    s_scratch.height = map->height ? map->height : 240;
    for (int index = 0; index < 8; index++) { s_scratch.sig[index] = map->signals[index]; }
    for (int index = 0; index < 16; index++) { s_scratch.data[index] = map->data[index]; }
    s_scratch.data_width = map->data_width;
    s_scratch.backlight_active_low = map->backlight_active_low;
    s_scratch.swap_xy = map->swap_xy;
    s_scratch.mirror_x = map->mirror_x;
    s_scratch.mirror_y = map->mirror_y;
    for (int index = 0; index < 3; index++) { s_init_spi[index] = (signed char) map->init_spi[index]; }
    for (int index = 0; index < 4; index++) { s_scratch.touch[index] = PIN_UNKNOWN; }
    s_scratch.touch_controller = "unknown";
    s_scratch.touch_addr = "0x00";
    pl_rgb_timing_t timing = map->rgb;
    timing.h_res = s_scratch.width;
    timing.v_res = s_scratch.height;
    probe_panel_rgb_timing(map->rgb_set ? &timing : NULL);
    probe_panel_colour_opts(map->bgr, map->swap_bytes);
    probe_panel_gap(map->gap[0], map->gap[1]);
    if (!probe_panel_up(&s_scratch)) {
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


/*
 * Sixteen vertical stripes, stripe N lit only by data bit N.
 *
 * This is the one pattern that turns "the colours look wrong" into "wire
 * number nine". In RGB565 the bits are five blue, six green, five red, so a
 * working bus draws five blue stripes darkest-to-brightest, then six green,
 * then five red - a shape a person can describe without knowing anything
 * about pixel formats.
 *
 * Every data-bus fault has a distinct signature in it:
 *   a stuck-low line   one black stripe, and its position is the bit number
 *   a stuck-high line  every stripe tinted with that bit's colour
 *   two lines swapped  the brightness order breaks - a bright stripe sits
 *                      among dim ones
 *   halves swapped     the colour groups arrive in the wrong order
 *
 * A solid fill can show none of these: it is one colour, and one colour
 * cannot say which of sixteen wires is wrong.
 */
bool probe_bit_stripes(void)
{
    if (!panel_drawable()) {
        return false;
    }
    int w = s_up->width;
    size_t px = (size_t) w * STRIP_ROWS;
    uint16_t *buf = heap_caps_malloc(px * sizeof(uint16_t), MALLOC_CAP_DMA);
    if (!buf) {
        return false;
    }
    for (int row = 0; row < STRIP_ROWS; row++) {
        for (int x = 0; x < w; x++) {
            int bit = (x * 16) / w;               /* 0..15 left to right */
            buf[row * w + x] = (uint16_t) (1u << bit);
        }
    }
    /* The third copy of the strip loop until @req HW-26 gave them all a
     * reason to agree: this one draws and is then asked about, so it has to
     * arm the settle gate exactly as the other two do. */
    return draw_strips(buf, NULL);
}
