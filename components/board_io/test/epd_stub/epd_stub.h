/* @req HW-97. The fake world epd_panel.c runs in on the host: a virtual clock, a BUSY pin, a timer and the io's tx_param. */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_lcd_types.h"

extern unsigned epd_stub_now_ms;
extern unsigned epd_stub_warnings;
extern int epd_stub_dma_capable;
/* The longest the task waited in vTaskDelay with no esp_task_wdt_reset() between; the test feeds when it returns to its loop. */
extern unsigned epd_stub_unfed_peak_ms;

/* Moves the clock, firing the 20 ms timer on the way. */
void epd_stub_advance(unsigned ms);
/* BUSY reads busy_level until the clock reaches until_ms, then the other level. */
void epd_stub_busy(int pin, int busy_level, unsigned until_ms);
/* Called with every command the io carries (command -1 continues a data phase); the test arms BUSY from it. */
extern void (*epd_stub_on_tx)(int command, const uint8_t *data, size_t length);
/* The io the last tx_param went to, and how many ios the driver deleted. */
extern esp_lcd_panel_io_handle_t epd_stub_last_io;
extern int epd_stub_ios_deleted;
/* Answers a read (esp_lcd_panel_io_rx_param; command -1 reads without one): the byte, or -1 for a bus refusal. */
extern int (*epd_stub_on_rx)(int command);
/* Answers every read (esp_lcd_panel_io_rx_param) into `data`; unset, epd_stub_on_rx answers. */
extern void (*epd_stub_on_read)(int command, uint8_t *data, size_t length);
/* Called with every pixel transfer (esp_lcd_panel_io_tx_color). */
extern void (*epd_stub_on_color)(int command, const void *color, size_t length);
/* BUSY with nothing driving it: it reads whatever pull is on, as an unpowered panel or an unwired pin does. */
extern int epd_stub_busy_floating;
/* Every ESP_LOGI line since the test last emptied it, one per line; cut at its size. */
extern char epd_stub_info_lines[4096];
void epd_stub_info(const char *format, ...) __attribute__((format(printf, 1, 2)));
/* Called with every gpio write. */
extern void (*epd_stub_on_gpio)(int pin, int level);
