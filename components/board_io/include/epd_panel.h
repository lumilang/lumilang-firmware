/* @req HW-23 @req HW-46 @req HW-97 @req HW-205 @req HW-207 @req HW-228 @req HW-241 @req HW-251. A black/white, tri-colour,
 * four-grey, four-colour or 4 bpp colour SPI e-paper (SSD1683, UC8179, SSD1677, SSD2677, JD79676, an IT8951 timing controller or
 * an epd_colour.h profile) as an esp_lcd panel; epd_panel.c says how. */
#pragma once

#include <stdbool.h>

#include "board_io.h"
#include "epd_check.h"
#include "epd_colour.h"
#include "esp_err.h"
#include "esp_lcd_types.h"
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif

/* 0 (env PANEL_EPD_COLOUR=0 at build; the panel's CMake defines it for board_io too) leaves the tri-colour path out. HW-46 */
#ifndef PANEL_EPD_COLOUR
#define PANEL_EPD_COLOUR 1
#endif

/* EPD_SSD1677 is the row for either part: the one the board names, else the one whose chip id answers. */
typedef enum { EPD_SSD1683, EPD_UC8179, EPD_SSD1677, EPD_JD79676, EPD_IT8951, EPD_FOUR_BIT } epd_controller_t;

/* @req HW-205. The chip id an SSD2677 answers to command 0x70 (SSD2677 datasheet 1.0, 70h, A[7:0] = 07h at POR); any other
 * answer, 0x00 and 0xFF from an SSD1677 or an undriven line included, is driven as an SSD1677, as Seeed's reference does. */
#define EPD_SSD2677_CHIP_ID 0x07
static inline bool epd_is_ssd2677(int chip_id)
{
    return chip_id == EPD_SSD2677_CHIP_ID;
}

typedef struct {
    epd_controller_t controller;   /* EPD_SSD1677 by chip id reads back over MOSI: its io is 3-wire (board_io_spi_io_t.read_back) */
    int rst, busy;      /* GPIOs; rst -1 when not wired, busy required */
    int width, height;  /* width a multiple of 8; a JD79676's is its RAM stride, the glass may show fewer columns */
    bool colour;        /* tri-colour (SSD1683): draw_bitmap takes the black plane then the colour plane; an IT8951 ignores it */
#if BOARD_IO_WITH_EPD_GREY4
    bool grey;          /* UC8179 four greys: draw_bitmap takes epd_uc8179_grey_planes()'s low plane then its high plane */
#endif
#if BOARD_IO_WITH_SSD1677
    board_io_ssd1677_part_t ssd1677_part;   /* EPD_SSD1677: a named part is driven without a read */
#endif
#if CONFIG_BOARD_IO_DRIVER_IT8951
    int voltage_millivolts;        /* IT8951: the VCOM to set when the controller holds another; 0 keeps its own */
#endif
    /* @req HW-251. EPD_FOUR_BIT: the vendor's table; draw_bitmap takes epd_colour.h's inks. With two controllers, their chip selects
     * (master first), driven here: the io then has none and is the panel's to delete. */
#if CONFIG_BOARD_IO_DRIVER_EPD_COLOUR   /* an image without the driver keeps main's layout and bytes */
    const epd_colour_profile_t *profile;
    int                         chip_selects[2];
#endif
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
/* How long the refresh out now may hold BUSY before the driver hands it back (its cap, which a JD79676 or a colour frame raises). */
int epd_panel_cap_ms(esp_lcd_panel_handle_t panel);
/* @req HW-228. The bits one pixel takes in draw_bitmap's frame: 2 on a JD79676 (epd_jd79676.h's codes, four pixels a byte), else 1. */
int epd_panel_pixel_bits(esp_lcd_panel_handle_t panel);
/* @req HW-133. The display's power enable as the panel drove it, before the controller is touched: `from_line` is a
 * `pwr=` entry, else the board's id table. The last call's time is when the panel was powered. */
void epd_panel_note_power(int gpio, int level, bool from_line);
/* A copy of what this panel's first bring-up and refresh showed. */
void epd_panel_check(esp_lcd_panel_handle_t panel, epd_check_t *out);
/* @req HW-251. The inks the glass shows, one bit per epd_colour_ink_t; 0 on a black/white or tri-colour panel. */
unsigned epd_panel_inks(esp_lcd_panel_handle_t panel);
/* The next frame refreshes fully (the screen proof never lands as a partial). @req HW-39 */
void epd_panel_full_next(esp_lcd_panel_handle_t panel);
