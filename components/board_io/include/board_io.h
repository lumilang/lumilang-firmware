/* @req HW-64. Which driver a board's controller names, for the panel and the probe alike.
 * Portable C: no ESP-IDF here, so a host test runs it over every board file. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* @req HW-205. The SSD1677 row's switch as portable code sees it, on on the host: an image without the row carries none
 * of its names or checks, so it keeps its size. */
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif
#if !defined(ESP_PLATFORM) || CONFIG_BOARD_IO_DRIVER_SSD1677
#define BOARD_IO_WITH_SSD1677 1
#else
#define BOARD_IO_WITH_SSD1677 0
#endif

/* A display controller family. Matched on the part number, because the corpus spells one
 * part a dozen ways ("ST7789", "st7789v3", "ILI9342C"): the number is the part, the suffix the lot. */
typedef enum {
    BOARD_IO_PANEL_UNKNOWN = 0,
    BOARD_IO_PANEL_ILI9341,    /* ILI9342 too: the same command set (esp-bsp drives the S3-BOX's with it) */
    BOARD_IO_PANEL_ILI9488,
    BOARD_IO_PANEL_ST7789,
    BOARD_IO_PANEL_ST7796,
    BOARD_IO_PANEL_GC9A01,
    BOARD_IO_PANEL_ST7701,     /* RGB, initialised over its own 3-wire bus */
    BOARD_IO_PANEL_EK79007,    /* MIPI-DSI */
    BOARD_IO_PANEL_SSD1683,    /* e-paper */
    BOARD_IO_PANEL_UC8179,     /* e-paper */
    BOARD_IO_PANEL_AXS15231B,  /* @req HW-68, QSPI; its touch is BOARD_IO_TOUCH_AXS15231B */
    BOARD_IO_PANEL_SH8601,     /* @req HW-68, QSPI AMOLED */
    BOARD_IO_PANEL_CO5300,     /* @req HW-68, QSPI AMOLED */
    BOARD_IO_PANEL_JD9365,     /* @req HW-69, MIPI-DSI: Guition JC8012P4A1; the reTerminal D1001 has an override */
    BOARD_IO_PANEL_JD9165,     /* @req HW-69, MIPI-DSI: Guition JC1060P470 */
    BOARD_IO_PANEL_ILI9881C,   /* @req HW-69, MIPI-DSI: Espressif P4 EV board, M5Stack Tab5's first panel (HW-90) */
    BOARD_IO_PANEL_ST7703,     /* @req HW-69, MIPI-DSI: Waveshare ESP32-P4-86 (inferred) */
    BOARD_IO_PANEL_ST7123,     /* @req HW-69, MIPI-DSI with integrated touch (M5Stack Tab5, HW-90) */
    BOARD_IO_PANEL_ST7121,     /* @req HW-69, MIPI-DSI (M5Stack Tab5, HW-90) */
    BOARD_IO_PANEL_ST7735,     /* @req HW-65, SPI: ST7735S too; 80x160 and 128x128 glass sit at an offset (`gap=`) */
    BOARD_IO_PANEL_HX8357D,    /* @req HW-165, SPI: its own sequence from Adafruit's library, unseen on glass; a bare HX8357 stays borrowed (B and C differ) */
    BOARD_IO_PANEL_SSD1963,    /* @req HW-167, i80: its own sequence from TFT_eSPI with the datasheet's PLL wait, unseen on glass */
    BOARD_IO_PANEL_SSD1351,    /* @req HW-168, SPI: its own command set and sequence from TFT_eSPI, unseen on glass */
    BOARD_IO_PANEL_GC9107,     /* @req HW-170, SPI: the esp-iot-solution list with the datasheet's inter register enable, unseen on glass */
    BOARD_IO_PANEL_SSD1677,    /* @req HW-205, e-paper: SSD1677 or SSD2677, told apart by the chip id; last, so an image without it keeps its tables */
    BOARD_IO_PANEL_KIND_COUNT
} board_io_panel_kind_t;

/* The family `controller` names, or UNKNOWN for NULL, "" and a part not listed. */
board_io_panel_kind_t board_io_panel_kind(const char *controller);
/* Lower-case family name ("st7789"), "unknown" for UNKNOWN. */
const char *board_io_panel_name(board_io_panel_kind_t kind);

