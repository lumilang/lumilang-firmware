/*
 * An XPT2046 resistive touch controller on SPI (HW-87): the server names a controller and pins to try, or the
 * run tries the common case itself when the operator said there is touch and no I2C part answered. Which board
 * that makes it is the server's call; this file reads the part, judges a press and a release, and fits the glass.
 */
/* @req HW-87 @req HW-107 begin */
#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

#include "board_io_touch_spi.h"
#include "panel_map.h"
#include "logic.h"
#include "probe.h"

#define CHIP_SELECT_MOST 4
#define INTERRUPT_MOST 8
#define SAMPLE_MS 20
#define TAP_SAMPLE_MS 10        /* the panel's own GEST_SAMPLE_MS: the press rule counts samples (HW-277) */
#define TAP_RUN 8               /* good samples that make a tap */
#define TAP_QUIET 10            /* samples up in a row that end it */
#define PRESS_LEAD_MS 3000      /* press=1: time to read what to do... */
#define PRESS_RECORD_MS 5000    /* ...then this long recorded */
#define TAPS_AGAIN 2            /* corners asked a second time when a tap does not agree with the others */
#define TAP_OFF_TENTHS 25       /* tenths of a millimetre off the common fit: a slip, where aim alone stays under it 99 times in 100 */
#define TAP_TIMEOUT_MS 60000
#define MARK_TIMEOUT_MS 20000   /* a mark the owner does not touch ends the test, as its page's Skip would */

enum { PHASE_IDLE, PHASE_HELD, PHASE_RELEASED };

typedef struct {
    int chip_selects[CHIP_SELECT_MOST], chip_select_count;
    int interrupts[INTERRUPT_MOST], interrupt_count;
    int clock, data_out, data_in;   /* an own bus; clock -1: the display's */
    bool taps, press;
} job_t;

static board_io_xpt2046_t s_wires[CHIP_SELECT_MOST];
static xpt2046_rule_t s_press[CHIP_SELECT_MOST];   /* each part's noise at rest, learned from the idle samples on */
static probe_xpt2046_t s_found = {.chip_select = -1, .data_in = -1, .interrupt = -1};
static bool s_touch_claimed;
static uint64_t s_touch_moved;

void probe_xpt2046_note_touch(uint64_t moved)
{
    s_touch_claimed = true;
    s_touch_moved = moved;
}

/* ---- the pins ----------------------------------------------------------- */

static bool display_pin(int gpio)
{
    const probe_board_t *board = probe_panel_board();
    for (int slot = 0; board && slot < 8; slot++) {
        if (board->sig[slot] == gpio) {
            return true;
        }
    }
    return false;
}

static bool readable(int gpio)
{
    return gpio >= 0 && gpio <= 48 && (!probe_pin_is_dangerous(gpio) || pin_read_only(probe_chip_kind(), gpio));
}

/* What `step` refuses, a display pin, or a pin read low under the pull-up: held high is a CS's own pull-up. */
static const char *drive_refused(int gpio)
{
    const char *why = probe_step_pin_refused(gpio, NULL);
    if (why || display_pin(gpio)) {
        return why ? why : "a pin of the display bus";
    }
    gpio_config_t input = {.pin_bit_mask = 1ULL << gpio, .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE};
    gpio_config(&input);
    esp_rom_delay_us(1000);
    bool low = gpio_get_level(gpio) == 0;
    probe_release_one(gpio);
    return low ? "read low under the pull-up - something drives it" : NULL;
}

static bool refuse(int gpio, const char *why)
{
    probe_emitf("{\"t\":\"err\",\"msg\":\"xpt2046 refused: GPIO %d is %s\",\"pin\":%d}", gpio, why, gpio);
    return true;
}

