/* @req HW-97. See epd_stub.h. */
#include <stdlib.h>
#include <string.h>

#include "epd_stub.h"
#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/task.h"

unsigned epd_stub_now_ms, epd_stub_warnings, epd_stub_unfed_peak_ms;
static unsigned s_unfed_ms;
int epd_stub_dma_capable;
void (*epd_stub_on_tx)(int command, const uint8_t *data, size_t length);
void (*epd_stub_on_gpio)(int pin, int level);
void (*epd_stub_on_color)(int command, const void *color, size_t length);

static int s_busy_pin = -1, s_busy_level;
static unsigned s_busy_until_ms;
static int s_levels[64];

struct epd_stub_timer {
    void (*callback)(void *);
    void *arg;
    unsigned period_ms, next_ms;
    int running;
};

static struct epd_stub_timer s_timer;

void epd_stub_busy(int pin, int busy_level, unsigned until_ms)
{
    s_busy_pin = pin;
    s_busy_level = busy_level;
    s_busy_until_ms = until_ms;
}

void epd_stub_advance(unsigned ms)
{
    for (; ms > 0; ms--) {
        epd_stub_now_ms++;
        if (s_timer.running && epd_stub_now_ms >= s_timer.next_ms) {
            s_timer.next_ms += s_timer.period_ms;
            s_timer.callback(s_timer.arg);
        }
    }
}

esp_err_t esp_lcd_panel_io_tx_param(esp_lcd_panel_io_handle_t io, int command, const void *parameters, size_t size)
{
    (void) io;
    if (epd_stub_on_tx) {
        epd_stub_on_tx(command, parameters, size);
    }
    return ESP_OK;
}

esp_err_t esp_lcd_panel_io_tx_color(esp_lcd_panel_io_handle_t io, int command, const void *color, size_t size)
{
    (void) io;
    if (epd_stub_on_color) {
        epd_stub_on_color(command, color, size);
    }
    return ESP_OK;
}

esp_err_t gpio_config(const gpio_config_t *config)
{
    (void) config;
    return ESP_OK;
}

esp_err_t gpio_set_level(int pin, uint32_t level)
{
    s_levels[pin & 63] = (int) level;
    if (epd_stub_on_gpio) {
        epd_stub_on_gpio(pin, (int) level);
    }
    return ESP_OK;
}

int gpio_get_level(int pin)
{
    if (pin == s_busy_pin) {
        return epd_stub_now_ms < s_busy_until_ms ? s_busy_level : !s_busy_level;
    }
    return s_levels[pin & 63];
}

void *heap_caps_malloc(size_t size, uint32_t caps)
{
    (void) caps;
    return malloc(size);
}

void heap_caps_free(void *memory)
{
    free(memory);
}

void vTaskDelay(TickType_t ticks)
{
    s_unfed_ms += ticks;
    if (s_unfed_ms > epd_stub_unfed_peak_ms) {
        epd_stub_unfed_peak_ms = s_unfed_ms;
    }
    epd_stub_advance(ticks);
}

esp_err_t esp_task_wdt_reset(void)
{
    s_unfed_ms = 0;
    return ESP_OK;
}

esp_err_t esp_timer_create(const esp_timer_create_args_t *args, esp_timer_handle_t *out)
{
    s_timer = (struct epd_stub_timer) {.callback = args->callback, .arg = args->arg};
    *out = &s_timer;
    return ESP_OK;
}

esp_err_t esp_timer_delete(esp_timer_handle_t timer)
{
    timer->running = 0;
    return ESP_OK;
}

esp_err_t esp_timer_start_periodic(esp_timer_handle_t timer, uint64_t period_us)
{
    timer->period_ms = (unsigned) (period_us / 1000);
    timer->next_ms = epd_stub_now_ms + timer->period_ms;
    timer->running = 1;
    return ESP_OK;
}

esp_err_t esp_timer_stop(esp_timer_handle_t timer)
{
    timer->running = 0;
    return ESP_OK;
}
