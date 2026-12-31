/* @req HW-165. See board_io_sequences.h. Each table is a vendor's own, byte for byte (components/board_io/test/golden/<name>.sequence holds the
 * same bytes read out of the pinned source by a script, and test_board_io.py fails on a difference); a pause that the source sends as a
 * command-less step is folded into the command before it. Nothing here has run on glass. */
#include <stddef.h>

#include "board_io_sequences.h"
#include "board_io_steps.h"

/* adafruit/Adafruit_HX8357_Library@01709163bc, Adafruit_HX8357.cpp lines 254-354, `initd` (HX8357D), run by Adafruit_HX8357::begin; the 0xFF step
 * of 500 ms there sends no command. TFT_eSPI@16e3759504 TFT_Drivers/HX8357D_Init.h lines 12-112 agrees on every register but MADCTL (a rotation).
 * Deviation, a finding: B0 (SETOSC) also sends its second parameter, OSC_EN = 1, as HX8357-D00/D01 (April 2012) section 6.2.73 defines it; the library leaves it at 0. */
static const uint8_t HX8357D[] = {
    BOARD_IO_STEP(0x01, 100),
    BOARD_IO_STEP(0xB9, 500, 0xFF, 0x83, 0x57),
    BOARD_IO_STEP(0xB3, 0, 0x80, 0x00, 0x06, 0x06),
    BOARD_IO_STEP(0xB6, 0, 0x25),
    BOARD_IO_STEP(0xB0, 0, 0x68, 0x01),   /* the library sends one parameter; the datasheet's second is OSC_EN, see the deviation above */
    BOARD_IO_STEP(0xCC, 0, 0x05),
    BOARD_IO_STEP(0xB1, 0, 0x00, 0x15, 0x1C, 0x1C, 0x83, 0xAA),
    BOARD_IO_STEP(0xC0, 0, 0x50, 0x50, 0x01, 0x3C, 0x1E, 0x08),
    BOARD_IO_STEP(0xB4, 0, 0x02, 0x40, 0x00, 0x2A, 0x2A, 0x0D, 0x78),
    BOARD_IO_STEP(0xE0, 0, 0x02, 0x0A, 0x11, 0x1D, 0x23, 0x35, 0x41, 0x4B, 0x4B, 0x42, 0x3A, 0x27, 0x1B, 0x08, 0x09, 0x03,
                  0x02, 0x0A, 0x11, 0x1D, 0x23, 0x35, 0x41, 0x4B, 0x4B, 0x42, 0x3A, 0x27, 0x1B, 0x08, 0x09, 0x03,
                  0x00, 0x01),
    BOARD_IO_STEP(0x3A, 0, 0x55),
    BOARD_IO_STEP(0x36, 0, 0xC0),
    BOARD_IO_STEP(0x35, 0, 0x00),
    BOARD_IO_STEP(0x44, 0, 0x00, 0x02),
    BOARD_IO_STEP(0x11, 150),
    BOARD_IO_STEP(0x29, 50),
};

/* @req HW-167. Bodmer/TFT_eSPI@16e3759504 TFT_Drivers/SSD1963_Init.h lines 308-395, SSD1963_800BD_DRIVER (the buydisplay 7 inch board of setup 50), 8-bit parallel.
 * Deviation, recorded as a finding: the PLL wait after E0 01 is 100 ms as SSD1963 Rev 1.1 section 7.2 says, the source waits 10 ms. */
static const uint8_t SSD1963[] = {
    BOARD_IO_STEP(0xE2, 0, 0x23, 0x02, 0x54),
    BOARD_IO_STEP(0xE0, 100, 0x01),
    BOARD_IO_STEP(0xE0, 10, 0x03),
    BOARD_IO_STEP(0x01, 100),
    BOARD_IO_STEP(0xE6, 0, 0x03, 0x33, 0x33),
    BOARD_IO_STEP(0xB0, 0, 0x20, 0x00, 0x03, 0x1F, 0x01, 0xDF, 0x00),
    BOARD_IO_STEP(0xB4, 0, 0x04, 0x1F, 0x00, 0xD2, 0x00, 0x00, 0x00, 0x00),
    BOARD_IO_STEP(0xB6, 0, 0x02, 0x0C, 0x00, 0x22, 0x00, 0x00, 0x00),
    BOARD_IO_STEP(0xB8, 0, 0x0F, 0x01),
    BOARD_IO_STEP(0xBA, 0, 0x01),
    BOARD_IO_STEP(0x36, 0, 0x29),
    BOARD_IO_STEP(0xF0, 0, 0x00),
    BOARD_IO_STEP(0xBC, 10, 0x40, 0x80, 0x40, 0x01),
    BOARD_IO_STEP(0x29, 0),
    BOARD_IO_STEP(0xBE, 0, 0x06, 0x80, 0x01, 0xF0, 0x00, 0x00),
    BOARD_IO_STEP(0xD0, 0, 0x0D),
};

