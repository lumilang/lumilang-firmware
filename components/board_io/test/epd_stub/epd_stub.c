/* @req HW-97. See epd_stub.h. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "epd_stub.h"
#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_rom_sys.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/task.h"

unsigned epd_stub_now_ms, epd_stub_warnings, epd_stub_unfed_peak_ms;
static unsigned s_unfed_ms;
int epd_stub_dma_capable;
void (*epd_stub_on_tx)(int command, const uint8_t *data, size_t length);
void (*epd_stub_on_gpio)(int pin, int level);
void (*epd_stub_on_color)(int command, const void *color, size_t length);
void (*epd_stub_on_read)(int command, uint8_t *data, size_t length);
int (*epd_stub_on_rx)(int command);

int epd_stub_busy_floating;
char epd_stub_info_lines[4096];
static int s_busy_pin = -1, s_busy_level, s_busy_pulled_up;
static unsigned s_busy_until_ms;
static int s_levels[64];

struct epd_stub_timer {
    void (*callback)(void *);
    void *arg;
    unsigned period_ms, next_ms;
    int running;
};

static struct epd_stub_timer s_timers[2];   /* the driver's poll and its one-shot late notice */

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
        for (size_t index = 0; index < sizeof s_timers / sizeof s_timers[0]; index++) {
            struct epd_stub_timer *timer = &s_timers[index];
            if (timer->running && epd_stub_now_ms >= timer->next_ms) {
                timer->next_ms += timer->period_ms;
                timer->running = timer->period_ms > 0;
                timer->callback(timer->arg);
            }
        }
    }
}

esp_lcd_panel_io_handle_t epd_stub_last_io;
int epd_stub_ios_deleted;

esp_err_t esp_lcd_panel_io_del(esp_lcd_panel_io_handle_t io)
{
    (void) io;
    epd_stub_ios_deleted++;
    return ESP_OK;
}

esp_err_t esp_lcd_panel_io_tx_param(esp_lcd_panel_io_handle_t io, int command, const void *parameters, size_t size)
{
    epd_stub_last_io = io;
    if (epd_stub_on_tx) {
        epd_stub_on_tx(command, parameters, size);
    }
    return ESP_OK;
}

esp_err_t esp_lcd_panel_io_rx_param(esp_lcd_panel_io_handle_t io, int command, void *parameters, size_t size)
{
    (void) io;
    memset(parameters, 0, size);
    if (epd_stub_on_read) {
        epd_stub_on_read(command, parameters, size);
        return ESP_OK;
    }
    int answer = epd_stub_on_rx ? epd_stub_on_rx(command) : 0;
    if (answer < 0) {
        return ESP_FAIL;
    }
    memset(parameters, answer, size);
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

esp_err_t gpio_reset_pin(int pin)
{
    (void) pin;
    return ESP_OK;
}

esp_err_t gpio_set_pull_mode(int pin, gpio_pull_mode_t pull)
{
    if (pin == s_busy_pin) {
        s_busy_pulled_up = pull == GPIO_PULLUP_ONLY;
    }
    return ESP_OK;
}

void esp_rom_delay_us(uint32_t us)
{
    (void) us;   /* below the clock's 1 ms step */
}

void epd_stub_info(const char *format, ...)
{
    size_t used = strlen(epd_stub_info_lines);
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(epd_stub_info_lines + used, sizeof epd_stub_info_lines - used, format, arguments);
    va_end(arguments);
    used = strlen(epd_stub_info_lines);
    if (used + 1 < sizeof epd_stub_info_lines) {
        strcpy(epd_stub_info_lines + used, "\n");
    }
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
    if (pin == s_busy_pin && epd_stub_busy_floating) {
        return s_busy_pulled_up;
    }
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

void *heap_caps_calloc(size_t count, size_t size, uint32_t caps)
{
    (void) caps;
    return calloc(count, size);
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
    for (size_t index = 0; index < sizeof s_timers / sizeof s_timers[0]; index++) {
        if (!s_timers[index].callback) {
            s_timers[index] = (struct epd_stub_timer) {.callback = args->callback, .arg = args->arg};
            *out = &s_timers[index];
            return ESP_OK;
        }
    }
    return ESP_ERR_NO_MEM;
}

esp_err_t esp_timer_delete(esp_timer_handle_t timer)
{
    *timer = (struct epd_stub_timer) {0};
    return ESP_OK;
}

esp_err_t esp_timer_start_periodic(esp_timer_handle_t timer, uint64_t period_us)
{
    timer->period_ms = (unsigned) (period_us / 1000);
    timer->next_ms = epd_stub_now_ms + timer->period_ms;
    timer->running = 1;
    return ESP_OK;
}

esp_err_t esp_timer_start_once(esp_timer_handle_t timer, uint64_t timeout_us)
{
    timer->period_ms = 0;
    timer->next_ms = epd_stub_now_ms + (unsigned) (timeout_us / 1000);
    timer->running = 1;
    return ESP_OK;
}

int64_t esp_timer_get_time(void)
{
    return (int64_t) epd_stub_now_ms * 1000;
}

esp_err_t esp_timer_stop(esp_timer_handle_t timer)
{
    timer->running = 0;
    return ESP_OK;
}
