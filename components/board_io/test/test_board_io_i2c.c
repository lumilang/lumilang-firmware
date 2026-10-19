/* @req HW-48
 * The bus layer against a fake i2c_master driver: one bus per pin pair, ports handed out in order, none past the chip's
 * high-power count, a timeout resets the bus and nothing else does.
 *
 *     for hp in 1 2; do cc -Wall -Wextra -Werror -DTEST_HP=$hp -o test_board_io_i2c test_board_io_i2c.c ../board_io_i2c.c \
 *        -Ii2c_stub -I../include -I../../../plugin/host/shim && ./test_board_io_i2c; done
 */
#include <stdio.h>

#include "board_io_i2c.h"
#include "soc/soc_caps.h"


static struct i2c_bus { int port; } s_bus[4];
static int s_open[4], s_resets, s_created;

esp_err_t i2c_new_master_bus(const i2c_master_bus_config_t *cfg, i2c_master_bus_handle_t *bus)
{
    if (cfg->i2c_port < 0 || cfg->i2c_port >= SOC_I2C_NUM || s_open[cfg->i2c_port]) {
        return ESP_ERR_INVALID_STATE;
    }
    s_open[cfg->i2c_port] = 1;
    s_bus[cfg->i2c_port].port = cfg->i2c_port;
    s_created++;
    *bus = &s_bus[cfg->i2c_port];
    return ESP_OK;
}
esp_err_t i2c_del_master_bus(i2c_master_bus_handle_t bus)   // namecheck: ok ESP-IDF's name
{
    s_open[((struct i2c_bus *) bus)->port] = 0;
    return ESP_OK;
}
esp_err_t i2c_master_bus_reset(i2c_master_bus_handle_t bus) { (void) bus; s_resets++; return ESP_OK; }

static int fails, checks;
static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("FAIL: %s\n", what);
    }
}

int main(void)
{
    i2c_master_bus_handle_t first = board_io_i2c_bus(39, 38);
    ok(first && s_created == 1, "the first ask opens a bus");
    ok(board_io_i2c_bus(39, 38) == first && s_created == 1, "the same pair is the same bus, opened once");
    ok(board_io_i2c_bus(38, 39) != first, "swapped pins are another bus");
    int want = TEST_HP;
    ok(s_created == (want > 2 ? 2 : want) && !s_open[TEST_HP], "ports open in order and stop at the high-power count");
    ok(board_io_i2c_bus(1, 2) == NULL && !s_open[TEST_HP], "a chip with no free port gets NULL, not the low-power port");
    ok(board_io_i2c_bus(39, 41) != first, "the same SDA with another SCL is not the bus");
    ok(board_io_i2c_bus(39, 38) == first, "an open pair still answers when the ports are full");
    ok(board_io_i2c_note(first, ESP_OK) == ESP_OK && board_io_i2c_note(first, ESP_FAIL) == ESP_FAIL && s_resets == 0,
       "success and a NACK leave the bus alone");
    ok(board_io_i2c_note(first, ESP_ERR_TIMEOUT) == ESP_ERR_TIMEOUT && s_resets == 1, "a timeout resets the bus and is passed on");
    /* @req HW-152: a closed bus frees its port for the next pair, and the pairs above it keep theirs. */
    i2c_master_bus_handle_t other = board_io_i2c_bus(38, 39);
    ok(board_io_i2c_bus_close(first) == ESP_OK && !s_open[0], "a closed bus gives its port back");
    ok(board_io_i2c_bus_close(first) == ESP_ERR_NOT_FOUND, "a bus closed twice is not found");
    if (TEST_HP > 1) {
        ok(board_io_i2c_bus(38, 39) == other, "a pair above the hole still answers with its own bus");
        ok(board_io_i2c_bus(5, 6) != NULL && s_open[0], "the freed port is the next pair's");
    } else {
        ok(board_io_i2c_bus(5, 6) != NULL && s_open[0], "the freed port is the next pair's");
    }
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
