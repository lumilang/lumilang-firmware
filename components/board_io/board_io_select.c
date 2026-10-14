/* @req HW-64. Controller names to driver families, and the I2C parts a display board carries. Portable C. */
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "board_io.h"

/* Case-insensitive substring search; strcasestr is a GNU extension the host's libc may lack. */
static bool contains(const char *text, const char *part)
{
    size_t length = strlen(part);
    for (; *text; text++) {
        if (strncasecmp(text, part, length) == 0) {
            return true;
        }
    }
    return false;
}

static const struct {
    const char          *number;
    board_io_panel_kind_t kind;
} PANEL_NUMBERS[] = {
    /* First match wins: "ST7789 / ILI9341" (a board that auto-detects) names ST7789. */
    {"7789", BOARD_IO_PANEL_ST7789},   {"7796", BOARD_IO_PANEL_ST7796},
    {"9A01", BOARD_IO_PANEL_GC9A01},   {"9341", BOARD_IO_PANEL_ILI9341},
    {"9342", BOARD_IO_PANEL_ILI9341},  {"9488", BOARD_IO_PANEL_ILI9488},
    {"7701", BOARD_IO_PANEL_ST7701},   {"79007", BOARD_IO_PANEL_EK79007},
    {"1683", BOARD_IO_PANEL_SSD1683},  {"8179", BOARD_IO_PANEL_UC8179},
    {"15231", BOARD_IO_PANEL_AXS15231B}, {"8601", BOARD_IO_PANEL_SH8601},
    {"5300", BOARD_IO_PANEL_CO5300},     {"9365", BOARD_IO_PANEL_JD9365},
    {"9165", BOARD_IO_PANEL_JD9165},     {"9881", BOARD_IO_PANEL_ILI9881C},
    {"7703", BOARD_IO_PANEL_ST7703},     {"7123", BOARD_IO_PANEL_ST7123},
    {"7121", BOARD_IO_PANEL_ST7121},     {"7735", BOARD_IO_PANEL_ST7735},
};

static const char *const PANEL_NAMES[BOARD_IO_PANEL_KIND_COUNT] = {
    "unknown", "ili9341", "ili9488", "st7789", "st7796", "gc9a01", "st7701", "ek79007", "ssd1683", "uc8179",
    "axs15231b", "sh8601", "co5300", "jd9365", "jd9165", "ili9881c", "st7703", "st7123", "st7121",
    "st7735",
};

board_io_panel_kind_t board_io_panel_kind(const char *controller)
{
    if (!controller) {
        return BOARD_IO_PANEL_UNKNOWN;
    }
    for (size_t entry = 0; entry < sizeof PANEL_NUMBERS / sizeof PANEL_NUMBERS[0]; entry++) {
        if (contains(controller, PANEL_NUMBERS[entry].number)) {
            return PANEL_NUMBERS[entry].kind;
        }
    }
    return BOARD_IO_PANEL_UNKNOWN;
}

/* Controllers SPI/i80 corpus boards name that no driver here matches, which the panel image has
 * always sent the ILI9341 init (boards/reference, 2026-10-12): kept, said, never extended silently. */
static const char *const ILI9341_FALLTHROUGH[] = {
    "GC9107", "ILI9481", "ILI9486", "HX8357", "NV3041A", "RM67162", "JD9613",
    "SH1107", "RM68140", "SSD1351", "SSD1963", "RM68120", "EPD", "unknown",
};

static bool names_several(const char *controller)
{
    board_io_panel_kind_t first = BOARD_IO_PANEL_UNKNOWN;
    for (size_t entry = 0; entry < sizeof PANEL_NUMBERS / sizeof PANEL_NUMBERS[0]; entry++) {
        if (contains(controller, PANEL_NUMBERS[entry].number)) {
            if (first != BOARD_IO_PANEL_UNKNOWN && first != PANEL_NUMBERS[entry].kind) {
                return true;
            }
            first = PANEL_NUMBERS[entry].kind;
        }
    }
    return false;
}

static bool blank(const char *text)
{
    for (; *text; text++) {
        if (*text != ' ' && *text != '\t') {
            return false;
        }
    }
    return true;
}

