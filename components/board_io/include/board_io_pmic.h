/* @req HW-285. The one AXP2101 rail a named board's display depends on. IDF-free over two callbacks, so plain cc checks every write. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "board_io_part.h"

typedef struct {
    void *context;
    bool (*read)(void *context, uint8_t register_address, uint8_t *value);
    bool (*write)(void *context, uint8_t register_address, uint8_t value);
} board_io_pmic_wire_t;

/* The rail of `board` (BOARD_IO_PART_AXP2101_*): its voltage, then its enable bit. A backlight rail is left off until
 * board_io_pmic_light(). Nothing is written unless register 0x03 reads 0x4A; false on a refusal or a failed transfer. */
bool board_io_pmic_prepare(const board_io_pmic_wire_t *wire, board_io_part_chip_t board);

/* Switches the backlight rail of `board`; false when its light is not on a rail of this chip, or a transfer failed. */
bool board_io_pmic_light(const board_io_pmic_wire_t *wire, board_io_part_chip_t board, bool on);

/* The CoreS3's expander pins other chips drive, made inputs; `expander` speaks to its AW9523B. Nothing is written unless
 * register 0x10 reads 0x23. */
bool board_io_pmic_cores3_inputs(const board_io_pmic_wire_t *expander);

#ifdef ESP_PLATFORM
#include "esp_err.h"

/* board_io_pmic_cores3_inputs() where `parts` names the CoreS3; run before the expander is opened, which keeps what it reads. */
void board_io_pmic_release_lines(const char *parts, int touch_sda, int touch_scl);

/* board_io_pmic_prepare() for the `part=` item in `parts` that names one, on its bus or the touch pair; ESP_OK when none does. */
esp_err_t board_io_pmic_start(const char *parts, int touch_sda, int touch_scl);

/* The backlight on or off where it is a rail of the started chip; false otherwise, and the caller drives its own. */
bool board_io_pmic_show(bool on);
#endif
