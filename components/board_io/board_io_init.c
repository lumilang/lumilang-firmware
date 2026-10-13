/* @req HW-69. Board init overrides for a controller's own sequence, and which controllers speak MIPI-DSI.
 * Portable C: the host test reads these tables. */
#include <string.h>

#include "board_io.h"

/* boards/waveshare-p4-7b.yml's init_override, measured on that board: the driver's gamma (tuned for the EV
 * board) lifts this panel's shadows; 0x88 is its flat curve, then sleep-out with 120 ms. */
static const board_io_lcd_command_t WAVESHARE_P4_7B[] = {
    {0x80, (const uint8_t[]){0x88}, 1, 0}, {0x81, (const uint8_t[]){0x88}, 1, 0},
    {0x82, (const uint8_t[]){0x88}, 1, 0}, {0x83, (const uint8_t[]){0x88}, 1, 0},
    {0x84, (const uint8_t[]){0x88}, 1, 0}, {0x85, (const uint8_t[]){0x88}, 1, 0},
    {0x86, (const uint8_t[]){0x88}, 1, 0}, {0x11, (const uint8_t[]){0x00}, 0, 120},
};

/* The Seeed reTerminal D1001's JD9365 glass takes a short sequence, not the ~170-command gate and gamma table
 * Espressif's esp_lcd_jd9365 sends by default (tuned for another 800x1280 panel): sleep-out and 500 ms, the
 * vendor password (E1-E3) on page 0, register 0x80 = 0x01, back to page 0, display-on and 50 ms. Source: Seeed's
 * reTerminal-D1001 BSP, components/esp_lcd_jd9365_8 `vendor_specific_init_default` (Apache-2.0). */
static const board_io_lcd_command_t SEEED_RETERMINAL_D1001[] = {
    {0x11, (const uint8_t[]){0x00}, 1, 500}, {0xE0, (const uint8_t[]){0x00}, 1, 0},
    {0xE1, (const uint8_t[]){0x93}, 1, 0},   {0xE2, (const uint8_t[]){0x65}, 1, 0},
    {0xE3, (const uint8_t[]){0xF8}, 1, 0},   {0x80, (const uint8_t[]){0x01}, 1, 0},
    {0xE0, (const uint8_t[]){0x00}, 1, 0},   {0x29, (const uint8_t[]){0x00}, 1, 50},
};

static const board_io_init_override_t OVERRIDES[] = {
    {"waveshare-p4-7b", BOARD_IO_PANEL_EK79007, WAVESHARE_P4_7B,
     (int) (sizeof WAVESHARE_P4_7B / sizeof WAVESHARE_P4_7B[0])},
    {"seeed-reterminal-d1001", BOARD_IO_PANEL_JD9365, SEEED_RETERMINAL_D1001,
     (int) (sizeof SEEED_RETERMINAL_D1001 / sizeof SEEED_RETERMINAL_D1001[0])},
};

const board_io_init_override_t *board_io_init_override(const char *board, board_io_panel_kind_t controller)
{
    for (size_t entry = 0; board && entry < sizeof OVERRIDES / sizeof OVERRIDES[0]; entry++) {
        if (OVERRIDES[entry].controller == controller && !strcmp(OVERRIDES[entry].board, board)) {
            return &OVERRIDES[entry];
        }
    }
    return NULL;
}

bool board_io_dsi_controller(board_io_panel_kind_t kind)
{
    switch (kind) {
    case BOARD_IO_PANEL_EK79007: case BOARD_IO_PANEL_JD9365: case BOARD_IO_PANEL_JD9165:
    case BOARD_IO_PANEL_ILI9881C: case BOARD_IO_PANEL_ST7703: case BOARD_IO_PANEL_ST7123:
    case BOARD_IO_PANEL_ST7121: case BOARD_IO_PANEL_ST7701:
        return true;
    default:
        return false;
    }
}
