#pragma once
/* @req DEV-29 @req HW-172. A stored line's `part=` applied in place: the driver of each part removed or changed is detached,
 * the new ones attached and started. IDF-free: the drivers' own files hold the bus. */
#include <stdbool.h>

/* Whether going from `before` to `after` needs no restart: every part that changed attaches live or has no driver. */
bool part_attach_live(const char *before, const char *after);
/* Detaches the changed parts' drivers and attaches `after`'s on the touch pair. Call only once part_attach_live() said so. */
void part_attach_swap(const char *before, const char *after, int touch_sda, int touch_scl);
