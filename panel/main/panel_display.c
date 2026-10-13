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
#include "esp_lcd_ili9341.h"
#include "esp_lcd_ili9488.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "epd_panel.h"
#include "board_hold.h"
#include "panel_env.h"
#include "panel_i2c.h"
#include "esp_lcd_touch.h"
#include "esp_lcd_gc9a01.h"
#include "esp_lcd_touch_cst816s.h"
#include "esp_lcd_touch_ft5x06.h"
#include "esp_lcd_touch_gt911.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "soc/soc_caps.h"
#if CONFIG_SPIRAM
#include "esp_psram.h"
#endif
#if SOC_LCD_RGB_SUPPORTED
#include "esp_lcd_panel_rgb.h"
#endif
#if SOC_MIPI_DSI_SUPPORTED
#include "esp_lcd_ek79007.h"
#include "esp_cache.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_ldo_regulator.h"
#endif
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"

#include "dma_chunk.h"
#include "epd_frame.h"
#include "esp_err.h"
#include "lumilang.h"
#include "lumilang_input.h"
#include "gesture.h"
#include "input_stats.h"
#include "panel_st7701.h"
#include "panel_xpt2046.h"
#include "panel.h"

static const char *TAG = "disp";

static esp_lcd_panel_handle_t s_panel;
static esp_lcd_touch_handle_t s_touch;
static i2c_master_bus_handle_t s_touch_bus;
static lv_display_t          *s_lv_disp;
static panel_config_t         s_cfg;
/* Kept because the transfer-done callback is registered on it, and because
 * whether there is one at all is what tells a queued bus apart from a
 * framebuffer. NULL on an rgb bus, which has no command channel. */
static esp_lcd_panel_io_handle_t s_io;

static uint32_t now_ms(void)
{
    return (uint32_t) (esp_timer_get_time() / 1000);
}

void panel_display_backlight(bool on)
{
    int pin = s_cfg.sig[panel_backlight_slot(s_cfg.bus)];
    if (pin < 0) {
        return;
    }
    gpio_set_level(pin, s_cfg.backlight_active_low ? !on : on);
}

/* -------------------------------------------------------- the instrument ---
 *
 * @req UI-17
 *
 * Three watermarks and three counters, because the board this was written for
 * is the only machine that can say whether any of it worked: the emulator
 * builds `board_qemu.c` and has neither this panel nor this touch controller,
 * so no lab reproduces the fault and none can confirm the fix. Rather than ask
 * for another diagnostic flash, the shipping image carries the measurement.
 *
 * What each one answers:
 *   poll_gap  the longest a finger went unsampled. This is the number the fix
 *             is about, and after it, it should stay at the poll period even
 *             while the numbers below spike.
 *   read_gap  the longest LVGL went without asking us for a sample. Before the
 *             fix this and poll_gap were the same number by construction.
 *   refr      the longest single refresh cycle, start to finish, which is what
 *             used to open the window read_gap measures.
 *   flushes   how many transfers the hardware has reported finished. A number
 *             that stays at zero on a panel that is visibly drawing means the
 *             completion callback is not arriving and the display is running
 *             on the fallback, which is the one failure of the flush fix that
 *             would otherwise be invisible.
 *
 * The cost is two `esp_timer_get_time()` calls per touch poll (100 a second),
 * two per refresh cycle, one per LVGL read and an increment per transfer: on
 * an S3 that is a few microseconds a second and about forty bytes of BSS. The
 * report is one line every INSTR_REPORT_MS, and only when a watermark actually
 * moved, so a panel nobody is touching prints it once and then goes quiet. */
#define INSTR_REPORT_MS 30000

/* The board whose measured quirks (gamma, touch clock) this file applies by name. */
#define WS_P4_7B "waveshare-p4-7b"

/* The six sync fields rgb and DPI timings name alike. */
#define SYNC_TIMING(c)                                                              \
    .hsync_pulse_width = (uint32_t) (c)->rgb.hpw, .hsync_back_porch = (uint32_t) (c)->rgb.hbp, \
    .hsync_front_porch = (uint32_t) (c)->rgb.hfp, .vsync_pulse_width = (uint32_t) (c)->rgb.vpw, \
    .vsync_back_porch = (uint32_t) (c)->rgb.vbp, .vsync_front_porch = (uint32_t) (c)->rgb.vfp


static uint32_t s_worst_poll_gap, s_worst_read_gap, s_worst_refr;
static uint32_t s_edges_queued, s_edges_dropped;
static uint32_t s_refr_begin;
static volatile uint32_t s_flushes;      /* written from the transfer ISR */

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

static void note_worst(uint32_t *worst, uint32_t v)
{
    if (v > *worst) {
        *worst = v;
    }
}

/* --------------------------------------------- the drag's way to the glass ---
 *
 * @req UI-90
 *
 * UI-17's watermarks say the worst that ever happened, not how far the glass
 * trails a finger while frames are steady. So a drag move is stamped at each
 * step: `sample` (touch_task, when the live point moves), `read` (touch_read),
 * `written` (lumilang's drag probe, after the write and repaint), `refresh`
 * (REFR_START of the next refresh) and `done` (the transfer-done of that
 * refresh's last flush). requirements/UI-90.md says why those end points. */

/* Only the newest written move waits for a refresh: an older one it overtook
 * was never on the glass. A refresh that drew nothing drops it, and a point
 * off the edge ring has no stamp. Everything below except the poll histogram
 * is written and reported on the LVGL task alone, so it needs no lock; the
 * report (panel_input_report) runs there too, from ctrl_service, and does
 * no work on touch_task's stack. tools/stackbound.py holds both bounds. */
#define LAT_RING  64    /* moves in the latency window */
#define COST_RING 64    /* drag writes in the cost window */

/* Shared by the touch latch below and the poll histogram here. */
static portMUX_TYPE s_latch = portMUX_INITIALIZER_UNLOCKED;
static TaskHandle_t s_touch_task;
/* @req UI-90 @req DEV-21. tools/stackbound.py bounds touch_task's deepest call at
 * 2,896 bytes with the interrupt frame, the coprocessor area and the end-of-stack
 * guard counted (stackbound.json): an I2C error logged through the console,
 * the mqtt log hook and the UART driver. 3 kB left it 176 bytes; 4 kB leaves
 * the 25% the check holds every build to. */
#define TOUCH_STACK 4096

static uint32_t now_us(void)
{
    return (uint32_t) esp_timer_get_time();
}

/* One clock read, as both: microseconds returned, milliseconds in `*ms`. */
static uint32_t stamp_us(uint32_t *ms)
{
    int64_t t = esp_timer_get_time();
    *ms = (uint32_t) (t / 1000);
    return (uint32_t) t;
}

typedef struct {
    uint32_t sample, read, written, refr;   /* us stamps of one move */
} lat_move_t;

/* LVGL task only. `pend` is written and not yet drawn; `rend` is drawn by
 * the refresh in progress, or sent and waiting for its last transfer. */
static lat_move_t s_pend, s_rend;
static bool       s_pend_on;
static enum { LAT_IDLE, LAT_DRAWING, LAT_SENT } s_rend_state;
static uint32_t   s_rend_flush, s_flush_sent, s_refr_us;
static bool       s_refr_fresh;     /* a refresh began and has not flushed yet */
/* Whole flushes finished, and when the last one did: written from the ISR. */
static uint32_t   s_flush_done, s_flush_done_us;

/* What the last LVGL read handed over, for the drag probe. LVGL task only. */
static uint32_t s_rd_sample, s_rd_us, s_probe_us, s_drag_last;
static bool     s_rd_down, s_drag_on;

/* Counted by the LVGL task, taken and cleared by the report on it. */
typedef struct {
    uint32_t moves, writes, refr, shown, st_n, drag_us;
    uint32_t st[4];   /* us sums: sample->read, read->written, ->refresh, ->done */
} input_win_t;
static input_win_t   s_win;
static uint16_t      s_lat_v[LAT_RING], s_cost_v[COST_RING];
static istat_ring_t  s_lat  = {s_lat_v, LAT_RING, 0, 0};
static istat_ring_t  s_cost = {s_cost_v, COST_RING, 0, 0};
static istat_hist_t  s_read_hist;   /* LVGL task only */
static istat_hist_t  s_poll_hist;   /* touch task adds, report takes: under s_latch */
static panel_input_t s_input;       /* the last report's figures; LVGL task */

/* Bytes of stack `t` has never touched, or 0 with no such task. */
static uint16_t stack_left(TaskHandle_t t)
{
    return t ? istat_sat16(uxTaskGetStackHighWaterMark(t)) : 0;
}

