/* @req HW-48
 * The bus layer against a fake i2c_master driver: one bus per pin pair, ports handed out in order, none past the chip's
 * high-power count, a lease counted and the last release closing the bus, a timeout resets the bus and nothing else does.
 *
 *     for hp in 1 2; do cc -Wall -Wextra -Werror -pthread -DESP_PLATFORM -DTEST_HP=$hp -o test_board_io_i2c test_board_io_i2c.c ../board_io_i2c.c \
 *        -Ii2c_stub -I../include -I../../../plugin/host/shim && ./test_board_io_i2c; done
 */
#include <stdio.h>

#include "board_io_i2c.h"
#include "soc/soc_caps.h"


static struct i2c_bus { int port; } s_bus[4];
static int s_open[4], s_resets, s_created, s_glitch[4];

esp_err_t i2c_new_master_bus(const i2c_master_bus_config_t *cfg, i2c_master_bus_handle_t *bus)
{
    if (cfg->i2c_port < 0 || cfg->i2c_port >= SOC_I2C_NUM || s_open[cfg->i2c_port]) {
        return ESP_ERR_INVALID_STATE;
    }
    s_open[cfg->i2c_port] = 1;
    s_glitch[cfg->i2c_port] = cfg->glitch_ignore_cnt;
    s_bus[cfg->i2c_port].port = cfg->i2c_port;
    s_created++;
    *bus = &s_bus[cfg->i2c_port];
    return ESP_OK;
}
static int s_devices_attached;   /* the IDF driver refuses to delete a bus a device is on */
esp_err_t i2c_del_master_bus(i2c_master_bus_handle_t bus)   // namecheck: ok ESP-IDF's name
{
    if (s_devices_attached) {
        return ESP_ERR_INVALID_STATE;
    }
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

static void lease_counting(void)
{
    /* @req HW-159: a lease is counted; only the last release closes, and a bus with a device on it stays open, unleased. */
    int created = s_created;   /* the pair is gone again after this block, so the counts below start over */
    i2c_master_bus_handle_t shared = board_io_i2c_lease(20, 21, BOARD_IO_I2C_UNFILTERED);
    ok(shared && board_io_i2c_lease(20, 21, BOARD_IO_I2C_UNFILTERED) == shared && s_created == created + 1, "two leases of a pair are one bus");
    ok(board_io_i2c_release(shared) == ESP_OK && s_open[((struct i2c_bus *) shared)->port], "the first release leaves the bus to the other holder");
    s_devices_attached = 1;
    ok(board_io_i2c_release(shared) == ESP_ERR_INVALID_STATE && s_open[((struct i2c_bus *) shared)->port], "a bus with a device on it is not closed");
    ok(board_io_i2c_release(shared) == ESP_ERR_INVALID_STATE, "a release with no lease held is refused");
    ok(board_io_i2c_lease(20, 21, BOARD_IO_I2C_UNFILTERED) == shared && s_created == created + 1, "the unleased bus still answers its pair");
    s_devices_attached = 0;
    ok(board_io_i2c_release(shared) == ESP_OK && !s_open[((struct i2c_bus *) shared)->port], "the last release closes it");
    ok(board_io_i2c_release(NULL) == ESP_ERR_NOT_FOUND, "no bus is not one of ours");
}

static void pulse_filter(void)
{
    /* @req HW-159: the opener's glitch filter reaches the driver and a later lease cannot change it. */
    i2c_master_bus_handle_t filtered = board_io_i2c_lease(30, 31, 7);
    int port = ((struct i2c_bus *) filtered)->port;
    ok(filtered && s_glitch[port] == 7, "the opener's glitch filter is the driver's");
    ok(board_io_i2c_lease(30, 31, BOARD_IO_I2C_UNFILTERED) == filtered && s_glitch[port] == 7, "a later lease leaves the filter as opened");
    board_io_i2c_release(filtered);
    board_io_i2c_release(filtered);
    i2c_master_bus_handle_t plain = board_io_i2c_lease(30, 31, BOARD_IO_I2C_UNFILTERED);
    ok(plain && s_glitch[((struct i2c_bus *) plain)->port] == 0, "a bus opened unfiltered has no filter");
    board_io_i2c_release(plain);
}

static void port_reuse(i2c_master_bus_handle_t first);

static void port_order(void)
{
    s_created = 0;
    i2c_master_bus_handle_t first = board_io_i2c_lease(39, 38, BOARD_IO_I2C_UNFILTERED);
    ok(first && s_created == 1, "the first ask opens a bus");
    ok(board_io_i2c_lease(39, 38, BOARD_IO_I2C_UNFILTERED) == first && s_created == 1, "the same pair is the same bus, opened once");
    ok(board_io_i2c_lease(38, 39, BOARD_IO_I2C_UNFILTERED) != first, "swapped pins are another bus");
    int want = TEST_HP;
    ok(s_created == (want > 2 ? 2 : want) && !s_open[TEST_HP], "ports open in order and stop at the high-power count");
    ok(board_io_i2c_lease(1, 2, BOARD_IO_I2C_UNFILTERED) == NULL && !s_open[TEST_HP], "a chip with no free port gets NULL, not the low-power port");
    ok(board_io_i2c_lease(39, 41, BOARD_IO_I2C_UNFILTERED) != first, "the same SDA with another SCL is not the bus");
    ok(board_io_i2c_lease(39, 38, BOARD_IO_I2C_UNFILTERED) == first, "an open pair still answers when the ports are full");
    ok(board_io_i2c_note(first, ESP_OK) == ESP_OK && board_io_i2c_note(first, ESP_FAIL) == ESP_FAIL && s_resets == 0,
       "success and a NACK leave the bus alone");
    ok(board_io_i2c_note(first, ESP_ERR_TIMEOUT) == ESP_ERR_TIMEOUT && s_resets == 1, "a timeout resets the bus and is passed on");
    /* @req HW-152: a closed bus frees its port for the next pair, and the pairs above it keep theirs. */
    port_reuse(first);
}

static void port_reuse(i2c_master_bus_handle_t first)
{
    i2c_master_bus_handle_t other = board_io_i2c_lease(38, 39, BOARD_IO_I2C_UNFILTERED);
    ok(board_io_i2c_release(first) == ESP_OK && board_io_i2c_release(first) == ESP_OK && s_open[0], "a bus asked for three times stays open for two releases");
    ok(board_io_i2c_release(first) == ESP_OK && !s_open[0], "the third release closes it and gives its port back");
    ok(board_io_i2c_release(first) == ESP_ERR_NOT_FOUND, "a bus closed twice is not found");
    if (TEST_HP > 1) {
        ok(board_io_i2c_lease(38, 39, BOARD_IO_I2C_UNFILTERED) == other, "a pair above the hole still answers with its own bus");
        ok(board_io_i2c_lease(5, 6, BOARD_IO_I2C_UNFILTERED) != NULL && s_open[0], "the freed port is the next pair's");
    } else {
        ok(board_io_i2c_lease(5, 6, BOARD_IO_I2C_UNFILTERED) != NULL && s_open[0], "the freed port is the next pair's");
    }
}

int main(void)
{
    lease_counting();
    pulse_filter();
    port_order();
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
