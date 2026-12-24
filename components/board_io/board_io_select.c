/* @req HW-64. Controller names to driver families, and the I2C parts a display board carries. Portable C. */
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "board_io.h"
#include "board_io_caps.h"
#include "board_io_expander_map.h"
#include "board_io_json.h"
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif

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
#if BOARD_IO_WITH_EPD_COLOUR   /* @req HW-251: an image without the driver names these as main did */
    {"2208", BOARD_IO_PANEL_EPD_COLOUR}, {"T133", BOARD_IO_PANEL_EPD_COLOUR},   /* epd_colour.c's, before the UC8179C an E1002 also lists */
    {"8159", BOARD_IO_PANEL_EPD_COLOUR}, {"SPD1656", BOARD_IO_PANEL_EPD_COLOUR},   /* not SSD1656, a tri-colour part */
#endif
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
    {"8357D", BOARD_IO_PANEL_HX8357D}, {"1963", BOARD_IO_PANEL_SSD1963},
    {"1351", BOARD_IO_PANEL_SSD1351}, {"9107", BOARD_IO_PANEL_GC9107},
#if BOARD_IO_WITH_SSD1677
    {"1677", BOARD_IO_PANEL_SSD1677}, {"2677", BOARD_IO_PANEL_SSD1677},
#endif
#if BOARD_IO_WITH_JD79676
    {"79676", BOARD_IO_PANEL_JD79676},
#endif
#if BOARD_IO_WITH_IT8951
    {"8951", BOARD_IO_PANEL_IT8951},
#endif
};

/* Indexed by kind; the kinds from SSD1677 on have switches: one that is off reads "unknown", as a hole before one that is on
 * or as no entry at all. */
#define OPTIONAL_KINDS 4
#define OPTIONAL_NAMES (BOARD_IO_WITH_EPD_COLOUR ? 4 : BOARD_IO_WITH_IT8951 ? 3 : BOARD_IO_WITH_JD79676 ? 2 : BOARD_IO_WITH_SSD1677)
static const char *const PANEL_NAMES[] = {
    "unknown", "ili9341", "ili9488", "st7789", "st7796", "gc9a01", "st7701", "ek79007", "ssd1683", "uc8179",
    "axs15231b", "sh8601", "co5300", "jd9365", "jd9165", "ili9881c", "st7703", "st7123", "st7121",
    "st7735", "hx8357d", "ssd1963", "ssd1351", "gc9107",
#if BOARD_IO_WITH_SSD1677
    "ssd1677",
#elif OPTIONAL_NAMES > 1
    "unknown",
#endif
#if BOARD_IO_WITH_JD79676
    "jd79676",
#elif OPTIONAL_NAMES > 2
    "unknown",
#endif
#if BOARD_IO_WITH_IT8951
    "it8951",
#elif OPTIONAL_NAMES > 3
    "unknown",
#endif
#if BOARD_IO_WITH_EPD_COLOUR
    "epd_colour",
#endif
};
_Static_assert(sizeof PANEL_NAMES / sizeof PANEL_NAMES[0] == BOARD_IO_PANEL_KIND_COUNT - OPTIONAL_KINDS + OPTIONAL_NAMES,
               "PANEL_NAMES names every kind in order");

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

/* @req HW-166. Controllers SPI/i80 corpus boards name that no driver here matches, which the panel image has
 * always sent the ILI9341 init (boards/reference, 2026-10-12): kept, said, never extended silently.
 * SH1107 (an I2C OLED), SSD1351 and SSD1963 are not here: their command sets are not ILI9341's, so a name needs its own init or is refused (SSD1351 and SSD1963 have one now). */
static const char *const ILI9341_FALLTHROUGH[] = {
    "ILI9481", "ILI9486", "HX8357", "NV3041A", "RM67162", "JD9613",
    "RM68140", "RM68120", "EPD", "unknown",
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
    return kind > 0 && (size_t) kind < sizeof PANEL_NAMES / sizeof PANEL_NAMES[0] ? PANEL_NAMES[kind] : PANEL_NAMES[0];
}

#if BOARD_IO_WITH_SSD1677
board_io_ssd1677_part_t board_io_ssd1677_part(const char *controller)
{
    bool ssd1677 = controller && contains(controller, "1677"), ssd2677 = controller && contains(controller, "2677");
    return ssd1677 == ssd2677 ? BOARD_IO_SSD1677_BY_CHIP_ID : ssd2677 ? BOARD_IO_SSD2677_NAMED : BOARD_IO_SSD1677_NAMED;
}
#endif

/* @req HW-64 @req HW-97 @req HW-150. One row per touch family, matched in this order (first row whose token the
 * controller name contains wins); `spi` marks a part on the display's SPI bus, which no I2C chain opens. */
