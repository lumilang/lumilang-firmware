/*
 * The touch test (HW-107): the marks of the staged map, one tap each, reported as the marks hit with the tap's
 * coordinates in the frame the probe draws in and the controller's own counts, so a later card of colour patches
 * reads the same line. The page decides what a result means; this file measures.
 */
/* @req HW-107 @req HW-123 begin */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "board_io.h"
#include "panel_map.h"
#include "logic.h"
#include "probe.h"

#define MARK_WAIT_MS 20000
#define MARK_COUNT 4
#define WAKE_WAIT_MS 5000
#define WAKE_STEP_MS 250

typedef struct {
    int sda, scl, reset, address, chip_select;
    bool own_bus;   /* `touch spi` with sck=, mosi= or miso= */
    char controller[16];
} touch_job_t;

/* The name sent, the id read (-1 none) and whether the two agree (-1: no id register). */
typedef struct {
    const char *controller;
    int chip_id, identified;
    xpt_cal_t fit;   /* @req HW-280. a resistive glass's, all 0 for none: the setup line's tcal once the test passed */
} part_evidence_t;

static int s_reach_pixels;   /* read while the staged map is up; the report is made after it is down */
static struct {
    bool found;
    board_io_flip_t flips;   /* the touch-only keys (tswap_xy, tmirror_x, tmirror_y) the taps call for */
} s_corrected;

static const char *const MARK_IDS[MARK_COUNT] = {"top-left", "top-right", "bottom-left", "bottom-right"};

/* @req HW-280. A passed test's fit as the setup line's tcal value, else null. */
static void fit_text(char *out, size_t size, const char *outcome, const xpt_cal_t *fit)
{
    snprintf(out, size, "null");
    if (!strcmp(outcome, "passed") && xpt_cal_ok(fit)) {
        snprintf(out, size, "\"%d,%d,%d,%d,%d\"", fit->x0, fit->x1, fit->y0, fit->y1, fit->swap);
    }
}

static void report(const char *bus, bool absent, const char *cause, const probe_hit_t hits[MARK_COUNT], int chip_select,
                   const part_evidence_t *part)
{
    char list[MARK_COUNT * 144] = "";
    int hit_count = 0;
    for (int mark = 0; mark < MARK_COUNT; mark++) {
        if (!hits[mark].tapped) {
            continue;
        }
        size_t used = strlen(list);
        snprintf(list + used, sizeof list - used,
                 "%s{\"id\":\"%s\",\"hit\":%s,\"x\":%d,\"y\":%d,\"dx\":%d,\"dy\":%d,\"misses\":%d,\"raw_x\":%d,\"raw_y\":%d}",
                 used ? "," : "", MARK_IDS[mark], hits[mark].hit ? "true" : "false", hits[mark].x, hits[mark].y,
                 hits[mark].dx, hits[mark].dy, hits[mark].misses, hits[mark].raw_x, hits[mark].raw_y);
        hit_count += hits[mark].hit;
    }
    const char *outcome = absent ? "absent" : cause ? "untestable" : hit_count == MARK_COUNT || s_corrected.found ? "passed" : "failed";
    char corrected[72] = "null";
    if (s_corrected.found && !absent && !cause) {
        snprintf(corrected, sizeof corrected, "{\"tswap_xy\":%d,\"tmirror_x\":%d,\"tmirror_y\":%d}", s_corrected.flips.swap_xy,
                 s_corrected.flips.mirror_x, s_corrected.flips.mirror_y);
    }
    char fit[40];
    fit_text(fit, sizeof fit, outcome, &part->fit);
    char cause_json[32] = "null";
    if (cause) {
        snprintf(cause_json, sizeof cause_json, "\"%s\"", cause);
    }
    probe_emitf("{\"t\":\"touch\",\"bus\":\"%s\",\"outcome\":\"%s\",\"cause\":%s,\"cs\":%d,\"hits\":[%s],"
                "\"reach\":%d,\"corrected\":%s,\"ctrl\":\"%s\",\"chip_id\":%d,\"identified\":%s,\"tcal\":%s}", bus, outcome, cause_json, chip_select, list,
                s_reach_pixels, corrected,
                part->controller, part->chip_id, part->identified < 0 ? "null" : part->identified ? "true" : "false", fit);
}

