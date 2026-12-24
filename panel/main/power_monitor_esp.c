/* @req PWR-8 @req HW-172. The chip that reads the pack, as a `part=` entry names it, on its bus leased from board_io (HW-159). Its
 * state is allocated when the line attaches it: a board without one holds a pointer. */
#include "power_monitor.h"

#if defined(ESP_PLATFORM) && !PANEL_SIM && CONFIG_PANEL_POWER_MONITOR
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_rom_sys.h"
#include "sdkconfig.h"

/* The chips this image reads: each one's switch is on in the board classes whose boards declare it. */
static const power_chip_t *const CHIPS[] = {
#if CONFIG_PANEL_POWER_INA226
    &POWER_INA226,
#endif
#if CONFIG_PANEL_POWER_TI_GAUGE
    &POWER_BQ27220, &POWER_BQ27427,
#endif
#if CONFIG_PANEL_POWER_MAX17048
    &POWER_MAX17048,
#endif
#if CONFIG_PANEL_POWER_PMIC
    &POWER_AXP192, &POWER_AXP202, &POWER_AXP2101,
#endif
#if CONFIG_PANEL_POWER_SY6970
    &POWER_SY6970,
#endif
};

typedef struct {
    i2c_part_t part;   /* first, as i2c_part_open() wants */
    power_monitor_t monitor;
} state_t;

static state_t *s_state;

/* vTaskDelay(n) may return up to a tick early, hence the one more. */
void power_monitor_wait(uint32_t microseconds)
{
    const uint32_t tick_microseconds = portTICK_PERIOD_MS * 1000;
#if CONFIG_PANEL_POWER_TI_GAUGE
    if (microseconds < 100) {   /* a gauge's packet gap: a tick would hold the UI task five times a read */
        esp_rom_delay_us(microseconds);
        return;
    }
#endif
    vTaskDelay((TickType_t) ((microseconds + tick_microseconds - 1) / tick_microseconds + 1));
}

bool power_monitor_open(const char *parts, int touch_sda, int touch_scl)
{
    for (size_t chip = 0; !s_state && chip < sizeof CHIPS / sizeof CHIPS[0]; chip++) {
        state_t *state = i2c_part_open(sizeof *state, parts, CHIPS[chip]->chip, CHIPS[chip]->low_byte_first, touch_sda, touch_scl);
        if (!state) continue;
        state->monitor.part = &state->part;
        state->monitor.entry = &state->part.part;
        state->monitor.chip = CHIPS[chip];
        if (!CHIPS[chip]->start(&state->monitor)) {
            i2c_part_warn(state->part.part.address, "no power monitor answers as its chip, or converts");
            i2c_part_close(&state->part);
            break;
        }
        s_state = state;
    }
    return s_state != NULL;
}

bool power_monitor_read(power_report_t *report)
{
    if (!s_state) return false;
    bool read = power_monitor_sample(&s_state->monitor, (uint32_t) (esp_timer_get_time() / 1000));
    power_monitor_report(&s_state->monitor, report);
    return read;
}

bool power_monitor_close(void)
{
    if (!s_state) return false;
    if (!s_state->monitor.chip->power_down) return true;
    bool written = s_state->monitor.chip->power_down(&s_state->monitor);
    if (!written) i2c_part_warn(s_state->part.part.address, "power monitor not powered down: 330 uA through the sleep");
    return written;
}
#endif