/* What an SPI or i80 panel image does with a board's controller. */
typedef enum {
    BOARD_IO_LCD_OWN,          /* the image carries this family's driver */
    BOARD_IO_LCD_FALLTHROUGH,  /* driven with the ILI9341 init, as every unmatched SPI/i80 board was before HW-65 */
    BOARD_IO_LCD_REFUSED,      /* a name no board file or corpus entry uses: refused, never guessed */
} board_io_lcd_choice_t;

/* The choice for `controller` given the families an image carries; `*kind` is the family to
 * construct (ILI9341 on a fallthrough, UNKNOWN when refused). A string naming several families
 * (a board that detects its panel at runtime) falls through until a read ID can choose. @req HW-65 */
board_io_lcd_choice_t board_io_lcd_choice(const char *controller, const board_io_panel_kind_t *carried, int count,
                                          board_io_panel_kind_t *kind);

/* @req HW-69. One step of a controller's init: the command, its parameter bytes, then a pause. The layout
 * is every esp_lcd vendor driver's own `*_lcd_init_cmd_t` (board_io_dsi.c asserts it). */
typedef struct {
    int          command;
    const void  *data;
    size_t       length;
    unsigned int delay_ms;
} board_io_lcd_command_t;

/* A board's own init sequence for its controller, transcribed from the vendor's source with the source named
 * beside it. The driver's default runs where none is listed; nothing here is guessed. */
typedef struct {
    const char                   *board;
    board_io_panel_kind_t         controller;
    const board_io_lcd_command_t *commands;
    int                           count;
} board_io_init_override_t;

/* `board`'s override for `controller`, or NULL. */
const board_io_init_override_t *board_io_init_override(const char *board, board_io_panel_kind_t controller);
/* True for a controller board_io drives over MIPI-DSI. */
bool board_io_dsi_controller(board_io_panel_kind_t kind);

/* How an RGB panel's controller is brought up before the host scans it: a 3-wire serial bus, or not at all (a pure TCON). */
typedef enum { BOARD_IO_RGB_INIT_NONE, BOARD_IO_RGB_INIT_BUS } board_io_rgb_init_t;

/* The init `controller` needs; NONE for NULL and a name with no row. @req HW-89 */
board_io_rgb_init_t board_io_rgb_init(const char *controller);

/* @req HW-90. One production revision of a board whose panel changed under the same name: how it is told apart on the
 * touch bus (an address that answers, and a byte its 16-bit register reads, -1 for any), then what drives it. */
typedef struct {
    const char           *name;            /* for the boot log */
    uint8_t               probe_address;
    int                   probe_register, probe_value;
    const char           *controller;      /* as a setup line names it */
    const char           *touch;
    uint16_t              touch_address;
    int                   hold_low_gpio;   /* held low once chosen; -1 none */
    int                   lane_mbps, pclk_hz;
    int                   hsync_pulse, hsync_back, hsync_front, vsync_pulse, vsync_back, vsync_front;
} board_io_revision_t;

/* A board's revisions in the order they are probed, and how long its touch controller needs after its reset. */
typedef struct {
    const char                *board;
    int                        settle_ms;
    const board_io_revision_t *revisions;
    int                        count;
} board_io_revisions_t;

/* What the probe asks of the touch bus: does `address` answer, and the byte `register_index` (sent high byte first)
 * reads. */
typedef struct {
    bool  (*answers)(void *context, uint8_t address);
    bool  (*read)(void *context, uint8_t address, uint16_t register_index, uint8_t *value);
    void  *context;
} board_io_revision_bus_t;

/* `board`'s revision table, or NULL for a board whose panel never changed. */
const board_io_revisions_t *board_io_revisions(const char *board);
/* The first revision in `table` the bus confirms, or NULL. */
const board_io_revision_t *board_io_revision_pick(const board_io_revisions_t *table, const board_io_revision_bus_t *bus);

/* A touch controller family. FT5x06 covers FT6x36, FT3267 and FT3168. GSL3680/GSL3670 is absent on purpose: every
 * driver is GPL or loads a firmware table no licence covers (HW-66, #2150). XPT2046 and STMPE610 are SPI. */
