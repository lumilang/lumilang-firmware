/* A board's I2C buses, one per SDA/SCL pair, on the ports the chip has, each leased and counted. @req HW-48 @req HW-159 */
#ifdef ESP_PLATFORM   /* empty off ESP-IDF; test_board_io_i2c.c defines it over test/i2c_stub/ */
#include "board_io_i2c.h"

#include <pthread.h>

#include "soc/soc_caps.h"

#ifdef SOC_HP_I2C_NUM
#define PORTS SOC_HP_I2C_NUM   /* the P4 and C6 count an LP port in SOC_I2C_NUM that needs the LP core */
#else
#define PORTS SOC_I2C_NUM
#endif
static struct { i2c_master_bus_handle_t bus; uint8_t sda, scl, leases; } s_port[PORTS];   /* pins + 1; ports fill in order */
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;   /* the table, and a port claimed in it: tasks on two cores may lease at once */

i2c_master_bus_handle_t board_io_i2c_lease(int sda, int scl, uint8_t ignored_pulse_clocks)
{
    i2c_master_bus_handle_t bus = NULL;
    pthread_mutex_lock(&s_lock);
    int free_port = PORTS;
    for (int port = 0; port < PORTS && !bus; port++) {
        if (!s_port[port].bus) {
            free_port = port < free_port ? port : free_port;
        } else if (s_port[port].sda == sda + 1 && s_port[port].scl == scl + 1) {
            s_port[port].leases++;
            bus = s_port[port].bus;
        }
    }
    const i2c_master_bus_config_t config = {.i2c_port = free_port, .sda_io_num = sda, .scl_io_num = scl,
                                            .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = ignored_pulse_clocks,
                                            .flags.enable_internal_pullup = true};
    if (!bus && free_port < PORTS && i2c_new_master_bus(&config, &bus) == ESP_OK) {
        s_port[free_port].sda = (uint8_t) (sda + 1);
        s_port[free_port].scl = (uint8_t) (scl + 1);
        s_port[free_port].leases = 1;
        s_port[free_port].bus = bus;
    }
    pthread_mutex_unlock(&s_lock);
    return bus;
}

esp_err_t board_io_i2c_release(i2c_master_bus_handle_t bus)
{
    esp_err_t error = ESP_ERR_NOT_FOUND;
    pthread_mutex_lock(&s_lock);
    for (int port = 0; bus && port < PORTS; port++) {
        if (s_port[port].bus != bus) {
            continue;
        }
        error = s_port[port].leases ? ESP_OK : ESP_ERR_INVALID_STATE;
        if (error == ESP_OK && --s_port[port].leases == 0) {
            error = i2c_del_master_bus(bus);   /* refused while a device is attached: the bus stays, unleased, for the next ask */
            s_port[port].bus = error == ESP_OK ? NULL : bus;
        }
    }
    pthread_mutex_unlock(&s_lock);
    return error;
}

esp_err_t board_io_i2c_note(i2c_master_bus_handle_t bus, esp_err_t error)
{
    if (error == ESP_ERR_TIMEOUT) {   /* a transaction another task has in flight fails once */
        i2c_master_bus_reset(bus);
    }
    return error;
}

#endif
