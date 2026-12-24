#pragma once
/* @req DEV-29 @req HW-172. A stored line's `part=` applied in place: the driver of each part removed or changed is detached,
 * the new ones attached and started. IDF-free: the drivers' own files hold the bus. */
#include <stdbool.h>
#include <stdint.h>

/* The chips whose entries differ between two `part=` values, one bit each (board_io_part_chip_t); every bit when either is not whole. */
uint32_t part_attach_changes(const char *before, const char *after);
/* Whether those changes need no restart: every part that changed attaches live or has no driver. */
bool part_attach_live(uint32_t changes);
/* Detaches the changed parts' drivers and attaches `parts`'s, each on its bus. Call only once part_attach_live() said so. */
void part_attach_swap(uint32_t changes, const char *parts, int touch_sda, int touch_scl);