static bool job_refused(const job_t *job)
{
    const int driven[2] = {job->clock, job->data_out};
    for (int index = 0; index < 2 && job->clock >= 0; index++) {
        const char *why = drive_refused(driven[index]);
        if (why) {
            return refuse(driven[index], why);
        }
    }
    for (int index = 0; index < job->chip_select_count; index++) {
        const char *why = drive_refused(job->chip_selects[index]);
        if (why) {
            return refuse(job->chip_selects[index], why);
        }
    }
    if (job->clock >= 0 && (!readable(job->data_in) || display_pin(job->data_in))) {
        return refuse(job->data_in, "neither safe to drive nor input-only, or a display pin");
    }
    for (int index = 0; index < job->interrupt_count; index++) {
        if (!readable(job->interrupts[index]) || display_pin(job->interrupts[index])) {
            return refuse(job->interrupts[index], "neither safe to drive nor input-only, or a display pin");
        }
    }
    return false;
}

/* ---- the bus ------------------------------------------------------------ */

static void output_high(int gpio)
{
    gpio_set_level(gpio, 1);   /* latch before enabling */
    gpio_config_t output = {.pin_bit_mask = 1ULL << gpio, .mode = GPIO_MODE_OUTPUT};
    gpio_config(&output);
    gpio_set_level(gpio, 1);
}

static void input(int gpio)
{
    bool pull = !pin_read_only(probe_chip_kind(), gpio);
    gpio_config_t config = {.pin_bit_mask = 1ULL << gpio, .mode = GPIO_MODE_INPUT,
                            .pull_up_en = pull ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE};
    gpio_config(&config);
}

static void bus_open(const job_t *job)
{
    for (int index = 0; index < job->interrupt_count; index++) {
        input(job->interrupts[index]);
    }
    memset(s_press, 0, sizeof s_press);
    for (int index = 0; index < job->chip_select_count; index++) {
        s_wires[index] = (board_io_xpt2046_t) {.chip_select = job->chip_selects[index], .clock = job->clock,
                                               .data_out = job->data_out, .data_in = job->data_in};
    }
    if (job->clock >= 0) {
        gpio_set_level(job->clock, 0);
        gpio_set_level(job->data_out, 0);
        gpio_config_t clock = {.pin_bit_mask = 1ULL << job->clock | 1ULL << job->data_out, .mode = GPIO_MODE_OUTPUT};
        gpio_config(&clock);
        input(job->data_in);
        for (int index = 0; index < job->chip_select_count; index++) {
            output_high(job->chip_selects[index]);
        }
        return;
    }
    for (int index = 0; index < job->chip_select_count; index++) {
        if (!board_io_xpt2046_attach(&s_wires[index])) {
            probe_emitf("{\"t\":\"err\",\"msg\":\"xpt2046: the display's spi bus refused CS %d\"}",
                        job->chip_selects[index]);
        }
    }
}

static void bus_close(const job_t *job)
{
    for (int index = 0; index < job->chip_select_count; index++) {
        board_io_xpt2046_detach(&s_wires[index]);
        probe_release_one(job->chip_selects[index]);
    }
    for (int index = 0; index < job->interrupt_count; index++) {
        probe_release_one(job->interrupts[index]);
    }
    if (job->clock >= 0) {
        probe_release_one(job->clock);
        probe_release_one(job->data_out);
        probe_release_one(job->data_in);
    }
}

static void read_sample(int slot, xpt2046_sample_t *sample)
{
    board_io_xpt2046_sample_t counts;
    board_io_xpt2046_sample(&s_wires[slot], &counts);
    *sample = (xpt2046_sample_t) {.z1 = counts.z1, .z2 = counts.z2, .x = counts.x, .y = counts.y};
}

/* ---- press and release -------------------------------------------------- */

static void tally_add(xpt2046_tally_t *tally, int phase, bool expected)
{
    int *count = phase == PHASE_IDLE ? &tally->idle_count : phase == PHASE_HELD ? &tally->held_count
                                                                                : &tally->released_count;
    int *matched = phase == PHASE_IDLE ? &tally->idle_at_rest : phase == PHASE_HELD ? &tally->held_pressed
                                                                                    : &tally->released_at_rest;
    (*count)++;
    *matched += expected;
}

