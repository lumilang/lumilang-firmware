/* @req HW-23 @req HW-46 @req HW-97. A black/white or tri-colour SPI e-paper (SSD1683 or UC8179) as an esp_lcd panel; epd_panel.c says how. */
#pragma once

#include <stdbool.h>

#include "esp_err.h"
#include "esp_lcd_types.h"

/* 0 (env PANEL_EPD_COLOUR=0 at build; the panel's CMake defines it for board_io too) leaves the tri-colour path out. HW-46 */
#ifndef PANEL_EPD_COLOUR
#define PANEL_EPD_COLOUR 1
#endif

typedef enum { EPD_SSD1683, EPD_UC8179 } epd_controller_t;

typedef struct {
    epd_controller_t controller;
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
/* The next frame refreshes fully (the screen proof never lands as a partial). @req HW-39 */
void epd_panel_full_next(esp_lcd_panel_handle_t panel);
