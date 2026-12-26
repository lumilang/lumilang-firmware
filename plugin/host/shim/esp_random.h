#pragma once
/* @req PLG-21
 *
 * A pseudo-random source that repeats, for the same reason the clock does
 * not move on its own: net-scan mints a run id from esp_random() and puts it
 * in every audit record, and a test that cannot predict the run id cannot
 * assert that every record in a run carries the same one.
 *
 * On silicon esp_random() is a hardware entropy source and this is not one.
 * Nothing that depends on the *quality* of the randomness can be tested here;
 * see the "what this cannot catch" list in plugin/host/README.md.
 */
#include <stddef.h>
#include <stdint.h>

uint32_t esp_random(void);
void esp_fill_random(void *bytes, size_t count);

void host_random_seed(uint32_t seed);
