/* @req HW-182. The frame gate on a scripted scan-out, flush by flush: each block plays the next letter of a script (e frame end, s stale
 * signal, t time out), and the trace shows whether the copy started before the frame end. Exits with the failure count.
 * cc -Wall -Wextra -Werror -o test_board_io_frame_gate test_board_io_frame_gate.c ../board_io_frame_gate.c -I../include */
#include "board_io_frame_gate.h"

#include <stdio.h>
#include <string.h>

static int failures;
static char s_trace[256];
static const char *s_script;

static void note(const char *event)
{
    strncat(s_trace, s_trace[0] ? " " : "", sizeof s_trace - strlen(s_trace) - 1);
    strncat(s_trace, event, sizeof s_trace - strlen(s_trace) - 1);
}

/* The frame-end ISR as board_io_dsi.c's frame_done runs it: the count, then the signal. */
static void frame_end(board_io_frame_gate_t *gate)
{
    board_io_frame_gate_frame_end(gate);
    note("frame-end");
}

static bool scripted_block(void *context, uint32_t timeout_us)
{
    board_io_frame_gate_t *gate = context;
    note(timeout_us == BOARD_IO_FRAME_GATE_TIMEOUT_US ? "wait" : "wait-wrong-timeout");
    char step = *s_script ? *s_script++ : 't';
    if (step == 'e') {
        frame_end(gate);
    }
    return step != 't';
}

/* One copy of a flush: the gate, then the copy, whatever the gate answered (a timeout copies too). */
static board_io_frame_gate_result_t copy(board_io_frame_gate_t *gate)
{
    board_io_frame_gate_result_t result = board_io_frame_gate_pass(gate, scripted_block, gate);
    note("copy");
    return result;
}

static void expect(const char *name, const char *want, board_io_frame_gate_result_t got, board_io_frame_gate_result_t wanted)
{
    if (strcmp(s_trace, want) || got != wanted) {
        failures++;
        printf("FAIL %s: trace \"%s\", wanted \"%s\"; result %d, wanted %d\n", name, s_trace, want, got, wanted);
    }
    s_trace[0] = '\0';
}

static void counts(const char *name, const board_io_frame_gate_t *gate, uint32_t waits, uint32_t timeouts)
{
    if (gate->waits != waits || gate->timeouts != timeouts) {
        failures++;
        printf("FAIL %s: waits %u timeouts %u, wanted %u %u\n", name, (unsigned) gate->waits, (unsigned) gate->timeouts,
               (unsigned) waits, (unsigned) timeouts);
    }
}

/* One flush of a refresh, as panel_display.c's flush() makes it: the gate is told, then the flush's copy. */
static board_io_frame_gate_result_t flush(board_io_frame_gate_t *gate, bool ends_refresh)
{
    board_io_frame_gate_flush(gate, ends_refresh);
    return copy(gate);
}

int main(void)
{
    board_io_frame_gate_t gate = {0};

    s_script = "";
    expect("a copy outside any flush starts at once", "copy", copy(&gate), BOARD_IO_FRAME_GATE_OPEN);

    s_script = "e";
    expect("a refresh's first copy starts after the frame end", "wait frame-end copy", flush(&gate, true), BOARD_IO_FRAME_GATE_FRAME_END);
    expect("the flush's second copy waits no more", "copy", copy(&gate), BOARD_IO_FRAME_GATE_OPEN);
    counts("one refresh", &gate, 1, 0);

    s_script = "e";
    expect("a refresh's first flush waits", "wait frame-end copy", flush(&gate, false), BOARD_IO_FRAME_GATE_FRAME_END);
    expect("its middle flush does not", "copy", flush(&gate, false), BOARD_IO_FRAME_GATE_OPEN);
    expect("nor its last", "copy", flush(&gate, true), BOARD_IO_FRAME_GATE_OPEN);
    s_script = "e";
    expect("the next refresh waits again", "wait frame-end copy", flush(&gate, true), BOARD_IO_FRAME_GATE_FRAME_END);
    counts("three refreshes", &gate, 3, 0);

    s_script = "e";
    board_io_frame_gate_flush(&gate, true);
    frame_end(&gate);   /* during the flush's own preparation (a CPU turn), before its copy asks */
    s_trace[0] = '\0';
    expect("a frame end before the ask does not open it", "wait frame-end copy", copy(&gate), BOARD_IO_FRAME_GATE_FRAME_END);

    s_script = "se";
    expect("a stale signal waits again", "wait wait frame-end copy", flush(&gate, true), BOARD_IO_FRAME_GATE_FRAME_END);
    counts("five refreshes", &gate, 5, 0);

    s_script = "t";
    expect("no frame end: the copy starts after the timeout", "wait copy", flush(&gate, true), BOARD_IO_FRAME_GATE_TIMED_OUT);
    counts("a timeout", &gate, 6, 1);

    s_script = "st";
    expect("a stale signal then none still times out", "wait wait copy", flush(&gate, true), BOARD_IO_FRAME_GATE_TIMED_OUT);

    s_script = "e";
    board_io_frame_gate_flush(&gate, false);
    board_io_frame_gate_flush(&gate, true);
    expect("two flushes before a copy wait once", "wait frame-end copy copy", (copy(&gate), copy(&gate)), BOARD_IO_FRAME_GATE_OPEN);
    counts("all of it", &gate, 8, 2);

    printf("frame gate: %d failure(s)\n", failures);
    return failures;
}
