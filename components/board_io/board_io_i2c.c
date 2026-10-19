/* A board's I2C buses, one per SDA/SCL pair, on the ports the chip has. @req HW-48 */
#if __has_include("driver/i2c_master.h")   /* empty on the host tier */
#include "board_io_i2c.h"

#include "soc/soc_caps.h"

#ifdef SOC_HP_I2C_NUM
#define PORTS SOC_HP_I2C_NUM   /* the P4 and C6 count an LP port in SOC_I2C_NUM that needs the LP core */
#else
#define PORTS SOC_I2C_NUM
#endif
static struct { i2c_master_bus_handle_t bus; uint8_t sda, scl; } s_port[PORTS];   /* pins + 1; ports fill in order */

i2c_master_bus_handle_t board_io_i2c_bus(int sda, int scl)
{
    int free_port = PORTS;
    for (int port = 0; port < PORTS; port++) {
        if (!s_port[port].bus) {
            free_port = port < free_port ? port : free_port;
        } else if (s_port[port].sda == sda + 1 && s_port[port].scl == scl + 1) {
            return s_port[port].bus;
        }
    }
    const i2c_master_bus_config_t config = {.i2c_port = free_port, .sda_io_num = sda, .scl_io_num = scl,
                                            .clk_source = I2C_CLK_SRC_DEFAULT, .flags.enable_internal_pullup = true};
    i2c_master_bus_handle_t bus = NULL;
    if (free_port == PORTS || i2c_new_master_bus(&config, &bus) != ESP_OK) {
        return NULL;
    }
    s_port[free_port].sda = (uint8_t) (sda + 1);
    s_port[free_port].scl = (uint8_t) (scl + 1);
    return s_port[free_port].bus = bus;
}

esp_err_t board_io_i2c_bus_close(i2c_master_bus_handle_t bus)
{
    for (int port = 0; port < PORTS; port++) {
        if (bus && s_port[port].bus == bus) {
            esp_err_t error = i2c_del_master_bus(bus);
            s_port[port].bus = error == ESP_OK ? NULL : bus;
            return error;
        }
    }
    return ESP_ERR_NOT_FOUND;
}

esp_err_t board_io_i2c_note(i2c_master_bus_handle_t bus, esp_err_t error)
{
    if (error == ESP_ERR_TIMEOUT) {   /* a transaction another task has in flight fails once */
        i2c_master_bus_reset(bus);
    }
    return error;
}

#endif