/* @req HW-168. Bodmer/TFT_eSPI@16e3759504 TFT_Drivers/SSD1351_Init.h lines 2-34 (default SPI list) and, as the last step, the remap of rotation 0 from
 * SSD1351_Rotation.h lines 6-32 (0x64 | 0x10). Not sent, as findings: the A1 start line the rotation file writes (128, the datasheet allows 0-127). */
static const uint8_t SSD1351[] = {
    BOARD_IO_STEP(0xFD, 0, 0x12),
    BOARD_IO_STEP(0xFD, 0, 0xB1),
    BOARD_IO_STEP(0xAE, 0),
    BOARD_IO_STEP(0xB3, 0, 0xF1),
    BOARD_IO_STEP(0xCA, 0, 0x7F),
    BOARD_IO_STEP(0xA2, 0, 0x00),
    BOARD_IO_STEP(0xB5, 0, 0x00),
    BOARD_IO_STEP(0xAB, 0, 0x01),
    BOARD_IO_STEP(0xB1, 0, 0x32),
    BOARD_IO_STEP(0xBE, 0, 0x05),
    BOARD_IO_STEP(0xA6, 0),
    BOARD_IO_STEP(0xC1, 0, 0xC8, 0x80, 0xC8),
    BOARD_IO_STEP(0xC7, 0, 0x0F),
    BOARD_IO_STEP(0xB4, 0, 0xA0, 0xB5, 0x55),
    BOARD_IO_STEP(0xB6, 0, 0x01),
    BOARD_IO_STEP(0xAF, 0),
    BOARD_IO_STEP(0xA0, 0, 0x74),
};

/* @req HW-170. espressif/esp-iot-solution@4962410c80 esp_lcd_gc9107.c: SLPOUT with its 120 ms (lines 211-213), COLMOD 55 (line 94) and the default list (lines 179-206).
 * Deviation, a finding: FE then EF come first among the inter registers, as GC9107 Datasheet V1.2 sections 6.3.1 and 6.3.2 require; the driver never sends them.
 * The list follows the datasheet's access gates (B2 before E8/E9/EA, B6 before A8, B3 before F0/F1). Arduino_GFX's GC9107 list is the GC9A01's and is not used. */
static const uint8_t GC9107[] = {
    BOARD_IO_STEP(0x11, 120),
    BOARD_IO_STEP(0xFE, 0),
    BOARD_IO_STEP(0xEF, 0),
    BOARD_IO_STEP(0x3A, 0, 0x55),
    BOARD_IO_STEP(0xB0, 0, 0xC0),
    BOARD_IO_STEP(0xB2, 0, 0x2F),
    BOARD_IO_STEP(0xB3, 0, 0x03),
    BOARD_IO_STEP(0xB6, 0, 0x19),
    BOARD_IO_STEP(0xB7, 0, 0x01),
    BOARD_IO_STEP(0xAC, 0, 0xCB),
    BOARD_IO_STEP(0xAB, 0, 0x0E),
    BOARD_IO_STEP(0xB4, 0, 0x04),
    BOARD_IO_STEP(0xA8, 0, 0x19),
    BOARD_IO_STEP(0xB8, 0, 0x08),
    BOARD_IO_STEP(0xE8, 0, 0x24),
    BOARD_IO_STEP(0xE9, 0, 0x48),
    BOARD_IO_STEP(0xEA, 0, 0x22),
    BOARD_IO_STEP(0xC6, 0, 0x30),
    BOARD_IO_STEP(0xC7, 0, 0x18),
    BOARD_IO_STEP(0xF0, 0, 0x1F, 0x28, 0x04, 0x3E, 0x2A, 0x2E, 0x20, 0x00, 0x0C, 0x06, 0x00, 0x1C, 0x1F, 0x0F),
    BOARD_IO_STEP(0xF1, 0, 0x00, 0x2D, 0x2F, 0x3C, 0x6F, 0x1C, 0x0B, 0x00, 0x00, 0x00, 0x07, 0x0D, 0x11, 0x0F),
    BOARD_IO_STEP(0x21, 0),
    BOARD_IO_STEP(0x11, 120),
    BOARD_IO_STEP(0x29, 20),
};

static const board_io_sequence_t SEQUENCES[] = {
    {BOARD_IO_PANEL_HX8357D, HX8357D, sizeof HX8357D},
    {BOARD_IO_PANEL_SSD1963, SSD1963, sizeof SSD1963},
    {BOARD_IO_PANEL_SSD1351, SSD1351, sizeof SSD1351},
    {BOARD_IO_PANEL_GC9107, GC9107, sizeof GC9107},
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
