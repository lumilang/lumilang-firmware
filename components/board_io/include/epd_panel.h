/* @req HW-23 @req HW-46 @req HW-97 @req HW-205. A black/white or tri-colour SPI e-paper (SSD1683, UC8179, SSD1677 or SSD2677) as an
 * esp_lcd panel; epd_panel.c says how. */
#pragma once

#include <stdbool.h>

#include "epd_check.h"
#include "esp_err.h"
#include "esp_lcd_types.h"

/* 0 (env PANEL_EPD_COLOUR=0 at build; the panel's CMake defines it for board_io too) leaves the tri-colour path out. HW-46 */
#ifndef PANEL_EPD_COLOUR
#define PANEL_EPD_COLOUR 1
#endif

/* EPD_SSD1677 is the board's name for either part: the driver reads the chip id and drives the one that answers. */
typedef enum { EPD_SSD1683, EPD_UC8179, EPD_SSD1677 } epd_controller_t;

/* @req HW-205. The chip id an SSD2677 answers to command 0x70 (SSD2677 datasheet 1.0, 70h, A[7:0] = 07h at POR); any other
 * answer, 0x00 and 0xFF from an SSD1677 or an undriven line included, is driven as an SSD1677, as Seeed's reference does. */
#define EPD_SSD2677_CHIP_ID 0x07
static inline bool epd_is_ssd2677(int chip_id)
{
    return chip_id == EPD_SSD2677_CHIP_ID;
}

typedef struct {
    epd_controller_t controller;   /* EPD_SSD1677 reads back over MOSI: its io is 3-wire (board_io_spi_io_t.read_back) */
    int rst, busy;      /* GPIOs; rst -1 when not wired, busy required */
    int width, height;  /* width a multiple of 8 */
    bool colour;        /* tri-colour: draw_bitmap takes the black plane then the colour plane */
} epd_panel_config_t;

/* Called from the esp_timer task once a refresh has settled (BUSY idle) or the BUSY cap ran out. */
typedef void (*epd_done_cb_t)(void *ctx);

esp_err_t epd_panel_new(esp_lcd_panel_io_handle_t io, const epd_panel_config_t *cfg, esp_lcd_panel_handle_t *out);
void epd_panel_on_done(esp_lcd_panel_handle_t panel, epd_done_cb_t cb, void *ctx);
/* After a done callback: 1 a colour refresh settled, -1 it ran into the BUSY cap, 0 the refresh carried no colour. */
int epd_panel_colour_outcome(esp_lcd_panel_handle_t panel);
/* BUSY reads working now: true after a done callback means the cap ran out. @req HW-98 */
bool epd_panel_busy(esp_lcd_panel_handle_t panel);
/* Partial refreshes between full ones; 0 when every refresh is full (no PSRAM for the old frame). @req DEV-28 */
int epd_panel_partials(esp_lcd_panel_handle_t panel);
/* @req HW-133. The display's power enable as the panel drove it, before the controller is touched: `from_line` is a
 * `pwr=` entry, else the board's id table. The last call's time is when the panel was powered. */
void epd_panel_note_power(int gpio, int level, bool from_line);
/* A copy of what this panel's first bring-up and refresh showed. */
void epd_panel_check(esp_lcd_panel_handle_t panel, epd_check_t *out);
/* The next frame refreshes fully (the screen proof never lands as a partial). @req HW-39 */
void epd_panel_full_next(esp_lcd_panel_handle_t panel);
