/* @req HW-231. gpio_set_level spaces the edges by its own call time, never less than the direct register writes of the vendor code
 * this is checked against; the 74HCT4094's 20 ns clock and strobe widths (TI SCHS211F 5.5) are not measured here. */
#include "board_io_shift_register_gpio.h"

#include "driver/gpio.h"
#include "esp_check.h"

static const char *TAG = "shift";

static void drive(void *context, board_io_shift_line_t line, bool high)
{
    const board_io_shift_gpio_t *latch = context;
    gpio_set_level(latch->pins[line], high);
}

esp_err_t board_io_shift_gpio_open(board_io_shift_gpio_t *latch, const int pins[BOARD_IO_SHIFT_LINE_COUNT],
                                   const int8_t output_of[BOARD_IO_SHIFT_ROLE_COUNT], uint32_t high_roles)
{
    uint64_t mask = 0;
    for (int line = 0; line < BOARD_IO_SHIFT_LINE_COUNT; line++) {
        ESP_RETURN_ON_FALSE(GPIO_IS_VALID_OUTPUT_GPIO(pins[line]) && !(mask >> pins[line] & 1), ESP_ERR_INVALID_ARG, TAG,
                            "GPIO %d", pins[line]);
        latch->pins[line] = pins[line];
        mask |= 1ULL << pins[line];
    }
    /* The output register is low before the pins become outputs, so the strobe holds whatever a power-up left until the first latch. */
    for (int line = 0; line < BOARD_IO_SHIFT_LINE_COUNT; line++) {
        gpio_set_level(pins[line], 0);
    }
    gpio_config_t config = {.pin_bit_mask = mask, .mode = GPIO_MODE_OUTPUT};
    ESP_RETURN_ON_ERROR(gpio_config(&config), TAG, "outputs");
    board_io_shift_start(&latch->chip, (board_io_shift_wire_t) {.context = latch, .drive = drive}, output_of);
    for (int role = 0; role < BOARD_IO_SHIFT_ROLE_COUNT; role++) {
        board_io_shift_set(&latch->chip, (board_io_shift_role_t) role, high_roles >> role & 1);
    }
    board_io_shift_latch(&latch->chip);
    return ESP_OK;
}

esp_err_t board_io_shift_gpio_write(board_io_shift_gpio_t *latch, board_io_shift_role_t role, bool high)
{
    ESP_RETURN_ON_FALSE(board_io_shift_set(&latch->chip, role, high), ESP_ERR_NOT_FOUND, TAG, "%s is on no output",
                        board_io_shift_role_name(role));
    board_io_shift_latch(&latch->chip);
    return ESP_OK;
}
