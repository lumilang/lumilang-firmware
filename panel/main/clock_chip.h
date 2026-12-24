#pragma once
/* @req DEV-43. The clock chip the `part=` line or the board file names (pcf8563, pcf85063): read once at boot to set the clock
 * before the network answers, and written from network time when they differ by more than 2 s, at most once an hour. */
#if defined(ESP_PLATFORM) && !PANEL_SIM
#include "sdkconfig.h"
#endif

#if CONFIG_PANEL_CLOCK_CHIP && defined(ESP_PLATFORM) && !PANEL_SIM
/* Boot, before Wi-Fi: nothing when neither names a clock chip. */
void clock_chip_start(const char *line_parts, const char *board_parts, int touch_sda, int touch_scl);
#else
static inline void clock_chip_start(const char *line_parts, const char *board_parts, int touch_sda, int touch_scl)
{
    (void) line_parts;
    (void) board_parts;
    (void) touch_sda;
    (void) touch_scl;
}
#endif
