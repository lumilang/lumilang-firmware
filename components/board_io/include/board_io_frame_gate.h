/* @req HW-182. A refresh's first copy waits for the scan-out's next frame end; IDF-free, so plain cc tests it
 * (test/test_board_io_frame_gate.c). The blocking is the caller's: board_io_dsi.c gives a semaphore from the frame-end ISR. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Three frames at 17.3 ms: past it the copy starts anyway, counted, since a torn area beats a frozen screen. */
#define BOARD_IO_FRAME_GATE_TIMEOUT_US 50000

typedef struct {
    uint32_t frame_ends;     /* counted by the frame-end ISR, read by the copy */
    bool inside_refresh;     /* a flush came that LVGL did not mark its refresh's last */
    bool next_copy_waits;    /* armed by a refresh's first flush, cleared by its first copy */
    uint32_t waits, timeouts;
} board_io_frame_gate_t;

/* Blocks until a frame end is signalled or `timeout_us` passes; true when signalled. A signal may be stale. */
typedef bool (*board_io_frame_block_t)(void *context, uint32_t timeout_us);

typedef enum {
    BOARD_IO_FRAME_GATE_OPEN,        /* not armed: no wait */
    BOARD_IO_FRAME_GATE_FRAME_END,   /* a frame ended after the copy asked */
    BOARD_IO_FRAME_GATE_TIMED_OUT,   /* none did in BOARD_IO_FRAME_GATE_TIMEOUT_US */
} board_io_frame_gate_result_t;

/* A flush starts; `ends_refresh` is LVGL's lv_display_flush_is_last(). The first flush of a refresh arms the gate. */
void board_io_frame_gate_flush(board_io_frame_gate_t *gate, bool ends_refresh);

/* Before a copy writes: armed, it waits for a frame end later than this call; a frame end before it does not count. */
board_io_frame_gate_result_t board_io_frame_gate_pass(board_io_frame_gate_t *gate, board_io_frame_block_t block, void *context);

/* From the frame-end ISR, before the signal; inlined because that ISR runs with the cache off (IRAM only). */
static inline __attribute__((always_inline)) void board_io_frame_gate_frame_end(board_io_frame_gate_t *gate)
{
    __atomic_add_fetch(&gate->frame_ends, 1, __ATOMIC_RELEASE);
}
