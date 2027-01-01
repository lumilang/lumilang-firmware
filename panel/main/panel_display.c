/* @req HW-1
 * @req HW-10
 *
 * Bringing up one known panel, and handing it to LVGL.
 *
 * The probe has a thousand lines for this because it does not know what it is
 * driving. Here the answer is already in hand, so this is short on purpose:
 * open the bus the config names, apply the settings the probe measured, and
 * get out of LVGL's way.
 */
#include <string.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "epd_panel.h"
#include "power_sleep.h"
#include "board_hold.h"
#include "panel_charge.h"
#include "board_io_power.h"
#include "board_io_backlight.h"
#include "board_io_display.h"
#include "board_io_expander_lines.h"
#include "board_io_pmic.h"
#include "board_io_flush_cost.h"
#include "board_io_touch_spi.h"
#include "board_io_i2c.h"
#include "board_io_st7701.h"
#include "board_io_touch.h"
#include "i2c_part.h"
#include "sensor_attach.h"
#include "clock_chip.h"
#include "adc_light.h"
#include "coprocessor_readings.h"
#include "panel_ports.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "soc/soc_caps.h"
#if CONFIG_SPIRAM
#include "esp_psram.h"
#endif
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"

#include "dma_chunk.h"
#include "epd_frame.h"
#include "esp_err.h"
#include "lumilang.h"
#include "panel_input.h"
#include "panel_xpt2046.h"
#include "panel.h"
#include "panel_rotation.h"
#include "pixel_fix.h"
#if SOC_MIPI_DSI_SUPPORTED
#include "pixel_strips.h"
#endif

static const char *TAG = "disp";

static esp_lcd_panel_handle_t s_panel;
static esp_lcd_touch_handle_t s_touch;
static i2c_master_bus_handle_t s_touch_bus;
static bool s_touch_resistive;   /* @req HW-40: an XPT2046, whose own point is its ADC counts */
static lv_display_t          *s_lv_disp;
static panel_config_t         s_cfg;
/* Kept because the transfer-done callback is registered on it, and because
 * whether there is one at all is what tells a queued bus apart from a
 * framebuffer. NULL on an rgb bus, which has no panel io. */
static esp_lcd_panel_io_handle_t s_io;
/* @req HW-70. Where a raw MADCTL goes: s_io on spi/i80/qspi, the DBI channel on dsi; none on e-paper or rgb (st7701_bus()). */
static esp_lcd_panel_io_handle_t s_command_io;
/* The family board_io_screen_open() constructs (HW-65), chosen before the bus is opened. */
static board_io_panel_kind_t s_kind;

/* @req HW-180 @req HW-198. Whether the light dims (LEDC on the pin, or an emissive controller's brightness command), the level shown while on (1-100) and whether the light is on. */
static bool s_backlight_dims;
static bool s_backlight_command;
static int  s_backlight_level = BOARD_IO_BACKLIGHT_LEVEL_MAX;
static bool s_backlight_on;

static void backlight_drive(void)
{
#if CONFIG_BOARD_IO_PMIC_PANEL
    if (board_io_pmic_show(s_backlight_on)) {   /* @req HW-285 */
        return;
    }
#endif
    if (s_backlight_command) {
        if (s_io) {   /* the command goes out once the bus is open; the first present sends the level then */
            board_io_backlight_command_send(s_io, s_backlight_on ? s_backlight_level : 0);
        }
        return;
    }
#if BOARD_IO_EXPANDER_HELPER
    if (board_io_expander_lines_dim(s_backlight_on ? s_backlight_level : 0)) {   /* @req HW-161 */
        return;
    }
#endif
    if (board_io_expander_lines_role(BOARD_IO_EXPANDER_BACKLIGHT, s_backlight_on)) {
        return;
    }
    int pin = s_cfg.sig[panel_backlight_slot(s_cfg.bus)];
    if (pin < 0) {
        return;
    }
    if (s_backlight_dims) {
        board_io_backlight_show(s_backlight_on ? s_backlight_level : 0);
        return;
    }
    gpio_set_level(pin, s_cfg.backlight_active_low ? !s_backlight_on : s_backlight_on);
}

void panel_display_backlight(bool on)
{
    s_backlight_on = on;
    backlight_drive();
}

void panel_display_backlight_level(int level)
{
    s_backlight_level = level;
    backlight_drive();
}

bool panel_display_dims(void)
{
    return s_backlight_dims;
}

/* @req HW-176. The black frame is rows of zero RGB565 pixels written through the bus; the first frame is a synchronous render. */
static void dark_draw(void *context, bool black)
{
    (void) context;
    if (!s_lv_disp || !s_panel) {
        return;
    }
    if (!black) {
        lumilang_refresh_now();
        return;
    }
    int width = lv_display_get_horizontal_resolution(s_lv_disp), height = lv_display_get_vertical_resolution(s_lv_disp);
    void *row = calloc(width, sizeof(uint16_t));
    for (int y = 0; row && y < height; y++) {
        esp_lcd_panel_draw_bitmap(s_panel, 0, y, width, y + 1, row);
    }
    free(row);
}

/* One 60 Hz frame is 16.7 ms; the next rounds up to whole ticks. */
static void dark_frame_wait(void *context)
{
    (void) context;
    vTaskDelay(pdMS_TO_TICKS(20));
}

static void dark_backlight(void *context, bool lit)
{
    (void) context;
    panel_display_backlight(lit);
}

/* @req HW-70 @req HW-176. An ST7701 rgb panel's init bus, kept after boot: the IO expander's lines, else its GPIOs; NULL elsewhere. */
static const st7701_port_t *st7701_bus(void)
{
    if (s_cfg.bus != PANEL_BUS_RGB || !board_io_st7701_wants(s_cfg.controller)) {
        return NULL;
    }
    const st7701_port_t *expander = board_io_expander_lines_init_port();
    return expander ? expander : board_io_st7701_gpio_port();
}

/* @req HW-176. The light for presence on or off: on a board whose backlight does not cut to true off the controller is blanked too. */
void panel_display_light(bool lit)
{
    static const st7701_dark_t HOOKS = {.draw = dark_draw, .frame_wait = dark_frame_wait, .backlight = dark_backlight};
    if (!board_io_st7701_dark(s_cfg.id, st7701_bus(), &HOOKS, !lit)) {
        panel_display_backlight(lit);
    }
}

/* @req HW-67. The board's expander, its panel powered and reset, through the sequence the probe runs too (HW-152). */
static esp_err_t expander_start(const panel_config_t *c)
{
    board_io_expander_wiring_t wiring = {.address = c->expander_address, .bus = {c->expander_bus[0], c->expander_bus[1]},
                                         .low = c->expander_low, .pull_up = c->expander_pull_up,
                                         .touch_interrupt = c->touch_int, .touch_address = c->touch_addr};
#if BOARD_IO_ST7701_MIXED_BUS
    memcpy(wiring.init_gpio, c->init_spi, sizeof wiring.init_gpio);   /* @req HW-201 */
#endif
    strlcpy(wiring.chip, c->expander, sizeof wiring.chip);
    memcpy(wiring.pins, c->expander_pins, sizeof wiring.pins);
    strlcpy(wiring.holds, c->expander_holds, sizeof wiring.holds);
    wiring.charge_count = panel_config_charge_holds(c, wiring.charge);   /* @req HW-186 */
    wiring.charge_count = wiring.charge_count > 0 ? wiring.charge_count : 0;
    return board_io_expander_lines_start(&wiring);
}

/* @req HW-15
 *
 * What one pixel costs in the draw buffer: LVGL renders RGB565 here. Every
 * offset into a draw buffer is a multiple of this, so it is what the chunk
 * arithmetic below reasons in. */
#define DRAW_BYTES_PER_PIXEL 2

/* The alignment a DMA transfer out of PSRAM has to keep, at both ends. On the
 * ESP32-S3 the GDMA reaches PSRAM through the data cache, and the bus derives
 * its requirement from the cache line: 32 or 64 bytes depending on
 * configuration, and never more. 64 satisfies either, which is why HW-14
 * allocates the buffers to it and why every transfer is cut to it here. */
#define PSRAM_DMA_ALIGN 64

/* Non-zero once the draw buffers are known to live in PSRAM behind an i80
 * bus - the one combination this IDF cannot be trusted to cut a transfer for
 * (see dma_chunk.h). Zero leaves a flush as it always was: one transfer. */
static int s_chunk_align;
/* Transfers of the flush in progress that the bus has yet to report done.
 * Written by flush() before the first is queued, counted down in the ISR. */
static volatile int s_chunks_left;
static bool s_chunk_warned;

/* @req HW-15
 *
 * Two internal-RAM buffers a chunk is copied through on its way to the bus,
 * used alternately. Observed on the board, 2026-09-03, image 0.1.1+7c0eacd6:
 * a transfer whose source is PSRAM does not hand its descriptor back even
 * when it is one aligned descriptor long (`lli full ... need=1 avail=0`,
 * once per chunk, one chunk in ten lost), and a transfer whose source is
 * internal RAM always does - every command the driver sends, and the draw
 * buffers this board was brought up with. So the source is internal RAM
 * again, four lines at a time, and LVGL keeps rendering into PSRAM. Why the
 * PSRAM path behaves so is a hypothesis in the register, not a fact here.
 *
 * Two, not one: chunk k+1 is copied while chunk k's DMA is still reading,
 * and the driver's CASET for k+1 waits for k to finish before k+2 reuses
 * k's buffer. */
/* @glass-hazard HW-15 prior:#97,#99,#102: this bounce pair is #106, sending each chunk from internal RAM because dma_chunk.c's own cut (#102, after #97 and #99) still lost one chunk in ten straight out of PSRAM; #106's PR title claims "seen on glass" but requirements/HW-15.md is explicit that the bounce itself has not been, and the register still carries HW-15 as next. See REG-6; retag or remove once glass-confirmed. */
#define BOUNCE_BYTES 4096       /* >= the largest cut dma_chunk_lines() makes */
static uint8_t *s_bounce[2];
static int s_bounce_next;

/* A whole flush is on the glass, and LVGL may have its buffer back. From the transfer ISR, or straight after a
 * flush that was finished when it returned. lv_display_flush_ready() is ISR-safe (see flush_done() below). */
static void flush_back(lv_display_t *d)
{
    panel_input_flush_stamp();
    LUMILANG_FRAME_STAMP(LUMILANG_FRAME_FLUSH_DONE, lv_display_flush_is_last(d), NULL);
    lv_display_flush_ready(d);
}

/* Diagnostic, no behaviour: the last rectangle handed to the bus and what draw_bitmap answered, for flush_watch(). */
static volatile int s_last_box[4];
static volatile esp_err_t s_last_draw_result;
static esp_err_t bus_draw(int x0, int y0, int x1, int y1, const void *px)
{
    s_last_box[0] = x0, s_last_box[1] = y0, s_last_box[2] = x1, s_last_box[3] = y1;
    esp_err_t result = esp_lcd_panel_draw_bitmap(s_panel, x0, y0, x1, y1, px);
    s_last_draw_result = result;
    return result;
}

