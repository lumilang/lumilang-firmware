/* @req HW-157. What an image can drive, and whether a setup line can be driven by it: one answer for the panel and
 * the probe. Portable C; board_io_caps_here (board_io_panel.c) fills it from the chip and the Kconfig switches. */
#pragma once

#include <stddef.h>

#include "board_io.h"
#include "board_io_line.h"

/* The display buses a setup line's `bus` names, in the schema's order. */
typedef enum {
    BOARD_IO_LINE_BUS_SPI,
    BOARD_IO_LINE_BUS_RGB,
    BOARD_IO_LINE_BUS_QSPI,
    BOARD_IO_LINE_BUS_DSI,
    BOARD_IO_LINE_BUS_I80,
    BOARD_IO_LINE_BUS_COUNT
} board_io_line_bus_t;

/* The bus's word ("spi"), NULL for COUNT or beyond. */
const char *board_io_line_bus_word(board_io_line_bus_t bus);

#define BOARD_IO_CAPS_DRIVERS_MAX (16 + BOARD_IO_WITH_JD79676 + BOARD_IO_WITH_IT8951 + BOARD_IO_WITH_EPD_COLOUR)   /* an image without those rows keeps its size */

typedef struct {
    board_io_panel_kind_t kind;
    unsigned              buses;   /* a bit per board_io_line_bus_t it is driven on; an e-paper counts as SPI */
} board_io_caps_driver_t;

typedef struct {
    unsigned               buses;   /* a bit per board_io_line_bus_t this image on this chip opens */
    board_io_caps_driver_t drivers[BOARD_IO_CAPS_DRIVERS_MAX];   /* the SPI, i80 and QSPI families this image carries */
    int                    driver_count;
} board_io_caps_t;

/* Fills `caps` from this chip and these Kconfig switches (board_io_panel.c). */
void board_io_caps_here(board_io_caps_t *caps);

/* {"v":1,"buses":["spi",...],"display":[{"family":"st7789","buses":["spi","i80"]},...],"dsi":["ek79007",...]} ; the
 * length written, or -1 when `size` is too small. */
int board_io_caps_json(const board_io_caps_t *caps, char *out, size_t size);

/* The name tables the classifier matches on, as a manifest reads them: panel name tokens, the controller names that
 * borrow the ILI9341 init, RGB controllers and their init, touch families and expander chips. */
int board_io_tables_json(char *out, size_t size);

/* Whether a named controller without a driver of its own may borrow the ILI9341 init (the panel does today) or is refused. */
typedef enum { BOARD_IO_BORROW_ALLOWED, BOARD_IO_BORROW_REFUSED } board_io_borrow_t;

/* Could `caps` drive `line`: BUS_ON_CHIP for a bus it does not open, NO_DRIVER for a controller it cannot run on that
 * bus (never another controller's init when `borrow` refuses). Touches no hardware. */
board_io_verdict_t board_io_line_check(const board_io_line_t *line, const board_io_caps_t *caps, board_io_borrow_t borrow);
