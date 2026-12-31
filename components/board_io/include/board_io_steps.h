/* @req HW-31 @req HW-165. A controller's start-up table as flash holds it. A step is its command, the number of its data bytes, its
 * pause in tens of milliseconds, then the data; the next step follows at once. Portable C. */
#pragma once

#include <stddef.h>
#include <stdint.h>

enum { BOARD_IO_STEP_HEAD = 3, BOARD_IO_STEP_PAUSE_UNIT_MS = 10 };

/* One step: the pause, then the data. A pause that is no whole ten, or past 2550 ms, does not compile. */
#define BOARD_IO_STEP(command, pause, ...)                                                                              \
    (command), sizeof((const uint8_t[]) {__VA_ARGS__}),                                                                 \
    (pause) / BOARD_IO_STEP_PAUSE_UNIT_MS * sizeof(char[(pause) % BOARD_IO_STEP_PAUSE_UNIT_MS == 0 && (pause) <= 2550 ? 1 : -1]), \
    ##__VA_ARGS__

typedef struct {
    const uint8_t *data;
    uint8_t        command, length;
    uint16_t       pause_ms;
} board_io_step_t;

/* The step at `at`; where the next one starts. */
static inline const uint8_t *board_io_step_read(const uint8_t *at, board_io_step_t *step)
{
    *step = (board_io_step_t) {.data = at + BOARD_IO_STEP_HEAD, .command = at[0], .length = at[1],
                               .pause_ms = (uint16_t) (at[2] * BOARD_IO_STEP_PAUSE_UNIT_MS)};
    return step->data + step->length;
}

static inline int board_io_steps_count(const uint8_t *steps, size_t size)
{
    int count = 0;
    board_io_step_t step;
    for (const uint8_t *at = steps; at < steps + size; count++) {
        at = board_io_step_read(at, &step);
    }
    return count;
}