void panel_input_read(panel_input_t *out)
{
    if (out) {
        *out = s_input;
        out->stk_touch = stack_left(s_touch_task);
        out->stk_ui    = stack_left(xTaskGetHandle("lvgl"));
    }
}

/* A whole flush is on the glass, and LVGL may have its buffer back. From
 * the transfer ISR, or straight after a flush that was finished when it
 * returned. lv_display_flush_ready() is ISR-safe (see flush_done() below), and
 * so is reading esp_timer. */
static void flush_back(lv_display_t *d)
{
    s_flush_done_us = now_us();
    __atomic_store_n(&s_flush_done, s_flush_done + 1, __ATOMIC_RELEASE);
    lv_display_flush_ready(d);
}

/* Closes the move in flight once its last transfer is done. Every flush
 * settles first, so the done stamp read here is still that transfer's. */
static void lat_settle(void)
{
    if (s_rend_state != LAT_SENT ||
        (int32_t) (__atomic_load_n(&s_flush_done, __ATOMIC_ACQUIRE) - s_rend_flush) < 0) {
        return;
    }
    const lat_move_t *m = &s_rend;
    uint32_t end = s_flush_done_us;
    s_win.st[0] += m->read - m->sample;
    s_win.st[1] += m->written - m->read;
    s_win.st[2] += m->refr - m->written;
    s_win.st[3] += end - m->refr;
    s_win.st_n++;
    istat_ring_push(&s_lat, (end - m->sample + 500) / 1000);
    s_rend_state = LAT_IDLE;
}

/* The refresh that began has something to draw: the written move goes with
 * it, and a drag in progress counts the refresh. */
static void lat_refresh_draws(void)
{
    bool shown = s_pend_on && s_rend_state == LAT_IDLE;
    if (shown) {
        s_rend = s_pend;
        s_rend.refr = s_refr_us;
        s_rend_state = LAT_DRAWING;
        s_pend_on = false;
    }
    if (s_drag_on) {
        s_win.refr++;
        s_win.shown += shown;
    }
}

/* Every flush, LVGL task, before anything is queued on the bus. */
static void lat_flush_begin(lv_display_t *d)
{
    lat_settle();
    s_flush_sent++;
    if (s_refr_fresh) {
        s_refr_fresh = false;
        lat_refresh_draws();
    }
    if (s_rend_state == LAT_DRAWING && lv_display_flush_is_last(d)) {
        s_rend_state = LAT_SENT;
        s_rend_flush = s_flush_sent;
    }
}

/* lumilang's drag probe (lumilang.h): times the write, and leaves a move that
 * changed a value waiting for the refresh that will draw it. */
static void drag_probe(bool after, bool moved)
{
    uint32_t us = now_us();
    if (!after) {
        s_probe_us = us;
        return;
    }
    if (moved && s_rd_sample) {
        s_pend = (lat_move_t) {s_rd_sample, s_rd_us, us, 0};
        s_pend_on = true;
    }
    istat_ring_push(&s_cost, us - s_probe_us);
    s_win.writes++;
    s_win.moves += moved;
    if (s_drag_on) {
        s_win.drag_us += us - s_drag_last;
    }
    if (s_rd_down) {
        s_drag_on = true;
        s_drag_last = us;
    }
}

static void on_refr_start(lv_event_t *e)
{
    (void) e;
    s_refr_begin = now_ms();
    lat_settle();   /* @req UI-90 */
    s_refr_us = now_us();
    s_refr_fresh = true;
}

static void on_refr_ready(lv_event_t *e)
{
    (void) e;
    note_worst(&s_worst_refr, now_ms() - s_refr_begin);
    /* @req UI-90. Nothing was flushed: the written move changed no pixel. */
    if (s_refr_fresh) {
        s_refr_fresh = false;
        s_pend_on = false;
    }
    if (s_rend_state == LAT_DRAWING) {
        s_rend_state = LAT_IDLE;
    }
}

/* @req UI-21. The same four numbers the log line below prints, handed to a
 * caller that is not reading a UART. See panel.h for why this is a snapshot
 * and why nothing here resets anything. */
void panel_perf_read(panel_perf_t *out)
{
    if (!out) {
        return;
    }
    out->refr_ms     = s_worst_refr;
    out->poll_gap_ms = s_worst_poll_gap;
    out->read_gap_ms = s_worst_read_gap;
    out->flushes     = s_flushes;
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
    s_flushes++;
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

#if PANEL_EPD_COLOUR
static bool s_variant_chosen;   /* the tri-colour driver runs because EPDVARIANT chose it */
#endif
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
    s_flushes++;
    flush_back((lv_display_t *) user_data);
}

static bool s_flush_async;
/* @req HW-23. Set once by start_panel_driver(); every other site reads this, never re-derives it. */
static bool s_is_epd;

/* @req HW-23. The e-paper controllers epd_panel.c drives (boards/nm-epd-420.yml, boards/trmnl-og-75.yml). */
static bool controller_is_epd(const panel_config_t *c)
{
    return c->bus == PANEL_BUS_SPI && (strstr(c->controller, "SSD1683") || strstr(c->controller, "UC8179"));
}

bool panel_display_is_epd(void)
{
    return s_is_epd;
}

/* @req HW-46. "SSD1683:bwy" in the controller string (a board file's `color_mode`, via boardnvs and boardgen). */
#if PANEL_EPD_COLOUR
static epd_ink_t s_ink;
#else
#define s_ink EPD_INK_BW
#endif

const char *panel_display_epd_palette(void)
{
    return s_ink == EPD_INK_RED ? "bwr" : s_ink == EPD_INK_YELLOW ? "bwy" : NULL;
}

/* What the draw-buffer and RGB setup below settled on. @req DEV-28 */
static panel_display_desc_t s_desc;

static const char *bus_name(panel_bus_t b)
{
    return b == PANEL_BUS_SPI ? "spi" : b == PANEL_BUS_RGB ? "rgb" : b == PANEL_BUS_DSI ? "dsi" : "i80";
}

void panel_display_describe(panel_display_desc_t *out)
{
    *out = s_desc;
    out->ctrl = s_cfg.controller;
    out->bus = bus_name(s_cfg.bus);
    /* esp_lcd_ili9488 converts each RGB565 pixel to RGB666 on its way out. */
    bool rgb666 = !s_is_epd && strstr(s_cfg.controller, "9488");
    out->wire = s_is_epd ? "bw" : rgb666 ? "rgb666" : "rgb565";
    out->bits = s_is_epd ? 1 : rgb666 ? 18 : 16;
    out->epd_partials = s_is_epd && s_panel ? epd_panel_partials(s_panel) : 0;
}

/* @req HW-39 */
void panel_display_full_next(void)
{
    if (s_is_epd && s_panel) {
        epd_panel_full_next(s_panel);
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
    esp_lcd_panel_draw_bitmap(s_panel, a->x1, a->y1, a->x2 + 1, a->y2 + 1, px);
    if (!s_flush_async) {
        flush_back(d);
    }
}

static void flush(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    lat_flush_begin(d);   /* @req UI-90 */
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
                esp_lcd_panel_draw_bitmap(s_panel, a->x1, a->y1 + y, a->x2 + 1,
                                          a->y1 + y + rows, src);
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
        esp_lcd_panel_draw_bitmap(s_panel, a->x1, a->y1, a->x2 + 1, a->y2 + 1,
                                  px);
        flush_back(d);
        return;
    }
    flush_whole(d, a, px);
}

static uint8_t *s_epd_packed;   /* the 1 bpp frame epd_frame_pack() fills, in PSRAM after LVGL's L8 buffer;
                                 * tri-colour: the black plane then the colour plane after LVGL's RGB565 buffer */

/* @req HW-23. The EPD flush path, not the LCD one above: cut_fits()/DMA-chunk
 * math exists for an i80/PSRAM alignment problem (HW-15) this SPI,
 * single-buffer display does not have. LVGL runs LV_DISPLAY_RENDER_MODE_FULL
 * for this controller, so this is called once per redraw, whole screen.
 * draw_bitmap() starts the refresh itself (epd_panel.c); epd_refresh_done() -
 * not this function - tells LVGL when it actually finished. */
