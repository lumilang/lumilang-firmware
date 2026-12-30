/* @req HW-285. board_io_pmic.c over the chip's I2C device; the bus stays leased and the device attached while the panel runs. */
#include "board_io_pmic.h"

#include "board_io_i2c.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "pmic";
static i2c_master_dev_handle_t s_device;
static board_io_part_chip_t    s_board;
static bool                    s_ready;   /* the chip answered as an AXP2101 and took its rail */

static bool read_register(void *context, uint8_t register_address, uint8_t *value)
{
    return i2c_master_transmit_receive(context, &register_address, 1, value, 1, BOARD_IO_I2C_TIMEOUT_MS) == ESP_OK;
}

static bool write_register(void *context, uint8_t register_address, uint8_t value)
{
    const uint8_t bytes[2] = {register_address, value};
    return i2c_master_transmit(context, bytes, sizeof bytes, BOARD_IO_I2C_TIMEOUT_MS) == ESP_OK;
}

/* The `part=` item of `parts` that names a rail; false when none does. */
static bool rail_part(const char *parts, board_io_part_t *part)
{
    board_io_part_t entries[BOARD_IO_PART_MAX];
    int count = board_io_part_parse(parts, entries);
    const board_io_part_t *found = board_io_part_find(entries, count, BOARD_IO_PART_AXP2101_CORES3);
    found = found ? found : board_io_part_find(entries, count, BOARD_IO_PART_AXP2101_AMOLED206);
    if (found) {
        *part = *found;
    }
    return found != NULL;
}

/* The device at `address` on the part's bus or the touch pair; `*bus` holds the lease. NULL, said, when it cannot be had. */
static i2c_master_dev_handle_t attach(const board_io_part_t *part, uint8_t address, int touch_sda, int touch_scl,
                                      i2c_master_bus_handle_t *bus)
{
    bool own = part->pins[BOARD_IO_PART_SDA] >= 0;
    int sda = own ? part->pins[BOARD_IO_PART_SDA] : touch_sda, scl = own ? part->pins[BOARD_IO_PART_SCL] : touch_scl;
    i2c_device_config_t config = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = address, .scl_speed_hz = 400000};
    i2c_master_dev_handle_t device = NULL;
    *bus = sda >= 0 && scl >= 0 ? board_io_i2c_lease(sda, scl, BOARD_IO_I2C_UNFILTERED) : NULL;
    if (!*bus || i2c_master_bus_add_device(*bus, &config, &device) != ESP_OK) {
        if (*bus) {
            board_io_i2c_release(*bus);
        }
        ESP_LOGE(TAG, "no I2C device at 0x%02x on sda %d scl %d", address, sda, scl);
        return NULL;
    }
    return device;
}

void board_io_pmic_release_lines(const char *parts, int touch_sda, int touch_scl)
{
    board_io_part_t part;
    i2c_master_bus_handle_t bus;
    if (!rail_part(parts, &part) || part.chip != BOARD_IO_PART_AXP2101_CORES3) {
        return;
    }
    i2c_master_dev_handle_t expander = attach(&part, 0x58, touch_sda, touch_scl, &bus);
    if (!expander) {
        return;
    }
    const board_io_pmic_wire_t wire = {.context = expander, .read = read_register, .write = write_register};
    if (!board_io_pmic_cores3_inputs(&wire)) {
        ESP_LOGW(TAG, "AW9523B at 0x58 did not answer: its interrupt lines stay as they were");
    }
    i2c_master_bus_rm_device(expander);
    board_io_i2c_release(bus);
}

esp_err_t board_io_pmic_start(const char *parts, int touch_sda, int touch_scl)
{
    board_io_part_t part;
    if (!rail_part(parts, &part)) {
        return ESP_OK;
    }
    if (!s_device) {
        i2c_master_bus_handle_t bus;
        s_device = attach(&part, part.address, touch_sda, touch_scl, &bus);
        if (!s_device) {
            return ESP_ERR_INVALID_STATE;
        }
    }
    s_board = part.chip;
    const board_io_pmic_wire_t wire = {.context = s_device, .read = read_register, .write = write_register};
    s_ready = board_io_pmic_prepare(&wire, s_board);
    if (!s_ready) {
        ESP_LOGE(TAG, "0x%02x did not answer as an AXP2101, or a write failed: the display rail stays as it was", part.address);
        return ESP_ERR_NOT_FOUND;
    }
    vTaskDelay(pdMS_TO_TICKS(50));   /* a supply settles before the panel's reset moves, as behind an expander */
    ESP_LOGW(TAG, "AXP2101 display rail set: unverified on glass");
    return ESP_OK;
}

bool board_io_pmic_show(bool on)
{
    const board_io_pmic_wire_t wire = {.context = s_device, .read = read_register, .write = write_register};
    return s_ready && board_io_pmic_light(&wire, s_board, on);
}
