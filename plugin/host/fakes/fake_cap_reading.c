/* @req PLG-21 @req PLG-184
 *
 * The `reading` capability's double, which is the capability.
 *
 * @double-uses-real plugin/caps/cap_reading/cap_reading.c
 *
 * cap_reading.c is a key table over the panel's list of readings, with nothing of the platform in it; the harness compiles
 * both unchanged.
 */
#include "cap_reading.h"