typedef enum {
    BOARD_IO_TOUCH_UNKNOWN = 0,
    BOARD_IO_TOUCH_FT5X06,
    BOARD_IO_TOUCH_GT911,
    BOARD_IO_TOUCH_CST816,
    BOARD_IO_TOUCH_XPT2046,
    BOARD_IO_TOUCH_CST328,      /* @req HW-66, 0x1A, 5 points */
    BOARD_IO_TOUCH_AXS15231B,   /* @req HW-66, 0x3B, the touch half of the AXS15231B display IC */
    BOARD_IO_TOUCH_CHSC6X,      /* @req HW-66, 0x2E, one point, 8-bit coordinates */
    BOARD_IO_TOUCH_ST7123,      /* @req HW-69, 0x55, the touch half of the ST7123 display IC */
    BOARD_IO_TOUCH_TT21100,     /* @req HW-66, 0x24 */
    BOARD_IO_TOUCH_GT1151,      /* @req HW-66, the GT911's 0x14/0x5D: opened only when named */
    BOARD_IO_TOUCH_STMPE610,    /* @req HW-66, SPI on the panel's bus */
    BOARD_IO_TOUCH_KIND_COUNT
} board_io_touch_kind_t;

board_io_touch_kind_t board_io_touch_kind(const char *controller);
/* "GT911", "FT5x06", ...; "unknown" for UNKNOWN. */
const char *board_io_touch_name(board_io_touch_kind_t kind);
/* @req HW-123. True for a family the I2C open reaches: known, and not one on the display's SPI bus. */
bool board_io_touch_is_i2c(board_io_touch_kind_t kind);

/* @req HW-67. An I2C IO expander a board drives its panel's reset, power, backlight or touch reset through. */
typedef enum {
    BOARD_IO_EXPANDER_NONE = 0,
    BOARD_IO_EXPANDER_CH422G,    /* Waveshare ESP32-S3-Touch-LCD 4.3/5/7 */
    BOARD_IO_EXPANDER_TCA9554,   /* also PCA9554(A), PCA9557 */
    BOARD_IO_EXPANDER_XL9535,    /* TCA9535/PCA9535 register map, 16 pins; also XL9555 */
    BOARD_IO_EXPANDER_PI4IOE5V6408,   /* M5Stack Tab5: 0x43 and 0x44 */
    BOARD_IO_EXPANDER_AW9523,    /* AW9523B: M5Stack CoreS3 0x58, AD35-S3 0x59 */
    BOARD_IO_EXPANDER_PCF8574,   /* also PCF8574A: no registers, one byte is the port; Elecrow CrowPanel 2.1 rotary 0x21 */
    BOARD_IO_EXPANDER_KIND_COUNT
} board_io_expander_kind_t;

/* The expander `chip` names, NONE for "" and NULL, KIND_COUNT for a chip with no driver here. */
board_io_expander_kind_t board_io_expander_kind(const char *chip);

/* What a board routes through its expander, in the order panel_config_t's expander_pins keeps them; the last three
 * are an RGB controller's 3-wire init bus (HW-89). */
typedef enum {
    BOARD_IO_EXPANDER_BACKLIGHT, BOARD_IO_EXPANDER_LCD_RESET, BOARD_IO_EXPANDER_LCD_POWER,
    BOARD_IO_EXPANDER_TOUCH_RESET, BOARD_IO_EXPANDER_INIT_CS, BOARD_IO_EXPANDER_INIT_SCK,
    BOARD_IO_EXPANDER_INIT_SDA, BOARD_IO_EXPANDER_ROLE_COUNT
} board_io_expander_role_t;

/* @req HW-67. The PI4IOE5V6408's Device ID and Control register: manufacturer ID 101 in bits 7-5, firmware revision
 * 000 in bits 4-2 (Diodes DS40583 rev 3-5, table 3; Linux gpio-pi4ioe5v6408.c checks the same six bits). */
#define BOARD_IO_DIODES_ID_REGISTER 0x01
static inline bool board_io_diodes_identity(uint8_t id)
{
    return (id & 0xFC) == 0xA0;
}

/* @req HW-67. A bit per role that is active low, when a board says nothing: both resets, as every expander-driven
 * panel and touch reset in Espressif's and Seeed's board support is; backlight and power active high. */
#define BOARD_IO_EXPANDER_LOW_DEFAULT ((1 << BOARD_IO_EXPANDER_LCD_RESET) | (1 << BOARD_IO_EXPANDER_TOUCH_RESET))

#define BOARD_IO_GT911_ID_REGISTER    0x8140   /* four ASCII bytes: "911", a GT9271 "9271" */
#define BOARD_IO_GT911_ADDRESS        0x5D   /* INT low while reset rises (Goodix GT911 datasheet) */
#define BOARD_IO_GT911_ADDRESS_BACKUP 0x14   /* INT high while reset rises */