static void flush_epd(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    lat_flush_begin(d);   /* @req UI-90 */
    int w = lv_area_get_width(a), h = lv_area_get_height(a);
    if (s_ink != EPD_INK_BW) {   /* @req UI-102 */
        uint32_t other = epd_frame_pack_colour(px, w, h, s_ink, s_epd_packed, s_epd_packed + epd_frame_packed_bytes(w, h));
        if (other) {
            ESP_LOGW(TAG, "epd: %u pixels not in the palette, packed as black or white", (unsigned) other);
        }
        flush_whole(d, a, s_epd_packed);
        return;
    }
    uint32_t grey = epd_frame_pack(px, w, h, s_epd_packed);
    if (grey) {   /* @req UI-96 */
        ESP_LOGW(TAG, "epd: %u pixels neither black nor white, packed at %d", (unsigned) grey, EPD_FRAME_MID);
    }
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

/* ------------------------------------------------------------- the touch ---
 *
 * @req UI-17 begin
 *
 * This controller has no usable interrupt. `boards/dlc35010r.yml` records why
 * - INT reaches GPIO0 only through R35, which is not fitted - so the part is
 * marked `poll_only` and `int_gpio_num` is -1 on purpose. Something has to ask
 * it, on a clock, and the question is which thread does the asking.
 *
 * It used to be LVGL's. `touch_read()` was the indev read callback, so the
 * controller was read from inside `lv_timer_handler()` - the same call that
 * renders every dirty area of a redraw and blocks on every flush. A refresh
 * that takes 200 ms is 200 ms in which the read timer, however short its
 * period, is not run and the controller is not asked anything at all. A tap
 * whose press and release both land in that window leaves no trace: by the
 * time anyone looks, the finger is gone and the FT6236 reports no contact.
 * That is the missed tap, and the same window is the lag.
 *
 * So the sampling moves off the UI thread onto a task of its own, at a higher
 * priority and on the other core, and what it finds is *latched*. The press
 * and release edges go into a small ring; the read callback drains the ring
 * before it reports anything live. A tap that happened entirely inside a
 * redraw is therefore still delivered - as a press at the point and a release
 * after it, in that order, which is what the recogniser in `gesture.c`
 * requires and what LVGL needs to raise a click.
 *
 * Three things this is deliberately not:
 *
 *  - **Not an interrupt.** There is no wire. Any design that leans on one is
 *    a design for a board other than this one.
 *  - **Not a second reader.** `esp_lcd_touch_read_data()` is called from this
 *    task and from nowhere else. The read callback touches only the ring, so
 *    `s_touch` and the I2C bus under it have exactly one driver, which is a
 *    stronger guarantee than the code had before.
 *  - **Not a queue of samples.** Only the *edges* are buffered, eight of them,
 *    not the whole stroke. Replaying a stroke's worth of intermediate points
 *    into a recogniser after the fact would let a stale drag act on a screen
 *    that has since changed, and an unbounded queue is a backlog that outlives
 *    the gesture that made it. Motion is read live instead, which means a drag
 *    that spans a redraw arrives as a jump rather than a curve - the same as
 *    before this change, and a limit worth stating rather than hiding. What is
 *    fixed is the thing that was actually lost: the edges.
 *
 * Delivering the backlog uses LVGL's own `continue_reading`, which exists for
 * exactly this - a driver with buffered events asking to be read again in the
 * same pass. So a latched tap becomes press-then-release inside one
 * `lv_indev_read()` rather than a press now and a release one period later,
 * and a press is never left standing long enough to become a long press.
 *
 * `data->timestamp` is left at zero for LVGL to fill in with `lv_tick_get()`:
 * the `esp_timer` milliseconds (tick_ms() below) that `panel_gesture.c` also
 * falls back to, so both read the time of the read, not of the sample. */
#define TOUCH_RING 8

typedef struct {
    int32_t  x, y;
    bool     down;
} touch_edge_t;

static touch_edge_t  s_ring[TOUCH_RING];
static uint8_t       s_ring_head, s_ring_tail;
static int32_t       s_live_x, s_live_y;
static bool          s_live_down;
static uint32_t      s_live_us;   /* when the live point last moved; @req UI-90 */

/* The watermark line. One line, and only when something moved. @req UI-17 */
static void report_watermarks(void)
{
    static uint32_t seen[6];
    uint32_t now[6] = {s_worst_poll_gap, s_worst_read_gap, s_worst_refr,
                       s_flushes, s_edges_queued, s_edges_dropped};
    if (!memcmp(now, seen, sizeof now)) {
        return;
    }
    memcpy(seen, now, sizeof now);
    ESP_LOGI(TAG, "input: polled every %u ms at worst (asked for %d), "
                  "lvgl read it every %u ms at worst, longest redraw %u "
                  "ms, %u transfers reported done, %u edges latched, "
                  "%u dropped",
             (unsigned) now[0], GEST_SAMPLE_MS, (unsigned) now[1],
             (unsigned) now[2], (unsigned) now[3], (unsigned) now[4],
             (unsigned) now[5]);
}

/* Mean of `n` sums of microseconds, in whole milliseconds. */
static uint16_t mean_ms(uint32_t sum_us, uint32_t n)
{
    return istat_sat16((sum_us / n + 500) / 1000);
}

/* The counted window's figures into `in`, the window cleared. A window with
 * no drag in it keeps the last one that had one. */
static void take_window(panel_input_t *in)
{
    if (s_win.st_n) {
        in->st_read  = mean_ms(s_win.st[0], s_win.st_n);
        in->st_write = mean_ms(s_win.st[1], s_win.st_n);
        in->st_wait  = mean_ms(s_win.st[2], s_win.st_n);
        in->st_draw  = mean_ms(s_win.st[3], s_win.st_n);
    }
    if (s_win.writes) {
        in->moves_s    = istat_per_s(s_win.moves, s_win.drag_us);
        in->writes_s   = istat_per_s(s_win.writes, s_win.drag_us);
        in->drag_refr  = istat_sat16(s_win.refr);
        in->drag_shown = istat_sat16(s_win.shown);
    }
    memset(&s_win, 0, sizeof s_win);
}

/* @req UI-90. Every CTRL_HEALTH_LOG_MS, on the LVGL task (ctrl_service), the
 * only task that writes what this reads - so no copies and no scratch: the
 * percentiles are selected in place (input_stats.h), and only the poll
 * histogram, which touch_task writes, is read under the latch. */
void panel_input_report(void)
{
    if (!s_touch_task) {
        return;
    }
    report_watermarks();
    panel_input_t in = s_input;
    taskENTER_CRITICAL(&s_latch);
    in.poll_p50 = istat_hist_pct(&s_poll_hist, 50);
    in.poll_p95 = istat_hist_pct(&s_poll_hist, 95);
    memset(&s_poll_hist, 0, sizeof s_poll_hist);
    taskEXIT_CRITICAL(&s_latch);
    in.read_p50 = istat_hist_pct(&s_read_hist, 50);
    in.read_p95 = istat_hist_pct(&s_read_hist, 95);
    memset(&s_read_hist, 0, sizeof s_read_hist);

    istat_pcts_t l = istat_ring_pcts(&s_lat), c = istat_ring_pcts(&s_cost);
    in.lat_n    = s_lat.count;
    in.lat_p50  = l.p50;
    in.lat_p95  = l.p95;
    in.lat_max  = l.max;
    in.cost_p50 = c.p50;
    in.cost_p95 = c.p95;
    take_window(&in);
    s_input = in;
}

static void touch_task(void *arg)
{
    (void) arg;
    TickType_t next = xTaskGetTickCount();
    uint32_t last = now_ms();
    lumilang_set_drag_probe(drag_probe);   /* @req UI-90 */

    /* @req UI-90. Nothing but the sample: a timestamp, the latch, two
     * counters. Every report is on the LVGL task (panel_input_report). */
    for (;;) {
        xTaskDelayUntil(&next, pdMS_TO_TICKS(GEST_SAMPLE_MS));

        uint16_t x[1], y[1];
        uint8_t  count = 0;
        panel_i2c_note(s_touch_bus, esp_lcd_touch_read_data(s_touch));   /* @req HW-48 */
        bool down = esp_lcd_touch_get_coordinates(s_touch, x, y, NULL, &count, 1)
                    && count;

        uint32_t t, stamp = stamp_us(&t);
        uint32_t gap = t - last;
        note_worst(&s_worst_poll_gap, gap);
        last = t;

        taskENTER_CRITICAL(&s_latch);
        istat_hist_add(&s_poll_hist, gap);   /* @req UI-90 */
        if (down != s_live_down) {
            uint8_t next_head = (uint8_t) ((s_ring_head + 1) % TOUCH_RING);
            if (next_head == s_ring_tail) {
                s_edges_dropped++;      /* the ring is full: nobody read it */
            } else {
                s_ring[s_ring_head].x    = down ? x[0] : s_live_x;
                s_ring[s_ring_head].y    = down ? y[0] : s_live_y;
                s_ring[s_ring_head].down = down;
                s_ring_head = next_head;
                s_edges_queued++;
            }
        }
        if (down) {
            if (!s_live_down || x[0] != s_live_x || y[0] != s_live_y) {
                s_live_us = stamp;
            }
            s_live_x = x[0];
            s_live_y = y[0];
        }
        s_live_down = down;
        taskEXIT_CRITICAL(&s_latch);
    }
}

static void touch_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void) indev;
    if (!s_touch) {
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }

    static uint32_t last_read;
    uint32_t t, sample, stamp = stamp_us(&t);
    uint32_t gap = last_read ? t - last_read : 0;
    note_worst(&s_worst_read_gap, gap);
    last_read = t;

    int32_t x, y;
    bool    down, buffered;

    if (gap) {
        istat_hist_add(&s_read_hist, gap);   /* @req UI-90; LVGL task */
    }

    taskENTER_CRITICAL(&s_latch);
    buffered = s_ring_tail != s_ring_head;
    if (buffered) {
        x    = s_ring[s_ring_tail].x;
        y    = s_ring[s_ring_tail].y;
        down = s_ring[s_ring_tail].down;
        s_ring_tail = (uint8_t) ((s_ring_tail + 1) % TOUCH_RING);
    } else {
        x    = s_live_x;
        y    = s_live_y;
        down = s_live_down;
    }
    sample = buffered ? 0 : s_live_us;
    taskEXIT_CRITICAL(&s_latch);

    /* @req UI-90. What the drag probe will stamp a move with: an edge off
     * the ring has no sample time, and a release ends the drag's span. */
    lat_settle();
    s_rd_sample = sample;
    s_rd_us     = stamp;
    s_rd_down   = down;
    s_drag_on  &= down;

    data->point.x = x;
    data->point.y = y;
    data->state   = down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    /* Come back for the rest of the backlog, and once more after it for the
     * live state - which is what ends the loop, because that read finds the
     * ring empty and asks for nothing further. */
    data->continue_reading = buffered;
}
/* @req end */