typedef struct {
    xpt2046_tally_t chip_selects[CHIP_SELECT_MOST], interrupts[INTERRUPT_MOST];
    bool asked[CHIP_SELECT_MOST];
} tallies_t;

/* `count` rounds: each INT read before the conversions mask it, then one record per CS asked. */
static void sample_phase(const job_t *job, int phase, int count, tallies_t *tallies)
{
    static const char *const NAMES[] = {"idle", "held", "released"};
    for (int round = 0; round < count; round++) {
        char levels[INTERRUPT_MOST * 3] = "";
        for (int index = 0; index < job->interrupt_count; index++) {
            int level = gpio_get_level(job->interrupts[index]);
            size_t used = strlen(levels);
            tally_add(&tallies->interrupts[index], phase, phase == PHASE_HELD ? level == 0 : level == 1);
            snprintf(levels + used, sizeof levels - used, "%s%d", index ? "," : "", level);
        }
        for (int slot = 0; slot < job->chip_select_count; slot++) {
            if (!tallies->asked[slot]) {
                continue;
            }
            xpt2046_sample_t sample;
            read_sample(slot, &sample);
            bool pressed = xpt2046_sample_press(&s_press[slot], &sample) != XPT2046_UP;
            tally_add(&tallies->chip_selects[slot], phase, phase == PHASE_HELD ? pressed : xpt2046_at_rest(&sample));
            probe_emitf("{\"t\":\"xpt2046\",\"phase\":\"%s\",\"cs\":%d,\"s\":[%d,%d,%d,%d],\"int\":[%s]}",
                        NAMES[phase], job->chip_selects[slot], sample.z1, sample.z2, sample.x, sample.y, levels);
        }
        vTaskDelay(pdMS_TO_TICKS(SAMPLE_MS));
    }
}

static bool ask_ready(const char *id, const char *question, const char *ready)
{
    const probe_option_t options[] = {{"ready", ready}, {"skip", "Skip this"}};
    return probe_ask(id, question, PROBE_UI_BUTTONS, options, 2, 60000) == 0;
}

/* The CS that answered at rest, pressed and released: its slot, or -1 when none or more than one did. */
static int judge(const job_t *job, tallies_t *tallies)
{
    int present = -1, count = 0, follows = -1;
    for (int slot = 0; slot < job->chip_select_count; slot++) {
        xpt2046_verdict_t verdict = xpt2046_verdict(&tallies->chip_selects[slot]);
        const xpt2046_tally_t *tally = &tallies->chip_selects[slot];
        probe_emitf("{\"t\":\"xpt2046\",\"phase\":\"verdict\",\"cs\":%d,\"verdict\":\"%s\",\"idle_at_rest\":%d,"
                    "\"idle\":%d,\"held_pressed\":%d,\"held\":%d,\"released_at_rest\":%d,\"released\":%d}",
                    job->chip_selects[slot], xpt2046_verdict_name(verdict), tally->idle_at_rest, tally->idle_count,
                    tally->held_pressed, tally->held_count, tally->released_at_rest, tally->released_count);
        if (verdict == XPT2046_PRESENT) {
            present = slot;
            count++;
        }
    }
    for (int index = 0; index < job->interrupt_count; index++) {
        bool followed = xpt2046_verdict(&tallies->interrupts[index]) == XPT2046_PRESENT;
        probe_emitf("{\"t\":\"xpt2046\",\"phase\":\"interrupt\",\"pin\":%d,\"follows\":%s,\"high_idle\":%d,"
                    "\"low_held\":%d,\"high_released\":%d}", job->interrupts[index], followed ? "true" : "false",
                    tallies->interrupts[index].idle_at_rest, tallies->interrupts[index].held_pressed,
                    tallies->interrupts[index].released_at_rest);
        follows = followed ? (follows == -1 ? job->interrupts[index] : -2) : follows;
    }
    s_found.interrupt = follows >= 0 ? follows : -1;
    return count == 1 ? present : -1;
}

