/* @req HW-237. An e-paper panel's supplies from a TPS65185 or TPS65186 PMIC: its WAKEUP, PWRUP and VCOM_CTRL pins on an IO
 * expander, its registers on I2C. IDF-free over callbacks, so plain cc checks the order. Register facts: TI's TPS65185 data sheet
 * (SLVSAQ8G, section 8.6); the order: FastEPD's EPDiyV7EinkPower (Apache-2.0), which LILYGO bundles for the T5 S3 Pro. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define BOARD_IO_EPD_POWER_VCOM_MAX 5110             /* millivolts below ground: VCOM[8:0] x -10 mV */
#define BOARD_IO_EPD_POWER_VCOM_STORED (-1)          /* keep the VCOM the board's maker programmed into the chip */
#define BOARD_IO_EPD_POWER_GOOD_MILLISECONDS 500     /* every rail in regulation by then, or the panel is powered down again */

typedef enum { BOARD_IO_EPD_POWER_WAKEUP, BOARD_IO_EPD_POWER_PWRUP, BOARD_IO_EPD_POWER_VCOM_CTRL } board_io_epd_power_line_t;

typedef enum {
    BOARD_IO_EPD_POWER_ON,
    BOARD_IO_EPD_POWER_REFUSED,    /* a VCOM out of range, or a line or register write that failed: nothing left on */
    BOARD_IO_EPD_POWER_NOT_GOOD,   /* the rails did not all report good in time: powered down */
} board_io_epd_power_result_t;

typedef struct {
    void *context;
    bool (*line)(void *context, board_io_epd_power_line_t line, bool high);
    bool (*write)(void *context, uint8_t register_address, const uint8_t *data, int length);
    bool (*read)(void *context, uint8_t register_address, uint8_t *value);
    void (*wait)(void *context, int milliseconds);
} board_io_epd_power_io_t;

/* WAKEUP, PWRUP, VCOM_CTRL high; every rail good; ENABLE 0x3F; VCOM at -`vcom_millivolts` (0 to BOARD_IO_EPD_POWER_VCOM_MAX, a
 * multiple of 10), or no VCOM write for BOARD_IO_EPD_POWER_VCOM_STORED; every rail good again. Another VCOM moves nothing; any later
 * failure powers down before it returns. VCOM2's ACQ, PROG and HiZ bits stay clear, so the stored VCOM is never rewritten. */
board_io_epd_power_result_t board_io_epd_power_up(const board_io_epd_power_io_t *io, int vcom_millivolts);

/* PWRUP and VCOM_CTRL low, then WAKEUP low: the chip runs its power-down order, then sleeps. */
void board_io_epd_power_down(const board_io_epd_power_io_t *io);

#ifdef ESP_PLATFORM
#include "board_io_part.h"
#include "board_io_expander.h"
#include "driver/i2c_master.h"

/* board_io_epd_power_up() or _down() for the `part` entry of a tps65185 or tps65186, its lines on `expander`, its registers on `bus`. */
board_io_epd_power_result_t board_io_epd_power_set(const board_io_part_t *part, i2c_master_bus_handle_t bus,
                                                   board_io_expander_handle_t expander, bool on);

/* What epd_parallel_config_t's `power` hook needs as its context (HW-248). */
typedef struct {
    board_io_part_t            part;
    i2c_master_bus_handle_t    bus;
    board_io_expander_handle_t expander;
} board_io_epd_power_hook_t;

/* epd_parallel_power_t over a board_io_epd_power_hook_t: ESP_OK once the rails are up, or down; ESP_FAIL with them down. */
esp_err_t board_io_epd_power_hook(void *context, bool on);
#endif