/* LVGL's clock read off esp_timer when asked: a 2 ms periodic timer to count it woke the esp_timer task 500 times a
 * second, busy or idle. */
static uint32_t tick_ms(void)
{
    return (uint32_t) (esp_timer_get_time() / 1000);
}

/* @req HW-15. One fixed budget for all draw buffers on every board: the old
 * LVGL pool's size (CONFIG_LV_MEM_SIZE, now in PSRAM), so internal RAM spent
 * is unchanged. Lines and count are derived from it, before the bus is built,
 * and every consumer reads these two functions - never a literal. */
#ifndef PANEL_DRAW_BUFFER_BYTES          /* @req HW-32: a no-PSRAM board's target states its own */
#define PANEL_DRAW_BUFFER_BYTES 98304
#endif
#define DRAW_BUFFER_BYTES PANEL_DRAW_BUFFER_BYTES

/* Two buffers when each is at least a tenth of the screen tall, else one that
 * takes the whole budget (a wide panel's two halves would be too thin). */
static int draw_buffer_count(const panel_config_t *c, int span)
{
    int two = DRAW_BUFFER_BYTES / (2 * span * DRAW_BYTES_PER_PIXEL);
    return two * 10 >= c->height ? 2 : 1;
}

static int draw_buffer_lines(const panel_config_t *c, int span)
{
    int n = DRAW_BUFFER_BYTES / (draw_buffer_count(c, span) * span * DRAW_BYTES_PER_PIXEL);
    /* A buffer is a whole number of PSRAM_DMA_ALIGN spans, so the PSRAM
     * fallback still cuts clean; round down until it is. */
    while (n > 1 && ((size_t) n * span * DRAW_BYTES_PER_PIXEL) % PSRAM_DMA_ALIGN) {
        n--;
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

/* ILI9488 8080 write cycle is >= 40 ns (25 MHz ceiling); the board yml's 80 MHz is the peripheral source clock, not this. */
#define I80_PCLK_HZ (20 * 1000 * 1000)

static esp_err_t open_bus(const panel_config_t *c, esp_lcd_panel_io_handle_t *io)
{
    /* @req UI-18. The wider of the two dimensions, not c->width: a live
     * 90/270 rotation makes the other one the logical width, and everything
     * sized below is sized once, here, at boot, and never revisited. Sizing
     * from width alone would be correct until the first quarter turn and
     * short by the aspect ratio afterwards. A board that never turns pays
     * nothing it would not already have paid if its height exceeded its
     * width. */
    int span = c->width > c->height ? c->width : c->height;
    if (c->bus == PANEL_BUS_I80) {
#if !SOC_LCD_I80_SUPPORTED
        /* The same shape as the rgb refusal below, and for the same reason:
         * a part without the peripheral has nothing here to enable. The C3
         * has no i80 LCD unit at all, so esp_lcd_i80_bus_config_t does not
         * exist in its headers and this file did not compile for it - which
         * is why the only C3 build that has ever existed is the emulator's,
         * where panel_display.c is left out entirely. */
        ESP_LOGE(TAG, "this configuration is an i80 panel and this chip has "
                      "no i80 lcd peripheral to drive one with");
        return ESP_ERR_NOT_SUPPORTED;
#else
        esp_lcd_i80_bus_config_t bus = {
            .clk_src = LCD_CLK_SRC_DEFAULT,
            .dc_gpio_num = c->sig[2],
            .wr_gpio_num = c->sig[0],
            .bus_width = c->data_width,
            .max_transfer_bytes = span * draw_buffer_lines(c, span)
                                    * WIRE_BYTES_PER_PIXEL
                                 + POOL_SPARE_DESCRIPTORS
                                    * GDMA_DESCRIPTOR_MAX_BYTES,
        };
        for (int i = 0; i < c->data_width; i++) {
            bus.data_gpio_nums[i] = c->data[i];
        }
        esp_lcd_i80_bus_handle_t h = NULL;
        ESP_ERROR_CHECK(esp_lcd_new_i80_bus(&bus, &h));

        /* The RD line is not part of esp_lcd's model of an i80 bus, and a
         * panel whose RD floats will not answer. Holding it high is what the
         * probe found necessary and is cheaper than reading nothing. */
        if (c->sig[1] >= 0) {
            gpio_config_t rd = {.pin_bit_mask = 1ULL << c->sig[1],
                                .mode = GPIO_MODE_OUTPUT};
            gpio_config(&rd);
            gpio_set_level(c->sig[1], 1);
        }
        esp_lcd_panel_io_i80_config_t iocfg = {
            .cs_gpio_num = c->sig[3],
            .pclk_hz = I80_PCLK_HZ,
            .trans_queue_depth = 10,
            .lcd_cmd_bits = 8,
            .lcd_param_bits = 8,
            .dc_levels = {.dc_idle_level = 0, .dc_cmd_level = 0,
                          .dc_dummy_level = 0, .dc_data_level = 1},
        };
        return esp_lcd_new_panel_io_i80(h, &iocfg, io);
#endif
    }

    spi_bus_config_t bus = {
        .sclk_io_num = c->sig[0],
        .mosi_io_num = c->sig[1],
        .miso_io_num = c->sig[2] >= 0 ? c->sig[2] : c->touch_miso,   /* @req HW-40: an XPT2046's DOUT */
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        /* @req HW-15. Same pool-sizing rule as the i80 bus above, and the
         * same reasoning - argued from the driver's shared DMA mechanism
         * rather than reproduced on an SPI+PSRAM board, since none has hit
         * this yet. Not sizing it the same way here would leave the next one
         * to find this the same way the i80 board just did. */
        /* @req HW-23. epd_panel.c sends in 1 KB pieces. */
        .max_transfer_sz = controller_is_epd(c) ? 4096 : span * draw_buffer_lines(c, span)
                             * WIRE_BYTES_PER_PIXEL
                          + POOL_SPARE_DESCRIPTORS
                             * GDMA_DESCRIPTOR_MAX_BYTES,
    };
    ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO));
    esp_lcd_panel_io_spi_config_t iocfg = {
        .dc_gpio_num = c->sig[4],
        .cs_gpio_num = c->sig[3],
        .pclk_hz = (controller_is_epd(c) ? 10 : 40) * 1000 * 1000,   /* SSD1683 writes to 20 MHz, UC8179 to 10 */
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .spi_mode = 0,
        .trans_queue_depth = 10,
    };
    return esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t) SPI2_HOST,
                                    &iocfg, io);
}