board_io_lcd_choice_t board_io_lcd_choice(const char *controller, const board_io_panel_kind_t *carried, int count,
                                          board_io_panel_kind_t *kind)
{
    const char *name = controller ? controller : "";
    *kind = BOARD_IO_PANEL_ILI9341;
    if (names_several(name)) {
        return BOARD_IO_LCD_FALLTHROUGH;
    }
    board_io_panel_kind_t named = board_io_panel_kind(name);
    for (int entry = 0; named != BOARD_IO_PANEL_UNKNOWN && entry < count; entry++) {
        if (carried[entry] == named) {
            *kind = named;
            return BOARD_IO_LCD_OWN;
        }
    }
    if (blank(name)) {
        return BOARD_IO_LCD_FALLTHROUGH;
    }
    for (size_t entry = 0; entry < sizeof ILI9341_FALLTHROUGH / sizeof ILI9341_FALLTHROUGH[0]; entry++) {
        if (contains(name, ILI9341_FALLTHROUGH[entry])) {
            return BOARD_IO_LCD_FALLTHROUGH;
        }
    }
    *kind = BOARD_IO_PANEL_UNKNOWN;
    return BOARD_IO_LCD_REFUSED;
}

const char *board_io_panel_name(board_io_panel_kind_t kind)
{
    return kind > 0 && kind < BOARD_IO_PANEL_KIND_COUNT ? PANEL_NAMES[kind] : PANEL_NAMES[0];
}

static const char *const TOUCH_NAMES[BOARD_IO_TOUCH_KIND_COUNT] = {
    "unknown", "FT5x06", "GT911", "CST816", "XPT2046", "CST328", "AXS15231B", "CHSC6x", "ST7123", "TT21100", "GT1151", "STMPE610",
};

board_io_touch_kind_t board_io_touch_kind(const char *controller)
{
    if (!controller) {
        return BOARD_IO_TOUCH_UNKNOWN;
    }
    if (contains(controller, "gt911")) {
        return BOARD_IO_TOUCH_GT911;
    }
    if (contains(controller, "cst816")) {
        return BOARD_IO_TOUCH_CST816;
    }
    if (contains(controller, "xpt2046")) {
        return BOARD_IO_TOUCH_XPT2046;
    }
    if (contains(controller, "cst328")) {
        return BOARD_IO_TOUCH_CST328;
    }
    if (contains(controller, "axs15231")) {
        return BOARD_IO_TOUCH_AXS15231B;
    }
    if (contains(controller, "chsc6")) {
        return BOARD_IO_TOUCH_CHSC6X;
    }
    if (contains(controller, "st7123")) {
        return BOARD_IO_TOUCH_ST7123;
    }
    if (contains(controller, "tt21100")) {
        return BOARD_IO_TOUCH_TT21100;
    }
    if (contains(controller, "gt1151")) {
        return BOARD_IO_TOUCH_GT1151;
    }
    if (contains(controller, "stmpe610")) {
        return BOARD_IO_TOUCH_STMPE610;
    }
    if (contains(controller, "ft5") || contains(controller, "ft6") || contains(controller, "ft3")) {
        return BOARD_IO_TOUCH_FT5X06;
    }
    return BOARD_IO_TOUCH_UNKNOWN;
}

const char *board_io_touch_name(board_io_touch_kind_t kind)
{
    return kind > 0 && kind < BOARD_IO_TOUCH_KIND_COUNT ? TOUCH_NAMES[kind] : TOUCH_NAMES[0];
}

board_io_expander_kind_t board_io_expander_kind(const char *chip)
{
    if (!chip || blank(chip)) {
        return BOARD_IO_EXPANDER_NONE;
    }
    if (contains(chip, "ch422")) {
        return BOARD_IO_EXPANDER_CH422G;
    }
    if (contains(chip, "9554")) {
        return BOARD_IO_EXPANDER_TCA9554;
    }
    if (contains(chip, "9535")) {
        return BOARD_IO_EXPANDER_XL9535;
    }
    if (contains(chip, "6408")) {
        return BOARD_IO_EXPANDER_PI4IOE5V6408;
    }
    return BOARD_IO_EXPANDER_KIND_COUNT;
}

void board_io_touch_tries(board_io_touch_kind_t named, uint16_t address, board_io_touch_try_t out[BOARD_IO_TOUCH_TRIES])
{
    /* An unnamed (or SPI) controller starts at the FT5x06, the commonest; a named one at itself. */
    board_io_touch_kind_t want = named == BOARD_IO_TOUCH_UNKNOWN || named == BOARD_IO_TOUCH_XPT2046
                                         || named == BOARD_IO_TOUCH_STMPE610
                                     ? BOARD_IO_TOUCH_FT5X06 : named;
    uint16_t gt911 = want == BOARD_IO_TOUCH_GT911 && address == BOARD_IO_GT911_ADDRESS_BACKUP
                         ? BOARD_IO_GT911_ADDRESS_BACKUP : BOARD_IO_GT911_ADDRESS;
    out[0] = (board_io_touch_try_t) {want, want == BOARD_IO_TOUCH_GT911 ? gt911 : address, true};
    out[1] = (board_io_touch_try_t) {want == BOARD_IO_TOUCH_FT5X06 ? BOARD_IO_TOUCH_GT911 : BOARD_IO_TOUCH_FT5X06,
                                     want == BOARD_IO_TOUCH_FT5X06 ? gt911 : 0, false};
    out[2] = (board_io_touch_try_t) {want == BOARD_IO_TOUCH_CST816 ? BOARD_IO_TOUCH_GT911 : BOARD_IO_TOUCH_CST816,
                                     want == BOARD_IO_TOUCH_CST816 ? gt911 : 0, false};
    out[3] = (board_io_touch_try_t) {BOARD_IO_TOUCH_GT911,
                                     gt911 == BOARD_IO_GT911_ADDRESS ? BOARD_IO_GT911_ADDRESS_BACKUP : BOARD_IO_GT911_ADDRESS,
                                     false};
}