/* ------------------------------------------------------------- the flush ---
 *
 * @req HW-13 begin
 *
 * LVGL hands us a rectangle and a buffer; esp_lcd wants the same thing with
 * an exclusive upper bound. The +1 is the whole adaptation.
 *
 * What is not an adaptation is when the buffer is given back. On a queued bus
 * `esp_lcd_panel_draw_bitmap()` fills a transaction descriptor, puts it on a
 * queue ten deep and returns; the DMA engine reads *this* buffer afterwards,
 * at its own pace. Calling `lv_display_flush_ready()` here would say the
 * buffer is free while the hardware is still reading it, and LVGL takes that
 * literally: it renders the next chunk into the buffer being transmitted. It
 * also flattens the pipeline the two buffers exist for - LVGL renders ahead
 * into the other buffer and then waits in `wait_for_flushing()` before
 * flushing it, so a display that is always already-flushed never overlaps
 * anything and the comment at the allocation below describes a thing that
 * cannot happen.
 *
 * So the answer comes from the one place that knows it. `flush_done()` is
 * registered on the panel IO as `on_color_trans_done` and runs from the i80
 * (or SPI) transfer-complete ISR. `lv_display_flush_ready()` is a single store
 * to a `volatile int` that LVGL's own header documents as clearable from an
 * IRQ, so there is nothing here that ISR context forbids - no logging, no
 * allocation, no blocking call. The return value is FreeRTOS's "did you wake a
 * higher priority task", and this wakes none.
 *
 * An rgb panel is the exception, and it is why `s_flush_async` is a flag
 * rather than a compile-time branch. That bus has no command channel and no
 * panel IO to register anything on; `draw_bitmap` is a copy into a framebuffer
 * the peripheral is already scanning, and it is finished when it returns. The
 * immediate answer is the true one there. The same fallback covers a panel IO
 * that refuses the registration: better a display that tears than one whose
 * renderer waits forever for a callback that will never come. */
static bool flush_done(esp_lcd_panel_io_handle_t io,
                       esp_lcd_panel_io_event_data_t *ev, void *ctx)
{
    (void) io;
    (void) ev;
    panel_input_note_flush();
    /* @req HW-15. A flush cut into several transfers is finished when the
     * last of them is, not the first. The bus completes them in order - the
     * driver's CASET for transfer k+1 waits for transfer k's done - so a
     * plain countdown is enough, and nothing else touches it while a flush
     * is in flight. */
    if (s_chunks_left > 1) {
        s_chunks_left--;
        return false;
    }
    s_chunks_left = 0;
    flush_back((lv_display_t *) ctx);
    return false;
}

#if SOC_MIPI_DSI_SUPPORTED
/* @req HW-93. A DSI area is in the framebuffer: from the PPA's ISR, or inside draw_bitmap where the CPU copied. */
static void dsi_copied(void *display)
{
    if (s_chunks_left > 1) {   /* a stretched area is several copies: the buffer is free after the last */
        s_chunks_left--;
        return;
    }
    s_chunks_left = 0;
    panel_input_note_flush();
    flush_back(display);
}
#endif

#if PANEL_EPD_COLOUR
static bool s_variant_chosen;   /* the tri-colour driver runs because EPDVARIANT chose it */
#endif
/* Written by the LVGL task as a frame goes out and by the esp_timer task as it settles; one flag, no ordering needed. */
static volatile bool s_epd_out;
static volatile int64_t s_epd_done_ms;
static uint32_t s_epd_hash;   /* of the frame out, for the record kept across deep sleep (PWR-2) */
/* @req HW-23. The e-paper's completion: draw_bitmap() returns once the frame is sent, seconds before BUSY
 * says the refresh settled (epd_panel.c). esp_timer task context. */
static void epd_refresh_done(void *user_data)
{
#if PANEL_EPD_COLOUR
    int o = s_variant_chosen ? epd_panel_colour_outcome(s_panel) : 0;   /* one NVS write, only after a colour frame */
    if (o) {
        panel_epd_strike(o > 0);
    }
#endif
    power_frame_drawn(s_epd_hash);
    panel_input_note_flush();
    s_epd_done_ms = esp_timer_get_time() / 1000;
    s_epd_out = false;
    flush_back((lv_display_t *) user_data);
}

static bool s_flush_async;
/* @req HW-23. Set once by choose_epd_ink(); every other site reads this, never re-derives it. */
static bool s_is_epd;

/* @req HW-23. The e-paper controllers epd_panel.c drives (boards/nm-epd-420.yml, boards/trmnl-og-75.yml). */
static bool controller_is_epd(const panel_config_t *c)
{
    return c->bus == PANEL_BUS_SPI && board_io_screen_is_epd(c->controller, BOARD_IO_SCREEN_SPI);
}

bool panel_display_is_epd(void)
{
    return s_is_epd;
}

/* @req HW-46. "SSD1683:bwy" in the controller string (a board file's `color_mode`, via boardnvs and boardgen); a JD79676 is
 * always four inks (HW-228). */
#if PANEL_EPD_COLOUR || BOARD_IO_WITH_JD79676
static epd_ink_t s_ink;
#else
#define s_ink EPD_INK_BW
#endif
/* @req HW-228. False, folded away, in an image without the JD79676 row. */
#define INK_IS_FOUR (BOARD_IO_WITH_JD79676 && s_ink == EPD_INK_FOUR)

/* @req HW-251. The glass takes 4 bpp inks (epd_colour.h): LVGL draws RGB565 and each pixel goes as the nearest ink it shows. */
#if CONFIG_BOARD_IO_DRIVER_EPD_COLOUR
static bool s_four_bit;
#else
#define s_four_bit false
#endif

const char *panel_display_epd_palette(void)
{
    if (INK_IS_FOUR) {
        return "bwry";
    }
    return s_ink == EPD_INK_RED ? "bwr" : s_ink == EPD_INK_YELLOW ? "bwy" : NULL;
}

/* @req HW-95. What pxby came to, resolved once in start_rotation(). */
static pixel_fix_mode_t s_pixel_mode;
static const char *s_pixel_why;
static bool s_copy_by_ppa;       /* the DSI copy has a PPA client */
static const char *s_dsi_copy;   /* @req HW-93. ppa, cpu or driver once a DSI copy started, else NULL */
#if SOC_MIPI_DSI_SUPPORTED
static uint16_t *s_strip_starts; /* where each strip of PIXEL_STRIP_COLUMNS logical lines lands on the glass; PPA mode */
static int s_squeezed_lines;     /* the lines LVGL draws along the glass's columns in PPA mode */
#endif

/* What the draw-buffer and RGB setup below settled on. @req DEV-28 */
static panel_display_desc_t s_desc;

static const char *bus_name(panel_bus_t b)
{
    return b == PANEL_BUS_SPI ? "spi" : b == PANEL_BUS_RGB ? "rgb" : b == PANEL_BUS_DSI ? "dsi"
           : b == PANEL_BUS_QSPI ? "qspi" : "i80";
}

void panel_display_describe(panel_display_desc_t *out)
{
    *out = s_desc;
    out->ctrl = s_cfg.controller;
    out->bus = bus_name(s_cfg.bus);
    /* esp_lcd_ili9488 converts each RGB565 pixel to RGB666 on its way out. */
    bool rgb666 = !s_is_epd && strstr(s_cfg.controller, "9488");
    out->wire = s_four_bit ? "inks4" : s_is_epd ? (INK_IS_FOUR ? "bwry" : "bw") : rgb666 ? "rgb666" : "rgb565";
    out->bits = s_four_bit ? 4 : s_is_epd ? (INK_IS_FOUR ? 2 : 1) : rgb666 ? 18 : 16;
    out->epd_partials = s_is_epd && s_panel ? epd_panel_partials(s_panel) : 0;
    out->pixel_by = pixel_fix_name(s_pixel_mode);   /* @req HW-95 */
    out->pixel_why = s_pixel_why;
    out->dsi_copy = s_cfg.bus == PANEL_BUS_DSI ? s_dsi_copy : NULL;   /* @req HW-93 */
}

/* @req HW-133. What the e-paper bring-up showed; false on any other display. */
bool panel_display_epd_check(epd_check_t *out)
{
    if (!s_is_epd || !s_panel) {
        return false;
    }
    epd_panel_check(s_panel, out);
    return true;
}

/* @req HW-39 */
void panel_display_full_next(void)
{
    if (s_is_epd && s_panel) {
        epd_panel_full_next(s_panel);
    }
}

/* @req PWR-2 */
uint32_t panel_display_quiet_ms(void)
{
    if (s_epd_out) {   /* a frame is out; a wake that never drew one is as quiet as the boot is old (PWR-7) */
        return 0;
    }
    int64_t since = esp_timer_get_time() / 1000 - s_epd_done_ms;
    return since > UINT32_MAX ? UINT32_MAX : (uint32_t) since;
}

/* @req PWR-2. The retained screen is in: render once more so the glass is judged on the final frame. LVGL task. */
void panel_display_release(void)
{
    panel_input_note_flush();
    s_epd_done_ms = esp_timer_get_time() / 1000;
    /* @lv-obj-del GS3 panel_display_release.arm: lv_obj_invalidate -> lumilang_redraw */
    lumilang_redraw();
}

/* @req PWR-2. The controller's own sleep; the rail stays as the board file's `hold:` left it. */
void panel_display_power_down(void)
{
    if (s_is_epd && s_panel) {
        esp_lcd_panel_disp_on_off(s_panel, false);
    }
}

/* @req HW-15
 *
 * Whether a flush can go to the bus in transfers that each fit a single DMA
 * descriptor and start and end on PSRAM's alignment - see dma_chunk.h for why
 * that is the only shape this IDF's i80 driver sends correctly out of PSRAM.
 * `*lines` is how many rows each transfer carries when it can. */
static bool cut_fits(int w, int h, int *lines)
{
    size_t line = (size_t) w * DRAW_BYTES_PER_PIXEL;
    int n = dma_chunk_lines(w, DRAW_BYTES_PER_PIXEL, s_chunk_align);
    *lines = n;
    /* Every transfer begins at a multiple of `n` lines and the last one ends
     * at `h`; if both of those are aligned so is everything between. */
    return n > 0 && dma_chunk_ok(line * (size_t) n, line * (size_t) h,
                                 s_chunk_align);
}

static void flush_whole(lv_display_t *d, const lv_area_t *a, const uint8_t *px)
{
    bus_draw(a->x1, a->y1, a->x2 + 1, a->y2 + 1, px);
    if (!s_flush_async) {
        flush_back(d);
    }
}

/* @req HW-95. A stretched area's pixels: where they start, and the pixels between lines when the copy turns columns. */
typedef struct {
    const uint8_t *start;
    int stride;
} stretched_pixels_t;

/* @req HW-95. One rectangle of a stretched area; where its lines are columns, the copy takes them from the area's start. */
static void draw_rows(void *context, int x_start, int y_start, int x_end, int y_end, const uint8_t *pixels)
{
    const stretched_pixels_t *source = context;
#if SOC_MIPI_DSI_SUPPORTED
    if (source->stride) {
        board_io_dsi_copy_block(source->stride, (int) (pixels - source->start) / (int) sizeof(uint16_t));
        pixels = source->start;
    }
#endif
    bus_draw(x_start, y_start, x_end, y_end, pixels);
}

