/* @req HW-165. See board_io_sequences.h. Each table is a vendor's own, byte for byte (components/board_io/test/golden/<name>.sequence holds the
 * same bytes read out of the pinned source by a script, and test_board_io.py fails on a difference); a pause that the source sends as a
 * command-less step is folded into the command before it. Nothing here has run on glass. */
#include <stddef.h>

#include "board_io_sequences.h"

/* adafruit/Adafruit_HX8357_Library@01709163bc, Adafruit_HX8357.cpp lines 254-354, `initd` (HX8357D), run by Adafruit_HX8357::begin; the 0xFF step
 * of 500 ms there sends no command. TFT_eSPI@16e3759504 TFT_Drivers/HX8357D_Init.h lines 12-112 agrees on every register but MADCTL (a rotation).
 * Deviation, a finding: B0 (SETOSC) also sends its second parameter, OSC_EN = 1, as HX8357-D00/D01 (April 2012) section 6.2.73 defines it; the library leaves it at 0. */
static const board_io_lcd_command_t HX8357D[] = {
    {0x01, (const uint8_t[]){0x00}, 0, 100},
    {0xB9, (const uint8_t[]){0xFF, 0x83, 0x57}, 3, 500},
    {0xB3, (const uint8_t[]){0x80, 0x00, 0x06, 0x06}, 4, 0},
    {0xB6, (const uint8_t[]){0x25}, 1, 0},
    {0xB0, (const uint8_t[]){0x68, 0x01}, 2, 0},   /* the library sends one parameter; the datasheet's second is OSC_EN, see the deviation above */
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

/* @req HW-167. Bodmer/TFT_eSPI@16e3759504 TFT_Drivers/SSD1963_Init.h lines 308-395, SSD1963_800BD_DRIVER (the buydisplay 7 inch board of setup 50), 8-bit parallel.
 * Deviation, recorded as a finding: the PLL wait after E0 01 is 100 ms as SSD1963 Rev 1.1 section 7.2 says, the source waits 10 ms. */
static const board_io_lcd_command_t SSD1963[] = {
    {0xE2, (const uint8_t[]){0x23, 0x02, 0x54}, 3, 0},
    {0xE0, (const uint8_t[]){0x01}, 1, 100},
    {0xE0, (const uint8_t[]){0x03}, 1, 10},
    {0x01, (const uint8_t[]){0x00}, 0, 100},
    {0xE6, (const uint8_t[]){0x03, 0x33, 0x33}, 3, 0},
    {0xB0, (const uint8_t[]){0x20, 0x00, 0x03, 0x1F, 0x01, 0xDF, 0x00}, 7, 0},
    {0xB4, (const uint8_t[]){0x04, 0x1F, 0x00, 0xD2, 0x00, 0x00, 0x00, 0x00}, 8, 0},
    {0xB6, (const uint8_t[]){0x02, 0x0C, 0x00, 0x22, 0x00, 0x00, 0x00}, 7, 0},
    {0xB8, (const uint8_t[]){0x0F, 0x01}, 2, 0},
    {0xBA, (const uint8_t[]){0x01}, 1, 0},
    {0x36, (const uint8_t[]){0x29}, 1, 0},
    {0xF0, (const uint8_t[]){0x00}, 1, 0},
    {0xBC, (const uint8_t[]){0x40, 0x80, 0x40, 0x01}, 4, 10},
    {0x29, (const uint8_t[]){0x00}, 0, 0},
    {0xBE, (const uint8_t[]){0x06, 0x80, 0x01, 0xF0, 0x00, 0x00}, 6, 0},
    {0xD0, (const uint8_t[]){0x0D}, 1, 0},
};

/* @req HW-168. Bodmer/TFT_eSPI@16e3759504 TFT_Drivers/SSD1351_Init.h lines 2-34 (default SPI list) and, as the last step, the remap of rotation 0 from
 * SSD1351_Rotation.h lines 6-32 (0x64 | 0x10). Not sent, as findings: the A1 start line the rotation file writes (128, the datasheet allows 0-127). */
static const board_io_lcd_command_t SSD1351[] = {
    {0xFD, (const uint8_t[]){0x12}, 1, 0},
    {0xFD, (const uint8_t[]){0xB1}, 1, 0},
    {0xAE, (const uint8_t[]){0x00}, 0, 0},
    {0xB3, (const uint8_t[]){0xF1}, 1, 0},
    {0xCA, (const uint8_t[]){0x7F}, 1, 0},
    {0xA2, (const uint8_t[]){0x00}, 1, 0},
    {0xB5, (const uint8_t[]){0x00}, 1, 0},
    {0xAB, (const uint8_t[]){0x01}, 1, 0},
    {0xB1, (const uint8_t[]){0x32}, 1, 0},
    {0xBE, (const uint8_t[]){0x05}, 1, 0},
    {0xA6, (const uint8_t[]){0x00}, 0, 0},
    {0xC1, (const uint8_t[]){0xC8, 0x80, 0xC8}, 3, 0},
    {0xC7, (const uint8_t[]){0x0F}, 1, 0},
    {0xB4, (const uint8_t[]){0xA0, 0xB5, 0x55}, 3, 0},
    {0xB6, (const uint8_t[]){0x01}, 1, 0},
    {0xAF, (const uint8_t[]){0x00}, 0, 0},
    {0xA0, (const uint8_t[]){0x74}, 1, 0},
};

/* @req HW-170. espressif/esp-iot-solution@4962410c80 esp_lcd_gc9107.c: SLPOUT with its 120 ms (lines 211-213), COLMOD 55 (line 94) and the default list (lines 179-206).
 * Deviation, a finding: FE then EF come first among the inter registers, as GC9107 Datasheet V1.2 sections 6.3.1 and 6.3.2 require; the driver never sends them.
 * The list follows the datasheet's access gates (B2 before E8/E9/EA, B6 before A8, B3 before F0/F1). Arduino_GFX's GC9107 list is the GC9A01's and is not used. */
static const board_io_lcd_command_t GC9107[] = {
    {0x11, (const uint8_t[]){0x00}, 0, 120},
    {0xFE, (const uint8_t[]){0x00}, 0, 0},
    {0xEF, (const uint8_t[]){0x00}, 0, 0},
    {0x3A, (const uint8_t[]){0x55}, 1, 0},
    {0xB0, (const uint8_t[]){0xC0}, 1, 0},
    {0xB2, (const uint8_t[]){0x2F}, 1, 0},
    {0xB3, (const uint8_t[]){0x03}, 1, 0},
    {0xB6, (const uint8_t[]){0x19}, 1, 0},
    {0xB7, (const uint8_t[]){0x01}, 1, 0},
    {0xAC, (const uint8_t[]){0xCB}, 1, 0},
    {0xAB, (const uint8_t[]){0x0E}, 1, 0},
    {0xB4, (const uint8_t[]){0x04}, 1, 0},
    {0xA8, (const uint8_t[]){0x19}, 1, 0},
    {0xB8, (const uint8_t[]){0x08}, 1, 0},
    {0xE8, (const uint8_t[]){0x24}, 1, 0},
    {0xE9, (const uint8_t[]){0x48}, 1, 0},
    {0xEA, (const uint8_t[]){0x22}, 1, 0},
    {0xC6, (const uint8_t[]){0x30}, 1, 0},
    {0xC7, (const uint8_t[]){0x18}, 1, 0},
    {0xF0, (const uint8_t[]){0x1F, 0x28, 0x04, 0x3E, 0x2A, 0x2E, 0x20, 0x00, 0x0C, 0x06, 0x00, 0x1C, 0x1F, 0x0F}, 14, 0},
    {0xF1, (const uint8_t[]){0x00, 0x2D, 0x2F, 0x3C, 0x6F, 0x1C, 0x0B, 0x00, 0x00, 0x00, 0x07, 0x0D, 0x11, 0x0F}, 14, 0},
    {0x21, (const uint8_t[]){0x00}, 0, 0},
    {0x11, (const uint8_t[]){0x00}, 0, 120},
    {0x29, (const uint8_t[]){0x00}, 0, 20},
};

static const board_io_sequence_t SEQUENCES[] = {
    {BOARD_IO_PANEL_HX8357D, HX8357D, (int) (sizeof HX8357D / sizeof HX8357D[0]),
     "adafruit/Adafruit_HX8357_Library@01709163bc Adafruit_HX8357.cpp:254-354 initd"},
    {BOARD_IO_PANEL_SSD1963, SSD1963, (int) (sizeof SSD1963 / sizeof SSD1963[0]),
     "Bodmer/TFT_eSPI@16e3759504 TFT_Drivers/SSD1963_Init.h:308-395 SSD1963_800BD_DRIVER, PLL wait 100 ms per datasheet"},
    {BOARD_IO_PANEL_SSD1351, SSD1351, (int) (sizeof SSD1351 / sizeof SSD1351[0]),
     "Bodmer/TFT_eSPI@16e3759504 TFT_Drivers/SSD1351_Init.h:2-34 and SSD1351_Rotation.h:6-32 rotation 0"},
    {BOARD_IO_PANEL_GC9107, GC9107, (int) (sizeof GC9107 / sizeof GC9107[0]),
     "espressif/esp-iot-solution@4962410c80 esp_lcd_gc9107.c:94,179-206,211-213 with FE EF per datasheet V1.2"},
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