/* The one slot whose CS answered at rest, or -1 when none or several did; `answering` counts them. */
static int answering_slot(const job_t *job, const tallies_t *tallies, int *answering)
{
    int found = -1;
    *answering = 0;
    for (int slot = 0; slot < job->chip_select_count; slot++) {
        if (xpt2046_answers_at_rest(&tallies->chip_selects[slot])) {
            found = slot;
            (*answering)++;
        }
    }
    return found;
}

/* ---- the corners -------------------------------------------------------- */

/* @req HW-277. Eight good samples, then a release; the tap is the whole press's point (xpt2046_press_point). A light sample between them is
 * left out, and only a lifted finger starts the tap again. False on the timeout. */
static bool wait_tap(int slot, xpt2046_tap_t *tap, int timeout_ms)
{
    TickType_t end = xTaskGetTickCount() + pdMS_TO_TICKS(timeout_ms);
    xpt2046_press_t press = {.count = 0};
    int run = 0, quiet = 0;
    while (run < TAP_RUN && xTaskGetTickCount() < end && !probe_console_line_waiting()) {
        xpt2046_sample_t sample;
        read_sample(slot, &sample);
        xpt2046_touch_t touch = xpt2046_sample_press(&s_press[slot], &sample);
        if (touch == XPT2046_UP) {
            run = press.count = 0;
        } else if (touch == XPT2046_DOWN) {
            run++;
            xpt2046_press_add(&press, &sample);
        }
        vTaskDelay(pdMS_TO_TICKS(TAP_SAMPLE_MS));
    }
    while (run == TAP_RUN && quiet < TAP_QUIET && xTaskGetTickCount() < end) {
        xpt2046_sample_t sample;
        read_sample(slot, &sample);
        xpt2046_touch_t touch = xpt2046_sample_press(&s_press[slot], &sample);
        quiet = touch == XPT2046_UP ? quiet + 1 : 0;
        if (touch == XPT2046_DOWN) {
            xpt2046_press_add(&press, &sample);
        }
        vTaskDelay(pdMS_TO_TICKS(TAP_SAMPLE_MS));
    }
    tap->raw_x = tap->raw_y = -1;
    return run == TAP_RUN && xpt2046_press_point(&press, &tap->raw_x, &tap->raw_y);
}

/* @req HW-277. The two-minute measurement: every sample untouched, then of a light and a normal press on each corner and in the
 * middle. panel/test/test_xpt2046_press.c reads the lines and says what the rule makes of them. */
static void record_presses(const job_t *job, int slot)
{
    static const char *const PLACES[] = {"top-left", "top-right", "bottom-left", "bottom-right", "middle"};
    static const char *const KINDS[] = {"light", "normal"};
    static const char *const HOW[] = {"touch it as LIGHTLY as you would like to on the finished panel", "press it as you normally would"};
    for (int step = 0; step <= 10 && !probe_console_line_waiting(); step++) {
        int place = (step - 1) / 2, kind = (step - 1) % 2;
        probe_fill(0x0000);
        if (step && place < 4) {
            probe_mark_aim(place, 0x07E0);
        }
        if (step) {
            probe_emitf("{\"t\":\"note\",\"msg\":\"%s: in 3 s %s, and hold until the next line\"}", PLACES[place], HOW[kind]);
        } else {
            probe_emitf("{\"t\":\"note\",\"msg\":\"hands off the screen for 8 s\"}");
        }
        vTaskDelay(pdMS_TO_TICKS(PRESS_LEAD_MS));
        for (int taken = 0; taken < PRESS_RECORD_MS / SAMPLE_MS && !probe_console_line_waiting(); taken++) {
            xpt2046_sample_t sample;
            read_sample(slot, &sample);
            probe_emitf("{\"t\":\"xpt2046\",\"phase\":\"%s\",\"cs\":%d,\"s\":[%d,%d,%d,%d],\"place\":\"%s\"}", step ? KINDS[kind] : "rest",
                        job->chip_selects[slot], sample.z1, sample.z2, sample.x, sample.y, step ? PLACES[place] : "none");
            vTaskDelay(pdMS_TO_TICKS(SAMPLE_MS));
        }
    }
    probe_fill(0x0000);
}