#if SOC_MIPI_DSI_SUPPORTED
/* @req HW-95. The copy squeezes the logical area; the area moves to its strips' glass pixels (all of it when not squeezing). */
static const lv_area_t *strips_area(const lv_area_t *area, lv_area_t *strips)
{
    if (!s_strip_starts) {
        return area;
    }
    const pixel_fix_frame_t *frame = panel_rotation_frame();
    bool squeezing = frame->columns_drawn != 0, tall = squeezing && frame->degrees % 180;
    int first = tall ? area->y1 : area->x1, last = tall ? area->y2 : area->x2;
    board_io_dsi_copy_source(first, squeezing ? last - first + 1 : 0);
    if (!squeezing) {
        return area;
    }
    *strips = *area;
    int32_t *strips_first = tall ? &strips->y1 : &strips->x1, *strips_last = tall ? &strips->y2 : &strips->x2;
    *strips_first = s_strip_starts[first / PIXEL_STRIP_COLUMNS];
    *strips_last = s_strip_starts[last / PIXEL_STRIP_COLUMNS + 1] - 1;
    return strips;
}
#endif

/* @req HW-95. A stretched area to the glass, one draw call per run of lines. */
static void flush_stretched(lv_display_t *display, const lv_area_t *area, uint8_t *px)
{
    const pixel_fix_frame_t *frame = panel_rotation_frame();
    stretched_pixels_t stretched = {.start = px, .stride = pixel_fix_lines_are_columns(frame) ? lv_area_get_width(area) : 0};
    s_chunks_left = s_flush_async ? panel_rotation_flush_rows(area, NULL, NULL, NULL) : 0;
    panel_rotation_flush_rows(area, px, draw_rows, &stretched);
#if SOC_MIPI_DSI_SUPPORTED
    board_io_dsi_copy_block(0, 0);   /* the hook read it inside each draw_bitmap */
#endif
    if (!s_flush_async) {
        flush_back(display);
    }
}

static void flush(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    panel_input_flush_begin(d);   /* @req UI-90 */
#if SOC_MIPI_DSI_SUPPORTED
    board_io_dsi_gate_flush(lv_display_flush_is_last(d));   /* @req HW-182: a refresh's first copy waits for a frame end */
    lv_area_t strips;
    a = strips_area(a, &strips);
#endif
    if (panel_rotation_frame()->rows_drawn) {   /* @req HW-95 */
        flush_stretched(d, a, px);
        return;
    }
    lv_area_t landed;
    px = panel_rotation_flush(a, px, &landed);   /* @req HW-70 */
    a = &landed;
    if (s_flush_async && s_chunk_align) {
        int w = lv_area_get_width(a), h = lv_area_get_height(a), n;
        if (cut_fits(w, h, &n)) {
            size_t line = (size_t) w * DRAW_BYTES_PER_PIXEL;
            s_chunks_left = (h + n - 1) / n;
            for (int y = 0; y < h; y += n) {
                int rows = h - y < n ? h - y : n;
                uint8_t *src = px + (size_t) y * line;
                if (s_bounce[0]) {
                    uint8_t *b = s_bounce[s_bounce_next];
                    s_bounce_next ^= 1;
                    memcpy(b, src, (size_t) rows * line);
                    src = b;
                }
                bus_draw(a->x1, a->y1 + y, a->x2 + 1, a->y1 + y + rows, src);
            }
            return;
        }
        /* round_area() exists so this cannot happen; if it has, the choice
         * is HW-13's: a transfer the driver may refuse and a torn rectangle,
         * over a renderer that waits forever for a completion that will not
         * come. Said once, because it will recur every frame if it recurs. */
        if (!s_chunk_warned) {
            s_chunk_warned = true;
            ESP_LOGW(TAG, "a %dx%d flush cannot be cut into aligned transfers, "
                          "so it is sent whole and handed back at once", w, h);
        }
        bus_draw(a->x1, a->y1, a->x2 + 1, a->y2 + 1, px);
        flush_back(d);
        return;
    }
    flush_whole(d, a, px);
}

static uint8_t *s_epd_packed;   /* the 1 bpp frame epd_frame_pack() fills, in PSRAM after LVGL's L8 buffer;
                                 * tri-colour: the black plane then the colour plane after LVGL's RGB565 buffer */

/* @req PWR-2. Never leave such a flush unanswered: the next render spins in LVGL's wait_for_flushing() and the watchdog fires. */
static bool epd_frame_unwanted(lv_display_t *display, size_t bytes)
{
    bool gathering = false;
    if (power_frame_wanted(s_epd_packed, bytes, &s_epd_hash, &gathering)) return false;
    s_epd_out = false;
    if (!gathering) {
        panel_input_note_flush();
        s_epd_done_ms = esp_timer_get_time() / 1000;
    }
    flush_back(display);
    return true;
}

/* @req HW-23. The EPD flush path, not the LCD one above: cut_fits()/DMA-chunk
 * math exists for an i80/PSRAM alignment problem (HW-15) this SPI,
 * single-buffer display does not have. LVGL runs LV_DISPLAY_RENDER_MODE_FULL
 * for this controller, so this is called once per redraw, whole screen.
 * draw_bitmap() starts the refresh itself (epd_panel.c); epd_refresh_done() -
 * not this function - tells LVGL when it actually finished. */
static void flush_epd(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    panel_input_flush_begin(d);   /* @req UI-90 */
    s_epd_out = true;
    int w = lv_area_get_width(a), h = lv_area_get_height(a);
    if (s_four_bit) {   /* @req HW-251 */
        uint32_t other = epd_frame_pack_inks(px, w, h, epd_panel_inks(s_panel), s_epd_packed);
        if (other) {
            ESP_LOGD(TAG, "epd: %u pixels drawn as their nearest ink", (unsigned) other);
        }
        if (epd_frame_unwanted(d, epd_frame_ink_bytes(w, h))) return;
        flush_whole(d, a, s_epd_packed);
        return;
    }
    if (INK_IS_FOUR) {   /* @req HW-228 */
        uint32_t other = epd_frame_pack_four(px, w, h, s_epd_packed);
        if (other) {
            ESP_LOGW(TAG, "epd: %u pixels not in the palette, packed as the nearest ink", (unsigned) other);
        }
        if (epd_frame_unwanted(d, epd_frame_packed_bytes_four(w, h))) return;
        flush_whole(d, a, s_epd_packed);
        return;
    }
    if (s_ink != EPD_INK_BW) {   /* @req UI-102 */
        uint32_t other = epd_frame_pack_colour(px, w, h, s_ink, s_epd_packed, s_epd_packed + epd_frame_packed_bytes(w, h));
        if (other) {
            ESP_LOGW(TAG, "epd: %u pixels not in the palette, packed as black or white", (unsigned) other);
        }
        if (epd_frame_unwanted(d, 2 * epd_frame_packed_bytes(w, h))) return;
        flush_whole(d, a, s_epd_packed);
        return;
    }
    uint32_t grey = epd_frame_pack(px, w, h, s_epd_packed);
    if (grey) {   /* @req UI-96 */
        ESP_LOGW(TAG, "epd: %u pixels neither black nor white, packed at %d", (unsigned) grey, EPD_FRAME_MID);
    }
    if (epd_frame_unwanted(d, epd_frame_packed_bytes(w, h))) return;
    flush_whole(d, a, s_epd_packed);
}

/* @req HW-15
 *
 * LVGL asks before it invalidates, and this widens the rectangle so that the
 * flush it later produces cuts clean: edges out to whole aligned spans of
 * pixels, and rows to match where the panel's own right edge leaves a span
 * ragged. It costs a few more pixels rendered per update and is what makes
 * cut_fits() a certainty rather than a hope. Registered only when the draw
 * buffers turned out to be in PSRAM - a panel drawing from internal RAM has
 * no alignment to keep. */
static void round_area(lv_event_t *e)
{
    lv_area_t *a = lv_event_get_param(e);
    int x1 = a->x1, y1 = a->y1, x2 = a->x2, y2 = a->y2;
    dma_chunk_round(&x1, &y1, &x2, &y2,
                    lv_display_get_horizontal_resolution(s_lv_disp),
                    lv_display_get_vertical_resolution(s_lv_disp),
                    DRAW_BYTES_PER_PIXEL, s_chunk_align);
    a->x1 = x1;
    a->y1 = y1;
    a->x2 = x2;
    a->y2 = y2;
}
/* @req end */

/* @req HW-68. An AMOLED controller (SH8601, CO5300) takes a window only from an even pixel to an odd one:
 * widen every invalidated area to that, inside the screen. */
static void round_even(lv_event_t *e)
{
    lv_area_t *a = lv_event_get_param(e);
    int32_t w = lv_display_get_horizontal_resolution(s_lv_disp), h = lv_display_get_vertical_resolution(s_lv_disp);
    a->x1 &= ~1;
    a->y1 &= ~1;
    a->x2 = (a->x2 | 1) < w ? (a->x2 | 1) : w - 1;
    a->y2 = (a->y2 | 1) < h ? (a->y2 | 1) : h - 1;
}

/* LVGL's clock read off esp_timer when asked: a 2 ms periodic timer to count it woke the esp_timer task 500 times a
 * second, busy or idle. */
static uint32_t tick_ms(void)
{
    return (uint32_t) (esp_timer_get_time() / 1000);
}

/* @req HW-15. One budget for all draw buffers with PSRAM unless the target states its own (HW-184): the old LVGL pool's
 * size (98,304 B). Lines and count are derived from it, before the bus is built,
 * and every consumer reads these two functions - never a literal. */
#ifndef PANEL_DRAW_BUFFER_BYTES
#define PANEL_DRAW_BUFFER_BYTES 98304
#endif
#define NO_PSRAM_DRAW_BUFFER_BYTES 24576   /* @req HW-32: a board without PSRAM, or whose PSRAM did not start; two buffers */

/* The heap has the PSRAM, if any, before app_main, so every reader gets one answer. */
static bool psram_found(void)
{
    return heap_caps_get_total_size(MALLOC_CAP_SPIRAM) > 0;
}

static int draw_buffer_budget(void)
{
    return psram_found() ? PANEL_DRAW_BUFFER_BYTES : NO_PSRAM_DRAW_BUFFER_BYTES;
}

/* Two buffers when each is at least a tenth of the screen tall, else one that
 * takes the whole budget (a wide panel's two halves would be too thin); a target may state the count. @req HW-184 */
static int draw_buffer_count(const panel_config_t *c, int span)
{
    if (!psram_found()) {
        return 2;
    }
#ifdef PANEL_DRAW_BUFFERS
    _Static_assert(PANEL_DRAW_BUFFERS == 1 || PANEL_DRAW_BUFFERS == 2, "alloc_lcd_buffers() makes one or two");
    (void) c, (void) span;
    return PANEL_DRAW_BUFFERS;
#else
    int two = PANEL_DRAW_BUFFER_BYTES / (2 * span * DRAW_BYTES_PER_PIXEL);
    return two * 10 >= c->height ? 2 : 1;
#endif
}

