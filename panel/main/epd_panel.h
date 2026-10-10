/* @req HW-23. A black/white SPI e-paper (SSD1683 or UC8179) as an esp_lcd panel; epd_panel.c says how. */
#pragma once

#include "esp_err.h"
#include "esp_lcd_types.h"

typedef enum { EPD_SSD1683, EPD_UC8179 } epd_controller_t;

typedef struct {
    epd_controller_t controller;
    int rst, busy;      /* GPIOs; rst -1 when not wired, busy required */
    int width, height;  /* width a multiple of 8 */
} epd_panel_config_t;

/* Called from the esp_timer task once a refresh has settled (BUSY idle) or the BUSY cap ran out. */
typedef void (*epd_done_cb_t)(void *ctx);

esp_err_t epd_panel_new(esp_lcd_panel_io_handle_t io, const epd_panel_config_t *cfg, esp_lcd_panel_handle_t *out);
void epd_panel_on_done(esp_lcd_panel_handle_t panel, epd_done_cb_t cb, void *ctx);
/* Partial refreshes between full ones; 0 when every refresh is full (no PSRAM for the old frame). @req DEV-28 */
int epd_panel_partials(esp_lcd_panel_handle_t panel);
/* The next frame refreshes fully (the screen proof never lands as a partial). @req HW-39 */
void epd_panel_full_next(esp_lcd_panel_handle_t panel);