/* One tap on the cross in a corner's green square. */
static bool ask_tap(const job_t *job, int slot, const xpt2046_frame_t *frame, int corner, xpt2046_tap_t *tap, int timeout_ms)
{
    static const char *const CORNERS[] = {"top-left", "top-right", "bottom-left", "bottom-right"};
    touch_mark_centre(corner, frame->width, frame->height, &tap->target_x, &tap->target_y);
    probe_fill(0x0000);
    probe_mark_aim(corner, 0x07E0);
    probe_emitf("{\"t\":\"note\",\"msg\":\"press the cross in the GREEN square (%s) firmly until it goes, then let go - "
                "a fingernail or stylus works best on a resistive screen\"}", CORNERS[corner]);
    bool tapped = wait_tap(slot, tap, timeout_ms);
    probe_emitf("{\"t\":\"xpt2046\",\"phase\":\"tap\",\"cs\":%d,\"corner\":\"%s\",\"x\":%d,\"y\":%d,"
                "\"raw_x\":%d,\"raw_y\":%d,\"tapped\":%s}", job->chip_selects[slot], CORNERS[corner],
                tap->target_x, tap->target_y, tap->raw_x, tap->raw_y, tapped ? "true" : "false");
    return tapped;
}

/* @req HW-280. A slip shows as a corner that disagrees with its two neighbours: that corner alone is asked again, at most TAPS_AGAIN times, no
 * corner twice. One nobody taps again keeps its first tap. */
static void taps_settle(const job_t *job, int slot, const xpt2046_frame_t *frame, xpt2046_tap_t taps[4], int timeout_ms)
{
    const probe_board_t *board = probe_panel_board();
    int limit = touch_pixels(TAP_OFF_TENTHS, board->width, board->height, board->width_mm, board->diagonal_mm);
    unsigned asked = 0;
    for (int again = 0; again < TAPS_AGAIN; again++) {
        int off, corner = xpt2046_worst_tap(frame, taps, limit, asked, &off);
        if (corner < 0) {
            return;
        }
        asked |= 1u << corner;
        probe_emitf("{\"t\":\"xpt2046\",\"phase\":\"again\",\"cs\":%d,\"off\":%d,\"limit\":%d}", job->chip_selects[slot], off, limit);
        xpt2046_tap_t tap;
        if (!ask_tap(job, slot, frame, corner, &tap, timeout_ms)) {
            return;
        }
        taps[corner] = tap;
    }
}

/* A tap on each corner's cross, each within `timeout_ms`, and a slipped one again: how many were made, stopping at the first that was not. */
static int collect_taps(const job_t *job, int slot, const xpt2046_frame_t *frame, xpt2046_tap_t taps[4], int timeout_ms)
{
    int made = 0;
    while (made < 4 && ask_tap(job, slot, frame, made, &taps[made], timeout_ms)) {
        made++;
    }
    if (made == 4) {
        taps_settle(job, slot, frame, taps, timeout_ms);
    }
    probe_fill(0x0000);
    return made;
}

/* @req HW-280. The frame the fit is made in: the panel's own way from the controller to the picture as drawn here, unturned - the picture's flips,
 * the touch-only keys and the mounting rotation (board_io_touch_flip) - so its `tcal` is this fit (HW-40, HW-191). */
static xpt2046_frame_t touch_frame(const probe_board_t *board)
{
    board_io_flip_t flip = board_io_touch_flip(probe_picture_flip(), probe_touch_flips(), probe_touch_mount(), 0);
    return (xpt2046_frame_t) {board->width, board->height, flip.swap_xy, flip.mirror_x, flip.mirror_y};
}

