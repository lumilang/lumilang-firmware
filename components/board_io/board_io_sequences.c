/* @req HW-165. See board_io_sequences.h. Each table is a vendor's own, byte for byte (components/board_io/test/golden/<name>.sequence holds the
 * same bytes read out of the pinned source by a script, and test_board_io.py fails on a difference); a pause that the source sends as a
 * command-less step is folded into the command before it. Nothing here has run on glass. */
#include <stddef.h>

#include "board_io_sequences.h"

/* adafruit/Adafruit_HX8357_Library@01709163bc, Adafruit_HX8357.cpp lines 254-354, `initd` (HX8357D), run by Adafruit_HX8357::begin; the 0xFF step
 * of 500 ms there sends no command. TFT_eSPI@16e3759504 TFT_Drivers/HX8357D_Init.h lines 12-112 agrees on every register but MADCTL (a rotation). */
static const board_io_lcd_command_t HX8357D[] = {
    {0x01, (const uint8_t[]){0x00}, 0, 100},
    {0xB9, (const uint8_t[]){0xFF, 0x83, 0x57}, 3, 500},
    {0xB3, (const uint8_t[]){0x80, 0x00, 0x06, 0x06}, 4, 0},
    {0xB6, (const uint8_t[]){0x25}, 1, 0},
    {0xB0, (const uint8_t[]){0x68}, 1, 0},
    {0xCC, (const uint8_t[]){0x05}, 1, 0},
    {0xB1, (const uint8_t[]){0x00, 0x15, 0x1C, 0x1C, 0x83, 0xAA}, 6, 0},
    {0xC0, (const uint8_t[]){0x50, 0x50, 0x01, 0x3C, 0x1E, 0x08}, 6, 0},
    {0xB4, (const uint8_t[]){0x02, 0x40, 0x00, 0x2A, 0x2A, 0x0D, 0x78}, 7, 0},
    {0xE0, (const uint8_t[]){0x02, 0x0A, 0x11, 0x1D, 0x23, 0x35, 0x41, 0x4B, 0x4B, 0x42, 0x3A, 0x27, 0x1B, 0x08, 0x09, 0x03,
                             0x02, 0x0A, 0x11, 0x1D, 0x23, 0x35, 0x41, 0x4B, 0x4B, 0x42, 0x3A, 0x27, 0x1B, 0x08, 0x09, 0x03,
                             0x00, 0x01}, 34, 0},
    {0x3A, (const uint8_t[]){0x55}, 1, 0},
    {0x36, (const uint8_t[]){0xC0}, 1, 0},
    {0x35, (const uint8_t[]){0x00}, 1, 0},
    {0x44, (const uint8_t[]){0x00, 0x02}, 2, 0},
    {0x11, (const uint8_t[]){0x00}, 0, 150},
    {0x29, (const uint8_t[]){0x00}, 0, 50},
};

static const board_io_sequence_t SEQUENCES[] = {
    {BOARD_IO_PANEL_HX8357D, HX8357D, (int) (sizeof HX8357D / sizeof HX8357D[0]),
     "adafruit/Adafruit_HX8357_Library@01709163bc Adafruit_HX8357.cpp:254-354 initd"},
};

const board_io_sequence_t *board_io_sequence(board_io_panel_kind_t kind)
{
    for (size_t entry = 0; entry < sizeof SEQUENCES / sizeof SEQUENCES[0]; entry++) {
        if (SEQUENCES[entry].kind == kind) {
            return &SEQUENCES[entry];
        }
    }
    return NULL;
}
