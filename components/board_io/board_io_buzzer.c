/* @req HW-226. The buzzer's LEDC half: timer 0 and channel 0 are the backlight's, timer 3 and channels 3-5 the RGB LED's. */
#include "board_io_buzzer.h"

#include "driver/ledc.h"
#include "esp_log.h"

#define TONE_TIMER LEDC_TIMER_2
#define TONE_CHANNEL LEDC_CHANNEL_2
#define TONE_BITS LEDC_TIMER_10_BIT
#define TONE_HALF (1u << (TONE_BITS - 1))

static const char *TAG = "buzzer";
static bool s_ready;
static unsigned s_frequency = BOARD_IO_BUZZER_HZ_MIN;   /* the timer's rate, kept while silent */

static bool start(int pin, int level)
{
    ledc_timer_config_t timer = {.speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = TONE_BITS, .timer_num = TONE_TIMER,
                                 .freq_hz = s_frequency, .clk_cfg = LEDC_AUTO_CLK};
    ledc_channel_config_t channel = {.gpio_num = pin, .speed_mode = LEDC_LOW_SPEED_MODE, .channel = TONE_CHANNEL,
                                     .timer_sel = TONE_TIMER, .intr_type = LEDC_INTR_DISABLE, .duty = 0, .hpoint = 0,
                                     .flags.output_invert = level == 0};   /* duty 0 is then a high pin: silent either way */
    return ledc_timer_config(&timer) == ESP_OK && ledc_channel_config(&channel) == ESP_OK;
}

bool board_io_buzzer_sound(int pin, int level, unsigned frequency)
{
    if (!s_ready && !(s_ready = start(pin, level))) {
        ESP_LOGE(TAG, "LEDC refused the buzzer on GPIO %d", pin);
        return false;
    }
    if (frequency && frequency != s_frequency) {
        if (frequency < BOARD_IO_BUZZER_HZ_MIN || frequency > BOARD_IO_BUZZER_HZ_MAX || ledc_set_freq(LEDC_LOW_SPEED_MODE, TONE_TIMER, frequency) != ESP_OK) {
            return false;
        }
        s_frequency = frequency;
    }
    return ledc_set_duty(LEDC_LOW_SPEED_MODE, TONE_CHANNEL, frequency ? TONE_HALF : 0) == ESP_OK
           && ledc_update_duty(LEDC_LOW_SPEED_MODE, TONE_CHANNEL) == ESP_OK;
}
