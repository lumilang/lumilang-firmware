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
    if (b < 0) return ESP_ERR_INVALID_ARG;
    gpio_install_isr_service(0);   /* another driver may have it already; where there is none the handler below is refused */
    const int pins[] = {a, b};
    s_knob.a = (gpio_num_t) a;
    s_knob.b = (gpio_num_t) b;
    esp_err_t set = ESP_OK;
    for (int contact = 0; contact < 2 && set == ESP_OK; contact++) {
        gpio_num_t pin = (gpio_num_t) pins[contact];
        set = board_key_init(pin);   /* an input with the chip's pull-up: some boards have none of their own */
        knob_start(&s_knob.knob, edges, levels_now());
        gpio_set_intr_type(pin, GPIO_INTR_ANYEDGE);
        if (set == ESP_OK) set = gpio_isr_handler_add(pin, on_edge, NULL);
    }
    return set;
}

int board_knob_clicks(void)
{
    int turned = s_knob.turned, clicks = turned - s_knob.told;
    s_knob.told = turned;
    return clicks;
}
#endif
#endif