static bool i2c_word(void *target, const char *key, char *value)
{
    touch_job_t *job = target;
    if (!strcmp(key, "ctrl")) {
        snprintf(job->controller, sizeof job->controller, "%s", value);
        return true;
    }
    if (!strcmp(key, "addr")) {
        job->address = (int) strtol(value, NULL, 0);
        return job->address > 0 && job->address < 0x80;
    }
    return !strcmp(key, "rst") ? probe_pin_number(value, &job->reset)
           : !strcmp(key, "sda") ? (job->sda = atoi(value)) >= 0 : !strcmp(key, "scl") ? (job->scl = atoi(value)) >= 0 : false;
}

static bool is_cst816(const char *name) { return board_io_touch_kind(name) == BOARD_IO_TOUCH_CST816; }

/* A controller board_io opens over I2C; any other is said to have no driver rather than read with the wrong one. */
static bool driven_controller(const char *name)
{
    return !name[0] || board_io_touch_is_i2c(board_io_touch_kind(name));
}

/* A CST816 sleeps untouched and NACKs; with no reset to wake it the person is asked for a touch and the open retried. */
static probe_touch_open_t open_part(const touch_job_t *job, const probe_touch_part_t *part)
{
    probe_touch_open_t opened = probe_touch_open(part);
    if (opened == PROBE_TOUCH_SILENT && is_cst816(job->controller) && part->reset < 0) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"touch the screen once to wake the controller\"}");
        for (int waited = 0; opened == PROBE_TOUCH_SILENT && waited < WAKE_WAIT_MS; waited += WAKE_STEP_MS) {
            vTaskDelay(pdMS_TO_TICKS(WAKE_STEP_MS));
            opened = probe_touch_open(part);
        }
    }
    return opened;
}

int probe_touch_reach_pixels(void)
{
    const probe_board_t *board = probe_panel_board();
    return board ? touch_reach(board->width, board->height, board->width_mm, board->diagonal_mm) : TOUCH_SQUARE_HALF;
}

/* One tap against its mark; a miss leaves the square drawn, and the tap is told to the page as it lands. */
static bool judge_tap(int mark, int x, int y, int misses, probe_hit_t *hit)
{
    int width = probe_panel_width(), height = probe_panel_height(), centre_x, centre_y;
    touch_mark_centre(mark, width, height, probe_panel_round(), &centre_x, &centre_y);
    int offset_x = x - centre_x, offset_y = y - centre_y;
    bool within = touch_within(offset_x, offset_y, probe_touch_reach_pixels());
    *hit = (probe_hit_t) {.tapped = true, .hit = within, .x = x, .y = y, .dx = offset_x, .dy = offset_y, .raw_x = -1, .raw_y = -1,
                          .misses = misses};
    probe_emitf("{\"t\":\"tap\",\"id\":\"%s\",\"hit\":%s,\"x\":%d,\"y\":%d,\"w\":%d,\"h\":%d,\"dx\":%d,\"dy\":%d}",
                MARK_IDS[mark], within ? "true" : "false", x, y, width, height, offset_x, offset_y);
    return within;
}

/* The controller's own point behind a tap read through `flip`: board_io_touch_read undone, with the maxima it frames. */
static void controller_point(board_io_flip_t flip, int width, int height, int x, int y, int *raw_x, int *raw_y)
{
    bool across = board_io_touch_across(flip.swap_xy, 0);
    int x_max = across ? height : width, y_max = across ? width : height;
    int before_x = flip.swap_xy ? y : x, before_y = flip.swap_xy ? x : y;
    *raw_x = flip.mirror_x ? x_max - before_x : before_x;
    *raw_y = flip.mirror_y ? y_max - before_y : before_y;
}

/* Whether `delta`, turned over the picture's flips, puts the last tap on each of the four marks within the reach. */
static bool flips_fit(board_io_flip_t picture, board_io_flip_t delta, const probe_hit_t hits[MARK_COUNT], int width, int height)
{
    for (int mark = 0; mark < MARK_COUNT; mark++) {
        int x, y, centre_x, centre_y;
        if (!hits[mark].tapped) {
            return false;
        }
        controller_point(picture, width, height, hits[mark].x, hits[mark].y, &x, &y);
        board_io_touch_read(picture, delta, 0, 0, width, height, &x, &y);
        touch_mark_centre(mark, width, height, probe_panel_round(), &centre_x, &centre_y);
        if (!touch_within(x - centre_x, y - centre_y, s_reach_pixels)) {
            return false;
        }
    }
    return true;
}