board_io_range_t board_io_gt911_range(const uint8_t stored[4], int x_max, int y_max, int *range_x, int *range_y)
{
    *range_x = stored[0] | stored[1] << 8;
    *range_y = stored[2] | stored[3] << 8;
    if (*range_x <= 0 || *range_y <= 0 || *range_x > 4096 || *range_y > 4096) {
        return BOARD_IO_RANGE_UNUSABLE;
    }
    return *range_x == x_max && *range_y == y_max ? BOARD_IO_RANGE_SAME : BOARD_IO_RANGE_SCALE;
}

/* @req HW-64 @req HW-80. Labels for a scan's answers, never a verdict: 0x40, 0x48 and 0x68 are many parts. */
const board_io_known_i2c_t BOARD_IO_KNOWN_I2C[] = {
    {0x38, "FT6236/FT5x06 (capacitive)"},
    {0x5D, "GT911 (capacitive)"},
    {0x14, "GT911 alt addr (capacitive)"},
    {0x15, "CST816/CST820 (capacitive)"},
    {0x1A, "CST328 (capacitive)"},          /* not CST226, which answers at 0x5A */
    {0x24, "TT21100 (capacitive)"},         /* @req HW-66 */
    {0x3B, "AXS15231B touch (capacitive)"},  /* @req HW-66 */
    {0x2E, "CHSC6x (capacitive)"},
    {0x55, "ST7123 touch (capacitive)"},     /* @req HW-90: the M5Stack Tab5's later panels */
    {0x5A, "CST226 (capacitive)"},
    {0x40, "NS2009 (resistive controller)"},
    {0x48, "TSC2007 (resistive controller)"},
    {0x51, "PCF8563 (RTC)"},
    {0x68, "DS3231/RTC"},
    {0x18, "ES8311 (codec)"},
    {0x24, "TT21100 (capacitive)"},
    {0x34, "AXP2101/AXP192 (PMU)"},
    {0x20, "PCA/TCA expander"}, {0x21, "PCA/TCA expander"}, {0x22, "PCA/TCA expander"}, {0x23, "PCA/TCA expander"},
    {0x25, "PCA/TCA expander"}, {0x26, "PCA/TCA expander"}, {0x27, "PCA/TCA expander"},
    {0x58, "AW9523 expander"}, {0x59, "AW9523 expander"}, {0x5B, "AW9523 expander"},
};
const int BOARD_IO_KNOWN_I2C_COUNT = (int) (sizeof BOARD_IO_KNOWN_I2C / sizeof BOARD_IO_KNOWN_I2C[0]);

static const board_io_chip_id_t CHIP_IDS[] = {
    {0x5D, {0x81, 0x40}, 2, 4, true},    /* GT911 product id "911" */
    {0x14, {0x81, 0x40}, 2, 4, true},
    {0x38, {0xA8}, 1, 1, false},         /* FT6x36 vendor id */
    {0x15, {0xA7}, 1, 1, false},         /* CST816 chip id */
    {0x34, {0x03}, 1, 1, false},         /* AXP2101 0x4A, AXP192 0x03: IC type */
    {0x18, {0xFD}, 1, 1, false},         /* ES8311 chip id 1, 0x83 */
};

const board_io_chip_id_t *board_io_chip_id_for(uint8_t address)
{
    for (size_t entry = 0; entry < sizeof CHIP_IDS / sizeof CHIP_IDS[0]; entry++) {
        if (CHIP_IDS[entry].address == address) {
            return &CHIP_IDS[entry];
        }
    }
    return NULL;
}

void board_io_chip_id_format(const board_io_chip_id_t *id, const uint8_t *answer, char out[8])
{
    if (!id->text) {
        snprintf(out, 8, "%02x", answer[0]);
        return;
    }
    int length = 0;
    /* '"' and '\\' would break the JSON record the id lands in. */
    for (; length < id->length && length < 7 && answer[length] >= 0x20 && answer[length] < 0x7f
           && answer[length] != '"' && answer[length] != '\\';
         length++) {
        out[length] = (char) answer[length];
    }
    out[length] = '\0';
}