/* @req HW-64. One attempt of the touch fallback chain: a family, its address (0 = the driver's
 * default) and whether this attempt may drive the reset line. */
typedef struct {
    board_io_touch_kind_t kind;
    uint16_t              address;
    bool                  reset;
} board_io_touch_try_t;

#define BOARD_IO_TOUCH_TRIES 4

/* The chain board_io_touch_open_any() walks: the named family first (`address` applies to it; for a
 * GT911 only 0x5D or 0x14 count), then the other families, then a GT911 on whichever of 0x5D/0x14 was
 * not tried. Only the first attempt resets: a GT911 latches its address when reset rises, so a second
 * pulse with INT floating could move it between two attempts. Fills BOARD_IO_TOUCH_TRIES entries. */
void board_io_touch_tries(board_io_touch_kind_t named, uint16_t address, board_io_touch_try_t out[BOARD_IO_TOUCH_TRIES]);

/* @req HW-123. CST816 id byte to variant 'S'/'T'/'D' (0xB4..0xB6; only 0xB6 read on a board), 0 if none; identified needs the variant `claimed` names to match. */
#define BOARD_IO_CST816_ID_REGISTER 0xA7
char board_io_cst816_variant(uint8_t id);
bool board_io_cst816_identified(const char *claimed, uint8_t id);

/* @req HW-64 @req HW-123. The product number a GT911-family id (0x8140) names: 911, 9271 (a GT9271, the GT911's
 * register map; Linux goodix.c's chip table), else -1. */
int board_io_gt911_product(const uint8_t id[4]);

/* @req HW-64. A GT911 reports in the output range stored in its own configuration (Goodix GT911
 * programming guide, registers 0x8048-0x804B: X max low/high, Y max low/high), not in the glass's
 * pixels. Given those four bytes and the frame the panel expects: SAME, SCALE (a usable range that
 * differs; taps are scaled into the frame) or UNUSABLE (0 or beyond 4096: nothing to scale from). */
typedef enum { BOARD_IO_RANGE_SAME, BOARD_IO_RANGE_SCALE, BOARD_IO_RANGE_UNUSABLE } board_io_range_t;
board_io_range_t board_io_gt911_range(const uint8_t stored[4], int x_max, int y_max, int *range_x, int *range_y);

/* `value` in 0..from mapped onto 0..to, rounded, clamped to `to`. */
static inline uint16_t board_io_touch_scale(uint16_t value, int from, int to)
{
    long scaled = ((long) value * to + from / 2) / (from > 0 ? from : 1);
    return (uint16_t) (scaled > to ? to : scaled);
}

/* An I2C address a display board's parts commonly answer at, and what usually sits there. */
typedef struct {
    uint8_t     address;
    const char *chip;
} board_io_known_i2c_t;

extern const board_io_known_i2c_t BOARD_IO_KNOWN_I2C[];
extern const int BOARD_IO_KNOWN_I2C_COUNT;

/* Where a part at `address` keeps its identity: `register_bytes` sent, `length` bytes read back.
 * `text` ids are ASCII ("911"), the rest one byte printed as hex. */
typedef struct {
    uint8_t address;
    uint8_t register_bytes[2], register_length;
    uint8_t length;
    bool    text;
} board_io_chip_id_t;

/* The id read for a part at `address`, or NULL when none is known. */
const board_io_chip_id_t *board_io_chip_id_for(uint8_t address);
/* `answer` (id->length bytes) as the fingerprint records it: printable ASCII for a text id, else "%02x". */
void board_io_chip_id_format(const board_io_chip_id_t *id, const uint8_t *answer, char out[8]);

/* @req HW-31. Bounce-buffer lines the RGB driver can be given: at most 16, a divisor
 * of the height (esp_lcd needs whole buffers per frame), and two of them leave
 * 32 KB of internal DMA RAM free. 0 = none. */
static inline int board_io_rgb_bounce_lines(int want, int width, int height, unsigned long free_internal)
{
    int lines = want > 16 ? 16 : want;
    while (lines > 0 && (height % lines || 2UL * (unsigned long) width * lines * 2 + 32768UL > free_internal)) {
        lines--;
    }
    return lines < 0 ? 0 : lines;
}