static int draw_buffer_lines(const panel_config_t *c, int span)
{
    int n = draw_buffer_budget() / (draw_buffer_count(c, span) * span * DRAW_BYTES_PER_PIXEL);
    /* A buffer is a whole number of PSRAM_DMA_ALIGN spans, so the PSRAM
     * fallback still cuts clean; round down until it is. */
    int whole = n;
    while (n > 1 && ((size_t) n * span * DRAW_BYTES_PER_PIXEL) % PSRAM_DMA_ALIGN) {
        n--;
    }
    if (n < 2 && !psram_found()) {   /* 390 or 466 wide: one line is too thin to draw, and no PSRAM has to cut clean */
        n = whole;
    }
    return n < 1 ? 1 : n;
}

/* What one pixel actually costs on the wire, which is not what it costs in
 * the draw buffer.
 *
 * LVGL renders RGB565, two bytes a pixel, and this file sized the bus from
 * `sizeof(uint16_t)` accordingly. But the ILI9488 in 18-bit mode does not
 * transmit what LVGL rendered: `esp_lcd_ili9488.c`'s draw_bitmap converts
 * RGB565 to RGB666 into a staging buffer of its own and sends
 * `color_data_len * 3`. Three bytes reach the bus for every two the draw
 * buffer holds, so every figure derived from `sizeof(uint16_t)` here was
 * short by half again - including the one the DMA descriptor pool is
 * computed from.
 *
 * 3 is the worst case across the controllers this file drives; an ILI9341
 * sends its 16 bits through unconverted, and so does the ILI9488 when it is
 * opened at 16 bits a pixel, as this file opens it - `dlc35010r`'s log proved
 * that: `need=10` is 38,400 bytes, two a pixel, not three. Assuming the worst
 * everywhere costs a handful of descriptors - a few hundred bytes of internal
 * RAM - and is worth more than a per-controller table that the next
 * controller would be added without. What it does not do is fix anything:
 * the pool was never the reason this board showed stripes (see dma_chunk.h),
 * and the register's HW-15 records how that was believed twice. @req HW-15 */
#define WIRE_BYTES_PER_PIXEL 3

/* The largest a single GDMA descriptor can ever describe: the length field is
 * twelve bits. One of these buys at least one descriptor from
 * esp_dma_calculate_node_count() whatever the run-time node size turns out to
 * be, which is what makes it usable as a unit of headroom from a file that
 * cannot see that size. @req HW-15 */
#define GDMA_DESCRIPTOR_MAX_BYTES 4095

/* Headroom the colour data does not account for, in descriptors.
 *
 * Two of them are CASET and RASET. Every `draw_bitmap` is bracketed by that
 * pair - `esp_lcd_ili9488.c` sends the column and row windows immediately
 * before the pixels - and those commands mount into the *same* descriptor
 * pool as the colour data between them. A pool sized for the colour transfer
 * alone therefore has exactly nothing left for the two commands that must
 * accompany it, which is the whole fault: on a 480-wide, 40-line buffer the
 * pool held ten descriptors and the colour transfer wanted all ten, so CASET
 * found none and the panel got a window it never set followed by pixels it
 * had nowhere to put. `gdma-link: ... lli full ... need=10 avail=0` and
 * `need=1 avail=0`, alternating, are those two failures - the colour data and
 * the commands - and they are one cause, not two.
 *
 * The third covers the gap between how the pool is sized and how it is spent:
 * esp_dma_calculate_node_count() ceil-divides one combined byte count once,
 * while gdma_link_mount_buffers() ceil-divides each mount separately, and
 * those disagree whenever a transfer is not an exact multiple of the node
 * size.
 *
 * Nothing here is reported. `esp_lcd_ili9488.c` discards the return value of
 * both its `esp_lcd_panel_io_tx_color()` calls and returns ESP_OK
 * regardless, so a refused transfer is indistinguishable from a sent one all
 * the way up through `flush()`. The completion callback never fires, HW-13's
 * `flushes` counter never moves, and the only evidence a person gets is the
 * glass. That is why this arrived as stripes rather than as an error, and it
 * is the reason to keep the headroom honest here rather than rely on being
 * told when it runs out. @req HW-15 */
#define POOL_SPARE_DESCRIPTORS 3

#if SOC_LCD_RGB_SUPPORTED || SOC_MIPI_DSI_SUPPORTED
/* The sync figures rgb and DSI timings share. */
static board_io_sync_t panel_sync(const panel_config_t *c)
{
    return (board_io_sync_t) {c->rgb.hpw, c->rgb.hbp, c->rgb.hfp, c->rgb.vpw, c->rgb.vbp, c->rgb.vfp};
}
#endif

/* An rgb panel, from the timing it was configured with. A pure TCON (ST7262)
 * is sent nothing; an ST7701 scans nothing until its 3-wire init arrives, so
 * that goes first (@req HW-31). The whole-panel frame buffer needs PSRAM. */
#if SOC_LCD_RGB_SUPPORTED
static esp_err_t start_rgb(const panel_config_t *c)
{
    board_io_rgb_t rgb = {
        .controller = c->controller,
        .width = c->width, .height = c->height,
        .pclk_hz = c->rgb.pclk_hz,
        .sync = panel_sync(c),
        .hsync_idle_low = c->rgb.hsync_idle_low, .vsync_idle_low = c->rgb.vsync_idle_low,
        .de_idle_high = c->rgb.de_idle_high, .pclk_neg = c->rgb.pclk_neg,
        .de = c->sig[0], .vsync = c->sig[1], .hsync = c->sig[2], .pclk = c->sig[3],
        .data = c->data,
        .init_spi = c->init_spi,
        .board = c->id,
        .init_port = board_io_expander_lines_init_port(),
        .bgr = c->bgr,
        .bounce_lines = board_io_rgb_bounce_lines(c->rgb.bb_lines, c->width, c->height,
                                                  heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA)),
        .restart_vsync = c->rgb.restart_vsync,
    };
    esp_err_t err = board_io_rgb_open(&rgb, &s_panel);
    s_desc.rgb_bb = err == ESP_OK ? rgb.bounce_lines : 0;
    if (rgb.bounce_lines != c->rgb.bb_lines) {
        ESP_LOGW(TAG, "bb=%d asked, %d given: at most 16, a divisor of %d, with 32 KB internal DMA RAM "
                      "left (%u B free)", c->rgb.bb_lines, rgb.bounce_lines, c->height,
                 (unsigned) heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
    }
    return err;
}
#endif

/* @req HW-10. A MIPI-DSI panel (board_io_dsi.c); draw_bitmap copies a partial area into the
 * framebuffer on show, as on rgb. */
#if SOC_MIPI_DSI_SUPPORTED
static esp_err_t start_dsi(const panel_config_t *c)
{
    board_io_dsi_t dsi = {
        .controller = c->controller, .board = c->id,
        .width = c->width, .height = c->height,
        .lanes = c->dsi_lanes, .lane_mbps = c->dsi_lane_mbps,
        .ldo_channel = c->dsi_ldo_chan, .ldo_millivolts = c->dsi_ldo_mv,
        .pclk_hz = c->rgb.pclk_hz,
        .sync = panel_sync(c),
        .reset_gpio = c->sig[0],
        .bgr = c->bgr,
    };
    return board_io_dsi_open(&dsi, &s_panel, &s_command_io);
}
#endif

/* @req HW-23. Sets s_is_epd and, for a tri-colour driver, the ink. */
static void choose_epd_ink(const panel_config_t *config)
{
    s_is_epd = controller_is_epd(config);
#if CONFIG_BOARD_IO_DRIVER_EPD_COLOUR
    s_four_bit = s_is_epd && epd_colour_named(config->controller);   /* @req HW-251 */
    if (s_four_bit) {
        return;
    }
#endif
    if (s_is_epd) {
#if PANEL_EPD_COLOUR
        const char *mode = strstr(config->controller, ":bw");   /* a confirmed default */
        s_variant_chosen = !mode && !strcmp(config->epd, "tricolour") && config->epd_opt[0];
        mode = mode ? mode + 1 : s_variant_chosen ? config->epd_opt : "";
        s_ink = !strcmp(mode, "bwr") ? EPD_INK_RED : !strcmp(mode, "bwy") ? EPD_INK_YELLOW : EPD_INK_BW;
        if (s_ink != EPD_INK_BW) {
            ESP_LOGW(TAG, "tri-colour driver: unconfirmed on glass (%s); setup epd=proven returns to black and white", mode);
        }
#endif
#if BOARD_IO_WITH_JD79676
        if (board_io_panel_kind(config->controller) == BOARD_IO_PANEL_JD79676) {   /* @req HW-228: its frame is two bits a pixel */
            s_ink = EPD_INK_FOUR;
            ESP_LOGW(TAG, "four-colour driver: unconfirmed on glass");
        }
#endif
    }
}

/* The sizes only the draw buffer knows; the rest of the bring-up is board_io_screen_open. @req HW-15 @req UI-18: `span` is the wider
 * dimension, since a live 90/270 rotation makes either one the logical width and the buffers are sized once. */
static board_io_screen_config_t screen_config(const panel_config_t *config, int span)
{
    const size_t buffer_pixels = (size_t) span * draw_buffer_lines(config, span);
    return (board_io_screen_config_t) {
        .controller = config->controller,
#if CONFIG_BOARD_IO_DRIVER_EPD_COLOUR
        .board = config->id,   /* @req HW-251 */
#endif
        .bus = config->bus == PANEL_BUS_I80 ? BOARD_IO_SCREEN_I80 : config->bus == PANEL_BUS_QSPI ? BOARD_IO_SCREEN_QSPI : BOARD_IO_SCREEN_SPI,
        .width = config->width, .height = config->height,
        .signals = {config->sig[0], config->sig[1], config->sig[2], config->sig[3], config->sig[4], config->sig[5], config->sig[6], config->sig[7]},
        .data = config->data, .data_width = config->data_width,
        .miso_fallback = config->touch_sck >= 0 ? -1 : config->touch_miso,   /* on a bus of its own the touch's MISO is not the display's */
        .busy_gpio = s_is_epd ? config->sig[panel_busy_slot(config->bus)] : -1,
        .max_transfer = buffer_pixels * (config->bus == PANEL_BUS_QSPI ? DRAW_BYTES_PER_PIXEL : WIRE_BYTES_PER_PIXEL)
                        + POOL_SPARE_DESCRIPTORS * GDMA_DESCRIPTOR_MAX_BYTES,
        .buffer_pixels = buffer_pixels,
        .bgr = config->bgr, .colour = s_ink != EPD_INK_BW && !INK_IS_FOUR,   /* the SSD1683's colour plane */
        .gap_x = config->gap_x, .gap_y = config->gap_y, .invert = config->invert,
    };
}

