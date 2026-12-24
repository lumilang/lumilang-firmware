/* @req HW-161. board_io_expander.c's TCA9535-map path (XL9535, PCAL6416A, TCA6416A) over a model of espressif's
 * esp_io_expander_tca95xx_16bit: the writes for PWRUP (P0_4) low, high, then WAKEUP (P0_3) high equal a reference, and no pin is driven high
 * before it was asked. Reference (facts only): esp-bsp's esp_io_expander_tca95xx_16bit.c (Apache-2.0), register then port 0 then port 1, reset
 * writes direction then output; Soldered's pcalExpander.cpp @a2d19fc (LGPL-3.0) writes OUTPORT low before CFGPORT. */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "board_io_expander.h"
#include "expander_unused.h"

static const uint8_t REFERENCE[][3] = {
    {0x06, 0xFF, 0xFF}, {0x02, 0xFF, 0xFF},   /* the driver's reset: every pin an input, every latch high */
    {0x02, 0xEF, 0xFF}, {0x06, 0xEF, 0xFF},   /* P0_4 output low: the latch first */
    {0x02, 0xFF, 0xFF},                       /* P0_4 high */
    {0x06, 0xE7, 0xFF},                       /* P0_3 output high: the latch already high */
};
enum { MAX_WRITES = 16 };

static uint8_t s_written[MAX_WRITES][3];
static int s_writes, s_violations;
static uint16_t s_output = 0xFFFF, s_direction = 0xFFFF, s_asked_high;   /* the chip's registers; direction 1 is an input */

static void chip_write(uint8_t register_index, uint16_t value)
{
    if (s_writes < MAX_WRITES) {
        s_written[s_writes][0] = register_index;
        s_written[s_writes][1] = (uint8_t) value;
        s_written[s_writes][2] = (uint8_t) (value >> 8);
    }
    s_writes++;
    *(register_index == 0x02 ? &s_output : &s_direction) = value;
    uint16_t driven_high = (uint16_t) (~s_direction & s_output) & (uint16_t) ~s_asked_high;
    if (driven_high & 0x0018) {
        printf("violation: a pin driven high before it was asked (output %04x direction %04x)\n", s_output, s_direction);
        s_violations++;
    }
}

/* The model of the tca95xx_16bit driver: its cached registers and the writes it makes. */
static struct {
    struct esp_io_expander_s base;
    uint16_t output, direction;
} s_driver;

static esp_err_t write_output(esp_io_expander_handle_t handle, uint32_t value)
{
    (void) handle;
    s_driver.output = (uint16_t) value;
    chip_write(0x02, s_driver.output);
    return ESP_OK;
}

static esp_err_t read_output(esp_io_expander_handle_t handle, uint32_t *value)
{
    (void) handle;
    *value = s_driver.output;
    return ESP_OK;
}

esp_err_t esp_io_expander_new_i2c_tca95xx_16bit(i2c_master_bus_handle_t bus, uint32_t address, esp_io_expander_handle_t *out)
{
    (void) bus, (void) address;
    s_driver.base = (struct esp_io_expander_s) {.write_output_reg = write_output, .read_output_reg = read_output};
    s_driver.direction = 0xFFFF;
    chip_write(0x06, s_driver.direction);
    write_output(&s_driver.base, 0xFFFF);
    *out = &s_driver.base;
    return ESP_OK;
}

esp_err_t esp_io_expander_set_dir(esp_io_expander_handle_t chip, uint32_t mask, esp_io_expander_dir_t direction)
{
    (void) chip;
    uint16_t wanted = direction == IO_EXPANDER_OUTPUT ? (uint16_t) (s_driver.direction & ~mask) : (uint16_t) (s_driver.direction | mask);
    if (wanted != s_driver.direction) {
        s_driver.direction = wanted;
        chip_write(0x06, wanted);
    }
    return ESP_OK;
}

esp_err_t esp_io_expander_set_level(esp_io_expander_handle_t chip, uint32_t mask, uint8_t level)
{
    if (s_driver.direction & mask) {
        return ESP_ERR_INVALID_STATE;   /* the driver refuses a level on an input */
    }
    uint32_t wanted = level ? s_driver.output | mask : s_driver.output & ~mask;
    return wanted == s_driver.output ? ESP_OK : write_output(chip, wanted);
}

esp_err_t i2c_master_bus_add_device(i2c_master_bus_handle_t bus, const i2c_device_config_t *config, i2c_master_dev_handle_t *out)
{
    (void) bus, (void) config, (void) out;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t i2c_master_transmit(i2c_master_dev_handle_t device, const uint8_t *bytes, size_t count, int timeout_ms)
{
    (void) device, (void) bytes, (void) count, (void) timeout_ms;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t device, const uint8_t *bytes, size_t count, uint8_t *read,
                                      size_t read_count, int timeout_ms)
{
    (void) device, (void) bytes, (void) count, (void) read, (void) read_count, (void) timeout_ms;
    return ESP_ERR_NOT_SUPPORTED;
}

int main(void)
{
    board_io_expander_handle_t expander = NULL;
    if (board_io_expander_open((i2c_master_bus_handle_t) &s_driver, BOARD_IO_EXPANDER_XL9535, 0x20, &expander) != ESP_OK) {
        printf("open failed\n");
        return 1;
    }
    esp_err_t result = board_io_expander_set(expander, 4, false);
    s_asked_high |= 0x0010;
    result = result ? result : board_io_expander_set(expander, 4, true);
    s_asked_high |= 0x0008;
    result = result ? result : board_io_expander_set(expander, 3, true);
    bool same = s_writes == (int) (sizeof REFERENCE / sizeof REFERENCE[0]) && !memcmp(s_written, REFERENCE, sizeof REFERENCE);
    for (int index = 0; index < s_writes && index < MAX_WRITES; index++) {
        printf("write %02x %02x %02x\n", s_written[index][0], s_written[index][1], s_written[index][2]);
    }
    printf("set -> %d; writes %s the reference; %d violations\n", (int) result, same ? "equal" : "differ from", s_violations);
    return result || !same || s_violations ? 2 : 0;
}
