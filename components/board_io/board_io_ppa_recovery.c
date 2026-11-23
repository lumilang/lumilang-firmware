/* @req HW-93. See board_io_ppa_recovery.h. */
#include "board_io_ppa_recovery.h"

void board_io_ppa_recovery_failed(board_io_ppa_recovery_t *recovery, int64_t now_us)
{
    recovery->failure_us[recovery->failure_next] = now_us;
    recovery->failure_next = (uint8_t) ((recovery->failure_next + 1) % BOARD_IO_PPA_FAILURES_MAX);
    int64_t oldest_us = recovery->failure_us[recovery->failure_next];   /* the ring's other end: the failure the limit back */
    if (oldest_us && now_us - oldest_us <= BOARD_IO_PPA_FAILURE_WINDOW_US) {
        recovery->dead = true;
    }
    uint32_t doubled = recovery->backoff_ms * 2;
    recovery->backoff_ms = !recovery->backoff_ms ? BOARD_IO_PPA_BACKOFF_FIRST_MS
                           : doubled > BOARD_IO_PPA_BACKOFF_CEILING_MS ? BOARD_IO_PPA_BACKOFF_CEILING_MS : doubled;
    recovery->retry_us = now_us + (int64_t) recovery->backoff_ms * 1000;
    recovery->on_trial = true;
}

bool board_io_ppa_recovery_paused(const board_io_ppa_recovery_t *recovery, int64_t now_us)
{
    return recovery->dead || (recovery->backoff_ms && now_us < recovery->retry_us);
}

void board_io_ppa_recovery_ended(board_io_ppa_recovery_t *recovery)
{
    if (recovery->on_trial) {
        recovery->on_trial = false;
        recovery->backoff_ms = 0;
        recovery->recoveries++;
    }
}
