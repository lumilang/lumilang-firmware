/* @req HW-288. A panel's start-up table that comes with the board's setup, for a controller this image has no init for. It is kept in
 * flash (NVS) in pieces of whole steps (board_io_steps.h) and goes to the panel through dcs_panel.c a piece at a time; none of it stays in
 * RAM. Without CONFIG_BOARD_IO_INIT_TABLE the calls a bring-up makes are empty. */
#pragma once

#include "sdkconfig.h"

#include "board_io_display.h"

#if CONFIG_BOARD_IO_INIT_TABLE
enum { BOARD_IO_INIT_EVEN_WINDOWS = 0x01,   /* the record's flags: a window goes from an even pixel to an odd one only */
       BOARD_IO_INIT_RESET_HIGH = 0x02 };   /* the board holds the panel in reset while the pin is high */

/* The words after `lcdinit`, written over: "<index> <hex>" puts a piece beside the record in use, piece 0 starting over;
 * "end <pieces> <crc32>" reads them all back and, only when they are whole, uses them instead of the old record; "clear" drops both. */
esp_err_t board_io_init_line(char *args);
esp_err_t board_io_init_forget(void);
/* Once a start, before the panel is opened: a start that follows a crash within a minute of using the stored table goes without it. */
void board_io_init_load(void);
/* The row that drives `controller` by the stored record, or NULL: no record, or one naming another controller. */
const board_io_panel_driver_t *board_io_init_driver(const char *controller);
/* Where `controller`'s record has a table per id: resets the panel and reads the id over a slow io of `config`'s pins, which it
 * closes again. */
void board_io_init_identify(const char *controller, const board_io_qspi_io_t *config, int reset_gpio);
/* The bus clock for `controller`: `hz`, or the record's where that is slower. */
int board_io_init_clock_hz(const char *controller, int hz);
/* Whether the panel built from a record takes windows from an even pixel to an odd one only. */
bool board_io_init_even_windows(void);
#else
static inline void board_io_init_load(void)
{
}

static inline const board_io_panel_driver_t *board_io_init_driver(const char *controller)
{
    (void) controller;
    return NULL;
}

static inline void board_io_init_identify(const char *controller, const board_io_qspi_io_t *config, int reset_gpio)
{
    (void) controller, (void) config, (void) reset_gpio;
}

static inline int board_io_init_clock_hz(const char *controller, int hz)
{
    (void) controller;
    return hz;
}

static inline bool board_io_init_even_windows(void)
{
    return false;
}
#endif

/* The record's row where it names `controller`, else `driver`. */
static inline const board_io_panel_driver_t *board_io_init_or(const char *controller, const board_io_panel_driver_t *driver)
{
    const board_io_panel_driver_t *sent = board_io_init_driver(controller);
    return sent ? sent : driver;
}

/* board_io_even_windows() for the panel that is up, a record's included. */
static inline bool board_io_windows_even(board_io_panel_kind_t kind)
{
    return board_io_even_windows(kind) || board_io_init_even_windows();
}
