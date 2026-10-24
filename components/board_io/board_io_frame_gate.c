/* @req HW-182. See board_io_frame_gate.h. */
#include "board_io_frame_gate.h"

void board_io_frame_gate_flush(board_io_frame_gate_t *gate, bool ends_refresh)
{
    if (!gate->inside_refresh) {
        gate->next_copy_waits = true;
    }
    gate->inside_refresh = !ends_refresh;
}

board_io_frame_gate_result_t board_io_frame_gate_pass(board_io_frame_gate_t *gate, board_io_frame_block_t block, void *context)
{
    if (!gate->next_copy_waits) {
        return BOARD_IO_FRAME_GATE_OPEN;
    }
    gate->next_copy_waits = false;
    gate->waits++;
    uint32_t asked_at = __atomic_load_n(&gate->frame_ends, __ATOMIC_ACQUIRE);
    /* A signal left from a frame end before the ask returns at once with the count unchanged: wait again. */
    while (__atomic_load_n(&gate->frame_ends, __ATOMIC_ACQUIRE) == asked_at) {
        if (!block(context, BOARD_IO_FRAME_GATE_TIMEOUT_US)) {
            gate->timeouts++;
            return BOARD_IO_FRAME_GATE_TIMED_OUT;
        }
    }
    return BOARD_IO_FRAME_GATE_FRAME_END;
}
