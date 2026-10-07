/* @req HW-23. The SSD1683 black/white e-paper as an esp_lcd panel; epd_panel.c says how. */
#pragma once

#include "esp_err.h"
#include "esp_lcd_types.h"

typedef struct {
    int rst, busy;      /* GPIOs; rst -1 when not wired, busy required */
    int width, height;  /* width a multiple of 8 */
} epd_panel_config_t;

/* Called from the esp_timer task once a refresh has settled (BUSY low) or the BUSY cap ran out. */
typedef void (*epd_done_cb_t)(void *ctx);

esp_err_t epd_panel_new(esp_lcd_panel_io_handle_t io, const epd_panel_config_t *cfg, esp_lcd_panel_handle_t *out);
void epd_panel_on_done(esp_lcd_panel_handle_t panel, epd_done_cb_t cb, void *ctx);