typedef struct {
    board_io_touch_kind_t kind;
    const char           *name;
    bool                  spi;
    const char           *tokens[3];
} touch_family_t;

static const touch_family_t TOUCH_FAMILIES[] = {
    {BOARD_IO_TOUCH_GT911, "GT911", false, {"gt911", "gt9271"}},
    {BOARD_IO_TOUCH_CST816, "CST816", false, {"cst816"}},
    {BOARD_IO_TOUCH_XPT2046, "XPT2046", true, {"xpt2046"}},
    {BOARD_IO_TOUCH_CST328, "CST328", false, {"cst328"}},
    {BOARD_IO_TOUCH_AXS15231B, "AXS15231B", false, {"axs15231"}},
    {BOARD_IO_TOUCH_CHSC6X, "CHSC6x", false, {"chsc6"}},
    {BOARD_IO_TOUCH_ST7123, "ST7123", false, {"st7123"}},
    {BOARD_IO_TOUCH_TT21100, "TT21100", false, {"tt21100"}},
    {BOARD_IO_TOUCH_GT1151, "GT1151", false, {"gt1151"}},
    {BOARD_IO_TOUCH_STMPE610, "STMPE610", true, {"stmpe610"}},
    {BOARD_IO_TOUCH_FT5X06, "FT5x06", false, {"ft5", "ft6", "ft3"}},
};
#define TOUCH_FAMILY_COUNT (sizeof TOUCH_FAMILIES / sizeof TOUCH_FAMILIES[0])

static const touch_family_t *touch_family(board_io_touch_kind_t kind)
{
    for (size_t family = 0; family < TOUCH_FAMILY_COUNT; family++) {
        if (TOUCH_FAMILIES[family].kind == kind) {
            return &TOUCH_FAMILIES[family];
        }
    }
    return NULL;
}

board_io_touch_kind_t board_io_touch_kind(const char *controller)
{
    if (!controller) {
        return BOARD_IO_TOUCH_UNKNOWN;
    }
    for (size_t family = 0; family < TOUCH_FAMILY_COUNT; family++) {
        for (size_t token = 0; token < 3 && TOUCH_FAMILIES[family].tokens[token]; token++) {
            if (contains(controller, TOUCH_FAMILIES[family].tokens[token])) {
                return TOUCH_FAMILIES[family].kind;
            }
        }
    }
    return BOARD_IO_TOUCH_UNKNOWN;
}

const char *board_io_touch_name(board_io_touch_kind_t kind)
{
    const touch_family_t *family = touch_family(kind);
    return family ? family->name : "unknown";
}

bool board_io_touch_is_i2c(board_io_touch_kind_t kind)
{
    const touch_family_t *family = touch_family(kind);
    return family && !family->spi;
}

/* @req HW-67 @req HW-97 @req HW-150 @req HW-161. One row per expander chip, matched in this order on a substring of the chip name. */
static const struct {
    const char              *token;
    board_io_expander_kind_t kind;
} EXPANDER_CHIPS[] = {
    {"ch422", BOARD_IO_EXPANDER_CH422G},
    {"9554", BOARD_IO_EXPANDER_TCA9554},
    {"9557", BOARD_IO_EXPANDER_TCA9554},   /* NXP PCA9557 rev 7 tables 4-8: registers 0-3 as the PCA9554; IO0 is open-drain, a high there floats */
    {"9535", BOARD_IO_EXPANDER_XL9535},
    {"9555", BOARD_IO_EXPANDER_XL9535},   /* Xinluda XL9535/XL9555 rev 2.2 tables 3-14: one data sheet, the TCA9535 registers, every pin an input at power-up */
#if BOARD_IO_PCAL6416_LINKED
    {"6416", BOARD_IO_EXPANDER_XL9535},   /* NXP PCAL6416A Rev. 7.1 table 6, TI TCA6416A SCPS194F table 8-4: registers 0x00-0x07 as the TCA9535; PCAL pulls off, interrupts masked */
#endif
    {"6408", BOARD_IO_EXPANDER_PI4IOE5V6408},
    {"9523", BOARD_IO_EXPANDER_AW9523},
    {"8574", BOARD_IO_EXPANDER_PCF8574},   /* TI SCPS068K (PCF8574, 0x20-0x27) and SCPS069H (PCF8574A, 0x38-0x3F) section 7: no registers */
#if BOARD_IO_CH32V003_LINKED
    {"ch32v003", BOARD_IO_EXPANDER_CH32V003},   /* Waveshare's firmware: the registers of board_io_expander_map.h */
#endif
#if BOARD_IO_MCP23017_LINKED
    {"23017", BOARD_IO_EXPANDER_MCP23017},   /* Microchip DS20001952D: 0x20-0x27, registers in table 3-3 */
#endif
#if BOARD_IO_M5_EXPANDERS
    {"m5ioe1", BOARD_IO_EXPANDER_M5IOE1},
    {"m5pm1", BOARD_IO_EXPANDER_M5PM1},
#endif
#if BOARD_IO_EXPANDER_HELPER
    /* No command reads the helper's version back, so the board names its command set; a bare STC8H1K28 is refused. */
    {"stc8h1k28-v1.2", BOARD_IO_EXPANDER_STC8H1K28_V12},
    {"stc8h1k28-v1.3", BOARD_IO_EXPANDER_STC8H1K28_V13},
#endif
};

