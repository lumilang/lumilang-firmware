/* @req HW-93. WORKAROUND(esp-idf#19096): when the PPA may run again after a lost job end; IDF-free, so plain cc tests it
 * (test/test_board_io_ppa_recovery.c) -- remove when a Tab5 soak on ESP-IDF >= v6.1.1 shows no lost end; tracking: display-fleet#2662 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define BOARD_IO_PPA_BACKOFF_FIRST_MS 1000
#define BOARD_IO_PPA_BACKOFF_CEILING_MS 60000
/* This many failures inside the window latch the PPA off until reboot, so a broken one costs no frame every few seconds for ever. */
#define BOARD_IO_PPA_FAILURES_MAX 5
#define BOARD_IO_PPA_FAILURE_WINDOW_US (600ll * 1000000)

typedef struct {
    int64_t retry_us;              /* the CPU copies until this time */
    int64_t failure_us[BOARD_IO_PPA_FAILURES_MAX];   /* the last failures' times, a ring; 0 is unused */
    uint32_t backoff_ms;           /* the wait of the last failure, 0 while the PPA works */
    uint32_t recoveries;           /* jobs that ended after a failure */
    uint8_t failure_next;
    bool dead;                     /* latched: no retry */
    bool on_trial;                 /* reset, and no job has ended since */
} board_io_ppa_recovery_t;

/* A job hung and the path is reset: doubles the wait (up to the ceiling), or latches dead at the window's limit. */
void board_io_ppa_recovery_failed(board_io_ppa_recovery_t *recovery, int64_t now_us);

/* True while the CPU is to copy: latched dead, or inside the wait. */
bool board_io_ppa_recovery_paused(const board_io_ppa_recovery_t *recovery, int64_t now_us);

/* A job ended: after a failure the PPA is back, and the next failure starts its wait again. */
void board_io_ppa_recovery_ended(board_io_ppa_recovery_t *recovery);
