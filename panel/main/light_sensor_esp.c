/* @req DEV-51 @req HW-172. The VEML7700 a `part=` entry names, on the touch pair leased from board_io (HW-159), read by one
 * esp_timer every two seconds; ctrl_env() on another task reads its one-word reading. Its state is allocated when the line
 * attaches it: a board without one holds a pointer. */
#include "light_sensor.h"

#if defined(ESP_PLATFORM) && !PANEL_SIM
#include "esp_timer.h"
#include "i2c_part.h"

#define SAMPLE_MICROSECONDS 2000000   /* past the 100 ms integration, quick enough for a room whose light is switched */

typedef struct {
    i2c_part_t part;   /* first, as i2c_part_open() wants */
    light_sensor_io_t io;
    light_sensor_t sensor;
} state_t;

static state_t *s_state;

static void on_timer(void *argument)
{
    state_t *state = argument;
    light_sensor_sample(&state->sensor, &state->io);
}

void light_sensor_open(const char *parts, int touch_sda, int touch_scl)
{
    esp_timer_handle_t timer;
    state_t *state = i2c_part_open(sizeof *state, parts, BOARD_IO_PART_VEML7700, true, touch_sda, touch_scl);
    if (!state) return;
    state->io = (light_sensor_io_t) { state, i2c_part_read_word, i2c_part_write_word };   /* the VEML7700 sends its low byte first (84286) */
    const esp_timer_create_args_t arguments = { .callback = on_timer, .arg = state };
    if (!light_sensor_start(&state->sensor, &state->io) || esp_timer_create(&arguments, &timer) != ESP_OK
        || esp_timer_start_periodic(timer, SAMPLE_MICROSECONDS) != ESP_OK) {
        i2c_part_warn(state->part.part.address, "no VEML7700 answers");
        i2c_part_close(&state->part);
        return;
    }
    s_state = state;
}

uint32_t light_sensor_lux(void)
{
    return s_state ? s_state->sensor.centilux : LIGHT_SENSOR_NONE;
}
#else
void light_sensor_open(const char *parts, int touch_sda, int touch_scl)
{
    (void) parts;
    (void) touch_sda;
    (void) touch_scl;
}

uint32_t light_sensor_lux(void)
{
    return LIGHT_SENSOR_NONE;
}
#endif