/* @req HW-93. Diagnostic, no behaviour: a flush LVGL waits on after 3 s is the spin in wait_for_flushing(); say where it stands. WORKAROUND(esp-idf#19096): the ppa_* fields -- remove when a Tab5 soak on ESP-IDF >= v6.1.1 shows no lost end; tracking: display-fleet#2662 */
static void flush_watch(void *unused)
{
    (void) unused;
    static uint32_t seen;
    static int stuck;
    uint32_t sent, done;
    panel_input_flush_counts(&sent, &done);
    if (sent == done || sent != seen) {
        seen = sent;
        stuck = 0;
        return;
    }
    if (++stuck >= 3 && stuck % 10 == 3) {
        ESP_LOGE(TAG, "flush stalled %d s: sent %u done %u copy %s box %d,%d-%d,%d draw_bitmap %s chunks_left %d "
                      "ppa_parts_left %d ppa_dead %d", stuck, (unsigned) sent, (unsigned) done, s_dsi_copy ? s_dsi_copy : "-",
                 s_last_box[0], s_last_box[1], s_last_box[2], s_last_box[3], esp_err_to_name(s_last_draw_result),
                 s_chunks_left,
#if SOC_MIPI_DSI_SUPPORTED
                 board_io_dsi_parts_left(), board_io_dsi_ppa_dead());
#else
                 0, 0);
#endif
    }
}

/* @req HW-13 @req HW-23. Ask the bus to say when a transfer finishes. rgb
 * has no `s_io`; an IO that refuses keeps the immediate answer - see
 * flush(). EPD has `s_io` (still SPI) but its completion is not
 * `on_color_trans_done`, so it registers on the panel handle instead - see
 * epd_refresh_done(). Split out of panel_display_start() as its own
 * decision, same reasoning as board_io_screen_open(). */
static void register_flush_done_callbacks(void)
{
    if (s_is_epd) {
        epd_panel_on_done(s_panel, epd_refresh_done, s_lv_disp);
        s_flush_async = true;
#if SOC_MIPI_DSI_SUPPORTED
    } else if (s_cfg.bus == PANEL_BUS_DSI) {   /* @req HW-93 */
        const char *copy = board_io_dsi_copy_start(s_panel, dsi_copied, s_lv_disp, strcmp(s_cfg.dsi_copy, "cpu") != 0);   /* @req HW-93 */
        s_dsi_copy = copy ? copy : "driver";
        s_flush_async = copy != NULL;
        s_copy_by_ppa = copy && !strcmp(copy, "ppa");
        ESP_LOGI(TAG, "dsi flushes reach the framebuffer by %s", copy ? copy : "the driver's own copy");
#endif
    } else if (s_io) {
        esp_lcd_panel_io_callbacks_t cbs = {.on_color_trans_done = flush_done};
        esp_err_t cb = esp_lcd_panel_io_register_event_callbacks(s_io, &cbs,
                                                                 s_lv_disp);
        s_flush_async = (cb == ESP_OK);
        if (!s_flush_async) {
            ESP_LOGW(TAG, "this bus will not report a finished transfer (%s), "
                          "so the draw buffer is handed back before the DMA "
                          "has read it - expect tearing", esp_err_to_name(cb));
        }
    }
    esp_timer_handle_t watch;
    const esp_timer_create_args_t args = {.callback = flush_watch, .name = "flush_watch"};
    if (esp_timer_create(&args, &watch) == ESP_OK) {
        esp_timer_start_periodic(watch, 1000000);
    }
}

/* What up/device says about the partial draw buffers. @req DEV-28 */
static void note_buffers(int count, int lines, const void *b1)
{
    s_desc.buf = "partial";
    s_desc.bufs = count;
    s_desc.buf_lines = lines;
    s_desc.buf_mem = esp_ptr_external_ram(b1) ? "psram" : "internal";
}

/* @req HW-14 @req HW-23. Split out of panel_display_start(): sizing,
 * allocating and formatting the draw buffers is one self-contained
 * decision (LCD DMA/PSRAM chunking vs EPD's single internal-RAM
 * buffer), same reasoning as board_io_screen_open(). Neither b1 nor b2
 * is used past this point, so both stay local here rather than
 * threaded back out through panel_display_start(). */
/* @req HW-14 @req HW-15. The LCD half of start_draw_buffers()'s if/s_is_epd
 * split, pulled out on its own: the PSRAM-vs-internal-RAM decision below
 * has its own nesting independent of the EPD branch, and splitting them
 * keeps each one readable alone rather than as two halves of one big
 * function. */
static esp_err_t alloc_lcd_buffers(const panel_config_t *c, int span,
                                   void **b1_out, void **b2_out)
{
    int lines = draw_buffer_lines(c, span), count = draw_buffer_count(c, span);
    size_t px = (size_t) span * lines;
    size_t bytes = px * DRAW_BYTES_PER_PIXEL;
    /* Internal first: write-heavy blending is faster in SRAM than behind the
     * PSRAM cache. Never silent when it does not fit (#1394). */
    void *i1 = heap_caps_aligned_alloc(PSRAM_DMA_ALIGN, bytes,
                                       MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    void *i2 = (i1 && count == 2)
                   ? heap_caps_aligned_alloc(PSRAM_DMA_ALIGN, bytes,
                                             MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA)
                   : NULL;
    if (i1 && (count == 1 || i2)) {
        ESP_LOGI(TAG, "draw buffers: %d x %d lines (%u B each) in internal RAM, %u free internal, %u B PSRAM",
                 count, lines, (unsigned) bytes,
                 (unsigned) heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned) heap_caps_get_total_size(MALLOC_CAP_SPIRAM));
        lv_display_set_buffers(s_lv_disp, i1, i2, bytes,
                               LV_DISPLAY_RENDER_MODE_PARTIAL);
        note_buffers(count, lines, i1);
        *b1_out = i1;
        *b2_out = i2;
        return ESP_OK;
    }
    heap_caps_free(i1);
    ESP_LOGW(TAG, "no internal DMA RAM for %d x %u B draw buffers (%u free internal DMA); falling back to PSRAM",
             count, (unsigned) bytes,
             (unsigned) heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
    uint32_t caps = MALLOC_CAP_DMA;
    if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) > 0) {
        /* @req HW-15. PSRAM only where a transfer out of it can be cut to
         * the alignment (dma_chunk_possible: a width whose ragged edge needs
         * more rows than fit one descriptor cannot be), in either
         * orientation. A panel that fails this is narrow, and narrow is
         * small: its two buffers are the size internal RAM can still hold. */
        if (c->bus == PANEL_BUS_I80
            && !(dma_chunk_possible(c->width, DRAW_BYTES_PER_PIXEL, PSRAM_DMA_ALIGN)
                 && dma_chunk_possible(c->height, DRAW_BYTES_PER_PIXEL,
                                       PSRAM_DMA_ALIGN))) {
            ESP_LOGW(TAG, "a %dx%d panel cannot be cut into aligned "
                          "transfers from PSRAM, so its draw buffers stay in "
                          "internal RAM",
                     c->width, c->height);
        } else {
            caps |= MALLOC_CAP_SPIRAM;
        }
    }
    void *b1 = heap_caps_aligned_alloc(PSRAM_DMA_ALIGN, px * DRAW_BYTES_PER_PIXEL,
                                       caps);
    void *b2 = count == 2 ? heap_caps_aligned_alloc(PSRAM_DMA_ALIGN, px * DRAW_BYTES_PER_PIXEL,
                                                    caps) : NULL;
    if (!b1 || (count == 2 && !b2)) {
        ESP_LOGE(TAG, "no DMA memory for the draw buffers (%u bytes each, "
                      "caps=0x%x, %u free internal DMA, %u free PSRAM)",
                 (unsigned) (px * DRAW_BYTES_PER_PIXEL), (unsigned) caps,
                 (unsigned) heap_caps_get_free_size(MALLOC_CAP_DMA),
                 (unsigned) heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "draw buffers: %d x %d lines (%u B each) in %s (fallback)", count, lines,
             (unsigned) bytes, esp_ptr_external_ram(b1) ? "PSRAM" : "internal RAM");
    lv_display_set_buffers(s_lv_disp, b1, b2, px * DRAW_BYTES_PER_PIXEL,
                           LV_DISPLAY_RENDER_MODE_PARTIAL);
    note_buffers(count, lines, b1);
    *b1_out = b1;
    *b2_out = b2;
    return ESP_OK;
}

/* @req HW-15. Split out of start_draw_buffers(): whether a flush needs
 * cutting into aligned PSRAM transfers is a question about where b1 landed,
 * answered and acted on in one place rather than inline in the function
 * that also owns buffer sizing and color format. */
static void setup_psram_chunking(const panel_config_t *c, int span, void *b1)
{
    /* @req HW-15
     *
     * Where the buffers landed decides how a flush leaves. Behind an i80 bus
     * a PSRAM buffer goes out in transfers this file cuts itself, each one
     * descriptor long and on the cache line at both ends, because the i80
     * driver in this IDF does not cut a PSRAM buffer that way and a transfer
     * cut wrongly never completes - dma_chunk.h has the whole of it. The
     * line below is the one to look for in a boot log: it says the cut is in
     * effect and what it is, on the board that showed stripes without it. */
    if (c->bus == PANEL_BUS_I80 && esp_ptr_external_ram(b1)) {
        s_chunk_align = PSRAM_DMA_ALIGN;
        lv_display_add_event_cb(s_lv_disp, round_area, LV_EVENT_INVALIDATE_AREA,
                                NULL);
        /* The bounce pair is small enough for the internal pool HW-14 found
         * exhausted at 76,800 bytes: 8 KB. Without it the chunks go straight
         * from PSRAM, which the board showed loses one in ten. */
        for (int i = 0; i < 2; i++) {
            s_bounce[i] = heap_caps_aligned_alloc(PSRAM_DMA_ALIGN, BOUNCE_BYTES,
                                                  MALLOC_CAP_DMA
                                                  | MALLOC_CAP_INTERNAL);
        }
        if (!s_bounce[0] || !s_bounce[1]) {
            ESP_LOGW(TAG, "no internal RAM for the bounce buffers (%u B "
                          "free for DMA), so some chunks sent from PSRAM "
                          "will be lost",
                     (unsigned) heap_caps_get_free_size(MALLOC_CAP_DMA
                                                        | MALLOC_CAP_INTERNAL));
            /* One may have succeeded; the fallback uses neither, so free
             * whichever did rather than stranding it for the run. */
            for (int i = 0; i < 2; i++) {
                heap_caps_free(s_bounce[i]);
                s_bounce[i] = NULL;
            }
        }
        ESP_LOGI(TAG, "draw buffers in PSRAM: each flush goes to the i80 bus "
                      "in %d-line transfers of one descriptor%s, areas "
                      "rounded to %d-pixel spans (HW-15)",
                 dma_chunk_lines(span, DRAW_BYTES_PER_PIXEL, PSRAM_DMA_ALIGN),
                 s_bounce[0] ? " through internal RAM" : "",
                 PSRAM_DMA_ALIGN / DRAW_BYTES_PER_PIXEL);
    }
}

/* @req HW-283: false in an image without the 18-bit driver. */
static bool ili9488_over_spi(const panel_config_t *config)
{
#if CONFIG_BOARD_IO_DRIVER_ILI9488_SPI
    return config->bus == PANEL_BUS_SPI && strstr(config->controller, "9488");
#else
    (void) config;
    return false;
#endif
}

