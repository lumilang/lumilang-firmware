/* @req HW-283. An ILI9488 over one-wire SPI takes 18-bit pixels only: RGB565 goes out as three bytes a pixel, in slices. */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_lcd_types.h"

/* The one staging buffer, in DMA RAM: whole rows of a flush go out from it, so it holds at least the widest row. */
#define BOARD_IO_RGB666_SLICE_PIXELS 1920
#define BOARD_IO_RGB666_WIDEST_ROW   480   /* the ILI9488's longer side */
_Static_assert(BOARD_IO_RGB666_SLICE_PIXELS >= BOARD_IO_RGB666_WIDEST_ROW, "a slice holds less than one row");

#define BOARD_IO_RGB666_RESET_WAIT_MS 120

/* The reference formula, on native-order RGB565: R6 = r5<<1 | r5>>4, G6 = g6, B6 = b5<<1 | b5>>4, each in bits 7..2. */
void board_io_rgb666_convert(const uint16_t *from, uint8_t *to, size_t pixels);

/* A panel that does everything through `inner` but draw_bitmap; it owns `inner`, which it deletes if it cannot be made. */
esp_err_t board_io_rgb666_new(esp_lcd_panel_io_handle_t io, esp_lcd_panel_handle_t inner, esp_lcd_panel_handle_t *out);