static void fit_corners(const job_t *job, int slot, const xpt2046_frame_t *frame)
{
    xpt2046_tap_t taps[4];
    if (collect_taps(job, slot, frame, taps, TAP_TIMEOUT_MS) < 4) {
        return;
    }
    s_found.fitted = xpt2046_corner_fit(frame, taps, &s_found.fit);
    probe_emitf("{\"t\":\"xpt2046\",\"phase\":\"fit\",\"ok\":%s,\"x0\":%d,\"x1\":%d,\"y0\":%d,\"y1\":%d,\"swap\":%d,"
                "\"frame\":{\"width\":%d,\"height\":%d,\"swap_xy\":%s,\"mirror_x\":%s,\"mirror_y\":%s}}",
                s_found.fitted ? "true" : "false", s_found.fit.x0, s_found.fit.x1, s_found.fit.y0, s_found.fit.y1,
                s_found.fit.swap, frame->width, frame->height, frame->swap_xy ? "true" : "false",
                frame->mirror_x ? "true" : "false", frame->mirror_y ? "true" : "false");
}

/* ---- the step ----------------------------------------------------------- */

static void emit_begin(const job_t *job)
{
    char chip_selects[CHIP_SELECT_MOST * 4], interrupts[INTERRUPT_MOST * 4], drove[(CHIP_SELECT_MOST + 2) * 4];
    char read_only[INTERRUPT_MOST * 4 + 4], straps[48];

    int driven[CHIP_SELECT_MOST + 2], driven_count = 0, quiet[INTERRUPT_MOST + 1], quiet_count = 0;
    for (int index = 0; index < job->chip_select_count; index++) {
        driven[driven_count++] = job->chip_selects[index];
    }
    if (job->clock >= 0) {
        driven[driven_count++] = job->clock;
        driven[driven_count++] = job->data_out;
    }
    for (int index = 0; index < job->interrupt_count; index++) {
        if (pin_read_only(probe_chip_kind(), job->interrupts[index])) {
            quiet[quiet_count++] = job->interrupts[index];
        }
    }
    if (job->clock >= 0 && pin_read_only(probe_chip_kind(), job->data_in)) {
        quiet[quiet_count++] = job->data_in;
    }
    pl_join_ints(chip_selects, sizeof chip_selects, job->chip_selects, job->chip_select_count);
    pl_join_ints(interrupts, sizeof interrupts, job->interrupts, job->interrupt_count);
    pl_join_ints(drove, sizeof drove, driven, driven_count);
    pl_join_ints(read_only, sizeof read_only, quiet, quiet_count);
    probe_straps_note(driven, driven_count, straps, sizeof straps);
    const probe_board_t *board = probe_panel_board();
    bool own = job->clock >= 0;
    probe_emitf("{\"t\":\"xpt2046\",\"phase\":\"begin\",\"bus\":\"%s\",\"sck\":%d,\"mosi\":%d,\"miso\":%d,"
                "\"cs\":[%s],\"int\":[%s],\"read_only\":[%s],\"drove\":[%s],\"hz\":%d,\"bit_banged\":%s%s}",
                own ? "own" : "display",
                own ? job->clock : board->sig[0], own ? job->data_out : board->sig[1],
                own ? job->data_in : board->sig[2], chip_selects, interrupts, read_only, drove,
                own ? 0 : BOARD_IO_XPT2046_PROBE_HZ, own ? "true" : "false", straps);
}

/* Rest, press, release, then the corners: the CS found, or -1. The bus is closed on every way out. */
static int run(const job_t *job, const xpt2046_frame_t *frame)
{
    tallies_t tallies;
    memset(&tallies, 0, sizeof tallies);
    emit_begin(job);
    bus_open(job);
    bool any = false;
    for (int slot = 0; slot < job->chip_select_count; slot++) {
        tallies.asked[slot] = true;
    }
    sample_phase(job, PHASE_IDLE, 16, &tallies);
    for (int slot = 0; slot < job->chip_select_count; slot++) {
        tallies.asked[slot] = xpt2046_answers_at_rest(&tallies.chip_selects[slot]);
        any = any || tallies.asked[slot];
    }
    if (any && ask_ready("touch.press", "Press and HOLD the screen firmly with a fingertip, fingernail or stylus, "
                         "and keep holding until asked to let go", "I am pressing it now")) {
        sample_phase(job, PHASE_HELD, 30, &tallies);
        if (ask_ready("touch.release", "Let go of the screen, then confirm", "Nothing is touching it")) {
            sample_phase(job, PHASE_RELEASED, 16, &tallies);
        }
    }
    int found = judge(job, &tallies);
    if (found >= 0 && job->taps && frame && probe_panel_is_up()) {
        fit_corners(job, found, frame);
    }
    bus_close(job);
    return found;
}