/* @req HW-107. The one of the eight touch-only flips that explains every tap, hits and misses; none or two or more explain nothing. */
static void orientation_found(const probe_hit_t hits[MARK_COUNT])
{
    board_io_flip_t picture = probe_picture_flip(), known = probe_touch_flips();
    board_io_flip_t read = {picture.swap_xy != known.swap_xy, picture.mirror_x != known.mirror_x, picture.mirror_y != known.mirror_y};
    int width = probe_panel_width(), height = probe_panel_height(), fits = 0;
    unsigned fitted = 0;
    for (unsigned bits = 0; bits < 8; bits++) {
        board_io_flip_t delta = {bits & 1, bits & 2, bits & 4};
        if (flips_fit(read, delta, hits, width, height)) {
            fits++;
            fitted = bits;
        }
    }
    s_corrected.found = fits == 1 && fitted != 0;
    /* what is reported replaces the line's touch keys: the ones it stated, turned by what the taps still called for */
    s_corrected.flips = (board_io_flip_t) {known.swap_xy != !!(fitted & 1), known.mirror_x != !!(fitted & 2),
                                           known.mirror_y != !!(fitted & 4)};
}

/* Each mark in turn, until a tap lands within its reach, MARK_WAIT_MS run out or the host sends a line, on the part just opened; the part and the screen are closed on the way out. */
static const char *tap_marks(probe_hit_t hits[MARK_COUNT])
{
    s_reach_pixels = probe_touch_reach_pixels();
    probe_hit_t first[MARK_COUNT] = {0};   /* each mark's first tap: aimed at the square, before the person hunted for a spot that answers */
    bool stopped = false;
    for (int mark = 0; mark < MARK_COUNT && !stopped; mark++) {
        probe_fill(0x0000);
        probe_mark_aim(mark, 0x07E0);
        probe_emitf("{\"t\":\"note\",\"msg\":\"touch the GREEN square (%s) until it goes\"}", MARK_IDS[mark]);
        TickType_t started = xTaskGetTickCount();
        bool landed = false, silent = false;
        for (int misses = 0; !landed && !silent; misses++) {
            int left = MARK_WAIT_MS - (int) ((xTaskGetTickCount() - started) * portTICK_PERIOD_MS);
            int x = -1, y = -1;
            silent = left <= 0 || !probe_touch_wait(&x, &y, left);
            landed = !silent && judge_tap(mark, x, y, misses, &hits[mark]);
            if (!silent && misses == 0) {
                first[mark] = hits[mark];
            }
        }
        stopped = silent && probe_console_line_waiting();
        if (silent && !hits[mark].tapped) {
            break;   /* nobody is tapping: the rest would only wait */
        }
    }
    /* A mirrored touch passes every square once the person finds the mirrored spot, so the first taps are asked first. */
    orientation_found(first);
    if (!s_corrected.found) {
        orientation_found(hits);
    }
    probe_fill(0x0000);
    probe_touch_close();
    return stopped ? "stopped" : NULL;
}

/* An STMPE610 on the display's SPI bus, opened through board_io and tapped as an I2C part is; on pins of its own it is not tried. */
static const char *spi_marks(const touch_job_t *job, probe_hit_t hits[MARK_COUNT])
{
    bool carried = !job->own_bus;
    probe_touch_open_t opened = carried ? probe_touch_open_spi(job->chip_select, &carried) : PROBE_TOUCH_UNUSABLE;
    if (!carried) {
        return "no_driver";
    }
    return opened == PROBE_TOUCH_OPENED ? tap_marks(hits) : "no_answer";
}

/* The named I2C part opened through board_io, then its marks; silence is `absent` only after a reset pulse or from a part that cannot sleep-NACK. */
static const char *i2c_marks(const touch_job_t *job, probe_hit_t hits[MARK_COUNT], bool *absent, part_evidence_t *part)
{
    const probe_board_t *board = probe_panel_board();
    part->controller = job->controller;
    part->chip_id = -1;
    part->identified = -1;
    if (!driven_controller(job->controller)) {
        return "no_driver";
    }
    int reset = job->reset >= 0 ? job->reset : board && board->touch[3] >= 0 ? board->touch[3] : -1;
    probe_touch_part_t wanted = {.sda = job->sda, .scl = job->scl, .reset = reset, .address = job->address,
                                 .controller = job->controller};
    probe_touch_open_t opened = board ? open_part(job, &wanted) : PROBE_TOUCH_UNUSABLE;
    if (opened != PROBE_TOUCH_OPENED) {
        *absent = opened == PROBE_TOUCH_SILENT && (reset >= 0 || !is_cst816(job->controller));
        return *absent ? "no_ack" : "no_answer";
    }
    part->chip_id = probe_touch_chip_id(&part->identified);
    return tap_marks(hits);
}

