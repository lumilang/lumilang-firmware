/* @req PWR-8 @req HW-172. The INA226 a `part=` entry names, on the touch pair leased from board_io (HW-159). Its state is
 * allocated when the line attaches it: a board without one holds a pointer. */
#include "power_monitor.h"

#if defined(ESP_PLATFORM) && !PANEL_SIM
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "i2c_part.h"

typedef struct {
    i2c_part_t part;   /* first, as i2c_part_open() wants */
    power_monitor_io_t io;
    power_monitor_t monitor;
} state_t;

static state_t *s_state;

/* vTaskDelay(n) may return up to a tick early, hence the one more. */
static void wait_microseconds(void *context, uint32_t microseconds)
{
    (void) context;
    const uint32_t tick_microseconds = portTICK_PERIOD_MS * 1000;
    vTaskDelay((TickType_t) ((microseconds + tick_microseconds - 1) / tick_microseconds + 1));
}

bool power_monitor_open(const char *parts, int touch_sda, int touch_scl)
{
    state_t *state = i2c_part_open(sizeof *state, parts, BOARD_IO_PART_INA226, false, touch_sda, touch_scl);   /* the INA226 sends its high byte first (7.1) */
    if (!state) return false;
    state->io = (power_monitor_io_t) { state, i2c_part_read_word, i2c_part_write_word, wait_microseconds };
    if (!power_monitor_start(&state->monitor, &state->part.part, &state->io)) {
        i2c_part_warn(state->part.part.address, "no INA226 answers, or converts");
        i2c_part_close(&state->part);
        return false;
    }
    s_state = state;
    return true;
}

bool power_monitor_read(power_report_t *report)
{
    if (!s_state) return false;
    bool read = power_monitor_sample(&s_state->monitor, &s_state->io);
    power_monitor_report(&s_state->monitor, report);
    return read;
}

bool power_monitor_close(void)
{
    if (!s_state) return false;
    bool written = power_monitor_power_down(&s_state->monitor, &s_state->io);
    if (!written) i2c_part_warn(s_state->part.part.address, "INA226 not powered down: 330 uA through the sleep");
    return written;
}
#endif
