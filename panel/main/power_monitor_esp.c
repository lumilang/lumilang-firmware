/* @req PWR-8 @req HW-172. The INA226 a `part=` entry names, on the touch pair leased from board_io (HW-159). */
#include "power_monitor.h"

#if defined(ESP_PLATFORM) && !PANEL_SIM
#include "board_io_i2c.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define TIMEOUT_MS 20

static const char *TAG = "power_monitor";
static i2c_master_dev_handle_t s_device;
static power_monitor_t s_monitor;

static bool read_register(void *context, uint8_t register_index, uint16_t *value)
{
    (void) context;
    uint8_t bytes[2];
    if (i2c_master_transmit_receive(s_device, &register_index, 1, bytes, sizeof bytes, TIMEOUT_MS) != ESP_OK) return false;
    *value = (uint16_t) (bytes[0] << 8 | bytes[1]);
    return true;
}

static bool write_register(void *context, uint8_t register_index, uint16_t value)
{
    (void) context;
    uint8_t bytes[3] = { register_index, (uint8_t) (value >> 8), (uint8_t) value };
    return i2c_master_transmit(s_device, bytes, sizeof bytes, TIMEOUT_MS) == ESP_OK;
}

/* vTaskDelay(n) may return up to a tick early, hence the one more. */
static void wait_microseconds(void *context, uint32_t microseconds)
{
    (void) context;
    const uint32_t tick_microseconds = portTICK_PERIOD_MS * 1000;
    vTaskDelay((TickType_t) ((microseconds + tick_microseconds - 1) / tick_microseconds + 1));
}

static const power_monitor_io_t IO = { NULL, read_register, write_register, wait_microseconds };

bool power_monitor_open(const char *parts, int touch_sda, int touch_scl)
{
    board_io_part_t entries[BOARD_IO_PART_MAX];
    const board_io_part_t *part = board_io_part_find(entries, board_io_part_parse(parts, entries), BOARD_IO_PART_INA226);
    if (!part) return false;
    i2c_master_bus_handle_t bus = touch_sda >= 0 && touch_scl >= 0 ? board_io_i2c_lease(touch_sda, touch_scl, BOARD_IO_I2C_UNFILTERED) : NULL;
    i2c_device_config_t device = { .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = part->address, .scl_speed_hz = 400000 };
    if (!bus || i2c_master_bus_add_device(bus, &device, &s_device) != ESP_OK) {
        if (bus) board_io_i2c_release(bus);
        ESP_LOGW(TAG, "no touch pair for the INA226 at 0x%02x", part->address);
        return false;
    }
    if (!power_monitor_start(&s_monitor, part, &IO)) {
        i2c_master_bus_rm_device(s_device);
        board_io_i2c_release(bus);
        ESP_LOGW(TAG, "no INA226 answers, or converts, at 0x%02x", part->address);
        return false;
    }
    return true;
}

bool power_monitor_read(power_report_t *report)
{
    bool read = power_monitor_sample(&s_monitor, &IO);
    power_monitor_report(&s_monitor, report);
    return read;
}

bool power_monitor_close(void)
{
    bool written = power_monitor_power_down(&s_monitor, &IO);
    if (!written) ESP_LOGW(TAG, "the INA226 at 0x%02x was not powered down: it draws about 330 uA through the sleep", s_monitor.part.address);
    return written;
}
#endif