/* @req HW-193 @req HW-283: the 18-bit converter reads native RGB565 whatever the setup line says. */
static lv_color_format_t draw_format(const panel_config_t *config)
{
    return config->swap_bytes && !ili9488_over_spi(config) ? LV_COLOR_FORMAT_RGB565_SWAPPED : LV_COLOR_FORMAT_RGB565;
}

/* @req UI-127. LumiLang's frame draws two dirty areas as one when the pixels their union adds cost less than the band it
 * saves, by this board's CPU and bus. Partial buffers only: an e-paper panel redraws whole frames. */
#if CONFIG_IDF_TARGET_ARCH_XTENSA
#define JOIN_CPU BOARD_IO_CPU_XTENSA
#else
#define JOIN_CPU BOARD_IO_CPU_RISCV
#endif
static void start_area_join(const panel_config_t *config, int span)
{
    static const board_io_flush_bus_t buses[] = {
        [PANEL_BUS_SPI] = BOARD_IO_FLUSH_SPI, [PANEL_BUS_I80] = BOARD_IO_FLUSH_I80, [PANEL_BUS_RGB] = BOARD_IO_FLUSH_RGB,
        [PANEL_BUS_DSI] = BOARD_IO_FLUSH_DSI, [PANEL_BUS_QSPI] = BOARD_IO_FLUSH_QSPI,
    };
    board_io_flush_board_t board = {
        .bus = config->bus > 0 && (unsigned) config->bus < sizeof buses / sizeof buses[0] ? buses[config->bus]
             : BOARD_IO_FLUSH_SPI,   /* an unknown bus is priced as the slowest wire */
        .data_lines = config->data_width, .cpu = JOIN_CPU, .cpu_mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
        .overlapped = s_flush_async && draw_buffer_count(config, span) == 2,
    };
    if (ili9488_over_spi(config)) {   /* @req HW-283 */
        board.bus = BOARD_IO_FLUSH_SPI_18BIT;
    }
    uint32_t slack = board_io_join_slack_px(&board);
    lumilang_set_join_slack(slack);
    ESP_LOGI(TAG, "dirty areas join when their union adds under %u px a band saved", (unsigned) slack);
}

static esp_err_t start_draw_buffers(const panel_config_t *c, int span)
{
    /* @req HW-14
     *
     * Two partial buffers, draw_buffer_lines() each. Enough that LVGL can render one
     * while the other is in flight - the width was chosen for a board with no
     * PSRAM, where MALLOC_CAP_DMA can only be internal RAM.
     *
     * UPDATE: internal DMA RAM is tried first now that the LVGL pool left it
     * (alloc_lcd_buffers); the PSRAM text below is the logged fallback.
     *
     * On a board that has PSRAM it is the wrong choice of memory rather than
     * the wrong size: with octal PSRAM active, IDF reserves only a small pool
     * of internal RAM for MALLOC_CAP_DMA (32 KB measured on dlc35010r, a
     * 480-wide i80 panel, where two 40-line buffers need 76,800 bytes) - and
     * every byte of it is claimed before this ever asks. Found on real
     * hardware, 2026-09-03: this path had never booted outside PANEL_SIM,
     * which models neither the display nor the PSRAM allocator, so nothing
     * before a physical board could have caught it. `esp_lcd_panel_io_i80.c`
     * allocates its own transaction buffers the same way when PSRAM is
     * present - `MALLOC_CAP_8BIT | MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA` - so
     * this is the combination IDF's own driver already trusts for this bus,
     * not a guess. Falls back to internal-only where PSRAM is absent, which
     * is the board this sizing was originally written for.
     *
     * 64-byte alignment rather than heap_caps_malloc's default: an i80 bus
     * built over PSRAM derives its own DMA alignment from the GDMA channel
     * (esp_lcd_new_i80_bus -> gdma_get_alignment_constraints, stored as
     * bus->ext_mem_align) and esp_lcd_panel_io_i80.c refuses a color buffer
     * that undershoots it before ever touching the wire - loudly
     * (ESP_ERR_INVALID_ARG on the first flush), not by corrupting the panel.
     * Nothing here can read that private field, so 64 is used as a same
     * order-of-magnitude bound: ESP32-S3's GDMA-to-PSRAM alignment is a cache
     * line, 32 or 64 bytes depending on cache configuration, and an
     * over-aligned buffer still satisfies a smaller true requirement. If that
     * bound is ever wrong, the failure mode is the loud one above, not a
     * silent one. */
    void *b1 = NULL, *b2 = NULL;
    if (s_is_epd) {
        /* @req HW-23 @req UI-96. No i80 alignment to keep (HW-15). In PSRAM: the
         * whole-frame L8 buffer LVGL draws in FULL mode, and the 1 bpp frame
         * epd_panel.c bounces to the wire 1 KB at a time. Four inks pack into the two planes' room (width a multiple of 8). */
        bool rgb = s_ink != EPD_INK_BW || s_four_bit;   /* @req HW-251: inks are picked from RGB565 too */
        size_t buffer_bytes = rgb ? epd_frame_bytes_colour(c->width, c->height) : epd_frame_bytes(c->width, c->height);
        size_t packed = s_four_bit ? epd_frame_ink_bytes(c->width, c->height)
                                   : epd_frame_packed_bytes(c->width, c->height) * (s_ink != EPD_INK_BW ? 2 : 1);
        b1 = heap_caps_aligned_alloc(4, buffer_bytes + packed, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!b1) {
            ESP_LOGE(TAG, "no PSRAM for the epaper frames (%u bytes)", (unsigned) (buffer_bytes + packed));
            return ESP_ERR_NO_MEM;
        }
        s_epd_packed = (uint8_t *) b1 + buffer_bytes;
        if (rgb) {
            epd_frame_attach_colour(s_lv_disp, b1, buffer_bytes);
        } else {
            epd_frame_attach(s_lv_disp, b1, buffer_bytes);
        }
        s_desc = (panel_display_desc_t) {.buf = "full", .buf_mem = "psram", .bufs = 1};
    } else {
        esp_err_t lerr = alloc_lcd_buffers(c, span, &b1, &b2);
        if (lerr != ESP_OK) {
            return lerr;
        }
        start_area_join(c, span);
    }

    setup_psram_chunking(c, span, b1);
    if (!s_is_epd && board_io_even_windows(s_kind)) {   /* @req HW-68 */
        lv_display_add_event_cb(s_lv_disp, round_even, LV_EVENT_INVALIDATE_AREA, NULL);
        if ((c->width | c->height) & 1) {
            ESP_LOGW(TAG, "a %dx%d AMOLED: its last odd column or row cannot end a window", c->width, c->height);
        }
    }
    if (!s_is_epd) {
        ESP_RETURN_ON_FALSE(PANEL_SWAP_RGB565 || !c->swap_bytes, ESP_ERR_NOT_SUPPORTED, TAG, "swap_bytes needs PANEL_LVGL_SWAP_RGB565");   /* @req HW-193 */
        lv_display_set_color_format(s_lv_disp, draw_format(c));
    }
    return ESP_OK;
}

#if PANEL_HAS_XPT2046
static bool open_stmpe610(const panel_config_t *c, const board_io_touch_spi_bus_t *own_bus)
{
    bool across = board_io_touch_across(panel_touch_swapped(c), c->rotation_mount);   /* @req HW-191 */
    const board_io_touch_spi_t part = {
        .own_bus = own_bus, .chip_select = c->touch_cs, .x_max = across ? c->height : c->width, .y_max = across ? c->width : c->height,
        .swap_xy = c->swap_xy, .mirror_x = c->mirror_x, .mirror_y = c->mirror_y,
    };
    if (board_io_touch_open_spi(BOARD_IO_TOUCH_STMPE610, &part, &s_touch, NULL) != ESP_OK) {
        return false;
    }
    ESP_LOGW(TAG, "touch: STMPE610 on %s spi bus, cs %d, at the driver's fixed range, not fitted",
             own_bus ? "its own" : "the panel's", c->touch_cs);
    return true;
}

static bool open_xpt2046(const panel_config_t *c, const board_io_touch_spi_bus_t *own_bus)
{
    if (panel_xpt2046_open(c, own_bus, &s_touch) != ESP_OK) {
        return false;
    }
    s_touch_resistive = true;
    ESP_LOGI(TAG, "touch: XPT2046 on %s spi bus, cs %d", own_bus ? "its own" : "the panel's", c->touch_cs);
    return true;
}
#endif

/* @req HW-40 @req HW-66 @req HW-281. An SPI touch controller on the panel's bus or, with tsck, on its own: an STMPE610 when named, else the XPT2046,
 * mapped by the configuration's tcal (the board-settings test fits one that has none). */
static void open_spi_touch(const panel_config_t *c)
{
    if (c->touch_cs < 0) {
        return;
    }
#if PANEL_HAS_XPT2046
    const board_io_touch_spi_bus_t pins = {c->touch_sck, c->touch_mosi, c->touch_miso}, *own_bus = c->touch_sck >= 0 ? &pins : NULL;
    if (own_bus || c->bus == PANEL_BUS_SPI) {
        bool stmpe610 = board_io_touch_kind(c->touch_controller) == BOARD_IO_TOUCH_STMPE610;
        if (stmpe610 ? open_stmpe610(c, own_bus) : open_xpt2046(c, own_bus)) {
            return;
        }
    }
#endif
    ESP_LOGW(TAG, "touch on spi cs %d: this image drives no %s there - carrying on without it",
             c->touch_cs, c->touch_controller[0] ? c->touch_controller : "controller");
}

/* @req HW-10. The named controller first, then the others (board_io_touch_open_any). */
static void open_touch(const panel_config_t *c)
{
    if (c->touch_cs >= 0 || c->touch_sda < 0) {   /* an SPI touch is opened before LVGL (open_spi_touch) */
        return;
    }
    i2c_master_bus_handle_t bus = s_touch_bus = board_io_i2c_lease(c->touch_sda, c->touch_scl, BOARD_IO_I2C_UNFILTERED);
    if (!bus) {
        return;
    }
    /* The controller's frame, before the swap: upright at the mounting rotation (HW-70). esp_lcd_touch
     * mirrors against these maxima, then swaps; panel_rotation_start() sets the flags. The frame follows the swap
     * in force, the touch-only keys' (HW-191) included. */
    bool across = board_io_touch_across(panel_touch_swapped(c), c->rotation_mount);
    board_io_touch_t touch = {
        .x_max = across ? c->height : c->width,
        .y_max = across ? c->width  : c->height,
        .swap_xy = c->swap_xy, .mirror_x = c->mirror_x, .mirror_y = c->mirror_y,
        .reset_gpio = c->touch_rst >= 0 ? c->touch_rst : -1,
        .interrupt_gpio = c->touch_int >= 0 ? c->touch_int : -1,   /* @req HW-64: picks a GT911's address */
        .address = (uint16_t) c->touch_addr,
        .timeout_ms = BOARD_IO_I2C_TIMEOUT_MS,
        /* @req HW-67. A CH422G on the touch bus takes FT5x06 writes as its own output register. */
        .avoid_address = board_io_expander_lines_chip() && c->expander_bus[0] == c->touch_sda && c->expander_bus[1] == c->touch_scl
                             ? board_io_expander_claims(board_io_expander_kind(c->expander)) : 0,
    };
    /* @req HW-64. The board file's touch.freq_hz, as `thz`; 0 leaves each driver's default. */
    uint32_t clock_hz = c->touch_clock_hz > 0 ? (uint32_t) c->touch_clock_hz : 0;
    board_io_touch_kind_t found = board_io_touch_open_any(bus, board_io_touch_kind(c->touch_controller), &touch,
                                                          clock_hz, &s_touch);
    if (found != BOARD_IO_TOUCH_UNKNOWN) {
        /* A line stored before thz has none: the log says so, as the board file's clock no longer applies by id. */
        ESP_LOGI(TAG, "touch: %s on sda %d scl %d, clock %u Hz (0: the driver's default)", board_io_touch_name(found),
                 c->touch_sda, c->touch_scl, (unsigned) clock_hz);
        return;
    }
    ESP_LOGW(TAG, "no touch controller answered on sda %d scl %d - carrying on without it",
             c->touch_sda, c->touch_scl);
}

