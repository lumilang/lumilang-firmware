#pragma once
/* @req PLG-30
 *
 * Declared because panel_wifi.c includes it, and empty because panel_wifi.c
 * does not use it: the file reaches for an event group in its includes and
 * signals through a callback and a flag instead. Left as a header with
 * nothing in it rather than removed, because the include is in a file this
 * tier compiles unchanged and the seam is the header, not the source.
 */
#include "freertos/FreeRTOS.h"
