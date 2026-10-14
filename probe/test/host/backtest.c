/* The console harness: the probe's console commands against a simulated board (truths.c), each run's transcript
 * checked for the needles the Makefile names. `backtest console TRUTH NEEDLES CMD...`. @req HW-79 */
#define _GNU_SOURCE
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "panel_map.h"
#include "probe.h"
#include "sim.h"
#include "simop.h"
#include "truths.h"

static char s_notes[2048];

void sim_note(const char *what, const char *fmt, ...)
{
    char line[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    size_t used = strlen(s_notes);
    snprintf(s_notes + used, sizeof(s_notes) - used, "%s: %s; ", what, line);
}

static bool truth_by_id(const char *id, truth_t *out)
{
    return truth_rail_board(id, out) || truth_i2c_case(id, out) || truth_expander_case(id, out);
}

static void setup(const truth_t *truth)
{
    world_reset(truth);
    op_cfg = (op_cfg_t) {.k = -1};
    op_reset();
    probe_emit_set(sim_op_sink);
    probe_ask_set((probe_ask_fn) sim_op_ask);
    probe_handoff_init();
    probe_console_start(NULL);
    sim_advance_us(1000);
}

/* Every `|`-separated needle is in `text`; each one missing is printed. */
static bool needles_in(const char *text, const char *id, const char *needles)
{
    bool everything = true;
    for (const char *at = needles; *at; at += strcspn(at, "|"), at += (*at == '|')) {
        char needle[256];
        snprintf(needle, sizeof needle, "%.*s", (int) strcspn(at, "|"), at);
        if (!strstr(text, needle)) {
            printf("  %-4s transcript lacks %s\n", id, needle);
            everything = false;
        }
    }
    return everything;
}

static jmp_buf *s_reset_target;

void simulated_board_reset(void)
{
    if (s_reset_target) {
        longjmp(*s_reset_target, 1);
    }
}

/* One console command; a board reset under it ends it there and runs what the probe runs at boot. @req HW-84 */
static void dispatch_until_reset(const char *command)
{
    jmp_buf target;
    s_reset_target = &target;
    if (setjmp(target)) {
        s_reset_target = NULL;
        i2cbus_reset();
        probe_emitf("{\"t\":\"sim\",\"msg\":\"the board reset\"}");
        probe_expander_boot();
        return;
    }
    probe_console_dispatch(command, NULL);
    s_reset_target = NULL;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    truth_t truth;
    if (argc < 5 || strcmp(argv[1], "console") || !truth_by_id(argv[2], &truth)) {
        fprintf(stderr, "usage: backtest console TRUTH NEEDLES CMD...\n");
        return 2;
    }
    setup(&truth);
    for (int command = 4; command < argc; command++) {
        dispatch_until_reset(argv[command]);
    }
    bool ok = needles_in(op_transcript(), argv[2], argv[3]);
    if (!ok) {
        fputs(op_transcript(), stdout);
    }
    printf("console %s: %s\n", argv[2], ok ? "ok" : "FAILED");
    return ok ? 0 : 1;
}
