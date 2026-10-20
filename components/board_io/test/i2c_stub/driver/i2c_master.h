#pragma once
/* Just what board_io_i2c.c uses of ESP-IDF's i2c_master.h; test_board_io_i2c.c supplies the functions. */
#include "esp_err.h"

typedef struct i2c_bus *i2c_master_bus_handle_t;
typedef enum { I2C_CLK_SRC_DEFAULT } i2c_clock_source_t;
typedef struct {
    int i2c_port, sda_io_num, scl_io_num;
    unsigned char glitch_ignore_cnt;
    i2c_clock_source_t clk_source;
    struct { unsigned enable_internal_pullup : 1; } flags;
} i2c_master_bus_config_t;

esp_err_t i2c_new_master_bus(const i2c_master_bus_config_t *cfg, i2c_master_bus_handle_t *bus);
esp_err_t i2c_master_bus_reset(i2c_master_bus_handle_t bus);
esp_err_t i2c_del_master_bus(i2c_master_bus_handle_t bus);
