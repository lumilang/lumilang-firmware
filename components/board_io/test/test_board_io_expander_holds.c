/* @req HW-67. board_io_expander_lines_start() and the PI4IOE5V6408 driver over two simulated chips at their power-on
 * registers (Diodes DS40583 rev 3-5, table 2); prints every register write to the second chip (0x44, the Tab5's
 * power pins) and fails when 0x44's P4 (PWROFF_PULSE) turns to an output or its P0 (the C6's supply) falls once high.
 * Arguments: chip address sda scl pin*7 low pull_up touch_interrupt touch_address exhold chg, as test_board_io.py gives them. */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board_io_expander_lines.h"
#include "board_io_expander_map.h"
#include "board_io_i2c.h"
#include "esp_io_expander_tca9554.h"

enum { REGISTER_COUNT = 0x14 };
enum { WATCHED_ADDRESS = 0x44, SUPPLY_PIN = 0, POWER_OFF_PIN = 4 };

typedef struct {
    uint16_t address;
    uint8_t  registers[REGISTER_COUNT];
} simulated_chip_t;

static simulated_chip_t s_chips[] = {{0x43, {0}}, {0x44, {0}}};
static int s_violations;

static bool pin_driven_high(const simulated_chip_t *chip, int pin)
{
    const uint8_t *registers = chip->registers;
    return (registers[BOARD_IO_PI4IOE_DIRECTION_REGISTER] >> pin & 1) && !(registers[BOARD_IO_PI4IOE_HIGH_Z_REGISTER] >> pin & 1)
           && (registers[BOARD_IO_PI4IOE_OUTPUT_REGISTER] >> pin & 1);
}

esp_err_t i2c_master_bus_add_device(i2c_master_bus_handle_t bus, const i2c_device_config_t *config, i2c_master_dev_handle_t *out)
{
    (void) bus;
    for (size_t index = 0; index < sizeof s_chips / sizeof s_chips[0]; index++) {
        if (s_chips[index].address == config->device_address) {
            *out = (i2c_master_dev_handle_t) &s_chips[index];
            return ESP_OK;
        }
    }
    return ESP_ERR_NOT_FOUND;
}

esp_err_t i2c_master_transmit(i2c_master_dev_handle_t device, const uint8_t *bytes, size_t count, int timeout_ms)
{
    (void) timeout_ms;
    simulated_chip_t *chip = (simulated_chip_t *) device;
    if (count != 2 || bytes[0] >= REGISTER_COUNT) {
        printf("violation: a %zu-byte write to 0x%02x\n", count, chip->address);
        s_violations++;
        return ESP_FAIL;
    }
    bool supply_was_high = pin_driven_high(chip, SUPPLY_PIN);
    chip->registers[bytes[0]] = bytes[1];
    if (chip->address != WATCHED_ADDRESS) {
        return ESP_OK;
    }
    printf("0x%02x %02x=%02x\n", chip->address, bytes[0], bytes[1]);
    if (chip->registers[BOARD_IO_PI4IOE_DIRECTION_REGISTER] >> POWER_OFF_PIN & 1) {
        printf("violation: 0x44 P4 (PWROFF_PULSE) turned to an output\n");
        s_violations++;
    }
    if (supply_was_high && !pin_driven_high(chip, SUPPLY_PIN)) {
        printf("violation: 0x44 P0 (the C6's supply) fell\n");
        s_violations++;
    }
    return ESP_OK;
}

esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t device, const uint8_t *bytes, size_t count, uint8_t *read,
                                      size_t read_count, int timeout_ms)
{
    (void) count, (void) timeout_ms;
    const simulated_chip_t *chip = (const simulated_chip_t *) device;
    memset(read, 0, read_count);
    *read = bytes[0] < REGISTER_COUNT ? chip->registers[bytes[0]] : 0;
    return ESP_OK;
}

esp_err_t i2c_master_bus_rm_device(i2c_master_dev_handle_t device)   // namecheck: ok ESP-IDF's name
{
    (void) device;
    return ESP_OK;
}

esp_err_t i2c_master_probe(i2c_master_bus_handle_t bus, uint16_t address, int timeout_ms)
{
    (void) bus, (void) address, (void) timeout_ms;
    return ESP_ERR_NOT_FOUND;
}

