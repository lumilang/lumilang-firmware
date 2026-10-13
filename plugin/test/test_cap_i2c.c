/* @req PLG-104
 *
 * cap_i2c.c, unchanged, over the mock bus in fake_cap_i2c.c: every refusal is a code and is made before the bus is
 * touched, the limits hold, a closed handle stays closed, and an owner's handles all close at once.
 *
 *     cc -Wall -Wextra -Werror -o test_cap_i2c test_cap_i2c.c ../caps/cap_i2c/cap_i2c.c \
 *        ../host/fakes/fake_cap_i2c.c -I../caps/cap_i2c/include -I../host/fakes -I../host/shim
 */
#include <stdio.h>
#include <string.h>

#include "cap_i2c.h"
#include "fakes.h"

static int fails, checks;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

/* What plugc writes into plugin_set.c for a set whose sensor plugin declares hardware.i2c. */
const cap_i2c_grant_t i2c_grants[] = {{"sensor", 0, 3, {0x44, 0x50, 0x38}}};   /* 0x38: a board part holds it */
const size_t i2c_grant_count = 1;

static void grants_and_opening(void)
{
    const cap_i2c_grant_t *grant = cap_i2c_grant_for("sensor");
    ok(grant && grant->address_count == 3, "a compiled grant is found by plugin id");
    ok(cap_i2c_grant_for("other") == NULL && cap_i2c_grant_for(NULL) == NULL, "no grant for an id without one");
    ok(cap_i2c_open(NULL) == CAP_I2C_ERR_DENIED, "no grant is DENIED, not a crash");
    cap_i2c_grant_t wrong_bus = *grant;
    wrong_bus.bus = 1;
    ok(cap_i2c_open(&wrong_bus) == CAP_I2C_ERR_NO_BUS, "a bus the board does not expose is refused");
    cap_i2c_grant_t general_call = *grant;
    general_call.addresses[0] = 0x00;
    ok(cap_i2c_open(&general_call) == CAP_I2C_ERR_ARGUMENT, "an address outside 0x08..0x77 is refused at open");
    cap_i2c_grant_t empty = *grant;
    empty.address_count = 0;
    ok(cap_i2c_open(&empty) == CAP_I2C_ERR_DENIED, "a grant of no address reaches nothing");
    int32_t handles[CAP_I2C_HANDLES_MAX];
    for (size_t index = 0; index < CAP_I2C_HANDLES_MAX; index++) handles[index] = cap_i2c_open(grant);
    ok(handles[0] > 0 && handles[CAP_I2C_HANDLES_MAX - 1] > 0, "four handles open");
    ok(cap_i2c_open(grant) == CAP_I2C_ERR_FULL, "the fifth is FULL");
    ok(cap_i2c_owned(handles[0], "sensor") && !cap_i2c_owned(handles[0], "other") && !cap_i2c_owned(handles[0], NULL),
       "a handle is owned by the grant it was opened under");
    ok(cap_i2c_close_owner("sensor") == CAP_I2C_HANDLES_MAX, "closing the owner closes all four");
    ok(cap_i2c_close(handles[0]) == CAP_I2C_ERR_HANDLE, "a closed handle is refused");
    int32_t again = cap_i2c_open(grant);
    ok(again > 0 && again != handles[0] && cap_i2c_write(handles[0], 0x44, (const uint8_t *) "x", 1, 5) ==
                                               CAP_I2C_ERR_HANDLE,
       "a slot's next handle differs, so the stale one never reaches the new owner");
    cap_i2c_close(again);
    ok(fake_i2c_lock_depth() == 0, "every lock of the handle table was released");
}

static void reading_the_climate_sensor(void)
{
    fake_i2c_add_climate_sensor(0x44, 2341, 4520);
    fake_i2c_add_registers(0x38);   /* the board's own sensor answers too, and scan must not report it */
    int32_t handle = cap_i2c_open(cap_i2c_grant_for("sensor"));
    uint8_t found[4];
    ok(cap_i2c_scan(handle, found, sizeof found) == 1 && found[0] == 0x44, "scan finds the granted sensor");
    const uint8_t measure[] = {0x24, 0x00};
    uint8_t frame[6];
    ok(cap_i2c_read(handle, 0x44, frame, 6, 10) == CAP_I2C_ERR_NACK, "a read before a measurement NACKs, as an SHT3x");
    ok(cap_i2c_write(handle, 0x44, measure, 2, 10) == 2, "the measure command is written");
    ok(cap_i2c_read(handle, 0x44, frame, 6, 10) == 6, "six bytes come back");
    int32_t temperature_hundredths = -4500 + 17500 * ((frame[0] << 8) | frame[1]) / 65535;
    ok(temperature_hundredths >= 2339 && temperature_hundredths <= 2341, "the temperature decodes back to 23.4 C");
    cap_i2c_close(handle);
}

static void refusals_before_the_bus(void)
{
    fake_i2c_add_registers(0x50);
    int32_t handle = cap_i2c_open(cap_i2c_grant_for("sensor"));
    uint8_t reply[CAP_I2C_TRANSFER_MAX + 1] = {0};
    int before = fake_i2c_transfers();
    ok(cap_i2c_write(handle, 0x51, (const uint8_t *) "\x01", 1, 5) == CAP_I2C_ERR_DENIED, "an ungranted address");
    ok(cap_i2c_read(handle, 0x38, reply, 1, 5) == CAP_I2C_ERR_DENIED, "a granted address a board part holds");
    ok(cap_i2c_read(handle, 0x50, reply, CAP_I2C_TRANSFER_MAX + 1, 5) == CAP_I2C_ERR_SIZE, "65 bytes is SIZE");
    ok(cap_i2c_write_read(handle, 0x50, NULL, 0, NULL, 0, 5) == CAP_I2C_ERR_ARGUMENT, "an empty transfer");
    ok(cap_i2c_write(handle, 0x50, NULL, 3, 5) == CAP_I2C_ERR_ARGUMENT, "a NULL buffer with a length");
    ok(fake_i2c_transfers() == before, "none of those reached the bus");
    const uint8_t page[] = {0x10, 'a', 'b', 'c'};
    ok(cap_i2c_write(handle, 0x50, page, 4, 1000) == 4 && fake_i2c_last_timeout() == CAP_I2C_TIMEOUT_MAX_MS,
       "a 1000 ms timeout is clamped to 25");
    ok(cap_i2c_write_read(handle, 0x50, page, 1, reply, 3, 0) == 3 && !memcmp(reply, "abc", 3) &&
           fake_i2c_last_timeout() == 1,
       "write-read reads back what was written; a 0 ms timeout is 1");
    fake_i2c_fail_next(CAP_I2C_ERR_TIMEOUT);
    ok(cap_i2c_read(handle, 0x50, reply, 1, 5) == CAP_I2C_ERR_TIMEOUT, "a bus timeout is a code");
    ok(!strcmp(cap_i2c_error_name(CAP_I2C_ERR_DENIED), "denied") && !strcmp(cap_i2c_error_name(-99), "unknown") &&
           !strcmp(cap_i2c_error_name(3), "ok"),
       "every code has a name");
    cap_i2c_close(handle);
}

int main(void)
{
    fake_i2c_reset();
    grants_and_opening();
    reading_the_climate_sensor();
    refusals_before_the_bus();
    printf("test_cap_i2c: %d/%d checks passed\n", checks - fails, checks);
    return fails ? 1 : 0;
}
