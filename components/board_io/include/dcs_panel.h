/* @req HW-165 @req HW-168. A controller that takes the MIPI DCS commands, or the SSD1351's, as an esp_lcd panel, brought up by a table of commands taken from its vendor. */
#pragma once

#include <stdbool.h>

#include "sdkconfig.h"

#include "board_io.h"
#include "esp_err.h"
#include "esp_lcd_types.h"

typedef enum { DCS_DIALECT_MIPI = 0, DCS_DIALECT_SSD1351 } dcs_dialect_id_t;

typedef struct {
    dcs_dialect_id_t              dialect;
    int                           reset_gpio;   /* -1: none, the table's own software reset (if it has one) is all there is */
    bool                          bgr;          /* flips the colour-order bit the table's MADCTL leaves */
    const board_io_lcd_command_t *init;         /* sent as listed, in order, each followed by its pause */
    int                           init_count;
#if CONFIG_BOARD_IO_INIT_TABLE
    bool                          quad;         /* a QSPI io: every command goes inside the 0x02 / 0x32 frame (@req HW-288) */
    bool                          reset_high;   /* the panel is held in reset while the pin is high, not low */
#endif
} dcs_panel_config_t;

#if CONFIG_BOARD_IO_INIT_TABLE
/* The reset this panel gives its pin, already an output: held active 20 ms, then 120 ms to settle. */
void dcs_panel_reset_pulse(int pin, bool active_high);
#endif

esp_err_t dcs_panel_new(esp_lcd_panel_io_handle_t io, const dcs_panel_config_t *config, esp_lcd_panel_handle_t *out);
