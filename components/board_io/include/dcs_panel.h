/* @req HW-165. A controller that takes the MIPI DCS commands as an esp_lcd panel, brought up by a table of commands taken from its vendor. */
#pragma once

#include <stdbool.h>

#include "board_io.h"
#include "esp_err.h"
#include "esp_lcd_types.h"

typedef struct {
    int                           reset_gpio;   /* -1: none, the table's own software reset (if it has one) is all there is */
    bool                          bgr;          /* flips the colour-order bit the table's MADCTL leaves */
    const board_io_lcd_command_t *init;         /* sent as listed, in order, each followed by its pause */
    int                           init_count;
} dcs_panel_config_t;

esp_err_t dcs_panel_new(esp_lcd_panel_io_handle_t io, const dcs_panel_config_t *config, esp_lcd_panel_handle_t *out);