/* Level set before the pin turns output, so it never glitches. */
static void hold_pin(int gpio, int level, const char *why)
{
    power_hold_note(gpio);   /* @req PWR-2: the last deep sleep's latch off first, this one's on at the next */
    gpio_set_level(gpio, level);
    gpio_config_t output = {.pin_bit_mask = 1ULL << gpio, .mode = GPIO_MODE_OUTPUT};
    gpio_config(&output);
    ESP_LOGI(TAG, "%s: GPIO %d held %s", why, gpio, level ? "high" : "low");
}

/* @req HW-23 @req HW-83. The line's power enables (`pwr=`), then a board file's `hold:` (tools/boardgen.py). */
static void apply_board_holds(const panel_config_t *config)
{
    int pins[BOARD_IO_POWER_MAX], levels[BOARD_IO_POWER_MAX];
    int powered = board_io_power_parse(config->power_enable, pins, levels);
    for (int power_index = 0; power_index < powered; power_index++) {
        hold_pin(pins[power_index], levels[power_index], "power enable");
        epd_panel_note_power(pins[power_index], levels[power_index], true);   /* @req HW-133 */
    }
    for (const board_hold_t *h = BOARD_HOLDS; h->board; h++) {
        if (!strcmp(h->board, config->id)) {
            hold_pin(h->gpio, h->level, h->why);
            epd_panel_note_power(h->gpio, h->level, false);
        }
    }
    /* @req DEV-67: the sensors the line attaches and the board's own */
#if CONFIG_PANEL_SENSOR_ON_BOARD
    sensor_attach_board(panel_config_board_parts(config->id));
#endif
    sensor_attach_open(config->parts, BOARD_IO_PART_CHIPS, config->touch_sda, config->touch_scl);
    i2c_part_warn_undriven(config->parts);
#if CONFIG_PANEL_CLOCK_CHIP   /* else the board's parts would still be looked up for nothing */
    clock_chip_start(config->parts, panel_config_board_parts(config->id), config->touch_sda, config->touch_scl);   /* @req DEV-43 */
#endif
#if CONFIG_BOARD_IO_MOTION
    motion_sensor_open(config);   /* @req DEV-44 */
#endif
#if CONFIG_PANEL_SENSOR_PRESENCE
    presence_sensor_open(config);   /* @req DEV-71 */
#endif
#if CONFIG_PANEL_SENSOR_ADC_LIGHT
    _Static_assert(sizeof config->light_sensor / sizeof config->light_sensor[0] == ADC_LIGHT_FIELDS, "light= fills adc_light.h's fields");
    adc_light_start(config->light_sensor, config->power_enable);   /* @req DEV-69 */
#endif
#if CONFIG_BOARD_IO_COPROCESSOR_LINK
    coprocessor_readings_start(config->coprocessor_uart);   /* @req DEV-70 */
#endif
    panel_ports_start(config->id);   /* @req HW-58: what the board file lends plugins; opens nothing */
}

/* @req HW-70. panel_rotation.c's way to the controller: the swap first, since a mirror before it mirrors the
 * wrong axis. An ST7701 on rgb mirrors on its init bus; any other rgb driver copies each pixel on the CPU for both. */
static esp_err_t controller_turn(board_io_flip_t flip)
{
    const st7701_port_t *bus = st7701_bus();
    if (bus) {
        return board_io_st7701_mirror(bus, flip, s_cfg.bgr) ? ESP_OK : ESP_ERR_NOT_SUPPORTED;
    }
    esp_err_t swap = esp_lcd_panel_swap_xy(s_panel, flip.swap_xy);
    return swap != ESP_OK ? swap : esp_lcd_panel_mirror(s_panel, flip.mirror_x, flip.mirror_y);
}

/* @req HW-70. esp_lcd_touch applies these in software on the next sample, whatever the controller. */
static esp_err_t touch_turn(board_io_flip_t flip)
{
    esp_err_t swap = esp_lcd_touch_set_swap_xy(s_touch, flip.swap_xy);
    esp_err_t mirror_x = esp_lcd_touch_set_mirror_x(s_touch, flip.mirror_x);
    esp_err_t mirror_y = esp_lcd_touch_set_mirror_y(s_touch, flip.mirror_y);
    return swap != ESP_OK ? swap : mirror_x != ESP_OK ? mirror_x : mirror_y;
}

static esp_err_t register_write(uint8_t value)
{
    const st7701_port_t *bus = st7701_bus();
    if (bus) {
        const uint8_t step[] = {BOARD_IO_STEP(0x36, 0, value)};
        board_io_st7701_send(bus, step, sizeof step);
        return ESP_OK;
    }
    return esp_lcd_panel_io_tx_param(s_command_io, 0x36, &value, 1);
}

static esp_err_t store_rotation(int degrees, const char *rotate_by)
{
    s_cfg.rotation = degrees;
    strlcpy(s_cfg.rotate_by, rotate_by, sizeof s_cfg.rotate_by);
    return panel_config_store(&s_cfg);
}

#if SOC_MIPI_DSI_SUPPORTED
/* @req HW-95. Widened to whole strips, so every strip is copied whole and lands where it always does. */
static void strip_area(lv_event_t *event)
{
    const pixel_fix_frame_t *frame = panel_rotation_frame();
    if (!frame->columns_drawn) {
        return;
    }
    lv_area_t *area = lv_event_get_param(event);
    bool tall = frame->degrees % 180;
    int32_t *first = tall ? &area->y1 : &area->x1;
    int32_t *last = tall ? &area->y2 : &area->x2;
    *first = *first / PIXEL_STRIP_COLUMNS * PIXEL_STRIP_COLUMNS;
    *last = (*last / PIXEL_STRIP_COLUMNS + 1) * PIXEL_STRIP_COLUMNS - 1;
    *last = *last >= s_squeezed_lines ? s_squeezed_lines - 1 : *last;
}

/* @req HW-95. The logical width the PPA squeezes onto the glass's, or 0 where it cannot be set up. */
static int start_strips(const panel_config_t *config)
{
    int logical = pixel_strips_logical_width(config->width, config->pixel_aspect);
    int strips = (logical + PIXEL_STRIP_COLUMNS - 1) / PIXEL_STRIP_COLUMNS;
    s_strip_starts = heap_caps_malloc(sizeof *s_strip_starts * (size_t) (strips + 1), MALLOC_CAP_INTERNAL);
    uint8_t *sixteenths = heap_caps_malloc((size_t) strips, MALLOC_CAP_INTERNAL);
    for (int strip = 0; s_strip_starts && sixteenths && strip <= strips; strip++) {
        s_strip_starts[strip] = (uint16_t) pixel_strips_start(strip, logical, config->width);
        if (strip) {
            int in = logical - (strip - 1) * PIXEL_STRIP_COLUMNS;
            sixteenths[strip - 1] = (uint8_t) pixel_strips_sixteenths(in < PIXEL_STRIP_COLUMNS ? in : PIXEL_STRIP_COLUMNS,
                                                                      s_strip_starts[strip] - s_strip_starts[strip - 1]);
        }
    }
    if (s_strip_starts && sixteenths && board_io_dsi_copy_strips(s_strip_starts, sixteenths, strips)) {
        s_squeezed_lines = logical;
        lv_display_add_event_cb(s_lv_disp, strip_area, LV_EVENT_INVALIDATE_AREA, NULL);
        return logical;
    }
    heap_caps_free(s_strip_starts);
    heap_caps_free(sixteenths);
    s_strip_starts = NULL;
    return 0;
}
#endif

/* @req HW-95. What pxby comes to on this panel, said once: the rows (stretch) or columns (ppa) LVGL draws, else 0 for both. */
static void resolve_pixel_fix(const panel_config_t *config, int *stretched, int *squeezed)
{
    pixel_fix_panel_t glass = {.bus = s_is_epd ? "epd" : bus_name(config->bus), .pixel_aspect = config->pixel_aspect,
                               .width = config->width, .partial_buffers = !s_is_epd, .ppa_copy = s_copy_by_ppa};
    s_pixel_mode = pixel_fix_resolve(config->pixel_by, &glass, &s_pixel_why);
    *squeezed = 0;
#if SOC_MIPI_DSI_SUPPORTED
    if (s_pixel_mode == PIXEL_FIX_PPA) {
        *squeezed = start_strips(config);
        if (!*squeezed) {
            s_pixel_mode = PIXEL_FIX_OFF;
            s_pixel_why = "ppa";
        }
    }
#endif
    *stretched = s_pixel_mode == PIXEL_FIX_STRETCH ? row_stretch_logical_rows(config->height, config->pixel_aspect) : 0;
    if (s_pixel_why || s_pixel_mode != PIXEL_FIX_OFF) {
        ESP_LOGI(TAG, "pxa %d: pxby %s%s%s, LVGL draws %d rows by %d columns", config->pixel_aspect,
                 pixel_fix_name(s_pixel_mode), s_pixel_why ? ", not as asked: " : "", s_pixel_why ? s_pixel_why : "",
                 *stretched ? *stretched : config->height, *squeezed ? *squeezed : config->width);
    }
}

