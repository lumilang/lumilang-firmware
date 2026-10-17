/* @req HW-97. The fake world epd_panel.c runs in on the host: a virtual clock, a BUSY pin, a timer and the io's tx_param. */
#pragma once

#include <stddef.h>
#include <stdint.h>

extern unsigned epd_stub_now_ms;
extern unsigned epd_stub_warnings;
extern int epd_stub_dma_capable;

/* Moves the clock, firing the 20 ms timer on the way. */
void epd_stub_advance(unsigned ms);
/* BUSY reads busy_level until the clock reaches until_ms, then the other level. */
void epd_stub_busy(int pin, int busy_level, unsigned until_ms);
/* Called with every command the io carries (command -1 continues a data phase); the test arms BUSY from it. */
extern void (*epd_stub_on_tx)(int command, const uint8_t *data, size_t length);
/* Called with every gpio write. */
extern void (*epd_stub_on_gpio)(int pin, int level);