board_io_expander_kind_t board_io_expander_kind(const char *chip)
{
    if (!chip || blank(chip)) {
        return BOARD_IO_EXPANDER_NONE;
    }
    for (size_t entry = 0; entry < sizeof EXPANDER_CHIPS / sizeof EXPANDER_CHIPS[0]; entry++) {
        if (contains(chip, EXPANDER_CHIPS[entry].token)) {
            return EXPANDER_CHIPS[entry].kind;
        }
    }
    return BOARD_IO_EXPANDER_KIND_COUNT;
}

/* @req HW-31 @req HW-89 @req HW-150. The RGB controllers a board file may name, matched on a prefix of the name. A
 * pure TCON needs no init; a name with no row is driven without one too, the generator offers only these rows. */
static const struct {
    const char          *prefix;
    board_io_rgb_init_t  init;
} RGB_CONTROLLERS[] = {
    {"ST7701", BOARD_IO_RGB_INIT_BUS},
    {"ST7262", BOARD_IO_RGB_INIT_NONE},
    {"EK9716", BOARD_IO_RGB_INIT_NONE},
};

board_io_rgb_init_t board_io_rgb_init(const char *controller)
{
    for (size_t entry = 0; controller && entry < sizeof RGB_CONTROLLERS / sizeof RGB_CONTROLLERS[0]; entry++) {
        if (strncasecmp(controller, RGB_CONTROLLERS[entry].prefix, strlen(RGB_CONTROLLERS[entry].prefix)) == 0) {
            return RGB_CONTROLLERS[entry].init;
        }
    }
    return BOARD_IO_RGB_INIT_NONE;
}