/* An rgb panel, from the timing it was configured with. A pure TCON (ST7262)
 * is sent nothing; an ST7701 scans nothing until its 3-wire init arrives, so
 * that goes first (@req HW-31). The whole-panel frame buffer needs PSRAM. */
#if SOC_LCD_RGB_SUPPORTED
/* @req HW-31. Only flags a restart the driver does later in this same VSYNC interrupt;
 * that ISR is not IRAM-safe, so it never runs while the cache is off. */
static IRAM_ATTR bool rgb_restart_on_vsync(esp_lcd_panel_handle_t panel,
                                           const esp_lcd_rgb_panel_event_data_t *e, void *ctx)
{
    (void) e;
    (void) ctx;
    esp_lcd_rgb_panel_restart(panel);
    return false;
}

static esp_err_t start_rgb(const panel_config_t *c)
{
    size_t fb = (size_t) c->width * c->height * 2;
    size_t psram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    if (psram < fb) {
        ESP_LOGE(TAG, "a %dx%d frame buffer at 16 bpp needs %u B, and this "
                      "board has only %u B of usable PSRAM", c->width, c->height,
                 (unsigned) fb, (unsigned) psram);
        return ESP_ERR_NO_MEM;
    }
    if (panel_st7701_wants(c->controller)) {
        esp_err_t ie = panel_st7701_init(c->init_spi);
        if (ie != ESP_OK) {
            return ie;
        }
    }

    esp_lcd_rgb_panel_config_t cfg = {
        .clk_src = LCD_CLK_SRC_DEFAULT,
        .timings = {
            .pclk_hz = (uint32_t) c->rgb.pclk_hz,
            .h_res = (uint32_t) c->width,
            .v_res = (uint32_t) c->height,
            SYNC_TIMING(c),
            .flags = {
                .hsync_idle_low = c->rgb.hsync_idle_low,
                .vsync_idle_low = c->rgb.vsync_idle_low,
                .de_idle_high = c->rgb.de_idle_high,
                .pclk_active_neg = c->rgb.pclk_neg,
            },
        },
        .data_width = 16,
        /* ESP-IDF 6.0 replaced bits_per_pixel with a color format; RGB565
         * is still what this bus carries. See probe/main/display.c's copy
         * of this same struct for the longer version of this note. */
        .in_color_format = ESP_COLOR_FOURCC_RGB16,
        .out_color_format = ESP_COLOR_FOURCC_RGB16,
        /* Two buffers here, where the probe uses one. The probe draws static
         * strips and double buffering would show it half-frames; an
         * application animates, and tearing is what the second buffer is for.
         * 800x480 costs 1.5 MB of the 8 MB part. */
        .num_fbs = 2,
        .hsync_gpio_num = c->sig[2],
        .vsync_gpio_num = c->sig[1],
        .de_gpio_num = c->sig[0],
        .pclk_gpio_num = c->sig[3],
        .disp_gpio_num = -1,
        .flags = { .fb_in_psram = 1 },
        .bounce_buffer_size_px = (size_t) c->width *
            panel_rgb_bb_lines(c->rgb.bb_lines, c->width, c->height,
                               heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA)),
    };
    for (int i = 0; i < 16; i++) {
        cfg.data_gpio_nums[i] = c->data[i];
    }
    s_desc.rgb_bb = (int) (cfg.bounce_buffer_size_px / (size_t) c->width);
    if (s_desc.rgb_bb != c->rgb.bb_lines) {
        ESP_LOGW(TAG, "bb=%d asked, %d given: at most 16, a divisor of %d, with 32 KB internal DMA RAM "
                      "left (%u B free)", c->rgb.bb_lines, s_desc.rgb_bb, c->height,
                 (unsigned) heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
    }

    esp_err_t err = esp_lcd_new_rgb_panel(&cfg, &s_panel);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "the rgb peripheral refused these pins or this timing "
                      "(%s)", esp_err_to_name(err));
        s_panel = NULL;
        return err;
    }
    if (c->rgb.restart_vsync) {
        esp_lcd_rgb_panel_event_callbacks_t cbs = {.on_vsync = rgb_restart_on_vsync};
        ESP_ERROR_CHECK(esp_lcd_rgb_panel_register_event_callbacks(s_panel, &cbs, NULL));
    }
    ESP_LOGI(TAG, "rgb dma: bounce %u px, restart every vsync %s",
             (unsigned) cfg.bounce_buffer_size_px, c->rgb.restart_vsync ? "on" : "off");
    ESP_ERROR_CHECK(esp_lcd_panel_reset(s_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(s_panel));
    ESP_LOGI(TAG, "rgb panel scanning: %dx%d at %d Hz, de %d vsync %d hsync %d "
                  "pclk %d", c->width, c->height, c->rgb.pclk_hz,
             c->sig[0], c->sig[1], c->sig[2], c->sig[3]);
    return ESP_OK;
}
#endif

/* @req HW-10. A MIPI-DSI panel: the PHY's LDO, the DSI bus, a DBI channel for
 * the controller's init sequence and a DPI panel scanning two PSRAM
 * framebuffers. draw_bitmap copies a partial area into the one on show, as on rgb. */
#if SOC_MIPI_DSI_SUPPORTED
/* boards/waveshare-p4-7b.yml's init_override: the driver's gamma (tuned for the EV board)
 * lifts this panel's shadows; 0x88 is its flat curve, then sleep-out with 120 ms. */
static const ek79007_lcd_init_cmd_t WS_P4_7B_INIT[] = {
    {0x80, (uint8_t[]){0x88}, 1, 0}, {0x81, (uint8_t[]){0x88}, 1, 0},
    {0x82, (uint8_t[]){0x88}, 1, 0}, {0x83, (uint8_t[]){0x88}, 1, 0},
    {0x84, (uint8_t[]){0x88}, 1, 0}, {0x85, (uint8_t[]){0x88}, 1, 0},
    {0x86, (uint8_t[]){0x88}, 1, 0}, {0x11, (uint8_t[]){0x00}, 0, 120},
};

static esp_err_t start_dsi(const panel_config_t *c)
{
    if (c->dsi_ldo_chan > 0) {
        esp_ldo_channel_handle_t ldo = NULL;
        esp_ldo_channel_config_t lc = {.chan_id = c->dsi_ldo_chan, .voltage_mv = c->dsi_ldo_mv};
        ESP_RETURN_ON_ERROR(esp_ldo_acquire_channel(&lc, &ldo), TAG, "the DSI PHY's LDO");
    }
    esp_lcd_dsi_bus_handle_t bus = NULL;
    esp_lcd_dsi_bus_config_t bc = {
        .bus_id = 0,
        .num_data_lanes = (uint8_t) c->dsi_lanes,
        .phy_clk_src = 0,                       /* the driver's per-revision default */
        .lane_bit_rate_mbps = (float) c->dsi_lane_mbps,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_dsi_bus(&bc, &bus), TAG, "the DSI bus");
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_dbi_io_config_t dbi = {.virtual_channel = 0, .lcd_cmd_bits = 8, .lcd_param_bits = 8};
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_dbi(bus, &dbi, &io), TAG, "the DBI channel");
    esp_lcd_dpi_panel_config_t dpi = {
        .virtual_channel = 0,
        .dpi_clk_src = 0,
        .dpi_clock_freq_mhz = (float) c->rgb.pclk_hz / 1e6f,
        .in_color_format = ESP_COLOR_FOURCC_RGB16,
        .out_color_format = ESP_COLOR_FOURCC_RGB16,
        .num_fbs = 2,
        .video_timing = {
            .h_size = (uint32_t) c->width,
            .v_size = (uint32_t) c->height,
            SYNC_TIMING(c),
        },
    };
    bool ws7b = !strcmp(c->id, WS_P4_7B);
    ek79007_vendor_config_t vendor = {
        .init_cmds = ws7b ? WS_P4_7B_INIT : NULL,
        .init_cmds_size = ws7b ? sizeof(WS_P4_7B_INIT) / sizeof(WS_P4_7B_INIT[0]) : 0,
        .mipi_config = {.dsi_bus = bus, .dpi_config = &dpi, .lane_num = (uint8_t) c->dsi_lanes},
    };
    esp_lcd_panel_dev_config_t dev = {
        .reset_gpio_num = c->sig[0],
        .rgb_ele_order = c->bgr ? LCD_RGB_ELEMENT_ORDER_BGR : LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
        .vendor_config = &vendor,
    };
    if (!strstr(c->controller, "EK79007")) {
        ESP_LOGE(TAG, "no DSI driver for controller %s", c->controller);
        return ESP_ERR_NOT_SUPPORTED;
    }
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_ek79007(io, &dev, &s_panel), TAG, "the EK79007");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(s_panel), TAG, "panel reset");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(s_panel), TAG, "panel init");
    /* DPI scans from here on: both framebuffers are uninitialised PSRAM until cleared and
     * written back. Partial flushes then land in the one on show. */
    void *fb[2] = {NULL, NULL};
    ESP_RETURN_ON_ERROR(esp_lcd_dpi_panel_get_frame_buffer(s_panel, 2, &fb[0], &fb[1]), TAG, "framebuffers");
    size_t fb_bytes = (size_t) c->width * c->height * 2;
    for (int i = 0; i < 2; i++) {
        memset(fb[i], 0, fb_bytes);
        esp_cache_msync(fb[i], fb_bytes, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
    }
    ESP_LOGI(TAG, "dsi panel scanning: %dx%d, %d lanes at %d Mbps, dpi %d Hz", c->width,
             c->height, c->dsi_lanes, c->dsi_lane_mbps, c->rgb.pclk_hz);
    return ESP_OK;
}
#endif

