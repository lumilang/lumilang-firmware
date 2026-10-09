/* @req HW-40. The XPT2046 resistive touch controller, where the build carries it. */
#pragma once

#include "esp_err.h"
#include "panel.h"

#if __has_include("esp_lcd_touch_xpt2046.h")
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_touch.h"

#define PANEL_HAS_XPT2046 1

/* On SPI2_HOST, which the panel's own bus already opened with MISO = touch_miso. */
esp_err_t panel_xpt2046_open(const panel_config_t *c, esp_lcd_touch_handle_t *out);
/* Before the touch task starts: the stored fit, or three taps for one (first boot, or the screen held). */
void      panel_xpt2046_settle(const panel_config_t *c, esp_lcd_panel_handle_t panel,
                               esp_lcd_panel_io_handle_t io, esp_lcd_touch_handle_t tp);
#else
#define PANEL_HAS_XPT2046 0
#endif