void board_io_touch_tries(board_io_touch_kind_t named, uint16_t address, board_io_touch_try_t out[BOARD_IO_TOUCH_TRIES])
{
    /* An unnamed (or SPI) controller starts at the FT5x06, the commonest; a named one at itself. */
    const touch_family_t *family = touch_family(named);
    board_io_touch_kind_t want = named == BOARD_IO_TOUCH_UNKNOWN || (family && family->spi) ? BOARD_IO_TOUCH_FT5X06 : named;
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

char board_io_cst816_variant(uint8_t id)
{
    return id == 0xB4 ? 'S' : id == 0xB5 ? 'T' : id == 0xB6 ? 'D' : 0;
}

bool board_io_cst816_identified(const char *claimed, uint8_t id)
{
    char variant = board_io_cst816_variant(id);
    if (!variant || !claimed || !contains(claimed, "cst816")) {
        return false;
    }
    for (const char *letter = "STD"; *letter; letter++) {
        const char name[8] = {'c', 's', 't', '8', '1', '6', *letter, 0};
        if (contains(claimed, name)) {
            return *letter == variant;
        }
    }
    return true;
}

int board_io_gt911_product(const uint8_t id[4])
{
    static const struct {
        const char *ascii;
        int         number;
    } PRODUCTS[] = {{"911", 911}, {"9271", 9271}};
    for (size_t product = 0; product < sizeof PRODUCTS / sizeof PRODUCTS[0]; product++) {
        if (!memcmp(id, PRODUCTS[product].ascii, strlen(PRODUCTS[product].ascii))) {
            return PRODUCTS[product].number;
        }
    }
    return -1;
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
    {0x35, "AXP202 (PMU)"},                 /* @req PWR-12: the T-Watch's, by its vendor's sources; the datasheet says 0x34 */
    {0x20, "PCA/TCA expander"}, {0x21, "PCA/TCA expander"}, {0x22, "PCA/TCA expander"}, {0x23, "PCA/TCA expander"},
    {0x25, "PCA/TCA expander"}, {0x26, "PCA/TCA expander"}, {0x27, "PCA/TCA expander"},
    {0x58, "AW9523 expander"}, {0x59, "AW9523 expander"}, {0x5B, "AW9523 expander"},
#if BOARD_IO_M5_EXPANDERS
    {BOARD_IO_M5IOE1_ADDRESS, "M5IOE1 expander"}, {BOARD_IO_M5PM1_ADDRESS, "M5PM1 (PMU)"},
#endif
};
const int BOARD_IO_KNOWN_I2C_COUNT = (int) (sizeof BOARD_IO_KNOWN_I2C / sizeof BOARD_IO_KNOWN_I2C[0]);

static const board_io_chip_id_t CHIP_IDS[] = {
    {0x5D, {0x81, 0x40}, 2, 4, true},    /* GT911 product id "911", GT9271 "9271" */
    {0x14, {0x81, 0x40}, 2, 4, true},
    {0x38, {0xA8}, 1, 1, false},         /* FT6x36 vendor id */
    {0x15, {BOARD_IO_CST816_ID_REGISTER}, 1, 1, false},   /* CST816 chip id */
    {0x34, {0x03}, 1, 1, false},         /* AXP2101 0x4A, AXP192 0x03, AXP202 0x41: IC type */
    {0x35, {0x03}, 1, 1, false},
    {0x18, {0xFD}, 1, 1, false},         /* ES8311 chip id 1, 0x83 */
#if BOARD_IO_M5_EXPANDERS
    {BOARD_IO_M5PM1_ADDRESS, {BOARD_IO_M5PM1_IDENTITY_REGISTER}, 1, 1, false},   /* M5PM1 Device_ID 0x50 */
#endif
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

/* @req HW-150 @req HW-157. The tables above as a manifest reads them, so no tool parses this file's source. */
static void put_name_tokens(board_io_json_t *json)
{
    board_io_json_put(json, "\"name_tokens\":[");
    for (size_t entry = 0; entry < sizeof PANEL_NUMBERS / sizeof PANEL_NUMBERS[0]; entry++) {
        board_io_json_put(json, "%s[\"%s\",\"%s\"]", entry ? "," : "", PANEL_NUMBERS[entry].number, board_io_panel_name(PANEL_NUMBERS[entry].kind));
    }
    board_io_json_put(json, "],\"borrowed_init_names\":[");
    for (size_t entry = 0; entry < sizeof ILI9341_FALLTHROUGH / sizeof ILI9341_FALLTHROUGH[0]; entry++) {
        board_io_json_put(json, "%s\"%s\"", entry ? "," : "", ILI9341_FALLTHROUGH[entry]);
    }
    board_io_json_put(json, "],\"rgb_controllers\":[");
    for (size_t entry = 0; entry < sizeof RGB_CONTROLLERS / sizeof RGB_CONTROLLERS[0]; entry++) {
        board_io_json_put(json, "%s[\"%s\",\"%s\"]", entry ? "," : "", RGB_CONTROLLERS[entry].prefix,
                          RGB_CONTROLLERS[entry].init == BOARD_IO_RGB_INIT_BUS ? "bus" : "none");
    }
    board_io_json_put(json, "],");
}

static void put_touch_and_expanders(board_io_json_t *json)
{
    static const char *const EXPANDER_NAMES[BOARD_IO_EXPANDER_KIND_COUNT] = {"none", "ch422g", "tca9554", "xl9535", "pi4ioe5v6408", "aw9523", "pcf8574",
#if BOARD_IO_CH32V003_LINKED
                                                                             "ch32v003",
#endif
#if BOARD_IO_MCP23017_LINKED
                                                                             "mcp23017",
#endif
#if BOARD_IO_M5_EXPANDERS
                                                                             "m5ioe1", "m5pm1",
#endif
#if BOARD_IO_EXPANDER_HELPER
                                                                             "stc8h1k28_v12", "stc8h1k28_v13",
#endif
    };
    board_io_json_put(json, "\"touch\":[");
    for (size_t family = 0; family < TOUCH_FAMILY_COUNT; family++) {
        board_io_json_put(json, "%s{\"family\":\"%s\",\"spi\":%s,\"tokens\":[", family ? "," : "", TOUCH_FAMILIES[family].name,
                          TOUCH_FAMILIES[family].spi ? "true" : "false");
        for (size_t token = 0; token < 3 && TOUCH_FAMILIES[family].tokens[token]; token++) {
            board_io_json_put(json, "%s\"%s\"", token ? "," : "", TOUCH_FAMILIES[family].tokens[token]);
        }
        board_io_json_put(json, "]}");
    }
    board_io_json_put(json, "],\"expanders\":[");
    for (size_t entry = 0; entry < sizeof EXPANDER_CHIPS / sizeof EXPANDER_CHIPS[0]; entry++) {
        board_io_json_put(json, "%s[\"%s\",\"%s\"]", entry ? "," : "", EXPANDER_CHIPS[entry].token, EXPANDER_NAMES[EXPANDER_CHIPS[entry].kind]);
    }
    board_io_json_put(json, "]}");
}

int board_io_tables_json(char *out, size_t size)
{
    board_io_json_t json = {out, size, 0};
    board_io_json_put(&json, "{");
    put_name_tokens(&json);
    put_touch_and_expanders(&json);
    return board_io_json_done(&json);
}