/* @req HW-23. Split out of panel_display_start(): a board's driver
 * (the SSD1683/UC8179 e-papers vs the ili9341/9488 pair) is one self-contained
 * decision, not inline weight in the function that also owns buffers and
 * callbacks. Sets s_is_epd (file-static, read by all three). */
/* The controller's window offset (@req HW-4) and colour inversion. */
static void window_and_invert(const panel_config_t *c)
{
    if (c->gap_x || c->gap_y) {
        ESP_ERROR_CHECK(esp_lcd_panel_set_gap(s_panel, c->gap_x, c->gap_y));
    }
    if (c->invert) {
        ESP_ERROR_CHECK(esp_lcd_panel_invert_color(s_panel, true));
    }
}

static void start_panel_driver(const panel_config_t *c,
                               esp_lcd_panel_io_handle_t io, int span)
{
    s_is_epd = controller_is_epd(c);
    if (s_is_epd) {
#if PANEL_EPD_COLOUR
        const char *mode = strstr(c->controller, ":bw");   /* a confirmed default */
        s_variant_chosen = !mode && !strcmp(c->epd, "tricolour") && c->epd_opt[0];
        mode = mode ? mode + 1 : s_variant_chosen ? c->epd_opt : "";
        s_ink = !strcmp(mode, "bwr") ? EPD_INK_RED : !strcmp(mode, "bwy") ? EPD_INK_YELLOW : EPD_INK_BW;
        if (s_ink != EPD_INK_BW) {
            ESP_LOGW(TAG, "tri-colour driver: unconfirmed on glass (%s); setup epd=proven returns to black and white", mode);
        }
#endif
        epd_panel_config_t epd = {.controller = strstr(c->controller, "UC8179") ? EPD_UC8179 : EPD_SSD1683,
                                  .rst = c->sig[5], .busy = c->sig[panel_busy_slot(c->bus)],
                                  .width = c->width, .height = c->height, .colour = s_ink != EPD_INK_BW};
        ESP_ERROR_CHECK(epd_panel_new(io, &epd, &s_panel));
    } else {
        esp_lcd_panel_dev_config_t dev = {
            .reset_gpio_num = c->sig[c->bus == PANEL_BUS_SPI ? 5 : 4],
            .rgb_ele_order = c->bgr ? LCD_RGB_ELEMENT_ORDER_BGR
                                    : LCD_RGB_ELEMENT_ORDER_RGB,
            .bits_per_pixel = 16,
            .flags.reset_active_high = false,
        };
        if (strstr(c->controller, "9488")) {
            ESP_ERROR_CHECK(esp_lcd_new_panel_ili9488(io, &dev, span * draw_buffer_lines(c, span),
                                                      &s_panel));
        } else if (strcasestr(c->controller, "GC9A01")) {
            /* @req HW-32. The component's own init (Apache-2.0); INVON comes from `invert`. */
            ESP_ERROR_CHECK(esp_lcd_new_panel_gc9a01(io, &dev, &s_panel));
        } else {
            ESP_ERROR_CHECK(esp_lcd_new_panel_ili9341(io, &dev, &s_panel));
        }
    }
}

/* @req HW-13 @req HW-23. Ask the bus to say when a transfer finishes. rgb
 * has no `s_io`; an IO that refuses keeps the immediate answer - see
 * flush(). EPD has `s_io` (still SPI) but its completion is not
 * `on_color_trans_done`, so it registers on the panel handle instead - see
 * epd_refresh_done(). Split out of panel_display_start() as its own
 * decision, same reasoning as start_panel_driver(). */
static void register_flush_done_callbacks(void)
{
    if (s_is_epd) {
        epd_panel_on_done(s_panel, epd_refresh_done, s_lv_disp);
        s_flush_async = true;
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
 * buffer), same reasoning as start_panel_driver(). Neither b1 nor b2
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
        ESP_LOGI(TAG, "draw buffers: %d x %d lines (%u B each) in internal RAM, %u free internal",
                 count, lines, (unsigned) bytes,
                 (unsigned) heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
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
         * epd_panel.c bounces to the wire 1 KB at a time. */
        size_t buf_bytes = s_ink != EPD_INK_BW ? epd_frame_bytes_colour(c->width, c->height)
                                               : epd_frame_bytes(c->width, c->height);
        size_t packed = epd_frame_packed_bytes(c->width, c->height) * (s_ink != EPD_INK_BW ? 2 : 1);
        b1 = heap_caps_aligned_alloc(4, buf_bytes + packed, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!b1) {
            ESP_LOGE(TAG, "no PSRAM for the epaper frames (%u bytes)", (unsigned) (buf_bytes + packed));
            return ESP_ERR_NO_MEM;
        }
        s_epd_packed = (uint8_t *) b1 + buf_bytes;
        if (s_ink != EPD_INK_BW) {
            epd_frame_attach_colour(s_lv_disp, b1, buf_bytes);
        } else {
            epd_frame_attach(s_lv_disp, b1, buf_bytes);
        }
        s_desc = (panel_display_desc_t) {.buf = "full", .buf_mem = "psram", .bufs = 1};
    } else {
        esp_err_t lerr = alloc_lcd_buffers(c, span, &b1, &b2);
        if (lerr != ESP_OK) {
            return lerr;
        }
    }

    setup_psram_chunking(c, span, b1);
    if (!s_is_epd) {
        lv_display_set_color_format(s_lv_disp, c->swap_bytes ? LV_COLOR_FORMAT_RGB565_SWAPPED
                                                             : LV_COLOR_FORMAT_RGB565);
    }
    return ESP_OK;
}

typedef enum { TOUCH_FT5X06, TOUCH_GT911, TOUCH_CST816 } touch_kind_t;
static const char *const TOUCH_NAME[] = {"FT5x06", "GT911", "CST816"};

/* @req HW-32. A CST816 sleeps a few seconds after its last touch and NACKs until touched;
 * register 0xFE (DisAutoSleep, CST816S datasheet) set non-zero keeps it answering. */
static void cst816_stay_awake(esp_lcd_panel_io_handle_t tio)
{
    const uint8_t on = 1;
    if (esp_lcd_panel_io_tx_param(tio, 0xFE, &on, 1) != ESP_OK) {
        ESP_LOGW(TAG, "CST816 refused DisAutoSleep - taps after an idle spell may be missed");
    }
}

/* One touch controller at one address; on failure nothing is left open. 0 keeps the
 * controller's default address and speed. */
