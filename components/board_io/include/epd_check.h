/* @req HW-133. What an e-paper's first bring-up and refresh showed on its pins, as facts and one verdict; portable so
 * components/board_io/test/test_board_io_epd.c checks it on the host. epd_panel.c fills it, up/device and the console's
 * `epd` say it. The verdict is about BUSY, never about the glass: only a person looking at it knows what it shows. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "board_io.h"   /* BOARD_IO_WITH_IT8951 */

typedef enum { EPD_FIRST_NOT_YET, EPD_FIRST_SENT, EPD_FIRST_SETTLED, EPD_FIRST_CAPPED } epd_first_t;

/* A full refresh of any panel here takes seconds (GDEY075T7: 3.5 s at 25 C); BUSY active for less did not drive it. */
#define EPD_CHECK_SHORT_MS 500
/* @req HW-241. An IT8951's GC16 runs about 450 ms (M5EPD's mode table); its LUTAFSR active this long drove the glass. */
#define EPD_CHECK_SHORT_TIMING_CONTROLLER_MS 200
/* BUSY active for less than this, in PON's wait and the refresh together, is no answer from the controller. */
#define EPD_CHECK_ANSWER_MS 40

/* One refresh's BUSY as seen from the panel: the level before the commands, when it was first seen active and when idle
 * again (ms from the last command, -1 never), and the first raw levels read, one per poll. */
#define EPD_TRACE_LEVELS 16
typedef struct {
    int before, active_ms, idle_ms, count;
    char levels[EPD_TRACE_LEVELS + 1];
} epd_trace_t;

static inline void epd_trace_begin(epd_trace_t *trace, int before)
{
    *trace = (epd_trace_t) {.before = before, .active_ms = -1, .idle_ms = -1};
}

/* One read of BUSY `at_ms` after the last command: kept while `levels` has room, noted the first time it is active. */
static inline void epd_trace_sample(epd_trace_t *trace, int at_ms, int level, bool active)
{
    if (active && trace->active_ms < 0) {
        trace->active_ms = at_ms;
    }
    if (trace->count < EPD_TRACE_LEVELS) {
        trace->levels[trace->count++] = level ? '1' : '0';
        trace->levels[trace->count] = '\0';
    }
}

/* How long BUSY was active: 0 when it never was. */
static inline int epd_trace_busy_ms(const epd_trace_t *trace)
{
    return trace->active_ms < 0 || trace->idle_ms < trace->active_ms ? 0 : trace->idle_ms - trace->active_ms;
}

typedef struct epd_check {
    char power[24];             /* the display's power enable as driven: "43:1 table" or "43:1 pwr", "" none known */
    int power_to_reset_ms;      /* from the power enable to the reset pulse, -1 not known */
    signed char pull_up, pull_down;   /* BUSY read with each pull before the reset, -1 not read: both following = undriven */
    signed char after_reset;          /* BUSY after the reset pulse, -1 not read */
    signed char before;               /* BUSY just before the first refresh's commands, -1 not read */
    int commands, spi_errors;         /* sent to the controller, and refused by the bus */
    int power_on_ms, busy_ms;        /* BUSY active during PON's wait and during the first refresh, -1 not measured */
    epd_first_t first;
    bool active_low;            /* BUSY is active low (UC8179), else high */
#if BOARD_IO_WITH_IT8951
    bool timing_controller;     /* an IT8951: "BUSY" is its LUTAFSR, held to the shorter threshold */
#endif
} epd_check_t;

static inline void epd_check_clear(epd_check_t *check, bool active_low)
{
    *check = (epd_check_t) {.power_to_reset_ms = -1, .pull_up = -1, .pull_down = -1, .after_reset = -1,
                            .before = -1, .power_on_ms = -1, .busy_ms = -1, .first = EPD_FIRST_NOT_YET, .active_low = active_low};
}

/* BUSY followed the pull in both directions, so nothing drives it: an unpowered panel or a pin not wired to one. */
static inline bool epd_check_undriven(const epd_check_t *check)
{
    return check->pull_up == 1 && check->pull_down == 0;
}

static inline const char *epd_check_state(const epd_check_t *check)
{
    return check->first == EPD_FIRST_NOT_YET ? "none" : check->first == EPD_FIRST_SENT ? "sent"
         : check->first == EPD_FIRST_SETTLED ? "settled" : "capped";
}

static inline const char *epd_check_verdict(const epd_check_t *check)
{
    if (check->first == EPD_FIRST_NOT_YET) {
        return "no_refresh";
    }
    if (check->first == EPD_FIRST_SENT) {
        return "refreshing";
    }
    if (check->first == EPD_FIRST_CAPPED) {
        return "busy_stuck";
    }
    if (epd_check_undriven(check)) {
        return "busy_undriven";
    }
    int active = (check->power_on_ms > 0 ? check->power_on_ms : 0) + (check->busy_ms > 0 ? check->busy_ms : 0);
    int short_ms = EPD_CHECK_SHORT_MS;
#if BOARD_IO_WITH_IT8951
    short_ms = check->timing_controller ? EPD_CHECK_SHORT_TIMING_CONTROLLER_MS : short_ms;
#endif
    return active < EPD_CHECK_ANSWER_MS ? "no_answer" : check->busy_ms < short_ms ? "busy_short" : "busy_ok";
}

/* What the verdict means for the person, in one sentence. */
static inline const char *epd_check_hint(const epd_check_t *check)
{
    const char *verdict = epd_check_verdict(check);
    return !strcmp(verdict, "no_refresh") ? "the glass still shows what it showed before: nothing has been drawn on it"
         : !strcmp(verdict, "refreshing") ? "the first refresh is under way"
         : !strcmp(verdict, "busy_stuck") ? "BUSY stayed active to the cap: the controller is stuck or BUSY is wired wrong"
         : !strcmp(verdict, "busy_undriven") ? "nothing drives BUSY: the panel is unpowered, its cable loose or inverted, or BUSY not wired"
         : !strcmp(verdict, "no_answer") ? (check->active_low ? "BUSY never went low after the refresh: panel not answering (power, cable, BUSY pin)"
                                                              : "BUSY never went high after the refresh: panel not answering (power, cable, BUSY pin)")
         : !strcmp(verdict, "busy_short") ? "BUSY was active too briefly for a full refresh: the glass may not have changed"
         : "BUSY was active as long as a full refresh takes; only a look at the glass says what it shows";
}

/* An upper bound on epd_check_json's length with its NUL, every field at its widest (253 B). */
#define EPD_CHECK_JSON_MAX 256

/* The object, as one up/device section and the console's `epd` line; its length, or -1 when it does not fit. */
static inline int epd_check_json(const epd_check_t *check, char *out, size_t size)
{
    int length = snprintf(out, size,
        "{\"first\":\"%s\",\"verdict\":\"%s\",\"power\":\"%s\",\"to_reset_ms\":%d,\"pull\":[%d,%d],\"after_reset\":%d,"
        "\"commands\":%d,\"spi_errors\":%d,\"before\":%d,\"power_on_ms\":%d,\"busy_ms\":%d}",
        epd_check_state(check), epd_check_verdict(check), check->power, check->power_to_reset_ms, check->pull_up,
        check->pull_down, check->after_reset, check->commands, check->spi_errors, check->before, check->power_on_ms,
        check->busy_ms);
    return length < 0 || (size_t) length >= size ? -1 : length;
}