static bool job_word(void *target, const char *key, char *value)
{
    job_t *job = target;
    int levels[INTERRUPT_MOST];
    return !strcmp(key, "cs") ? probe_pin_levels_parse(value, job->chip_selects, levels, &job->chip_select_count,
                                                       CHIP_SELECT_MOST)
         : !strcmp(key, "int") ? probe_pin_levels_parse(value, job->interrupts, levels, &job->interrupt_count,
                                                        INTERRUPT_MOST)
         : !strcmp(key, "sck") ? probe_pin_number(value, &job->clock)
         : !strcmp(key, "mosi") ? probe_pin_number(value, &job->data_out)
         : !strcmp(key, "miso") ? probe_pin_number(value, &job->data_in)
         : !strcmp(key, "press") ? (job->press = !strcmp(value, "1")) || !strcmp(value, "0")
         : !strcmp(key, "taps") ? (job->taps = !strcmp(value, "1")) || !strcmp(value, "0") : false;
}

/* What the job left empty: every input-only pin and `moved` as INT. CS is the server's to name (`cs=`). */
static void defaults(job_t *job, uint64_t moved)
{
    bool interrupts = !job->interrupt_count;
    for (int gpio = 0; interrupts && gpio < 49; gpio++) {
        bool candidate = pin_read_only(probe_chip_kind(), gpio) || (moved >> gpio & 1ULL);
        if (candidate && readable(gpio) && !display_pin(gpio) && job->interrupt_count < INTERRUPT_MOST) {
            job->interrupts[job->interrupt_count++] = gpio;
        }
    }
}

static bool own_pins_named(const job_t *job)
{
    return job->clock >= 0 || job->data_out >= 0 || job->data_in >= 0;
}

static bool own_pins_whole(const job_t *job)
{
    return job->clock >= 0 && job->data_out >= 0 && job->data_in >= 0;
}

/* A panel up on SPI with a MISO to read through and a CS of its own: one tied low would take every byte as a command. */
static bool display_bus_ready(void)
{
    const probe_board_t *board = probe_panel_board();
    return probe_panel_is_up() && board && board->bus == BUS_SPI && board->sig[2] >= 0 && board->sig[3] >= 0;
}

static void remember(const job_t *job, int found)
{
    s_found.found = found >= 0;
    s_found.chip_select = found >= 0 ? job->chip_selects[found] : -1;
    s_found.data_in = job->clock >= 0 ? job->data_in : probe_panel_board()->sig[2];
}

/* `xpt2046 [cs=G,...] [int=G,...] [sck=G mosi=G miso=G] [taps=1]`: the server's controller, tried on its pins. */
void probe_xpt2046_command(char *words)
{
    job_t job = {.clock = -1, .data_out = -1, .data_in = -1};
    s_found = (probe_xpt2046_t) {.chip_select = -1, .data_in = -1, .interrupt = -1};
    bool parsed = probe_words_parse(words, job_word, &job);
    bool own = own_pins_named(&job);
    if (!parsed || job.press || probe_safe_mode() || (own && !own_pins_whole(&job))
        || (!own && !display_bus_ready())) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"usage: xpt2046 [cs=G,...] [int=G,...] [sck=G mosi=G miso=G] [taps=1] "
                    "- without sck/mosi/miso a panel must be up on SPI with a MISO and a CS; not in safe mode\"}");
        return;
    }
    defaults(&job, 0);
    if (!job.chip_select_count || job_refused(&job)) {
        probe_emitf("{\"t\":\"xpt2046\",\"phase\":\"refused\",\"cs_candidates\":%d}", job.chip_select_count);
        return;
    }
    const probe_board_t *board = probe_panel_board();
    xpt2046_frame_t frame = {0};
    if (board) {
        frame = touch_frame(board);
    }
    remember(&job, run(&job, board ? &frame : NULL));
}

