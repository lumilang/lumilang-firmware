/* @req DEV-51 @req HW-172. The VEML7700 a `part=` entry names, on the touch pair leased from board_io (HW-159), read by one
 * esp_timer every two seconds; ctrl_env() on another task reads its one-word reading. Its state is allocated when the line
 * attaches it and freed when a setup line detaches it (DEV-29): a board without one holds two pointers. */
#include "light_sensor.h"

#if defined(ESP_PLATFORM) && !PANEL_SIM
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "i2c_part.h"

#define SAMPLE_MICROSECONDS 2000000   /* past the 100 ms integration, quick enough for a room whose light is switched */

typedef struct {
    i2c_part_t part;   /* first, as i2c_part_open() wants */
    light_sensor_io_t io;
    light_sensor_t sensor;
    esp_timer_handle_t timer;
} state_t;

static state_t *s_state;
static SemaphoreHandle_t s_lock;   /* made at the first attach, never freed: guards s_state */

/* s_state, not the argument: a detached sensor's timer may already be dispatched, waiting on the lock. */
static void on_timer(void *argument)
{
    (void) argument;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_state) {
        light_sensor_sample(&s_state->sensor, &s_state->io);
    }
    xSemaphoreGive(s_lock);
}

void light_sensor_open(const char *parts, int touch_sda, int touch_scl)
{
    if (s_state || (!s_lock && !(s_lock = xSemaphoreCreateMutex()))) return;
    state_t *state = i2c_part_open(sizeof *state, parts, BOARD_IO_PART_VEML7700, true, touch_sda, touch_scl);
    if (!state) return;
    state->io = (light_sensor_io_t) { state, i2c_part_read_word, i2c_part_write_word };   /* the VEML7700 sends its low byte first (84286) */
    const esp_timer_create_args_t arguments = { .callback = on_timer, .name = "light" };
    bool started = light_sensor_start(&state->sensor, &state->io) && esp_timer_create(&arguments, &state->timer) == ESP_OK;
    if (started && esp_timer_start_periodic(state->timer, SAMPLE_MICROSECONDS) != ESP_OK) {
        esp_timer_delete(state->timer);
        started = false;
    }
    if (!started) {
        i2c_part_warn(state->part.part.address, "no VEML7700 answers");
        i2c_part_close(&state->part);
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_state = state;
    xSemaphoreGive(s_lock);
}

void light_sensor_close(void)
{
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    state_t *state = s_state;
    s_state = NULL;
    if (state) {
        esp_timer_stop(state->timer);
        esp_timer_delete(state->timer);   /* deferred to the timer task: safe while its callback waits above */
    }
    xSemaphoreGive(s_lock);
    if (state) i2c_part_close(&state->part);
}

uint32_t light_sensor_lux(void)
{
    if (!s_lock) return LIGHT_SENSOR_NONE;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    uint32_t centilux = s_state ? s_state->sensor.centilux : LIGHT_SENSOR_NONE;
    xSemaphoreGive(s_lock);
    return centilux;
}
#else
void light_sensor_open(const char *parts, int touch_sda, int touch_scl)
{
    (void) parts;
    (void) touch_sda;
    (void) touch_scl;
}

void light_sensor_close(void) {}

uint32_t light_sensor_lux(void)
{
    return LIGHT_SENSOR_NONE;
}
#endif
