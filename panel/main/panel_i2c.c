/* The panel's I2C buses, one per SDA/SCL pair, on the ports the chip has. @req HW-48 */
#if __has_include("driver/i2c_master.h")   /* empty on the host tier */
#include "panel_i2c.h"

#include "soc/soc_caps.h"

#ifdef SOC_HP_I2C_NUM
#define PORTS SOC_HP_I2C_NUM   /* the P4 and C6 count an LP port in SOC_I2C_NUM that needs the LP core */
#else
#define PORTS SOC_I2C_NUM
#endif
static struct { i2c_master_bus_handle_t bus; uint8_t sda, scl; } s_port[PORTS];   /* pins + 1; ports fill in order */

i2c_master_bus_handle_t panel_i2c_bus(int sda, int scl)
{
    int p = 0;
    for (; p < PORTS && s_port[p].bus; p++) {
        if (s_port[p].sda == sda + 1 && s_port[p].scl == scl + 1) {
            return s_port[p].bus;
        }
    }
    const i2c_master_bus_config_t bc = {.i2c_port = p, .sda_io_num = sda, .scl_io_num = scl,
                                        .clk_source = I2C_CLK_SRC_DEFAULT, .flags.enable_internal_pullup = true};
    i2c_master_bus_handle_t bus = NULL;
    if (p == PORTS || i2c_new_master_bus(&bc, &bus) != ESP_OK) {
        return NULL;
    }
    s_port[p].sda = (uint8_t) (sda + 1);
    s_port[p].scl = (uint8_t) (scl + 1);
    return s_port[p].bus = bus;
}

esp_err_t panel_i2c_note(i2c_master_bus_handle_t bus, esp_err_t err)
{
    if (err == ESP_ERR_TIMEOUT) {   /* a transaction another task has in flight fails once */
        i2c_master_bus_reset(bus);
    }
    return err;
}

#endif
