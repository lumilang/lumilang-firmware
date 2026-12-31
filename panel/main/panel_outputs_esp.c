/* @req DEV-42 @req HW-172. The hardware half of panel_outputs.c: GPIO and LEDC for the pins, board_io's LEDC tone for a buzzer and RMT for a WS2812,
 * NVS for the restore image, one timer for due work. Compiled to stubs where there is no chip (the bench, the host harness). */
#include "panel_outputs_esp.h"

#include <stdlib.h>

#include "esp_private/system_internal.h"
#include "esp_system.h"

#include "panel_backlight.h"

#if defined(ESP_PLATFORM) && !PANEL_SIM
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_rom_gpio.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "power_battery.h"
#if BOARD_IO_OUT_BUZZER_LINKED
#include "board_io_buzzer.h"
#endif
#if BOARD_IO_OUT_WS2812_LINKED
#include "board_io_pixel.h"
#endif

#define PWM_TIMER LEDC_TIMER_3          /* the backlight, when it dims, takes timer 0 and channel 0 */
#define PWM_FIRST_CHANNEL LEDC_CHANNEL_3
#define PWM_BITS LEDC_TIMER_8_BIT
#define PLANNED_MARKER 0x504c4e44u      /* "PLND" */
#define NVS_SPACE "outputs"
#define NVS_KEY "state"

static const char *TAG = "outputs";
static panel_outputs_t *s_outputs;   /* on the heap, so a board with no output pays nothing static */
static SemaphoreHandle_t s_lock;        /* recursive: the watcher asks for the report from inside the change */
static esp_timer_handle_t s_timer;
static void (*s_watcher)(void);
static power_battery_pins_t s_battery;
static bool s_pwm_ready;
static RTC_NOINIT_ATTR uint32_t s_planned;   /* kept across a software restart, random after power-on */

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static void pin_level(void *context, int pin, int level)
{
    (void) context;
    gpio_set_level((gpio_num_t) pin, (uint32_t) level);
}

static void pin_output(void *context, int pin)
{
    (void) context;
    esp_rom_gpio_pad_select_gpio((uint32_t) pin);
    gpio_set_direction((gpio_num_t) pin, GPIO_MODE_OUTPUT);
}

static bool pwm_attach(void *context, int channel, int pin, uint32_t duty)
{
    (void) context;
    if (!s_pwm_ready) {
        ledc_timer_config_t timer = {.speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = PWM_BITS, .timer_num = PWM_TIMER,
                                     .freq_hz = PANEL_OUTPUTS_PWM_HZ, .clk_cfg = LEDC_AUTO_CLK};
        s_pwm_ready = ledc_timer_config(&timer) == ESP_OK;
    }
    ledc_channel_config_t config = {.gpio_num = pin, .speed_mode = LEDC_LOW_SPEED_MODE, .channel = (ledc_channel_t) channel,
                                    .timer_sel = PWM_TIMER, .intr_type = LEDC_INTR_DISABLE, .duty = duty, .hpoint = 0};
    return s_pwm_ready && ledc_channel_config(&config) == ESP_OK;
}

static void pwm_duty(void *context, int channel, uint32_t duty)
{
    (void) context;
    ledc_set_duty(LEDC_LOW_SPEED_MODE, (ledc_channel_t) channel, duty);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, (ledc_channel_t) channel);
}

static bool store_read(void *context, void *bytes, size_t size)
{
    (void) context;
    nvs_handle_t handle;
    size_t kept = size;
    bool ok = nvs_open(NVS_SPACE, NVS_READONLY, &handle) == ESP_OK;
    if (ok) {
        ok = nvs_get_blob(handle, NVS_KEY, bytes, &kept) == ESP_OK && kept == size;
        nvs_close(handle);
    }
    return ok;
}

static bool store_write(void *context, const void *bytes, size_t size)
{
    (void) context;
    nvs_handle_t handle;
    bool ok = nvs_open(NVS_SPACE, NVS_READWRITE, &handle) == ESP_OK;
    if (ok) {
        ok = nvs_set_blob(handle, NVS_KEY, bytes, size) == ESP_OK && nvs_commit(handle) == ESP_OK;
        nvs_close(handle);
    }
    return ok;
}

static bool battery_low(void *context)
{
    (void) context;
    uint16_t millivolts;
    return power_battery_declared(&s_battery) && power_battery_read(&s_battery, &millivolts) && power_battery_below_floor(millivolts);
}

static void changed(void *context)
{
    (void) context;
    if (s_watcher) {
        s_watcher();
    }
}

#if BOARD_IO_OUT_BUZZER_LINKED
static bool sound(void *context, int pin, int level, unsigned frequency)
{
    (void) context;
    return board_io_buzzer_sound(pin, level, frequency);
}
#endif

