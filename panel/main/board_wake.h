#pragma once
/*
 * The wake hardware of the chip, behind plain types: the one place that names esp_sleep_*, rtc_gpio_* and the pad wake
 * calls. panel/main/panel_wake.c maps it onto the wake-source registry; panel/test shims the IDF calls and records them.
 * Pads wake deep sleep on the S3 (ext1, any level) and the C3 (GPIO wake); every other chip has the timer only.
 * @req PWR-9
 */
#include <stdbool.h>
#include <stdint.h>

/* Equal to wake_source.h's WAKE_CAUSE_*, WAKE_LEVEL_* and WAKE_PULL_*; panel_wake.c asserts it. */
enum { BOARD_WAKE_CAUSE_TIMER = 1u << 0, BOARD_WAKE_CAUSE_PAD = 1u << 1 };
enum { BOARD_WAKE_LEVEL_LOW, BOARD_WAKE_LEVEL_HIGH, BOARD_WAKE_LEVEL_EDGE };
enum { BOARD_WAKE_PULL_NONE, BOARD_WAKE_PULL_UP, BOARD_WAKE_PULL_DOWN, BOARD_WAKE_PULL_EXTERNAL };

bool board_wake_pads_supported(void);
bool board_wake_timer_arm(uint32_t seconds);
void board_wake_timer_disarm(void);
/* Prepares one pad (its pull is held through the sleep) and adds it to the set board_wake_pads_commit enables; false on a chip without pad wake, a level it lacks, or a level unlike the set's. */
bool board_wake_pad_arm(int pin, int level, int pull);
void board_wake_pad_disarm(int pin);
void board_wake_pads_commit(void);
/* BOARD_WAKE_CAUSE_* bits of the last wake, and the pads that caused it in *pad_mask. */
uint32_t board_wake_causes(uint64_t *pad_mask);
/* Test builds only (BOARD_WAKE_PAD_SELFTEST): asks the IDF about every pad and logs each that differs from the table; returns the count. */
int board_wake_selftest(uint64_t deep_pad_mask);
