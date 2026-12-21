/* @req HW-220. See board_io_storage.h; each row is held to its reference catalogue entry by test/test_board_io_storage.py. */
#include "board_io_storage.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "board_io_id.h"
#include "board_io_keys.h"
#include "board_io_power.h"

#define PIN_MAX 54   /* the ESP32-P4's GPIO0-54 */
#define SDMMC_ONE_LINE(clk, cmd, d0) {.bus = BOARD_IO_STORAGE_SDMMC, .width = 1, .pins = {clk, cmd, d0, -1, -1, -1}}
#define SDMMC_FOUR_LINES(clk, cmd, d0, d1, d2, d3, ldo) {.bus = BOARD_IO_STORAGE_SDMMC, .width = 4, .pins = {clk, cmd, d0, d1, d2, d3}, .supply_channel = ldo}
#define SPI(sck, mosi, miso, cs, address, pin, level) \
    {.bus = BOARD_IO_STORAGE_SPI, .width = 1, .pins = {sck, mosi, miso, cs, -1, -1}, .select_address = address, .select_pin = pin, .select_level = level}

/* The sources are the reference entries' (boards/reference/boards/<id>.yaml, `sd:` and an expander's `sd_cs` role). */
typedef struct {
    const char                *board;
    board_io_storage_wiring_t  wiring;
} board_row_t;

static const board_row_t BOARDS[] = {
    {"waveshare_esp32_s3_touch_lcd_4", SDMMC_ONE_LINE(2, 1, 4)},
    {"waveshare_esp32_s3_touch_lcd_43_family", SPI(12, 11, 13, -1, 0x24, 4, 0)},
    {"waveshare_esp32_s3_touch_lcd_5", SPI(12, 11, 13, -1, 0x24, 4, 0)},
    {"esp32_s3touchlcd7", SPI(12, 11, 13, -1, 0x24, 4, 0)},
    {"jc3248w535", SDMMC_ONE_LINE(12, 11, 13)},
    {"freenove_fnk0104s", SDMMC_FOUR_LINES(38, 40, 39, 41, 48, 47, 0)},
    {"wt32_sc01_plus", SPI(39, 40, 38, 41, 0, 0, 0)},
    {"hosyond_esp32_32e_e32r40t", SPI(18, 23, 19, 5, 0, 0, 0)},
    {"jc8012p4a1", SDMMC_FOUR_LINES(43, 44, 39, 40, 41, 42, 4)},
    {"jc1060p470", SDMMC_FOUR_LINES(43, 44, 39, 40, 41, 42, 4)},
    {"guition_jc4880p443", SDMMC_FOUR_LINES(43, 44, 39, 40, 41, 42, 4)},
    {"waveshare_esp32_p4_wifi6_touch_lcd_10_1", SDMMC_FOUR_LINES(43, 44, 39, 40, 41, 42, 4)},
    {"waveshare_esp32_p4_wifi6_touch_lcd_7", SDMMC_FOUR_LINES(43, 44, 39, 40, 41, 42, 4)},
};

const board_io_storage_wiring_t *board_io_storage_for_board(const char *board_id)
{
    const board_row_t *row = board_io_id_row(BOARDS, sizeof BOARDS / sizeof BOARDS[0], sizeof BOARDS[0], board_id);
    return row ? &row->wiring : NULL;
}

/* `count` comma-separated GPIOs, each 0-PIN_MAX without a leading zero or `-1` where `unwired` allows it; false for anything else. */
static bool pins_in(const char *text, int count, int unwired, int *out)
{
    for (int item = 0; item < count; item++) {
        char *stop;
        bool minus_one = !strncmp(text, "-1", 2) && item == unwired;
        long value = minus_one ? -1 : strtol(text, &stop, 10);
        stop = minus_one ? (char *) text + 2 : stop;
        if ((!minus_one && (text[0] < '0' || text[0] > '9' || (text[0] == '0' && stop - text > 1) || value > PIN_MAX))
            || *stop != (item < count - 1 ? ',' : '\0')) {
            return false;
        }
        out[item] = (int) value;
        text = stop + 1;
    }
    return true;
}

/* A comma-separated list's length: 1 more than its commas. */
static int items(const char *text)
{
    int count = 1;
    for (; *text; text++) {
        count += *text == ',';
    }
    return count;
}

