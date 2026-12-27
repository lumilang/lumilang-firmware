/* @req HW-34. The pin primitives of the fingerprint's HAL, apart from bfp_esp.c's chip reads so
 * the probe's host backtest links them over its gpio stubs. */
#include "bfp_esp.h"

#include "driver/gpio.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* Watched for 24 ms against one pull, so a PWM, a clock or a bus between transactions is
 * caught moving rather than read once and called free. */
int bfp_esp_read_level(int gpio, bool up, bool down, bool *moved)
{
    gpio_config_t cfg = {
        .pin_bit_mask = 1ULL << gpio,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = up ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE,
        .pull_down_en = down ? GPIO_PULLDOWN_ENABLE : GPIO_PULLDOWN_DISABLE,
    };
    if (gpio_config(&cfg) != ESP_OK) {
        return -1;
    }
    vTaskDelay(pdMS_TO_TICKS(3));
    int first = gpio_get_level(gpio);
    for (int i = 0; i < 24; i++) {
        if (gpio_get_level(gpio) != first && moved) {
            *moved = true;
        }
        esp_rom_delay_us(1000);
    }
    return first;
}

int bfp_esp_read_pull(int gpio, bool up, bool *moved)
{
    return bfp_esp_read_level(gpio, up, !up, moved);
}

/* gpio_reset_pin() revokes the reservation an output config took (HW-8) and leaves a pull-up
 * on, so the plain floating input goes back on after it. */
void bfp_esp_release(int gpio)
{
    gpio_reset_pin(gpio);
    gpio_config_t in = {.pin_bit_mask = 1ULL << gpio, .mode = GPIO_MODE_INPUT};
    gpio_config(&in);
}
