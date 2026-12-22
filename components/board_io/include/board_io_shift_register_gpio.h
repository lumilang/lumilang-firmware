/* @req HW-231. board_io_shift_register.h's latch on three GPIOs; built only with CONFIG_BOARD_IO_SHIFT_REGISTER. */
#pragma once

#include "board_io_shift_register.h"
#include "esp_err.h"

typedef struct {
    board_io_shift_register_t chip;
    int                       pins[BOARD_IO_SHIFT_LINE_COUNT];   /* data, clock, strobe */
} board_io_shift_gpio_t;

/* The three pins made outputs and the outputs latched at once, each role in `high_roles` (a bit per role) high and the rest low,
 * so the levels a power-up left are replaced before anything else runs. ESP_ERR_INVALID_ARG for a pin that is no output GPIO or is named twice. */
esp_err_t board_io_shift_gpio_open(board_io_shift_gpio_t *latch, const int pins[BOARD_IO_SHIFT_LINE_COUNT],
                                   const int8_t output_of[BOARD_IO_SHIFT_ROLE_COUNT], uint32_t high_roles);
/* One role's level, latched now; ESP_ERR_NOT_FOUND for a role no output carries, which drives nothing. */
esp_err_t board_io_shift_gpio_write(board_io_shift_gpio_t *latch, board_io_shift_role_t role, bool high);
