/* @req PLG-104
 *
 * The `i2c` capability's double, which is the capability over a mock bus.
 *
 * @double-uses-real plugin/caps/cap_i2c/cap_i2c.c
 *
 * cap_i2c.c is the grants, the limits and the handle table, and none of it touches hardware, so it is compiled
 * unchanged; this file is only the leaf it delegates to (i2c_backend.h): which bus indices the board exposes,
 * which addresses its own parts hold, and the devices that answer. Deterministic: no clock, no thread.
 * What it cannot see: clock stretching, a wedged bus, the i2c_master driver's own lock - i2c_backend_esp.c's.
 */
#include <string.h>

#include "cap_i2c.h"
#include "fakes.h"
#include "../../caps/cap_i2c/i2c_backend.h"

enum { DEVICES_MAX = 8, RESERVED_MAX = 8 };
typedef enum { NONE, SHT3X, REGISTERS } device_kind_t;

static struct {
    device_kind_t kind;
    uint8_t address;
    bool measured;              /* SHT3x: a measurement waits to be read */
    uint16_t raw_temperature, raw_humidity;
    uint8_t registers[256];
} s_devices[DEVICES_MAX];

static uint8_t s_bus_count = 1;
static uint8_t s_reserved[RESERVED_MAX] = {0x38};
static size_t s_reserved_count = 1;
static int32_t s_fail_next;
static int s_transfers, s_lock_depth;
static uint32_t s_last_timeout;

void fake_i2c_reset(void)
{
    memset(s_devices, 0, sizeof s_devices);
    s_bus_count = 1;
    s_reserved[0] = 0x38;
    s_reserved_count = 1;
    s_fail_next = 0;
    s_transfers = s_lock_depth = 0;
    s_last_timeout = 0;   /* open handles are the real table's and stay open, as on a panel */
}

void fake_i2c_expose(uint8_t bus_count, const uint8_t *reserved, size_t reserved_count)
{
    s_bus_count = bus_count;
    s_reserved_count = reserved_count < RESERVED_MAX ? reserved_count : RESERVED_MAX;
    if (reserved) memcpy(s_reserved, reserved, s_reserved_count);
}

static int device_slot(uint8_t address)
{
    for (int slot = 0; slot < DEVICES_MAX; slot++) {
        if (s_devices[slot].kind != NONE && s_devices[slot].address == address) return slot;
    }
    for (int slot = 0; slot < DEVICES_MAX; slot++) {
        if (s_devices[slot].kind == NONE) return slot;
    }
    return -1;
}

void fake_i2c_add_climate_sensor(uint8_t address, int16_t temperature_hundredths, uint16_t humidity_hundredths)
{
    int slot = device_slot(address);
    if (slot < 0) return;
    s_devices[slot].kind = SHT3X;
    s_devices[slot].address = address;
    s_devices[slot].measured = false;
    /* The datasheet's conversion, inverted: T = -45 + 175 * raw / 65535, RH = 100 * raw / 65535. */
    s_devices[slot].raw_temperature = (uint16_t) (((int32_t) temperature_hundredths + 4500) * 65535 / 17500);
    s_devices[slot].raw_humidity = (uint16_t) ((uint32_t) humidity_hundredths * 65535u / 10000u);
}

void fake_i2c_add_registers(uint8_t address)
{
    int slot = device_slot(address);
    if (slot < 0) return;
    memset(&s_devices[slot], 0, sizeof s_devices[slot]);
    s_devices[slot].kind = REGISTERS;
    s_devices[slot].address = address;
}

uint8_t fake_i2c_register(uint8_t address, uint8_t register_index)
{
    int slot = device_slot(address);
    return slot >= 0 && s_devices[slot].kind == REGISTERS ? s_devices[slot].registers[register_index] : 0;
}

void fake_i2c_fail_next(int32_t code) { s_fail_next = code; }
int fake_i2c_transfers(void) { return s_transfers; }
uint32_t fake_i2c_last_timeout(void) { return s_last_timeout; }
int fake_i2c_lock_depth(void) { return s_lock_depth; }

/* Sensirion's CRC-8: polynomial 0x31, initial 0xFF. */
static uint8_t crc8(const uint8_t *bytes, size_t length)
{
    uint8_t crc = 0xFF;
    for (size_t index = 0; index < length; index++) {
        crc ^= bytes[index];
        for (int bit = 0; bit < 8; bit++) crc = (uint8_t) (crc & 0x80 ? (crc << 1) ^ 0x31 : crc << 1);
    }
    return crc;
}

static void put_word(uint8_t *out, uint16_t word)
{
    out[0] = (uint8_t) (word >> 8);
    out[1] = (uint8_t) word;
    out[2] = crc8(out, 2);
}

static int32_t sht3x(int slot, const uint8_t *write, size_t write_length, uint8_t *read, size_t read_length)
{
    if (write_length == 2 && write[0] == 0x24 && write[1] == 0x00) s_devices[slot].measured = true;
    else if (write_length) return CAP_I2C_ERR_NACK;   /* a command this model does not know */
    if (!read_length) return 0;
    if (!s_devices[slot].measured) return CAP_I2C_ERR_NACK;
    uint8_t frame[6];
    put_word(frame, s_devices[slot].raw_temperature);
    put_word(frame + 3, s_devices[slot].raw_humidity);
    memcpy(read, frame, read_length < sizeof frame ? read_length : sizeof frame);
    if (read_length > sizeof frame) memset(read + sizeof frame, 0xFF, read_length - sizeof frame);
    s_devices[slot].measured = false;
    return 0;
}

static int32_t registers(int slot, const uint8_t *write, size_t write_length, uint8_t *read, size_t read_length)
{
    uint8_t *file = s_devices[slot].registers;
    uint8_t first = write_length ? write[0] : 0;
    for (size_t index = 1; index < write_length; index++) file[(uint8_t) (first + index - 1)] = write[index];
    for (size_t index = 0; index < read_length; index++) read[index] = file[(uint8_t) (first + index)];
    return 0;
}

static bool bus_exposed(uint8_t bus) { return bus < s_bus_count; }

static bool address_reserved(uint8_t bus, uint8_t address)
{
    (void) bus;
    return memchr(s_reserved, address, s_reserved_count) != NULL;
}

static int32_t transfer(uint8_t bus, uint8_t address, const uint8_t *write, size_t write_length, uint8_t *read,
                        size_t read_length, uint32_t timeout_ms)
{
    s_transfers++;
    s_last_timeout = timeout_ms;
    int32_t failed = s_fail_next;
    s_fail_next = 0;
    if (failed) return failed;
    int slot = device_slot(address);
    if (!bus_exposed(bus) || slot < 0 || s_devices[slot].kind == NONE) return CAP_I2C_ERR_NACK;
    return s_devices[slot].kind == SHT3X ? sht3x(slot, write, write_length, read, read_length)
                                         : registers(slot, write, write_length, read, read_length);
}

static int32_t probe(uint8_t bus, uint8_t address, uint32_t timeout_ms)
{
    s_transfers++;
    s_last_timeout = timeout_ms;
    int32_t failed = s_fail_next;
    s_fail_next = 0;
    if (failed) return failed;
    int slot = device_slot(address);
    return bus_exposed(bus) && slot >= 0 && s_devices[slot].kind != NONE ? 0 : CAP_I2C_ERR_NACK;
}

static void lock(void) { s_lock_depth++; }
static void unlock(void) { s_lock_depth--; }

const cap_i2c_backend_t *cap_i2c_platform(void)
{
    static const cap_i2c_backend_t backend = {bus_exposed, address_reserved, transfer, probe, lock, unlock};
    return &backend;
}
