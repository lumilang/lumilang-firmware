#pragma once
/*
 * The deep-sleep wake of the panel through the wake-source registry: the keys of the setup line become its sources, the
 * hardware is board_wake.c, and the wake's cause is resolved to one of them. Only a hardware build has it.
 * @req PWR-9
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "power_state.h"

/* Registers the sources of the setup line's wake= (else its keys, for deep sleep) that the chip can wake from; a refused one is logged with the rule. */
void panel_wake_start(const int keys[POWER_KEY_SLOTS], const char *wake);
/* The pads registered, bit per GPIO. */
uint32_t panel_wake_key_mask(void);
/* Arms the timer and the registered pads for deep sleep but those `wake_off` names (comma-separated); false when nothing could be armed. */
bool panel_wake_arm_deep(uint32_t seconds, bool below_floor, const char *wake_off);
/* The names the same call would arm, comma-separated into `out` ("" none); false when they do not fit. */
bool panel_wake_allowed(bool below_floor, const char *wake_off, char *out, size_t size);
/* After a deep sleep: a pad is a key wake, anything else the timer; *source names the registered pad (NULL for the timer). */
power_wake_t panel_wake_cause(const char **source, int *pin);
