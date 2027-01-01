/* @req HW-42 @req UI-100. The board's rotary encoder on its two GPIOs: an interrupt at each change counts, the key clock asks
 * (panel_keys.c), so no click is lost while the screen draws and nothing runs while the knob rests. */
#include "board.h"

#if defined(ESP_PLATFORM) && !PANEL_SIM
#include "sdkconfig.h"

#if CONFIG_PANEL_KNOB
#include "driver/gpio.h"
#include "esp_timer.h"

#include "knob.h"

static struct {
    knob_t knob;
    gpio_num_t a, b;
    volatile int turned;   /* clicks since the start; written by the interrupt alone */
    int told;
    uint32_t changed_us;   /* when a contact last did */
} s_knob;

static unsigned levels_now(void) { return (unsigned) (gpio_get_level(s_knob.a) << 1 | gpio_get_level(s_knob.b)); }

/* In flash like the service itself: a flash write holds it back, and the next click's end counts right again. */
static void on_edge(void *unused)
{
    (void) unused;
    uint32_t now = (uint32_t) esp_timer_get_time();
    bool quiet = now - s_knob.changed_us > KNOB_QUIET_US;
    s_knob.changed_us = now;
    s_knob.turned = s_knob.turned + knob_edge(&s_knob.knob, levels_now(), quiet);
}

esp_err_t board_knob_open(int a, int b, int edges)
{
    if (!GPIO_IS_VALID_GPIO(a) || !GPIO_IS_VALID_GPIO(b) || a == b) return ESP_ERR_INVALID_ARG;
    gpio_config_t contacts = {.pin_bit_mask = 1ULL << a | 1ULL << b, .mode = GPIO_MODE_INPUT,
                              .pull_up_en = GPIO_PULLUP_ENABLE, .intr_type = GPIO_INTR_ANYEDGE};   /* some boards have no pull-ups of their own */
    esp_err_t service = gpio_install_isr_service(0);   /* another driver may have installed it already */
    if (service != ESP_OK && service != ESP_ERR_INVALID_STATE) return service;
    esp_err_t set = gpio_config(&contacts);
    if (set != ESP_OK) return set;
    s_knob.a = (gpio_num_t) a;
    s_knob.b = (gpio_num_t) b;
    knob_start(&s_knob.knob, edges, levels_now());
    set = gpio_isr_handler_add(s_knob.a, on_edge, NULL);
    return set == ESP_OK ? gpio_isr_handler_add(s_knob.b, on_edge, NULL) : set;
}

int board_knob_clicks(void)
{
    int turned = s_knob.turned, clicks = turned - s_knob.told;
    s_knob.told = turned;
    return clicks;
}
#endif
#endif