i2c_master_bus_handle_t board_io_i2c_lease(int sda, int scl, uint8_t ignored_pulse_clocks)
{
    (void) sda, (void) scl, (void) ignored_pulse_clocks;
    return (i2c_master_bus_handle_t) s_chips;
}

esp_err_t board_io_i2c_release(i2c_master_bus_handle_t bus)
{
    (void) bus;
    return ESP_OK;
}

esp_err_t esp_io_expander_new_i2c_tca9554(i2c_master_bus_handle_t bus, uint32_t address, esp_io_expander_handle_t *out)
{
    (void) bus, (void) address, (void) out;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t esp_io_expander_new_i2c_tca95xx_16bit(i2c_master_bus_handle_t bus, uint32_t address, esp_io_expander_handle_t *out)
{
    return esp_io_expander_new_i2c_tca9554(bus, address, out);
}

esp_err_t esp_io_expander_set_dir(esp_io_expander_handle_t chip, uint32_t mask, esp_io_expander_dir_t direction)
{
    (void) chip, (void) mask, (void) direction;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t esp_io_expander_set_level(esp_io_expander_handle_t chip, uint32_t mask, uint8_t level)
{
    (void) chip, (void) mask, (void) level;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t esp_io_expander_del(esp_io_expander_handle_t chip)
{
    (void) chip;
    return ESP_OK;
}

const char *esp_err_to_name(esp_err_t error)
{
    return error == ESP_OK ? "ESP_OK" : "error";
}

void vTaskDelay(TickType_t ticks)   // namecheck: ok FreeRTOS's name
{
    (void) ticks;
}

esp_err_t gpio_config(const gpio_config_t *config)
{
    (void) config;
    return ESP_OK;
}

esp_err_t gpio_set_level(int pin, uint32_t level)
{
    (void) pin, (void) level;
    return ESP_OK;
}

esp_err_t gpio_set_direction(int pin, gpio_mode_t mode)
{
    (void) pin, (void) mode;
    return ESP_OK;
}

int main(int argc, char **argv)
{
    if (argc != 11 + BOARD_IO_EXPANDER_ROLE_COUNT) {
        fprintf(stderr, "usage: %s chip address sda scl pin*%d low pull_up touch_interrupt touch_address exhold chg\n", argv[0],
                BOARD_IO_EXPANDER_ROLE_COUNT);
        return 2;
    }
    for (size_t index = 0; index < sizeof s_chips / sizeof s_chips[0]; index++) {
        uint8_t *registers = s_chips[index].registers;
        registers[BOARD_IO_DIODES_ID_REGISTER] = 0xA2;   /* DS40583 table 2; direction, output and pull select power on 0 */
        registers[BOARD_IO_PI4IOE_HIGH_Z_REGISTER] = registers[BOARD_IO_PI4IOE_PULL_ENABLE_REGISTER] = 0xFF;
    }
    board_io_expander_wiring_t wiring = {.address = atoi(argv[2]), .bus = {atoi(argv[3]), atoi(argv[4])}};
    snprintf(wiring.chip, sizeof wiring.chip, "%s", argv[1]);
    for (int role = 0; role < BOARD_IO_EXPANDER_ROLE_COUNT; role++) {
        wiring.pins[role] = atoi(argv[5 + role]);
    }
    char **rest = &argv[5 + BOARD_IO_EXPANDER_ROLE_COUNT];
    wiring.low = atoi(rest[0]), wiring.pull_up = atoi(rest[1]);
    wiring.touch_interrupt = atoi(rest[2]), wiring.touch_address = atoi(rest[3]);
    snprintf(wiring.holds, sizeof wiring.holds, "%s", rest[4]);
    wiring.charge_count = board_io_expander_holds_parse(rest[5], wiring.charge);
    if (wiring.charge_count < 0) {
        fprintf(stderr, "chg is not holds\n");
        return 2;
    }
    esp_err_t started = board_io_expander_lines_start(&wiring);
    if (started != ESP_OK) {
        printf("violation: the lines did not start (%d)\n", started);
        s_violations++;
    }
    return s_violations ? 1 : 0;
}