static bool spi_word(void *target, const char *key, char *value)
{
    touch_job_t *job = target;
    if (!strcmp(key, "ctrl")) {
        snprintf(job->controller, sizeof job->controller, "%s", value);
    } else if (!strcmp(key, "cs")) {
        job->chip_select = atoi(value);
    }
    job->own_bus = job->own_bus || !strcmp(key, "sck") || !strcmp(key, "mosi") || !strcmp(key, "miso");
    return true;
}

/* `ctrl=STMPE610` on `touch spi`: the one SPI part board_io reads through esp_lcd; any other SPI touch is the XPT2046's own test. */
static bool stmpe610_named(const char *words, touch_job_t *job)
{
    char copy[96];
    snprintf(copy, sizeof copy, "%s", words ? words : "");
    return probe_words_parse(copy, spi_word, job) && board_io_touch_kind(job->controller) == BOARD_IO_TOUCH_STMPE610;
}

/* The bus word and, for I2C, its pins; false (with the usage said) for anything else. */
static bool touch_parsed(char *words, bool *spi, touch_job_t *job, char **rest)
{
    char *bus = strtok_r(words, " ", rest);
    *spi = bus && !strcmp(bus, "spi");
    bool i2c = bus && !strcmp(bus, "i2c");
    bool pins = *spi || (i2c && probe_words_parse(*rest, i2c_word, job) && job->sda >= 0 && job->scl >= 0);
    if (pins && !*spi && job->reset >= 0 && (probe_pin_is_dangerous(job->reset) || job->reset == job->sda || job->reset == job->scl)) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"touch refused: GPIO %d cannot be the reset\",\"pin\":%d}", job->reset, job->reset);
        return false;
    }
    if (!pins) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"usage: touch spi cs=G[,G] [int=G,...] [sck=G mosi=G miso=G] [press=1] [ctrl=STMPE610] | touch i2c sda=G scl=G [ctrl=NAME] [rst=G] [addr=0xNN] - after lamp map\"}");
    }
    return pins;
}

/* `touch spi cs=G[,G] [int=G,...] [sck=G mosi=G miso=G] [press=1] [ctrl=STMPE610]` or `touch i2c sda=G scl=G [ctrl=NAME]`: the staged map up, four marks, one record. */
void probe_touch_command(char *words)
{
    touch_job_t job = {.sda = -1, .scl = -1, .reset = -1, .chip_select = -1};
    char *rest = NULL;
    bool spi;
    if (!touch_parsed(words, &spi, &job, &rest)) {
        return;
    }
    probe_hit_t hits[MARK_COUNT] = {{0}};
    s_reach_pixels = 0;
    s_corrected.found = false;
    int chip_select = -1;
    bool absent = false;
    bool stmpe610 = spi && stmpe610_named(rest, &job);
    part_evidence_t part = {.controller = stmpe610 ? job.controller : spi ? "XPT2046" : job.controller, .chip_id = -1, .identified = -1};
    const char *cause = probe_staged_up();
    if (!cause) {
        if (stmpe610) {
            chip_select = job.chip_select;
            cause = spi_marks(&job, hits);
        } else if (spi) {
            cause = probe_xpt2046_marks(rest, hits, &chip_select, &part.fit);
        } else {
            cause = i2c_marks(&job, hits, &absent, &part);
        }
        s_reach_pixels = probe_touch_reach_pixels();
        probe_staged_down();
    }
    for (int mark = 0; spi && !stmpe610 && !cause && !xpt_cal_ok(&part.fit) && mark < MARK_COUNT; mark++) {
        hits[mark].hit = false;   /* taps no fit explains are not hits */
    }
    report(spi ? "spi" : "i2c", absent, cause, hits, chip_select, &part);
}
/* @req end */
