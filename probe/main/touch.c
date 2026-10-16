/*
 * The touch test (HW-107): the marks of the staged map, one tap each, reported as the marks hit with the tap's
 * coordinates in the frame the probe draws in and the controller's own counts, so a later card of colour patches
 * reads the same line. The page decides what a result means; this file measures.
 */
/* @req HW-107 begin */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "panel_map.h"
#include "logic.h"
#include "probe.h"

#define MARK_WAIT_MS 20000
#define MARK_COUNT 4

typedef struct {
    int sda, scl;
    char controller[16];
} i2c_job_t;

static const char *const MARK_IDS[MARK_COUNT] = {"top-left", "top-right", "bottom-left", "bottom-right"};

static void report(const char *bus, const char *cause, const probe_hit_t hits[MARK_COUNT], int chip_select)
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
    const char *outcome = cause ? "untestable" : hit_count == MARK_COUNT ? "passed" : "failed";
    char cause_json[32] = "null";
    if (cause) {
        snprintf(cause_json, sizeof cause_json, "\"%s\"", cause);
    }
    probe_emitf("{\"t\":\"touch\",\"bus\":\"%s\",\"outcome\":\"%s\",\"cause\":%s,\"cs\":%d,\"hits\":[%s]}", bus, outcome,
                cause_json, chip_select, list);
}

static bool i2c_word(void *target, const char *key, char *value)
{
    i2c_job_t *job = target;
    if (!strcmp(key, "ctrl")) {
        snprintf(job->controller, sizeof job->controller, "%s", value);
        return true;
    }
    return !strcmp(key, "sda") ? (job->sda = atoi(value)) >= 0 : !strcmp(key, "scl") ? (job->scl = atoi(value)) >= 0 : false;
}

/* The probe drives only the FT5x06 family; another controller named is said to have no driver rather than read with the wrong one. */
static bool driven_controller(const char *name)
{
    return !name[0] || !strncmp(name, "FT", 2) || !strncmp(name, "ft", 2);
}

/* Each mark in turn: drawn alone, waited for, and judged by the quadrant it sits in. */
static const char *i2c_marks(const i2c_job_t *job, probe_hit_t hits[MARK_COUNT])
{
    const probe_board_t *board = probe_panel_board();
    if (!driven_controller(job->controller)) {
        return "no_driver";
    }
    if (!board || !probe_touch_open(job->sda, job->scl, board->swap_xy, board->mirror_x, board->mirror_y)) {
        return "no_answer";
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
    if (!pins) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"usage: touch spi cs=G[,G] [int=G,...] | touch i2c sda=G scl=G [ctrl=NAME] - after lamp map\"}");
    }
    return pins;
}

/* `touch spi cs=G[,G] [int=G,...]` or `touch i2c sda=G scl=G [ctrl=NAME]`: the staged map up, four marks, one record. */
void probe_touch_command(char *words)
{
    i2c_job_t job = {.sda = -1, .scl = -1};
    char *rest = NULL;
    bool spi;
    if (!touch_parsed(words, &spi, &job, &rest)) {
        return;
    }
    probe_hit_t hits[MARK_COUNT] = {{0}};
    int chip_select = -1;
    bool fitted = false;
    const char *cause = probe_staged_up();
    if (!cause) {
        cause = spi ? probe_xpt2046_marks(rest, hits, &chip_select, &fitted) : i2c_marks(&job, hits);
        probe_staged_down();
    }
    for (int mark = 0; spi && !cause && !fitted && mark < MARK_COUNT; mark++) {
        hits[mark].hit = false;   /* taps no fit explains are not hits */
    }
    report(spi ? "spi" : "i2c", cause, hits, chip_select);
}
/* @req end */
