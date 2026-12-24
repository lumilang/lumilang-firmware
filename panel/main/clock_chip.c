/* @req DEV-43. The chip holds UTC; the zone stays the panel's. A chip that lost its time sets nothing, so a wrong date never
 * reaches the glass, and the network stays the authority: its answer is written back, the chip never overrides it. */
#include "clock_chip.h"

#if CONFIG_PANEL_CLOCK_CHIP && defined(ESP_PLATFORM) && !PANEL_SIM
#include <sys/time.h>

#include "board_io_clock.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "i2c_part.h"
#include "panel_time.h"

typedef struct {
    i2c_part_t part;   /* first, as i2c_part_open() wants */
    board_io_clock_chip_t chip;
} clock_chip_t;

static const char *TAG = "clock";
static clock_chip_t *s_clock;
static esp_timer_handle_t s_timer;
static int64_t s_written_microseconds = -1;

static bool chip_read(int64_t *seconds)
{
    const uint8_t first = 0;
    uint8_t registers[BOARD_IO_CLOCK_READ_MAX];
    return i2c_part_transfer(&s_clock->part, &first, 1, registers, (size_t) board_io_clock_read_size(s_clock->chip))
        && board_io_clock_decode(s_clock->chip, registers, seconds);
}

/* On the esp_timer task, after the network answered: write the chip when it is off by more than 2 s. */
static void on_timer(void *argument)
{
    (void) argument;
    int64_t chip_seconds = 0, uptime = esp_timer_get_time();
    bool valid = chip_read(&chip_seconds);
    struct timeval now;
    gettimeofday(&now, NULL);
    int64_t since_write = s_written_microseconds < 0 ? -1 : (uptime - s_written_microseconds) / 1000000;
    uint8_t write[BOARD_IO_CLOCK_WRITE_SIZE];
    if (!board_io_clock_should_write(valid, chip_seconds, now.tv_sec, since_write)
        || !board_io_clock_encode(s_clock->chip, now.tv_sec, write)) {
        return;
    }
    s_written_microseconds = uptime;
    bool written = i2c_part_transfer(&s_clock->part, write, sizeof write, NULL, 0);
    ESP_LOGI(TAG, "network time %s the clock chip (it was %s)", written ? "written to" : "not written to",
             valid ? "off by more than 2 s" : "without a time");
}

/* On the lwIP task: only hand over, the bus is used on the timer's task. */
static void on_answer(void)
{
    esp_timer_stop(s_timer);
    esp_timer_start_once(s_timer, 0);
}

void clock_chip_start(const char *line_parts, const char *board_parts, int touch_sda, int touch_scl)
{
    static const struct {
        board_io_part_chip_t part;
        board_io_clock_chip_t chip;
    } CHIPS[] = {{BOARD_IO_PART_PCF85063, BOARD_IO_CLOCK_PCF85063}, {BOARD_IO_PART_PCF8563, BOARD_IO_CLOCK_PCF8563}};
    const char *parts = board_io_part_source(line_parts, board_parts, BOARD_IO_PART_BIT(BOARD_IO_PART_PCF85063) | BOARD_IO_PART_BIT(BOARD_IO_PART_PCF8563));
    for (size_t chip_index = 0; parts && chip_index < sizeof CHIPS / sizeof CHIPS[0] && !s_clock; chip_index++) {
        if ((s_clock = i2c_part_open(sizeof *s_clock, parts, CHIPS[chip_index].part, false, touch_sda, touch_scl))) {
            s_clock->chip = CHIPS[chip_index].chip;
        }
    }
    const esp_timer_create_args_t arguments = {.callback = on_timer, .name = "clock"};
    if (!s_clock || esp_timer_create(&arguments, &s_timer) != ESP_OK) {
        return;
    }
    int64_t seconds;
    if (chip_read(&seconds)) {
        panel_time_set_from_chip((time_t) seconds);
        ESP_LOGI(TAG, "the clock chip set the time");
    } else {
        i2c_part_warn(s_clock->part.part.address, "the clock chip holds no time: the clock waits for the network");
    }
    panel_time_on_answer(on_answer);
}
#endif
