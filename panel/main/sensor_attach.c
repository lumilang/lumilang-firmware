/* @req DEV-67 @req DEV-51 @req DEV-32 @req HW-172. The sensors the `part=` line or the board file names, each on its bus leased from
 * board_io (HW-159), stepped by its own one-shot esp_timer. Its state is allocated when it attaches; a detach (DEV-29) only marks it,
 * and its timer frees it, so nothing is freed under a running step. A board without one holds a pointer. */
#include "sensor_attach.h"

#if defined(ESP_PLATFORM) && !PANEL_SIM
#include <stdalign.h>

#include "driver/gpio.h"
#include "esp_timer.h"
#include "i2c_part.h"
#include "panel.h"
#include "sdkconfig.h"
#include "sensor_driver.h"

#define FIRST_STEP_MICROSECONDS 1000000

/* The drivers this image carries: each chip's switch is on in the board classes whose boards declare it (DEV-67). */
static const sensor_driver_t *const DRIVERS[] = {
#if CONFIG_PANEL_SENSOR_AHT20
    &AHT20_DRIVER,
#endif
#if CONFIG_PANEL_SENSOR_AHT30
    &AHT30_DRIVER,
#endif
#if CONFIG_PANEL_SENSOR_SHT4X
    &SHT4X_DRIVER,
#endif
#if CONFIG_PANEL_SENSOR_SHT3X
    &SHT3X_DRIVER,
#endif
#if CONFIG_PANEL_SENSOR_SHTC3
    &SHTC3_DRIVER,
#endif
#if CONFIG_PANEL_SENSOR_VEML7700
    &LIGHT_SENSOR_DRIVER,
#endif
};
#define DRIVER_COUNT (sizeof DRIVERS / sizeof DRIVERS[0])

typedef struct attached {
    i2c_part_t part;   /* first, as i2c_part_open() wants */
    struct attached *next;
    const sensor_driver_t *driver;
    sensor_part_t sensor;
    esp_timer_handle_t timer;
    volatile bool detached;
    alignas(8) uint8_t state[];   /* the driver's */
} attached_t;

static attached_t *s_attached;

#if CONFIG_PANEL_SENSOR_ON_BOARD
static const char *s_board_parts = "";

void sensor_rail_switch(sensor_part_t *sensor, bool on)
{
    const board_io_part_t *part = &((const i2c_part_t *) sensor->part)->part;
    int rail = part->pins[BOARD_IO_PART_RAIL];
    if (rail >= 0) gpio_set_level(rail, on == part->values[BOARD_IO_SENSOR_RAIL_LEVEL]);
}

static void rail_take(sensor_part_t *sensor)
{
    int rail = ((const i2c_part_t *) sensor->part)->part.pins[BOARD_IO_PART_RAIL];
    sensor_rail_switch(sensor, false);   /* level before direction: the rail never glitches */
    if (rail >= 0) gpio_set_direction(rail, GPIO_MODE_OUTPUT);
}
#endif

static void release(attached_t *attached)
{
#if CONFIG_PANEL_SENSOR_ON_BOARD
    sensor_rail_switch(&attached->sensor, false);
#endif
    esp_timer_delete(attached->timer);
    i2c_part_close(&attached->part);
}

static void on_timer(void *argument)
{
    attached_t *attached = argument;
    if (attached->detached) {
        release(attached);
        return;
    }
    esp_timer_start_once(attached->timer, (uint64_t) attached->driver->step(&attached->sensor, attached->state) * 1000);
}

static void attach(const sensor_driver_t *driver, const char *parts, int touch_sda, int touch_scl)
{
    size_t size = sizeof(attached_t) + driver->state_size;
    attached_t *attached = i2c_part_open(size, parts, driver->chip, true, touch_sda, touch_scl);
#if CONFIG_PANEL_SENSOR_ON_BOARD
    if (!attached) attached = i2c_part_open(size, s_board_parts, driver->chip, true, touch_sda, touch_scl);
#endif
    if (!attached) return;
    attached->driver = driver;
    attached->sensor.part = &attached->part;
#if CONFIG_PANEL_SENSOR_ON_BOARD
    rail_take(&attached->sensor);
#endif
    const esp_timer_create_args_t arguments = { .callback = on_timer, .arg = attached, .name = "sensor" };
    if (!driver->open(&attached->sensor, attached->state) || esp_timer_create(&arguments, &attached->timer) != ESP_OK) {
        i2c_part_warn(attached->part.part.address, "no sensor answers as its chip");
        release(attached);
        return;
    }
    for (int reading = 0; reading < SENSOR_READINGS_MAX && driver->kinds[reading]; reading++) {
        attached->sensor.readings[reading] = reading_claim(driver->kinds[reading]);
    }
    attached->next = s_attached;
    s_attached = attached;
    esp_timer_start_once(attached->timer, FIRST_STEP_MICROSECONDS);
}

void sensor_attach_open(const char *parts, board_io_part_chip_t chip, int touch_sda, int touch_scl)
{
    for (size_t driver = 0; driver < DRIVER_COUNT; driver++) {
        if (chip == BOARD_IO_PART_CHIPS || DRIVERS[driver]->chip == chip) attach(DRIVERS[driver], parts, touch_sda, touch_scl);
    }
}

void sensor_attach_close(board_io_part_chip_t chip)
{
    for (attached_t **link = &s_attached; *link; link = &(*link)->next) {
        attached_t *attached = *link;
        if (attached->driver->chip == chip) {
            *link = attached->next;
            for (int reading = 0; reading < SENSOR_READINGS_MAX; reading++) reading_release(attached->sensor.readings[reading]);
            esp_timer_stop(attached->timer);
            attached->detached = true;
            esp_timer_start_once(attached->timer, 0);   /* refused while a step has armed it again: then freed at that step */
            return;
        }
    }
}

#if CONFIG_PANEL_SENSOR_ON_BOARD
void sensor_attach_board(const char *parts)
{
    s_board_parts = parts;
}
#endif
#else
void sensor_attach_open(const char *parts, board_io_part_chip_t chip, int touch_sda, int touch_scl)
{
    (void) parts;
    (void) chip;
    (void) touch_sda;
    (void) touch_scl;
}

void sensor_attach_close(board_io_part_chip_t chip)
{
    (void) chip;
}
#endif
