/* @req DEV-67. The end of a climate sample, good or failed, for every temperature and humidity driver. */
#include "climate.h"

#include "esp_log.h"

enum { MISSES_MAX = 2 };
enum { TEMPERATURE, HUMIDITY };   /* the drivers' readings, in order */

static const char *TAG = "env";

uint32_t climate_miss(sensor_part_t *sensor, climate_state_t *climate, const char *why)
{
    sensor_rail_switch(sensor, false);
    climate->stage = CLIMATE_STAGE_IDLE;
    if (climate->misses < MISSES_MAX) {
        climate->misses++;
        ESP_LOGW(TAG, "climate sensor %s: %s (%d in a row)", climate->answered ? "failed" : "not found", why, climate->misses);
    }
    if (climate->misses >= MISSES_MAX) {
        reading_store(sensor->readings[TEMPERATURE], READING_NONE);
        reading_store(sensor->readings[HUMIDITY], READING_NONE);
    }
    return CLIMATE_PERIOD_MS;
}

uint32_t climate_store(sensor_part_t *sensor, climate_state_t *climate, int16_t temperature, uint16_t humidity)
{
    sensor_rail_switch(sensor, false);
    climate->stage = CLIMATE_STAGE_IDLE;
    if (climate->misses) {
        ESP_LOGI(TAG, "climate sensor answers again");
    }
    climate->misses = 0;
    reading_store(sensor->readings[TEMPERATURE], temperature);
    reading_store(sensor->readings[HUMIDITY], humidity);
    return CLIMATE_PERIOD_MS;
}
