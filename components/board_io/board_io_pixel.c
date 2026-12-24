/* @req HW-172. WS2812 timing, GRB order and the RMT encoder are led_strip's; this file only holds the one strip. */
#include "board_io_pixel.h"

#include "esp_log.h"
#include "led_strip.h"

#define SIGNAL_RESOLUTION_HZ (10 * 1000 * 1000)   /* 100 ns ticks, which the WS2812's 0.4/0.8 us halves need */

static const char *TAG = "pixel";
static led_strip_handle_t s_strip;   /* a line names one LED, so its pin never changes */

bool board_io_pixel_show(int pin, uint8_t red, uint8_t green, uint8_t blue)
{
    if (!s_strip) {
        led_strip_config_t strip = {.strip_gpio_num = pin, .max_leds = 1, .led_model = LED_MODEL_WS2812,
                                    .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB};
        led_strip_rmt_config_t signal_channel = {.clk_src = RMT_CLK_SRC_DEFAULT, .resolution_hz = SIGNAL_RESOLUTION_HZ};
        esp_err_t result = led_strip_new_rmt_device(&strip, &signal_channel, &s_strip);
        if (result != ESP_OK) {
            ESP_LOGE(TAG, "no RMT channel for the WS2812 on GPIO %d: %s", pin, esp_err_to_name(result));
            s_strip = NULL;
            return false;
        }
    }
    return led_strip_set_pixel(s_strip, 0, red, green, blue) == ESP_OK && led_strip_refresh(s_strip) == ESP_OK;
}
