/* @req AUD-1 @req AUD-9. board_audio on ESP-IDF: I2C through board_io's bus lease, I2S channels from the wiring's pins or the chip's DAC, the amplifier on an expander pin or a GPIO. */
#pragma once

#include "board_audio.h"
#include "board_io_expander.h"

/* `amplifier_expander` is the panel's open chip (board_io_expander_lines_chip()): a second handle on one chip resets its lines (TCA9554) or races the panel's; NULL opens one. */
esp_err_t board_audio_open(const board_audio_config_t *config, board_io_expander_handle_t amplifier_expander, board_audio_t **out);
/* board_audio_open on the row of `board_id` (config->wiring is set here); ESP_ERR_NOT_FOUND when the board has none. */
esp_err_t board_audio_open_for_board(const char *board_id, board_audio_config_t *config, board_io_expander_handle_t amplifier_expander, board_audio_t **out);
