/* @req HW-165 @req HW-168. A controller that takes the MIPI DCS commands, or the SSD1351's, as an esp_lcd panel, brought up by a table of commands taken from its vendor. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_lcd_types.h"

typedef enum { DCS_DIALECT_MIPI = 0, DCS_DIALECT_SSD1351, DCS_DIALECT_AXS15231B } dcs_dialect_id_t;

/* What a controller's own driver does besides its table. */
enum {
    DCS_LIVE_ORIENT = 1,           /* the table's orientation step goes out with the colour order and axes already in it */
    DCS_FIXED_AXES = 2,            /* no swap and no mirror along y: both are refused */
    DCS_RESET_RELEASED_FIRST = 4,  /* the reset pin is released 10 ms before the pulse */
    DCS_DISPLAY_PAUSE = 8,         /* 100 ms after display on and off */
};

/* One controller: its table and how it is reset, times in tens of ms. */
typedef struct {
    const uint8_t *steps;          /* board_io_steps.h; sent as listed, in order, each followed by its pause */
    uint16_t       size;
    uint8_t        dialect, reset_low, reset_settle;
    uint8_t        soft_reset;     /* the wait after a software reset without a pin; 0: none is sent */
    uint8_t        traits;
} dcs_table_t;

typedef struct {
    dcs_table_t      table;
    const char      *name;         /* for the log */
    int              reset_gpio;   /* -1: none, the table's own software reset (if it has one) is all there is */
    bool             bgr;          /* flips the colour-order bit the table's MADCTL leaves */
    bool             quad;         /* a QSPI io: every command goes inside the 0x02 / 0x32 frame (@req HW-68) */
} dcs_panel_config_t;

esp_err_t dcs_panel_new(esp_lcd_panel_io_handle_t io, const dcs_panel_config_t *config, esp_lcd_panel_handle_t *out);
