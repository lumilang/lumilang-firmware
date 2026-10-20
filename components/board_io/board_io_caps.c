/* @req HW-157. The capability report and the check of a line against it. Portable C. */
#include "board_io_caps.h"

#include <string.h>

#include "board_io_json.h"

static const char *const BUS_WORDS[BOARD_IO_LINE_BUS_COUNT] = {"spi", "rgb", "qspi", "dsi", "i80"};

const char *board_io_line_bus_word(board_io_line_bus_t bus)
{
    return (unsigned) bus < BOARD_IO_LINE_BUS_COUNT ? BUS_WORDS[bus] : NULL;
}

static void put_buses(board_io_json_t *json, unsigned buses)
{
    const char *separator = "";
    board_io_json_put(json, "[");
    for (int bus = 0; bus < BOARD_IO_LINE_BUS_COUNT; bus++) {
        if (buses & (1u << bus)) {
            board_io_json_put(json, "%s\"%s\"", separator, BUS_WORDS[bus]);
            separator = ",";
        }
    }
    board_io_json_put(json, "]");
}

int board_io_caps_json(const board_io_caps_t *caps, char *out, size_t size)
{
    board_io_json_t json = {out, size, 0};
    board_io_json_put(&json, "{\"v\":1,\"buses\":");
    put_buses(&json, caps->buses);
    board_io_json_put(&json, ",\"display\":[");
    for (int row = 0; row < caps->driver_count; row++) {
        board_io_json_put(&json, "%s{\"family\":\"%s\",\"buses\":", row ? "," : "", board_io_panel_name(caps->drivers[row].kind));
        put_buses(&json, caps->drivers[row].buses);
        board_io_json_put(&json, "}");
    }
    board_io_json_put(&json, "],\"dsi\":[");
    const char *separator = "";
    for (int kind = 1; caps->buses & (1u << BOARD_IO_LINE_BUS_DSI) && kind < BOARD_IO_PANEL_KIND_COUNT; kind++) {
        if (board_io_dsi_controller((board_io_panel_kind_t) kind)) {
            board_io_json_put(&json, "%s\"%s\"", separator, board_io_panel_name((board_io_panel_kind_t) kind));
            separator = ",";
        }
    }
    board_io_json_put(&json, "]}");
    return board_io_json_done(&json);
}

static board_io_verdict_t verdict(board_io_reject_t code, const char *key)
{
    board_io_verdict_t found = {code, ""};
    strncpy(found.key, key, sizeof found.key - 1);
    return found;
}

/* The line's bus, or COUNT for a word the schema does not have. */
static board_io_line_bus_t bus_of(const char *word)
{
    for (int bus = 0; bus < BOARD_IO_LINE_BUS_COUNT; bus++) {
        if (!strcmp(word, BUS_WORDS[bus])) {
            return (board_io_line_bus_t) bus;
        }
    }
    return BOARD_IO_LINE_BUS_COUNT;
}

/* Whether the SPI, i80 or QSPI rows this image carries on `bus` drive `controller`, borrowing the ILI9341 init if `borrow` lets it. */
static bool panel_driven(const board_io_caps_t *caps, board_io_line_bus_t bus, const char *controller, board_io_borrow_t borrow)
{
    board_io_panel_kind_t carried[BOARD_IO_CAPS_DRIVERS_MAX], kind;
    int count = 0;
    for (int row = 0; row < caps->driver_count; row++) {
        if (caps->drivers[row].buses & (1u << bus)) {
            carried[count++] = caps->drivers[row].kind;
        }
    }
    board_io_lcd_choice_t choice = board_io_lcd_choice(controller, carried, count, &kind);
    bool kind_carried = false;
    for (int row = 0; row < count; row++) {
        kind_carried = kind_carried || carried[row] == kind;
    }
    return choice == BOARD_IO_LCD_OWN || (choice == BOARD_IO_LCD_FALLTHROUGH && borrow == BOARD_IO_BORROW_ALLOWED && kind_carried);
}

board_io_verdict_t board_io_line_check(const board_io_line_t *line, const board_io_caps_t *caps, board_io_borrow_t borrow)
{
    const char *word = board_io_line_value(line, "bus");
    const char *controller = board_io_line_value(line, "ctrl");
    if (line->problem_count) {
        return line->problem[0];
    }
    if (!word) {
        return verdict(BOARD_IO_REJECT_MISSING, "bus");
    }
    board_io_line_bus_t bus = bus_of(word);
    if (bus == BOARD_IO_LINE_BUS_COUNT || !(caps->buses & (1u << bus))) {
        return verdict(BOARD_IO_REJECT_BUS_ON_CHIP, "bus");
    }
    bool driven = bus == BOARD_IO_LINE_BUS_RGB
                  || (bus == BOARD_IO_LINE_BUS_DSI ? board_io_dsi_controller(board_io_panel_kind(controller))
                                                   : panel_driven(caps, bus, controller, borrow));
    return driven ? verdict(BOARD_IO_REJECT_NONE, "") : verdict(BOARD_IO_REJECT_NO_DRIVER, "ctrl");
}
