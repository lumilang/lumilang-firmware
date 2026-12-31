/* @req UI-17 @req UI-90 @req HW-75. The touch sampler, the drag's latency record and the input watermarks: the part of
 * the LVGL glue that panel_display.c hooks into at four points (panel_input.h). */
#include <string.h>

#include "board_io_i2c.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "lumilang.h"
#include "lumilang_input.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "gesture.h"
#include "input_stats.h"
#include "lvgl.h"
#include "panel.h"
#include "panel_input.h"
#include "panel_rotation.h"
#include "panel_xpt2046.h"
#include "pixel_fix.h"
#include "screen_confirm.h"

static const char *TAG = "disp";

static uint32_t now_ms(void)
{
    return (uint32_t) (esp_timer_get_time() / 1000);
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


static uint32_t s_worst_poll_gap, s_worst_read_gap, s_worst_refr;
static uint32_t s_edges_queued, s_edges_dropped;
static uint32_t s_refr_begin;
static volatile uint32_t s_flushes;      /* written from the transfer ISR */
/* @req HW-75. The touch sampler's last point in the controller's frame, its strength, and its counts. */
static volatile int s_raw_x = -1, s_raw_y = -1, s_raw_strength = -1;
static bool s_touch_resistive;   /* @req HW-40: an XPT2046, whose own point is its ADC counts */
static volatile uint32_t s_touch_samples, s_touch_errors;
static esp_lcd_touch_handle_t s_touch;   /* panel_input_start()'s, owned by the sampler from then on */
static i2c_master_bus_handle_t s_touch_bus;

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
void panel_input_flush_begin(lv_display_t *display)
{
    lat_settle();
    s_flush_sent++;
    if (s_refr_fresh) {
        s_refr_fresh = false;
        lat_refresh_draws();
    }
    if (s_rend_state == LAT_DRAWING && lv_display_flush_is_last(display)) {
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

void panel_input_refresh_start(lv_event_t *event)
{
    (void) event;
    s_refr_begin = now_ms();
    lat_settle();   /* @req UI-90 */
    s_refr_us = now_us();
    s_refr_fresh = true;
}

void panel_input_refresh_ready(lv_event_t *event)
{
    (void) event;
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
 * touch_read() delivers the whole backlog in one read, so a latched tap
 * becomes press-then-release inside one read rather than a press now and a
 * release one period later, and a press is never left standing long enough
 * to become a long press.
 *
 * Every sample is stamped `lv_tick_get()` as it is handed over: the
 * `esp_timer` milliseconds (tick_ms() below) that `panel_gesture.c` also
 * falls back to, so both read the time of the read, not of the sample. */
#define TOUCH_RING 8

typedef struct {
    int32_t  x, y;
    bool     down;
} touch_edge_t;

static touch_edge_t  s_ring[TOUCH_RING];
static uint8_t       s_ring_head, s_ring_tail;
static int32_t       s_live_x, s_live_y;
static bool          s_live_down, s_live_lost;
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

/* @req HW-75. esp_lcd_touch mirrors against its maxima, then swaps, in software (no controller here does it in
 * hardware): undone, the point is the controller's own. */
static void note_raw(uint16_t x, uint16_t y, uint16_t strength)
{
    /* The flags the set_*() calls wrote: the get_*() calls would add an indirect call the touch task's stack bound cannot see. */
    int raw_x = x, raw_y = y;
    confirm_touch_unmap(s_touch->config.flags.swap_xy, s_touch->config.flags.mirror_x, s_touch->config.flags.mirror_y,
                        s_touch->config.x_max, s_touch->config.y_max, &raw_x, &raw_y);
    s_raw_x = raw_x;
    s_raw_y = raw_y;
    s_raw_strength = strength == UINT16_MAX ? -1 : strength;
    s_touch_samples++;
}

bool panel_touch_raw(int *x, int *y, int *strength)
{
    *x = s_raw_x;
    *y = s_raw_y;
    *strength = s_raw_strength;
#if PANEL_HAS_XPT2046
    if (s_touch_resistive) {
        *strength = -1;
        return panel_xpt2046_counts(x, y);
    }
#endif
    return s_raw_x >= 0;
}

bool panel_touch_calibrate(const int *x, const int *y, const int *raw_x, const int *raw_y, int fit[5])
{
#if PANEL_HAS_XPT2046
    return s_touch_resistive && panel_xpt2046_calibrate(x, y, raw_x, raw_y, fit);
#else
    (void) x, (void) y, (void) raw_x, (void) raw_y, (void) fit;
    return false;
#endif
}

void panel_touch_counts(uint32_t *samples, uint32_t *errors)
{
    *samples = s_touch_samples;
    *errors = s_touch_errors;
}

#if PANEL_HAS_XPT2046
/* @req HW-277: the press rule decides, and a light sample keeps the last point. */
static bool resistive_down(uint16_t *x, uint16_t *y)
{
    xpt2046_touch_t touch = panel_xpt2046_touch();
    if (touch == XPT2046_WEAK) {
        *x = (uint16_t) s_live_x;
        *y = (uint16_t) s_live_y;
    }
    return touch != XPT2046_UP;
}
#endif

/* One sample under the latch: the poll gap, an edge into the ring, the live point. x and y are read only while down. */
static void latch_sample(bool down, bool lost, const uint16_t *x, const uint16_t *y, uint32_t gap, uint32_t stamp)
{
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
    s_live_lost = lost;
    taskEXIT_CRITICAL(&s_latch);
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

        uint16_t x[1], y[1], strength[1] = {UINT16_MAX};
        uint8_t  count = 0;
        esp_err_t read = esp_lcd_touch_read_data(s_touch);
        s_touch_errors += read != ESP_OK;
        board_io_i2c_note(s_touch_bus, read);   /* @req HW-48 */
        bool down = esp_lcd_touch_get_coordinates(s_touch, x, y, strength, &count, 1)
                    && count;
#if PANEL_HAS_XPT2046
        if (s_touch_resistive) {
            down = resistive_down(x, y);
        }
#endif
        if (down && count) {   /* a light sample may carry no point (HW-277) */
            note_raw(x[0], y[0], strength[0]);   /* @req HW-75 */
        }

        uint32_t t, stamp = stamp_us(&t);
        uint32_t gap = t - last;
        note_worst(&s_worst_poll_gap, gap);
        last = t;

        bool lost = false;
#if PANEL_HAS_XPT2046
        lost = s_touch_resistive && panel_xpt2046_lost();   /* @req HW-277 */
#endif

        latch_sample(down, lost, x, y, gap, stamp);
    }
}

/* One sample to lumilang_input(); true: the ring holds more. */
static bool touch_take(void)
{
    static uint32_t last_read;
    uint32_t t, sample, stamp = stamp_us(&t);
    uint32_t gap = last_read ? t - last_read : 0;
    note_worst(&s_worst_read_gap, gap);
    last_read = t;

    int32_t x, y;
    bool    down, buffered, lost = false;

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
        lost = s_live_lost;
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

    int point_x = (int) x, point_y = (int) y;
    pixel_fix_touch(panel_rotation_frame(), &point_x, &point_y);   /* @req HW-95: LVGL's lines are not the glass's */
    x = point_x;
    y = point_y;
    uint32_t ms = lv_tick_get();
    bool told = true;
#if PANEL_HAS_XPT2046
    static uint32_t told_ms;
    told = !s_touch_resistive || xpt2046_told(down, lost, told_ms, &ms);   /* @req HW-277 */
    told_ms = told ? ms : told_ms;
#endif
    (void) lost;
    if (told) {
        lumilang_input(x, y, down, ms);   /* @req UI-113 */
    }
    return buffered;
}

/* The backlog, then once more for the live state - which ends the loop, because that take finds the ring empty. */
static void touch_read(void)
{
    while (touch_take()) {
    }
}
/* @req end */


/* A transfer the hardware reported finished; from the transfer ISR. */
void panel_input_note_flush(void)
{
    s_flushes++;
}

/* A whole flush is on the glass: the done stamp lat_settle() reads. */
void panel_input_flush_stamp(void)
{
    s_flush_done_us = now_us();
    __atomic_store_n(&s_flush_done, s_flush_done + 1, __ATOMIC_RELEASE);
}

void panel_input_flush_counts(uint32_t *sent, uint32_t *done)
{
    *sent = s_flush_sent;
    *done = __atomic_load_n(&s_flush_done, __ATOMIC_ACQUIRE);
}

void panel_input_start(esp_lcd_touch_handle_t touch, i2c_master_bus_handle_t bus, bool resistive)
{
    s_touch = touch;
    s_touch_bus = bus;
    s_touch_resistive = resistive;
    if (!lumilang_pointer_start(touch_read)) {
        ESP_LOGE(TAG, "no memory for the pointer clock: the glass is not read");
    }

    /* @req UI-17
     *
     * Above the LVGL task's priority 5 and pinned to the other core, which
     * are two ways of saying the same thing and both are wanted: priority
     * is what preempts a redraw, and the core split is what keeps the
     * sampler off the one that is busy rendering. Its stack is
     * TOUCH_STACK, bounded above; it reports nothing and never allocates. */
#if CONFIG_SPIRAM && CONFIG_IDF_TARGET_ESP32S3
    /* In PSRAM, internal as the fallback: stackbound.json's psram `touch` proves it on the esp32s3 build. @req DEV-54 */
    if (xTaskCreatePinnedToCoreWithCaps(touch_task, "touch", TOUCH_STACK, NULL, 6, &s_touch_task, 1,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS) {
        return;
    }
#endif
    xTaskCreatePinnedToCore(touch_task, "touch", TOUCH_STACK, NULL, 6, &s_touch_task, 1);
}