static const char *key_sdmmc(void *target, const char *value)
{
    board_io_storage_wiring_t *wiring = target;
    int width = items(value) == 6 ? 4 : 1;
    if ((items(value) != 3 && items(value) != 6) || !pins_in(value, items(value), -1, wiring->pins)) {
        return "CLK,CMD,D0 or CLK,CMD,D0,D1,D2,D3, GPIO 0-54";
    }
    wiring->bus = BOARD_IO_STORAGE_SDMMC, wiring->width = width;
    return NULL;
}

static const char *key_spi(void *target, const char *value)
{
    board_io_storage_wiring_t *wiring = target;
    if (!pins_in(value, 4, 3, wiring->pins)) {
        return "SCK,MOSI,MISO,CS, GPIO 0-54, CS -1 with sdcs=";
    }
    wiring->bus = BOARD_IO_STORAGE_SPI, wiring->width = 1;
    return NULL;
}

static const char *key_select(void *target, const char *value)
{
    board_io_storage_wiring_t *wiring = target;
    board_io_expander_hold_t holds[BOARD_IO_HOLD_MAX];   /* the parser may write every slot before it counts */
    if (board_io_expander_holds_parse(value, holds) != 1) {
        return "0xAA:PIN:LEVEL, one expander output";
    }
    wiring->select_address = holds[0].address, wiring->select_pin = holds[0].pin, wiring->select_level = holds[0].level;
    return NULL;
}

static const char *key_supply(void *target, const char *value)
{
    board_io_storage_wiring_t *wiring = target;
    bool ok = value[0] >= '1' && value[0] <= '4' && !value[1];
    wiring->supply_channel = ok ? value[0] - '0' : 0;
    return ok ? NULL : "an LDO channel, 1-4";
}

static const board_io_key_t KEYS[] = {{"sdmmc", key_sdmmc}, {"sdspi", key_spi}, {"sdcs", key_select}, {"sdldo", key_supply}};
enum { KEY_SDMMC, KEY_SPI, KEY_SELECT, KEY_SUPPLY, KEY_COUNT };
_Static_assert(sizeof KEYS / sizeof KEYS[0] == KEY_COUNT, "a key without its place");

/* What makes a whole wiring of keys that each parsed; NULL when it is one. */
static const char *whole_problem(const board_io_storage_wiring_t *wiring, const bool *seen)
{
    if (seen[KEY_SDMMC] == seen[KEY_SPI]) {
        return "one of sdmmc= and sdspi=";
    }
    if (seen[KEY_SELECT] != (wiring->bus == BOARD_IO_STORAGE_SPI && wiring->pins[3] < 0)) {
        return "sdcs= exactly when sdspi='s CS is -1";
    }
    for (int pin = 0; pin < BOARD_IO_STORAGE_PINS; pin++) {
        for (int earlier = 0; earlier < pin && wiring->pins[pin] >= 0; earlier++) {
            if (wiring->pins[earlier] == wiring->pins[pin]) {
                return "a GPIO is named twice";
            }
        }
    }
    return NULL;
}

int board_io_storage_line_parse(const char *body, board_io_storage_wiring_t *wiring, char *reason, size_t reason_size)
{
    bool seen[KEY_COUNT] = {0};
    *wiring = (board_io_storage_wiring_t) {.pins = {-1, -1, -1, -1, -1, -1}};
    const char *why = NULL;
    if (board_io_keys_take(body, KEYS, KEY_COUNT, wiring, seen, reason, reason_size) || (why = whole_problem(wiring, seen))) {
        *wiring = (board_io_storage_wiring_t) {0};
        return why ? board_io_keys_reject(reason, reason_size, "line", why) : -1;
    }
    return 0;
}

int board_io_storage_slot(const board_io_storage_wiring_t *wiring, const int (*fixed)[BOARD_IO_STORAGE_PINS], int slot_count)
{
    int routed = -1;
    for (int slot = 0; wiring->bus == BOARD_IO_STORAGE_SDMMC && slot < slot_count; slot++) {
        bool same = true;
        for (int pin = 0; pin < 3 + (wiring->width == 4 ? 3 : 0); pin++) {
            same = same && fixed[slot][pin] == wiring->pins[pin];
        }
        if (same) {
            return slot;
        }
        routed = fixed[slot][0] < 0 ? slot : routed;
    }
    return routed;
}
