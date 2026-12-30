/* @req HW-285. board_io_pmic.c over the chip's I2C device; the bus stays leased and the device attached while the panel runs. */
#include "board_io_pmic.h"

#include "board_io_i2c.h"
#include "esp_log.h"

static const char *TAG = "pmic";
static i2c_master_dev_handle_t s_device;
static board_io_part_chip_t    s_board;

static bool read_register(void *context, uint8_t register_address, uint8_t *value)
{
    (void) context;
    return i2c_master_transmit_receive(s_device, &register_address, 1, value, 1, BOARD_IO_I2C_TIMEOUT_MS) == ESP_OK;
}

static bool write_register(void *context, uint8_t register_address, uint8_t value)
{
    (void) context;
    const uint8_t bytes[2] = {register_address, value};
    return i2c_master_transmit(s_device, bytes, sizeof bytes, BOARD_IO_I2C_TIMEOUT_MS) == ESP_OK;
}

static const board_io_pmic_wire_t WIRE = {.read = read_register, .write = write_register};

esp_err_t board_io_pmic_start(const char *parts, int touch_sda, int touch_scl)
{
    board_io_part_t entries[BOARD_IO_PART_MAX];
    int count = board_io_part_parse(parts, entries);
    const board_io_part_t *part = board_io_part_find(entries, count, BOARD_IO_PART_AXP2101_CORES3);
    part = part ? part : board_io_part_find(entries, count, BOARD_IO_PART_AXP2101_AMOLED206);
    if (!part) {
        return ESP_OK;
    }
    if (!s_device) {
        bool own = part->pins[BOARD_IO_PART_SDA] >= 0;
        int sda = own ? part->pins[BOARD_IO_PART_SDA] : touch_sda, scl = own ? part->pins[BOARD_IO_PART_SCL] : touch_scl;
        i2c_master_bus_handle_t bus = sda >= 0 && scl >= 0 ? board_io_i2c_lease(sda, scl, BOARD_IO_I2C_UNFILTERED) : NULL;
        i2c_device_config_t config = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = part->address, .scl_speed_hz = 400000};
        if (!bus || i2c_master_bus_add_device(bus, &config, &s_device) != ESP_OK) {
            if (bus) {
                board_io_i2c_release(bus);
            }
            s_device = NULL;
            ESP_LOGE(TAG, "no I2C device at 0x%02x on sda %d scl %d", part->address, sda, scl);
            return ESP_ERR_INVALID_STATE;
        }
    }
    s_board = part->chip;
    if (!board_io_pmic_prepare(&WIRE, s_board)) {
        ESP_LOGE(TAG, "0x%02x did not answer as an AXP2101, or a write failed: the display rail stays as it was", part->address);
        return ESP_ERR_NOT_FOUND;
    }
    ESP_LOGW(TAG, "AXP2101 display rail set: unverified on glass");
    return ESP_OK;
}

bool board_io_pmic_show(bool on)
{
    return s_device && board_io_pmic_light(&WIRE, s_board, on);
}