#if BOARD_IO_OUT_WS2812_LINKED
static bool pixel_show(void *context, int pin, const uint8_t colour[3])
{
    (void) context;
    return board_io_pixel_show(pin, colour[0], colour[1], colour[2]);
}
#endif

static const panel_outputs_io_t IO = {NULL, pin_level, pin_output, pwm_attach, pwm_duty, store_read, store_write, battery_low, changed,
#if BOARD_IO_OUT_BUZZER_LINKED
                                      sound,
#endif
#if BOARD_IO_OUT_WS2812_LINKED
                                      pixel_show,
#endif
};

/* Under the lock: do what is due and arm the timer for what is next. */
static void schedule(void)
{
    int64_t wait = panel_outputs_poll(s_outputs, now_ms());
    esp_timer_stop(s_timer);
    if (wait >= 0) {
        esp_timer_start_once(s_timer, (uint64_t) (wait + 1) * 1000);
    }
}

static void timer_fired(void *argument)
{
    (void) argument;
    xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    schedule();
    xSemaphoreGiveRecursive(s_lock);
}

static const char *START[] = {"off", "on", "restored"};
static const char *WHY[] = {"", "crash", "battery", "bad_policy"};

void panel_outputs_boot(const panel_config_t *config)
{
    bool planned = s_planned == PLANNED_MARKER;
    s_planned = 0;   /* spent whether or not this line declares an output */
    if (!config->outputs[0]) {
        return;
    }
    s_battery = (power_battery_pins_t) {config->battery[0], config->battery[1], config->battery[2], config->battery[3]};
    s_outputs = calloc(1, sizeof *s_outputs);
    s_lock = xSemaphoreCreateRecursiveMutex();
    const esp_timer_create_args_t timer = {.callback = timer_fired, .name = "outputs"};
    if (!s_outputs || !s_lock || esp_timer_create(&timer, &s_timer) != ESP_OK) {
        ESP_LOGE(TAG, "no memory, lock or timer: no output is driven");
        free(s_outputs);
        s_outputs = NULL;
        return;
    }
    panel_outputs_cause_t cause = panel_outputs_cause((int) esp_reset_reason(), planned);
    int count = panel_outputs_start(s_outputs, &IO, config->outputs, cause, PWM_FIRST_CHANNEL, now_ms());
    for (int index = 0; index < count; index++) {
        const panel_outputs_output_t *output = &s_outputs->output[index];
        ESP_LOGI(TAG, "%s boot %s: started %s%s%s", output->name, board_io_out_boot_word(output->entry.boot), START[output->start],
                 output->why ? ", why " : "", WHY[output->why]);
    }
    if (s_outputs->counters.bad_policy) {
        ESP_LOGW(TAG, "%u boot word(s) were not off, on or restore: read as off", (unsigned) s_outputs->counters.bad_policy);
    }
    xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    schedule();
    xSemaphoreGiveRecursive(s_lock);
}

bool panel_outputs_json(char *out, size_t size)
{
    if (!s_outputs || !s_outputs->count) {
        return false;
    }
    xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    bool ok = panel_outputs_report(s_outputs, out, size) > 0;
    xSemaphoreGiveRecursive(s_lock);
    return ok;
}

bool panel_outputs_apply(const char *name, const char *json, bool retained)
{
    static bool retained_said;
    if (!s_outputs || !s_outputs->count) {
        return false;
    }
    xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    panel_outputs_result_t result = panel_outputs_command(s_outputs, name, json, retained, now_ms());
    schedule();
    xSemaphoreGiveRecursive(s_lock);
    if (result == PANEL_OUTPUTS_RETAINED && !retained_said) {
        retained_said = true;
        ESP_LOGW(TAG, "a retained command for an output was ignored; commands are never retained");
    }
    return result == PANEL_OUTPUTS_APPLIED || result == PANEL_OUTPUTS_DEFERRED;
}

void panel_outputs_watch(void (*watcher)(void))
{
    s_watcher = watcher;
}

void panel_restart_planned(void)
{
    panel_backlight_flush();   /* @req UI-120 */
    if (s_outputs && s_outputs->count) {
        xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
        panel_outputs_flush(s_outputs, now_ms());
        xSemaphoreGiveRecursive(s_lock);
    }
    s_planned = PLANNED_MARKER;
    esp_restart();
}

void panel_restart_now(void)
{
    s_planned = PLANNED_MARKER;
    esp_restart_noos();
}

#else

void panel_outputs_boot(const panel_config_t *config) { (void) config; }
bool panel_outputs_json(char *out, size_t size) { (void) out; (void) size; return false; }
bool panel_outputs_apply(const char *name, const char *json, bool retained) { (void) name; (void) json; (void) retained; return false; }
void panel_outputs_watch(void (*watcher)(void)) { (void) watcher; }
void panel_restart_planned(void) { panel_backlight_flush(); esp_restart(); }
void panel_restart_now(void) { esp_restart_noos(); }

#endif