/* @req HW-70 @req UI-18. The stored rotation on the glass, once the display and touch are up. */
static void start_rotation(const panel_config_t *config, int span)
{
    if (!s_is_epd && config->bus != PANEL_BUS_RGB && !s_command_io) {
        s_command_io = s_io;
    }
    int stretched, squeezed;
    resolve_pixel_fix(config, &stretched, &squeezed);
    const st7701_port_t *st7701 = st7701_bus();
    panel_rotation_port_t port = {
        .stretch_rows = stretched,
        .squeeze_columns = squeezed,
        .display = s_lv_disp, .width = config->width, .height = config->height,
        .bus = s_is_epd ? "epd" : bus_name(config->bus),
        .wiring = {config->swap_xy, config->mirror_x, config->mirror_y},
        .touch_flipped = {config->touch_swap_axes, config->touch_mirror_x, config->touch_mirror_y},   /* @req HW-191 */
        .degrees = config->rotation, .mount = config->rotation_mount, .rotate_by = config->rotate_by,
        .flush_turns = !s_is_epd,
#if SOC_MIPI_DSI_SUPPORTED
        .copy_turn = config->bus == PANEL_BUS_DSI ? board_io_dsi_copy_turn : NULL,   /* @req HW-93 */
        .copy_by_ppa = s_copy_by_ppa,
#endif
        .buffer_bytes = (size_t) span * (size_t) draw_buffer_lines(config, span) * DRAW_BYTES_PER_PIXEL,
        .controller_turn = controller_turn,
        .driver_flag_only = config->bus == PANEL_BUS_RGB && !st7701,
        .mirrors_only = st7701 != NULL,
        .touch_turn = s_touch ? touch_turn : NULL,
        .register_write = s_command_io || st7701 ? register_write : NULL,
        .store = store_rotation,
    };
    panel_rotation_start(&port);
    if (config->madctl >= 0) {
        panel_orient_madctl((uint8_t) config->madctl);
    }
}

/* An SPI, QSPI, i80 or e-paper panel: its driver chosen (HW-65), its bus, its controller's init. */
static esp_err_t start_lcd(const panel_config_t *c, int span)
{
    choose_epd_ink(c);
    const board_io_screen_config_t config = screen_config(c, span);
    board_io_screen_t screen;
    ESP_RETURN_ON_ERROR(board_io_screen_open(&config, &screen), TAG, "the controller");
    s_kind = screen.kind;
    /* Kept for the transfer-done callback, which cannot be registered until LVGL has a display to be told about. @req HW-13 */
    s_io = screen.io;
    s_panel = screen.panel;
    return ESP_OK;
}

/* @req HW-90. A board whose panel changed under its name: the revision its touch bus confirms, once the expander has
 * let its touch out of reset, replaces the line's controller, link, timing and touch; with none, the line's, said.
 * The configuration to drive from here on: s_cfg. */
static const panel_config_t *pick_revision(void)
{
    const board_io_revisions_t *table = board_io_revisions(s_cfg.id);
    i2c_master_bus_handle_t bus = table ? board_io_i2c_lease(s_cfg.touch_sda, s_cfg.touch_scl, BOARD_IO_I2C_UNFILTERED) : NULL;
    if (!bus) {
        return &s_cfg;
    }
    vTaskDelay(pdMS_TO_TICKS(table->settle_ms));
    board_io_revision_bus_t asker = board_io_i2c_revision_asker(bus);
    const board_io_revision_t *found = board_io_revision_pick(table, &asker);
    if (!found) {
        ESP_LOGE(TAG, "%s: none of its %d panel revisions answered on sda %d scl %d - driving the line's %s",
                 s_cfg.id, table->count, s_cfg.touch_sda, s_cfg.touch_scl, s_cfg.controller);
        return &s_cfg;
    }
    strlcpy(s_cfg.controller, found->controller, sizeof s_cfg.controller);
    strlcpy(s_cfg.touch_controller, found->touch, sizeof s_cfg.touch_controller);
    s_cfg.touch_addr = found->touch_address;
    s_cfg.touch_int = -1;
    s_cfg.dsi_lane_mbps = found->lane_mbps;
    s_cfg.rgb.pclk_hz = found->pclk_hz;
    s_cfg.rgb.hpw = found->hsync_pulse;
    s_cfg.rgb.hbp = found->hsync_back;
    s_cfg.rgb.hfp = found->hsync_front;
    s_cfg.rgb.vpw = found->vsync_pulse;
    s_cfg.rgb.vbp = found->vsync_back;
    s_cfg.rgb.vfp = found->vsync_front;
    if (found->hold_low_gpio >= 0) {
        hold_pin(found->hold_low_gpio, 0, "this revision's touch INT, which a pull-up blocks");
    }
    ESP_LOGI(TAG, "%s: revision \"%s\" (0x%02x answered): %s, %d Mbps a lane, dpi %d Hz, touch %s at 0x%02x",
             s_cfg.id, found->name, found->probe_address, found->controller, found->lane_mbps, found->pclk_hz,
             found->touch, found->touch_address);
    return &s_cfg;
}

/* The expander's rails (HW-67), then the backlight pin driven dark until there is something to show. */
static esp_err_t rails_up(const panel_config_t *c)
{
#if CONFIG_BOARD_IO_PMIC_PANEL
    board_io_pmic_release_lines(c->parts, c->touch_sda, c->touch_scl);   /* @req HW-285 */
#endif
    ESP_RETURN_ON_ERROR(expander_start(c), TAG, "the io expander");
#if CONFIG_BOARD_IO_PMIC_PANEL
    /* @req HW-285. After the expander, before the panel's reset: a panel's supply enable may be a rail. */
    ESP_RETURN_ON_ERROR(board_io_pmic_start(c->parts, c->touch_sda, c->touch_scl), TAG, "the panel's power chip");
#endif
    int bl = c->sig[panel_backlight_slot(c->bus)];
    board_io_backlight_wiring_t wiring = {.kind = board_io_panel_kind(c->controller), .pin = bl, .pwm_hz = c->backlight_pwm_hz,
                                          .expander = c->expander[0] && c->expander_pins[BOARD_IO_EXPANDER_BACKLIGHT] >= 0};
    board_io_backlight_path_t path = board_io_backlight_path(&wiring);
    s_backlight_command = path == BOARD_IO_BACKLIGHT_COMMAND;
    s_backlight_dims = s_backlight_command;
#if BOARD_IO_EXPANDER_HELPER
    s_backlight_dims = s_backlight_dims || board_io_expander_lines_dims();   /* @req HW-161 */
#endif
    if (bl >= 0) {
        gpio_config_t g = {.pin_bit_mask = 1ULL << bl, .mode = GPIO_MODE_OUTPUT};
        gpio_config(&g);
        panel_display_backlight(false);
        s_backlight_dims = s_backlight_dims || (path == BOARD_IO_BACKLIGHT_PWM && board_io_backlight_start(bl, c->backlight_pwm_hz, c->backlight_active_low));
    }
    if (c->backlight_pwm_hz > 0 && !s_backlight_dims) {
        ESP_LOGW(TAG, "backlight PWM of %d Hz refused: the backlight only switches", c->backlight_pwm_hz);
    }
    return ESP_OK;
}

esp_err_t panel_display_start(const panel_config_t *c)
{
    s_cfg = *c;
    apply_board_holds(c);
    /* @req UI-18. The wider
     * dimension, because a live 90/270 rotation can make either one the
     * logical width and every buffer below is sized once, here, for the
     * life of the board. */
    int span = c->width > c->height ? c->width : c->height;

    /* Settles #77/#52's open premise on the one bench that matters: no lab
     * boots this chip's real octal PSRAM, so every widget-pool ceiling this
     * project has measured so far (41/45/60/66 widgets, the CAP-1 costs
     * table, #77's 192 KB target) was measured against CONFIG_LV_MEM_SIZE_
     * KILOBYTES - LVGL's own Kconfig default, never deliberately set here -
     * on a board boards/dlc35010r.yml says has 8 MB of PSRAM behind an
     * efuse read nobody has confirmed with a boot. esp_psram_get_size()
     * returns 0 both when this build has no SPIRAM support compiled in and
     * when the chip answered nothing in the mode asked - probe/main/
     * probe_main.c hit the same ambiguity and the fix is the same: print the
     * mode and the efuse-derived expectation alongside the measurement
     * rather than trusting a bare zero. Nothing here decides whether the
     * pool should move into PSRAM - it only tells the next reader whether
     * that question is still worth asking on this board. */
    ESP_LOGI(TAG, "psram: %u KB free of %u KB total (mode=%s), "
                  "lv pool %d KB",
             (unsigned) (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
#if CONFIG_SPIRAM
             (unsigned) (esp_psram_get_size() / 1024),
#if CONFIG_SPIRAM_MODE_OCT
             "oct",
#else
             "quad",
#endif
#else
             0u, "disabled",
#endif
#ifdef CONFIG_PANEL_LVGL_POOL_SIZE
             (CONFIG_PANEL_LVGL_POOL_SIZE / 1024)
#else
             -1
#endif
             );

    /* @req HW-11. The shape reaches the renderer before anything is laid out, here because the host tier
     * (plugin/host/board/) answers this same entry point; panel_shape() says so when the board stated none. */
    LUMILANG_SCREEN_SET(shape, panel_shape(c));

    esp_err_t rails = rails_up(c);
    if (rails != ESP_OK) {
        return rails;
    }
    c = pick_revision();

    if (c->bus == PANEL_BUS_RGB) {
#if SOC_LCD_RGB_SUPPORTED
        esp_err_t r = start_rgb(c);
        if (r != ESP_OK) {
            return r;
        }
#else
        /* Not a property of this build - a property of the die. The classic
         * ESP32 has no LCD_CAM peripheral at all, so there is nothing here to
         * enable and nothing to work around. */
        ESP_LOGE(TAG, "this configuration is an rgb panel and this chip has no "
                      "rgb peripheral to drive one with");
        return ESP_ERR_NOT_SUPPORTED;
#endif
    } else if (c->bus == PANEL_BUS_DSI) {
#if SOC_MIPI_DSI_SUPPORTED
        esp_err_t r = start_dsi(c);
        if (r != ESP_OK) {
            return r;
        }
#else
        ESP_LOGE(TAG, "this configuration is a MIPI-DSI panel and this chip has no DSI");
        return ESP_ERR_NOT_SUPPORTED;
#endif
    } else {
        ESP_RETURN_ON_ERROR(start_lcd(c, span), TAG, "the panel");
    }

    open_spi_touch(c);      /* @req HW-40: before LVGL - its first-boot taps draw on the bare panel */
    lv_init();
    s_lv_disp = lv_display_create(c->width, c->height);
    lv_display_set_flush_cb(s_lv_disp, s_is_epd ? flush_epd : flush);

    register_flush_done_callbacks();
    /* @req UI-17. What a redraw costs, measured where LVGL brackets one. */
    lv_display_add_event_cb(s_lv_disp, panel_input_refresh_start, LV_EVENT_REFR_START, NULL);
    lv_display_add_event_cb(s_lv_disp, panel_input_refresh_ready, LV_EVENT_REFR_READY, NULL);

    esp_err_t berr = start_draw_buffers(c, span);
    if (berr != ESP_OK) {
        return berr;
    }

    open_touch(c);
    if (s_touch) {
        panel_input_start(s_touch, s_touch_bus, s_touch_resistive);
    }

    start_rotation(c, span);
    lv_tick_set_cb(tick_ms);

    ESP_LOGI(TAG, "panel up: %dx%d, touch %s", c->width, c->height,
             s_touch ? "yes" : "no");
    return ESP_OK;
}

void panel_display_none(const panel_config_t *c)
{
    if (!s_cfg.width) {   /* panel_display_start() did not run */
        s_cfg = *c;
        apply_board_holds(c);
        choose_epd_ink(c);
    }
    if (!s_lv_disp) {
        lv_init();
        s_lv_disp = lv_display_create(c->width, c->height);
    }
    lv_tick_set_cb(tick_ms);
}
