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
    int sda, scl, reset, address;
    char controller[16];
} i2c_job_t;

/* The name sent, the id byte read (-1 none) and whether the two agree (-1: no id register). */
typedef struct {
    const char *controller;
    int chip_id, identified;
} part_evidence_t;

static const char *const MARK_IDS[MARK_COUNT] = {"top-left", "top-right", "bottom-left", "bottom-right"};

static void report(const char *bus, bool absent, const char *cause, const probe_hit_t hits[MARK_COUNT], int chip_select,
                   const part_evidence_t *part)
{
    char list[MARK_COUNT * 112] = "";
    int hit_count = 0;
    for (int mark = 0; mark < MARK_COUNT; mark++) {
        if (!hits[mark].tapped) {
            continue;
        }
        size_t used = strlen(list);
        snprintf(list + used, sizeof list - used, "%s{\"id\":\"%s\",\"hit\":%s,\"x\":%d,\"y\":%d,\"raw_x\":%d,\"raw_y\":%d}",
                 used ? "," : "", MARK_IDS[mark], hits[mark].hit ? "true" : "false", hits[mark].x, hits[mark].y,
                 hits[mark].raw_x, hits[mark].raw_y);
        hit_count += hits[mark].hit;
    }
    const char *outcome = absent ? "absent" : cause ? "untestable" : hit_count == MARK_COUNT ? "passed" : "failed";
    char cause_json[32] = "null";
    if (cause) {
        snprintf(cause_json, sizeof cause_json, "\"%s\"", cause);
    }
    probe_emitf("{\"t\":\"touch\",\"bus\":\"%s\",\"outcome\":\"%s\",\"cause\":%s,\"cs\":%d,\"hits\":[%s],"
                "\"ctrl\":\"%s\",\"chip_id\":%d,\"identified\":%s}", bus, outcome, cause_json, chip_select, list,
                part->controller, part->chip_id, part->identified < 0 ? "null" : part->identified ? "true" : "false");
}

static bool i2c_word(void *target, const char *key, char *value)
{
    i2c_job_t *job = target;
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

/* The families board_io opens that the probe drives; another controller is said to have no driver rather than read with the wrong one. */
static bool driven_controller(const char *name)
{
    return !name[0] || is_cst816(name) || board_io_touch_kind(name) == BOARD_IO_TOUCH_FT5X06;
}

/* A CST816 sleeps untouched and NACKs; with no reset to wake it the person is asked for a touch and the open retried. */
static probe_touch_open_t open_part(const i2c_job_t *job, const probe_touch_part_t *part)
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

/* Each mark in turn, judged by its quadrant; silence is `absent` only after a reset pulse or from a part that cannot sleep-NACK. */
static const char *i2c_marks(const i2c_job_t *job, probe_hit_t hits[MARK_COUNT], bool *absent, part_evidence_t *part)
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
    if (board) {
        wanted.swap_xy = board->swap_xy;
        wanted.mirror_x = board->mirror_x;
        wanted.mirror_y = board->mirror_y;
    }
    probe_touch_open_t opened = board ? open_part(job, &wanted) : PROBE_TOUCH_UNUSABLE;
    if (opened != PROBE_TOUCH_OPENED) {
        *absent = opened == PROBE_TOUCH_SILENT && (reset >= 0 || !is_cst816(job->controller));
        return *absent ? "no_ack" : "no_answer";
    }
    part->chip_id = probe_touch_chip_id();
    if (part->chip_id >= 0) {
        part->identified = board_io_cst816_identified(job->controller, (uint8_t) part->chip_id);
    }
    int width = probe_panel_width(), height = probe_panel_height();
    for (int mark = 0; mark < MARK_COUNT; mark++) {
        probe_fill(0x0000);
        probe_mark_corner(mark, 0x07E0);
        probe_emitf("{\"t\":\"note\",\"msg\":\"touch the GREEN square (%s) until it goes\"}", MARK_IDS[mark]);
        int x = -1, y = -1;
        if (!probe_touch_wait(&x, &y, MARK_WAIT_MS)) {
            break;
        }
        bool right = x >= width / 2, down = y >= height / 2;
        hits[mark] = (probe_hit_t) {.tapped = true, .hit = right == (mark & 1) && down == ((mark >> 1) & 1), .x = x, .y = y,
                                    .raw_x = -1, .raw_y = -1};
    }
    probe_fill(0x0000);
    probe_touch_close();
    return NULL;
}

/* The bus word and, for I2C, its pins; false (with the usage said) for anything else. */
static bool touch_parsed(char *words, bool *spi, i2c_job_t *job, char **rest)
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
        probe_emitf("{\"t\":\"err\",\"msg\":\"usage: touch spi cs=G[,G] [int=G,...] | touch i2c sda=G scl=G [ctrl=NAME] [rst=G] [addr=0xNN] - after lamp map\"}");
    }
    return pins;
}

/* `touch spi cs=G[,G] [int=G,...]` or `touch i2c sda=G scl=G [ctrl=NAME]`: the staged map up, four marks, one record. */
void probe_touch_command(char *words)
{
    i2c_job_t job = {.sda = -1, .scl = -1, .reset = -1};
    char *rest = NULL;
    bool spi;
    if (!touch_parsed(words, &spi, &job, &rest)) {
        return;
    }
    probe_hit_t hits[MARK_COUNT] = {{0}};
    int chip_select = -1;
    bool fitted = false;
    bool absent = false;
    part_evidence_t part = {.controller = spi ? "XPT2046" : job.controller, .chip_id = -1, .identified = -1};
    const char *cause = probe_staged_up();
    if (!cause) {
        if (spi) {
            cause = probe_xpt2046_marks(rest, hits, &chip_select, &fitted);
        } else {
            cause = i2c_marks(&job, hits, &absent, &part);
        }
        probe_staged_down();
    }
    for (int mark = 0; spi && !cause && !fitted && mark < MARK_COUNT; mark++) {
        hits[mark].hit = false;   /* taps no fit explains are not hits */
    }
    report(spi ? "spi" : "i2c", absent, cause, hits, chip_select, &part);
}
/* @req end */