/* Each tap as the controller's counts and, once four taps made a fit, the frame's coordinates and whether they lie within the mark's reach. */
static void taps_to_hits(const xpt2046_frame_t *frame, const xpt2046_tap_t taps[4], int made, bool fitted, const xpt_cal_t *fit, probe_hit_t hits[4])
{
    for (int mark = 0; mark < made; mark++) {
        hits[mark] = (probe_hit_t) {.tapped = true, .hit = true, .x = -1, .y = -1, .raw_x = taps[mark].raw_x, .raw_y = taps[mark].raw_y};
        if (fitted) {
            xpt2046_apply(frame, fit, taps[mark].raw_x, taps[mark].raw_y, &hits[mark].x, &hits[mark].y);
            hits[mark].dx = hits[mark].x - taps[mark].target_x;
            hits[mark].dy = hits[mark].y - taps[mark].target_y;
            hits[mark].hit = touch_within(hits[mark].dx, hits[mark].dy, probe_touch_reach_pixels());
        }
    }
}

/* Why the marks cannot be tried on these words and this panel, else NULL with the job filled: on the display's bus, or whole pins of its own. */
static const char *marks_refused(char *words, job_t *job)
{
    if (!probe_words_parse(words, job_word, job) || job->taps || (own_pins_named(job) && !own_pins_whole(job))) {
        return "other";
    }
    if (probe_safe_mode() || !(own_pins_named(job) ? probe_panel_is_up() : display_bus_ready())) {
        return "map_unready";
    }
    defaults(job, 0);
    return !job->chip_select_count || job_refused(job) ? "ctrl_refused" : NULL;
}

/* @req HW-107. The marks: the XPT2046 that answers at rest, a tap on each corner square, and the fit read back as the frame's
 * coordinates. NULL when it ran; else the cause class it could not. `press=1` records presses instead (record_presses). */
const char *probe_xpt2046_marks(char *words, probe_hit_t hits[4], int *chip_select, xpt_cal_t *fit)
{
    job_t job = {.clock = -1, .data_out = -1, .data_in = -1};
    s_found = (probe_xpt2046_t) {.chip_select = -1, .data_in = -1, .interrupt = -1};
    const char *refused = marks_refused(words, &job);
    if (refused) {
        return refused;
    }
    const probe_board_t *board = probe_panel_board();
    const xpt2046_frame_t frame = touch_frame(board);
    tallies_t tallies;
    memset(&tallies, 0, sizeof tallies);
    emit_begin(&job);
    bus_open(&job);
    memset(tallies.asked, true, job.chip_select_count);
    sample_phase(&job, PHASE_IDLE, 16, &tallies);
    int answering, found = answering_slot(&job, &tallies, &answering);
    if (job.press && answering == 1) {
        record_presses(&job, found);
    }
    xpt2046_tap_t taps[4];
    int made = answering == 1 && !job.press ? collect_taps(&job, found, &frame, taps, MARK_TIMEOUT_MS) : 0;
    s_found.fitted = made == 4 && xpt2046_corner_fit(&frame, taps, &s_found.fit);
    taps_to_hits(&frame, taps, made, s_found.fitted, &s_found.fit, hits);
    *fit = s_found.fitted ? s_found.fit : (xpt_cal_t) {0};
    bus_close(&job);
    remember(&job, answering == 1 ? found : -1);
    *chip_select = answering == 1 ? job.chip_selects[found] : -1;
    return answering == 0 ? "no_answer" : answering > 1 || job.press ? "other" : made < 4 && probe_console_line_waiting() ? "stopped" : NULL;
}

/* @req end */
