/* @req HW-260. An IQS323 capacitive touch bar whose three zones are keys: started once with the TRMNL X's own settings or, for any other bar, touch events alone, then read only when
 * its RDY line falls (event mode, a touch starting or ending). The logic is IDF-free over register callbacks, so plain cc tests it
 * with a fake chip. Register facts: Azoteq's IQS323 datasheet v1.14 (sections 6.6, 8 and 9, appendix A). */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "board_io_registers.h"

#define BOARD_IO_TOUCH_BAR_ZONES 3
#define BOARD_IO_TOUCH_BAR_RESET_MILLISECONDS 100   /* a soft reset's wait before the chip answers again */
#define BOARD_IO_TOUCH_BAR_CALIBRATION_MILLISECONDS 1000   /* waits between polls of the chip's own calibration (ATI), at most */

typedef struct {
    board_io_registers_t io;   /* each call one transfer in a communication window of its own */
    uint8_t channel[BOARD_IO_TOUCH_BAR_ZONES];   /* the chip's channel of key 0, 1 and 2 */
    uint8_t held;                                /* bit k: key k is touched */
} board_io_touch_bar_t;

/* Identity, a reset when the chip shows none, the settings (`maker_settings`: the TRMNL X's, else the touch event alone), the reset acknowledged, calibration, then event mode; `channels`
 * is the chip's channel for each key in role order, each of 0-2 once. False when the chip does not answer as an IQS323 or its
 * calibration fails or does not end. */
bool board_io_touch_bar_start(board_io_touch_bar_t *bar, const board_io_registers_t *io, const uint8_t channels[BOARD_IO_TOUCH_BAR_ZONES],
                              bool maker_settings);

/* After RDY fell: the status read into `held`. False when the read fails or the chip reset, which loses its settings: start again. */
bool board_io_touch_bar_update(board_io_touch_bar_t *bar);

#ifdef ESP_PLATFORM
#include "driver/i2c_master.h"

/* The ESP side: `device` on the bus and the RDY GPIO, which the chip pulls low while a communication window is open. */
typedef struct {
    i2c_master_dev_handle_t device;
    int ready_pin;
} board_io_touch_bar_bus_t;

/* board_io_touch_bar_start() over `bus` (kept by the caller for the bar's life), RDY made an input with its pull-up. */
bool board_io_touch_bar_open(board_io_touch_bar_t *bar, board_io_touch_bar_bus_t *bus, const uint8_t channels[BOARD_IO_TOUCH_BAR_ZONES],
                             bool maker_settings);
/* Whether RDY is low: a window is open and board_io_touch_bar_update() has news. */
bool board_io_touch_bar_ready(const board_io_touch_bar_bus_t *bus);
#endif
