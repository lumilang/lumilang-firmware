/* @req HW-31 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* One step of the ST7701 init: a command, its parameters, then a pause. */
typedef struct {
    uint8_t  cmd, n;
    uint8_t  d[16];
    uint16_t ms;
} st7701_op_t;

extern const st7701_op_t BOARD_IO_ST7701_INIT[];
extern const int BOARD_IO_ST7701_INIT_COUNT;

/* The three lines of the 3-wire bus and a millisecond wait; the host test
 * supplies its own. which: 0 cs, 1 sck, 2 sda. */
typedef struct {
    void (*pin)(void *ctx, int which, int level);
    void (*wait_ms)(void *ctx, int ms);
    void *ctx;
} st7701_port_t;

/* True for a controller this file can initialise. */
bool board_io_st7701_wants(const char *controller);

/* Every op, as 9-bit words (D/C first, MSB first, sampled on SCK rising),
 * CS low around each command and its parameters. */
void board_io_st7701_send(const st7701_port_t *port);

#ifdef ESP_PLATFORM
#include "esp_err.h"
/* pins: cs, sck, sda. */
esp_err_t board_io_st7701_init(const int pins[3]);
#endif
