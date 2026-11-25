/* @req HW-180. The LEDC half of board_io_backlight.h; timer 0 and channel 0 are the backlight's, the outputs use timer 3. */
#include "board_io_backlight.h"

#include "driver/ledc.h"
#include "esp_lcd_panel_io.h"

#define BACKLIGHT_TIMER LEDC_TIMER_0
#define BACKLIGHT_CHANNEL LEDC_CHANNEL_0

static bool s_active_low;

bool board_io_backlight_start(int pin, int rate, bool active_low)
{
    if (pin < 0 || !board_io_backlight_rate_ok(rate)) {
        return false;
    }
    s_active_low = active_low;
    ledc_timer_config_t timer = {.speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = BOARD_IO_BACKLIGHT_BITS, .timer_num = BACKLIGHT_TIMER,
                                 .freq_hz = (uint32_t) rate, .clk_cfg = LEDC_AUTO_CLK};
    ledc_channel_config_t channel = {.gpio_num = pin, .speed_mode = LEDC_LOW_SPEED_MODE, .channel = BACKLIGHT_CHANNEL,
                                     .timer_sel = BACKLIGHT_TIMER, .intr_type = LEDC_INTR_DISABLE,
                                     .duty = board_io_backlight_duty(0, active_low), .hpoint = 0};
    return ledc_timer_config(&timer) == ESP_OK && ledc_channel_config(&channel) == ESP_OK;
}

void board_io_backlight_show(int level)
{
    ledc_set_duty(LEDC_LOW_SPEED_MODE, BACKLIGHT_CHANNEL, board_io_backlight_duty(level, s_active_low));
    ledc_update_duty(LEDC_LOW_SPEED_MODE, BACKLIGHT_CHANNEL);
}

#define QSPI_WRITE_COMMAND 0x02u         /* the opcode both drivers put above the command on a QSPI IO */
#define DCS_WRITE_DISPLAY_BRIGHTNESS 0x51u

bool board_io_backlight_command_send(void *panel_io, int level)
{
    uint8_t value = board_io_backlight_command_value(level);
    return esp_lcd_panel_io_tx_param((esp_lcd_panel_io_handle_t) panel_io,
                                     (int) ((QSPI_WRITE_COMMAND << 24) | (DCS_WRITE_DISPLAY_BRIGHTNESS << 8)), &value, 1) == ESP_OK;
}