static esp_err_t touch_try(i2c_master_bus_handle_t bus, const panel_config_t *c, touch_kind_t kind,
                           uint16_t addr, uint32_t hz)
{
    esp_lcd_panel_io_i2c_config_t cfg =
        kind == TOUCH_GT911    ? (esp_lcd_panel_io_i2c_config_t) ESP_LCD_TOUCH_IO_I2C_GT911_CONFIG()
        : kind == TOUCH_CST816 ? (esp_lcd_panel_io_i2c_config_t) ESP_LCD_TOUCH_IO_I2C_CST816S_CONFIG()
                               : (esp_lcd_panel_io_i2c_config_t) ESP_LCD_TOUCH_IO_I2C_FT5x06_CONFIG();
    cfg.dev_addr = addr ? addr : cfg.dev_addr;
    cfg.scl_speed_hz = hz ? hz : cfg.scl_speed_hz;
    /* 0 means wait forever: a wedged bus would stall the touch task for good. */
    cfg.transaction_timeout_ms = PANEL_I2C_TIMEOUT_MS;
    esp_lcd_panel_io_handle_t tio = NULL;
    if (esp_lcd_new_panel_io_i2c(bus, &cfg, &tio) != ESP_OK) {
        return ESP_FAIL;
    }
    esp_lcd_touch_config_t tp = {
        /* The controller's frame, before the swap: esp_lcd_touch swaps, then mirrors against
         * these maxima. probe_touch_open() uses the same convention; the transform crosses. */
        .x_max = c->swap_xy ? c->height : c->width,
        .y_max = c->swap_xy ? c->width  : c->height,
        .rst_gpio_num = c->touch_rst >= 0 ? c->touch_rst : -1,
        .int_gpio_num = -1,
        /* The panel's transform, applied to taps as well. Without
         * this the screen is right way up and the touches are
         * not, which is a confusing thing to debug and a
         * one-line thing to prevent. */
        .flags = {.swap_xy = c->swap_xy,
                  .mirror_x = c->mirror_x,
                  .mirror_y = c->mirror_y},
    };
    esp_err_t t = kind == TOUCH_GT911    ? esp_lcd_touch_new_i2c_gt911(tio, &tp, &s_touch)
                  : kind == TOUCH_CST816 ? esp_lcd_touch_new_i2c_cst816s(tio, &tp, &s_touch)
                                         : esp_lcd_touch_new_i2c_ft5x06(tio, &tp, &s_touch);
    if (t != ESP_OK) {
        esp_lcd_panel_io_del(tio);
    } else if (kind == TOUCH_CST816) {
        cst816_stay_awake(tio);
    }
    return t;
}

/* The named controller first, then the others (a name is evidence, the address is what
 * answers), then a GT911 on 0x14, where one with no reset line can sit after a cold start. @req HW-10 */
/* @req HW-40. An SPI touch controller on the panel's bus: the XPT2046, fitted to the glass first. */
static void open_spi_touch(const panel_config_t *c)
{
    if (c->touch_cs < 0) {
        return;
    }
#if PANEL_HAS_XPT2046
    if (c->bus == PANEL_BUS_SPI && panel_xpt2046_open(c, &s_touch) == ESP_OK) {
        panel_xpt2046_settle(c, s_panel, s_io, s_touch);
        ESP_LOGI(TAG, "touch: XPT2046 on the panel's spi bus, cs %d", c->touch_cs);
        return;
    }
#endif
    ESP_LOGW(TAG, "touch on spi cs %d: this image drives no %s there - carrying on without it",
             c->touch_cs, c->touch_controller[0] ? c->touch_controller : "controller");
}

static void open_touch(const panel_config_t *c)
{
    if (c->touch_cs >= 0 || c->touch_sda < 0) {   /* an SPI touch is opened before LVGL (open_spi_touch) */
        return;
    }
    i2c_master_bus_handle_t bus = s_touch_bus = panel_i2c_bus(c->touch_sda, c->touch_scl);
    if (!bus) {
        return;
    }
    touch_kind_t want = strcasestr(c->touch_controller, "gt911")    ? TOUCH_GT911
                        : strcasestr(c->touch_controller, "cst816") ? TOUCH_CST816
                                                                    : TOUCH_FT5X06;
    /* boards/waveshare-p4-7b.yml measured its GT911 at 400 kHz. */
    uint32_t gt911_hz = strcmp(c->id, WS_P4_7B) ? 0 : 400000;
    const struct { touch_kind_t kind; uint16_t addr; } tries[] = {
        {want, 0},
        {want == TOUCH_FT5X06 ? TOUCH_GT911 : TOUCH_FT5X06, 0},
        {want == TOUCH_CST816 ? TOUCH_GT911 : TOUCH_CST816, 0},
        {TOUCH_GT911, ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS_BACKUP},
    };
    for (size_t i = 0; i < sizeof(tries) / sizeof(tries[0]); i++) {
        if (touch_try(bus, c, tries[i].kind, tries[i].addr,
                      tries[i].kind == TOUCH_GT911 ? gt911_hz : 0) == ESP_OK) {
            ESP_LOGI(TAG, "touch: %s on sda %d scl %d", TOUCH_NAME[tries[i].kind], c->touch_sda, c->touch_scl);
            return;
        }
        ESP_LOGW(TAG, "%s at %s address did not answer", TOUCH_NAME[tries[i].kind],
                 tries[i].addr ? "its alternate" : "its default");
    }
    ESP_LOGW(TAG, "no touch controller answered on sda %d scl %d - carrying on without it",
             c->touch_sda, c->touch_scl);
}

/* @req HW-23. A board file's `hold:` (tools/boardgen.py): level set before the pin turns output, so it never glitches. */
static void apply_board_holds(const char *id)
{
    for (const board_hold_t *h = BOARD_HOLDS; h->board; h++) {
        if (strcmp(h->board, id)) {
            continue;
        }
        gpio_set_level(h->gpio, h->level);
        gpio_config_t o = {.pin_bit_mask = 1ULL << h->gpio, .mode = GPIO_MODE_OUTPUT};
        gpio_config(&o);
        ESP_LOGI(TAG, "%s: GPIO %d held %s", h->why, h->gpio, h->level ? "high" : "low");
    }
    panel_env_start(id);   /* @req DEV-32: the board's own sensor, if its file declares one */
}

/* The panel's mounting transform, set once after init. */
static void orient_panel(const panel_config_t *c)
{
    /* Order matters: swapping the axes after mirroring mirrors the wrong one.
     * The probe reports these three together for the same reason.
     *
     * On an rgb bus these are a software transform costing a full-frame copy
     * per draw, and the driver may refuse them outright. A refusal is worth a
     * line in the log and is not worth failing over: an upside-down panel is
     * still a panel, and this is a wall display rather than an instrument. */
    esp_err_t rot = ESP_OK;
    if (c->swap_xy) {
        rot = esp_lcd_panel_swap_xy(s_panel, true);
    }
    esp_err_t mir = esp_lcd_panel_mirror(s_panel, c->mirror_x, c->mirror_y);
    if (rot != ESP_OK || mir != ESP_OK) {
        if (c->bus == PANEL_BUS_RGB || c->bus == PANEL_BUS_DSI) {
            ESP_LOGW(TAG, "this rgb panel will not rotate or mirror in the "
                          "driver - the picture may be flipped");
        } else {
            ESP_ERROR_CHECK(rot);
            ESP_ERROR_CHECK(mir);
        }
    }
}

esp_err_t panel_display_start(const panel_config_t *c)
{
    s_cfg = *c;
    apply_board_holds(c->id);
    /* @req UI-18. See open_bus()'s own copy of this comment: the wider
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
                  "lv pool CONFIG_LV_MEM_SIZE=%d KB",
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
#ifdef CONFIG_LV_MEM_SIZE
             (CONFIG_LV_MEM_SIZE / 1024)
#else
             -1
#endif
             );

    /* @req HW-11
     *
     * The board's shape reaching the renderer, at the moment the board comes
     * up and before anything is laid out. It goes here rather than beside
     * the screen's dpi in main.c because a shape is a property of the display
     * being started, and because the host tier (plugin/host/board/) answers
     * the same entry point - so both paths get it from one place instead of
     * two that can disagree. panel_shape() says so on the console when the
     * board did not state one. */
    LUMILANG_SCREEN_SET(shape, panel_shape(c));

    int bl = c->sig[panel_backlight_slot(c->bus)];
    if (bl >= 0) {
        gpio_config_t g = {.pin_bit_mask = 1ULL << bl, .mode = GPIO_MODE_OUTPUT};
        gpio_config(&g);
        panel_display_backlight(false);     /* dark until there is something */
    }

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
        esp_lcd_panel_io_handle_t io = NULL;
        ESP_ERROR_CHECK(open_bus(c, &io));
        /* Kept for the transfer-done callback, which cannot be registered
         * until LVGL has a display to be told about. @req HW-13 */
        s_io = io;

        start_panel_driver(c, io, span);
        ESP_ERROR_CHECK(esp_lcd_panel_reset(s_panel));
        ESP_ERROR_CHECK(esp_lcd_panel_init(s_panel));
        window_and_invert(c);
        ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(s_panel, true));
    }

    orient_panel(c);
    open_spi_touch(c);      /* @req HW-40: before LVGL - its first-boot taps draw on the bare panel */
    lv_init();
    s_lv_disp = lv_display_create(c->width, c->height);
    lv_display_set_flush_cb(s_lv_disp, s_is_epd ? flush_epd : flush);

    register_flush_done_callbacks();
    /* @req UI-17. What a redraw costs, measured where LVGL brackets one. */
    lv_display_add_event_cb(s_lv_disp, on_refr_start, LV_EVENT_REFR_START, NULL);
    lv_display_add_event_cb(s_lv_disp, on_refr_ready, LV_EVENT_REFR_READY, NULL);

    esp_err_t berr = start_draw_buffers(c, span);
    if (berr != ESP_OK) {
        return berr;
    }

    open_touch(c);
    if (s_touch) {
        lv_indev_t *indev = lv_indev_create();
        lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
        lv_indev_set_read_cb(indev, touch_read);
        lv_indev_set_display(indev, s_lv_disp);

        /* @req UI-17
         *
         * Above the LVGL task's priority 5 and pinned to the other core, which
         * are two ways of saying the same thing and both are wanted: priority
         * is what preempts a redraw, and the core split is what keeps the
         * sampler off the one that is busy rendering. Its stack is
         * TOUCH_STACK, bounded above; it reports nothing and never allocates. */
        xTaskCreatePinnedToCore(touch_task, "touch", TOUCH_STACK, NULL, 6, &s_touch_task, 1);
    }

    lv_tick_set_cb(tick_ms);

    ESP_LOGI(TAG, "panel up: %dx%d, touch %s", c->width, c->height,
             s_touch ? "yes" : "no");
    return ESP_OK;
}

