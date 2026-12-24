/* @req HW-172. One WS2812 on an RMT channel through Espressif's led_strip; linked only with CONFIG_BOARD_IO_LED_STRIP. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* The LED on `pin` shows red, green and blue (0-255 each); the first call takes an RMT channel for it. False when the
 * channel or the write fails; a later call tries again. */
bool board_io_pixel_show(int pin, uint8_t red, uint8_t green, uint8_t blue);
