/* @req HW-288. The record on a board (board_io_init_table.h): the one held in RAM drives the controller it names through
 * dcs_panel.c, and the panel keeps one in flash (NVS "lcdinit"). Without CONFIG_BOARD_IO_INIT_TABLE the calls a bring-up makes are empty. */
#pragma once

#include "sdkconfig.h"

#include "board_io_display.h"

#if CONFIG_BOARD_IO_INIT_TABLE
/* The `lcdinit` console verb, one line: what to say back in `answer` (one JSON object). `keep` (the panel) writes a whole record to
 * flash for the next start and erases it on clear; without it (the probe) the record is only held in RAM, from now on. */
void board_io_init_line(const char *args, bool keep, char *answer, size_t size);
/* The record kept in flash into RAM; nothing kept or a record this image refuses leaves none, and so does a start that follows a
 * crash within a minute of taking it up. */
void board_io_init_load(void);
/* The row that drives `controller` by the held record, or NULL: no record, or one naming another controller. */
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
