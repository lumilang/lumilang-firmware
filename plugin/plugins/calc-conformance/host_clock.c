/* The one thing host_plug.c needs that only the host harness has.
 *
 * On the host the clock is a variable a test advances. Here it is the device's
 * own, so hp_tick()'s request to move time on 33 ms is already true by the time
 * it is asked for, and this is deliberately empty rather than a delay: adding
 * one would make a twenty-check suite take a second for no assertion's sake. */
#include <stdint.h>
void host_clock_advance_us(int64_t us) { (void) us; }
