/* @req HW-40. The XPT2046 resistive touch controller, where the board class turns on CONFIG_BOARD_IO_TOUCH_SPI. */
#pragma once

#include "esp_err.h"
#include "panel.h"

#include "sdkconfig.h"
#ifdef CONFIG_BOARD_IO_TOUCH_SPI
#define PANEL_HAS_XPT2046 CONFIG_BOARD_IO_TOUCH_SPI
#else
#define PANEL_HAS_XPT2046 0
#endif

#if PANEL_HAS_XPT2046
#include "board_io_touch_spi.h"
#include "esp_lcd_touch.h"
#include "xpt2046_press.h"

/* On `own_bus`, or with NULL on SPI2_HOST, which the panel's own bus already opened with MISO = touch_miso; mapped by the
 * configuration's tcal. */
esp_err_t panel_xpt2046_open(const panel_config_t *c, const board_io_touch_spi_bus_t *own_bus, esp_lcd_touch_handle_t *out);
/* @req HW-277. What the poll just made is worth, once after each esp_lcd_touch_get_coordinates(). */
xpt2046_touch_t panel_xpt2046_touch(void);
/* Whether that poll found nothing there, in a press that is still waiting for it. */
bool      panel_xpt2046_lost(void);
/* The last press's raw counts, averaged over it; false before any. */
bool      panel_xpt2046_counts(int *x, int *y);
/* panel.h's panel_touch_calibrate(), for this controller. */
bool      panel_xpt2046_calibrate(const int *x, const int *y, const int *raw_x, const int *raw_y, int fit[5]);
#endif