/* @req UI-18
 *
 * Whether this board can change orientation without a restart. Derived from
 * the bus rather than probed against the vtable at the point of asking,
 * because the bus IS the fact that decides it: an rgb panel has no command
 * channel - "nothing is sent to it" is start_rgb()'s own comment above - so
 * there is no MADCTL to write live regardless of what any function pointer
 * says. Every other bus this project targets drives esp_lcd_ili9341 or
 * esp_lcd_ili9488, and reading both sources confirms swap_xy/mirror are
 * plain LCD_CMD_MADCTL writes, valid any time after esp_lcd_panel_init() -
 * which the boot sequence above already proves by calling them live, once,
 * right after init.
 *
 * One answer for the whole four-state cycle rather than one per rotation:
 * nothing in this project makes any of 0/90/180/270 available where another
 * is not. The display side is the same MADCTL write regardless of which
 * bits it carries; the touch side (below) always accepts a live change,
 * hardware setter or software fallback; the draw-buffer and bus sizing
 * this file computes at boot (span, above) is sized for whichever dimension
 * is larger from the start; and HW-15's PSRAM cut reads LVGL's live
 * resolution at flush time and checks both dimensions at boot, so it
 * follows a rotation on its own. */
bool panel_orient_live_capable(const panel_config_t *c)
{
    return c && c->bus != PANEL_BUS_RGB && c->bus != PANEL_BUS_DSI;
}

/* @req UI-18
 *
 * The panel driver, the touch controller and (when swap_xy changes) LVGL's
 * own notion of the display's resolution all change together, in one call
 * path, so nothing downstream can observe a state where only some of them
 * have moved.
 *
 * Touch: esp_lcd_touch_set_swap_xy()/_mirror_x()/_mirror_y() are read from
 * esp_lcd_touch.c (not assumed) to always return ESP_OK and take effect -
 * every touch controller this project uses (GT911, FT5x06) implements none
 * of the three as a hardware register, so esp_lcd_touch's own software path
 * applies the flag to the next sample instead, which is exactly the
 * "runtime, no rebuild" property this needs. What that software path reads
 * to do the mirror step is `x_max`/`y_max`, applied to the raw sample
 * *before* the swap - and those two fields are `esp_lcd_touch_config_t`
 * construction-time-only, with no live setter of their own. This function
 * never touches them: they were set once, in panel_display_start(), from
 * this board's physical wiring, and stay correct through every live
 * orientation change for exactly that reason - "set them once from the
 * true native range and leave them alone" is not a workaround, it is what
 * not calling a setter that does not exist already does.
 *
 * s_panel, s_touch and s_lv_disp are panel_display_start()'s own statics,
 * which is exactly the scope this belongs in: nothing outside this file has
 * ever had a live handle to any of them. */
/* @glass-hazard UI-18 prior:#302,#411,#413: this live-apply path (and round_area()/dma_chunk_lines() downstream of it) has produced a rotation bug on real glass through four prior "completed" attempts; every attempt was green on host/QEMU tests. See REG-6; retag or remove once a fix is glass-confirmed. */
esp_err_t panel_orient_apply_live(bool swap_xy, bool mirror_x, bool mirror_y)
{
    if (!panel_orient_live_capable(&s_cfg)) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    esp_err_t derr = ESP_OK;
    if (swap_xy != s_cfg.swap_xy) {
        derr = esp_lcd_panel_swap_xy(s_panel, swap_xy);
    }
    if (derr == ESP_OK) {
        esp_err_t mrr = esp_lcd_panel_mirror(s_panel, mirror_x, mirror_y);
        derr = (mrr != ESP_OK) ? mrr : derr;
    }
    esp_err_t terr = ESP_OK;
    if (s_touch) {
        esp_err_t t1 = (swap_xy == s_cfg.swap_xy) ? ESP_OK
                      : esp_lcd_touch_set_swap_xy(s_touch, swap_xy);
        esp_err_t t2 = esp_lcd_touch_set_mirror_x(s_touch, mirror_x);
        esp_err_t t3 = esp_lcd_touch_set_mirror_y(s_touch, mirror_y);
        terr = (t1 != ESP_OK) ? t1 : (t2 != ESP_OK) ? t2 : t3;
    }
    if (derr != ESP_OK || terr != ESP_OK) {
        ESP_LOGE(TAG, "live orientation change refused (display %s, touch "
                      "%s) - the config on disk is unchanged",
                 esp_err_to_name(derr), esp_err_to_name(terr));
        return (derr != ESP_OK) ? derr : terr;
    }
    /* LVGL's own idea of the display's shape, only when it actually changed
     * - a 180-degree change swaps nothing here, and calling this
     * unconditionally would ask LVGL to invalidate and re-lay-out the whole
     * tree for a resolution that did not move. c->width/c->height are the
     * fixed, probe-measured logical dimensions and never change themselves;
     * only which of the two is "horizontal" does, so the new resolution is
     * read directly off the new swap_xy rather than off the direction of
     * the change - swapped is (height, width), not swapped is (width,
     * height), regardless of which one this call is undoing. HW-15's
     * round_area and flush chunking read this resolution live, so they
     * follow it without being told. */
    if (swap_xy != s_cfg.swap_xy) {
        if (swap_xy) {
            lv_display_set_resolution(s_lv_disp, s_cfg.height, s_cfg.width);
        } else {
            lv_display_set_resolution(s_lv_disp, s_cfg.width, s_cfg.height);
        }
    }
    /* s_cfg moves first and unconditionally, because it is the record of
     * what the hardware is actually doing, and the hardware has already
     * done it. A store that fails must not be able to make this file
     * believe the panel is still in the orientation it just left - the next
     * quarter turn is computed from here (panel_orient_current), and
     * computing it from a stale triple would turn the wrong way. */
    s_cfg.swap_xy  = swap_xy;
    s_cfg.mirror_x = mirror_x;
    s_cfg.mirror_y = mirror_y;

    esp_err_t serr = panel_config_store(&s_cfg);
    if (serr != ESP_OK) {
        /* The change is applied and visible and can be tapped again; what
         * it is not is remembered. Saying so is the whole of what can be
         * done here: un-applying it would need the same driver calls that
         * have just been shown to be the reliable half of this pair, and
         * would leave the glass disagreeing with both the disk and the
         * person. The failure direction is the safe one - the next boot
         * comes up in the last orientation that did persist. */
        ESP_LOGE(TAG, "orientation applied but not stored (%s): the panel is "
                      "turned now and will come back in its previous "
                      "orientation after a restart",
                 esp_err_to_name(serr));
        return serr;
    }
    ESP_LOGI(TAG, "orientation changed live: swap_xy %d mirror_x %d "
                  "mirror_y %d", swap_xy, mirror_x, mirror_y);
    return ESP_OK;
}

/* @req UI-18. The live triple, from the one place that knows it. */
bool panel_orient_current(bool *swap_xy, bool *mirror_x, bool *mirror_y)
{
    if (!s_panel) {
        return false;
    }
    if (swap_xy) {
        *swap_xy = s_cfg.swap_xy;
    }
    if (mirror_x) {
        *mirror_x = s_cfg.mirror_x;
    }
    if (mirror_y) {
        *mirror_y = s_cfg.mirror_y;
    }
    return true;
}
