/* A bit-level I2C bus for the scan tests (HW-80): one device on the truth's touch
 * pair, driven by the probe's own pin writes. Lines are wired-AND of the probe and
 * the device, rise only after T.i2c_rise_us from a released low, and only where a
 * pull-up exists (the truth's or the internal one). Only truths with T.i2c_model
 * use it, so no other run changes. */
#include <string.h>

#include "sim.h"

typedef enum { BUS_IDLE, BUS_ADDRESS, BUS_WRITE, BUS_READ } phase_t;

static struct {
    phase_t phase;
    int bits, shift, pointer_bytes, read_index, pass, scl_rises;
    bool selected, reading, ack_bit, device_low, master_ack;
    uint8_t pointer[2];
    uint64_t released_at[64], scl_held_until;
    bool was_low[64];
    int last_sda, last_scl;
} s_bus;

static bool modelled(int gpio)
{
    return T.i2c_model && (gpio == T.t_sda || gpio == T.t_scl);
}

static bool master_low(int gpio)
{
    return g_gpio.mode[gpio] != GM_INPUT && g_gpio.out[gpio] == 0;
}

static bool pulled_up(int gpio)
{
    return g_gpio.pull[gpio] == GP_UP || (world_role(gpio) == PR_I2C && world_rail_on());
}

/* The line as the pad reads it, now. */
int i2cbus_level(int gpio)
{
    if (!modelled(gpio)) {
        return -1;
    }
    if (gpio == T.t_sda && (T.i2c_stuck_sda || s_bus.scl_rises < T.i2c_hold_clocks)) {
        return 0;
    }
    bool held = master_low(gpio) || (gpio == T.t_sda && s_bus.device_low)
                || (gpio == T.t_scl && sim_now_us() < s_bus.scl_held_until);
    bool rise_done = sim_now_us() >= s_bus.released_at[gpio] + (uint64_t) T.i2c_rise_us;
    return !held && rise_done && pulled_up(gpio);
}

/* Register `pointer` of the truth's chip, as its identity read returns it. */
static uint8_t register_byte(int index)
{
    int register_address = s_bus.pointer_bytes == 2 ? s_bus.pointer[0] << 8 | s_bus.pointer[1] : s_bus.pointer[0];
    const char *chip = T.t_chip ? T.t_chip : "";
    if (!strcmp(chip, "GT911") && register_address == 0x8140) return (uint8_t) "9110"[index & 3];
    if (!strcmp(chip, "CST816") && register_address == 0xA7) return 0xB5;
    if (!strcmp(chip, "FT6236") && register_address == 0xA8) return 0x11;
    if (!strcmp(chip, "AW9523") && register_address == 0x10) return 0x23;
    if (!strcmp(chip, "PCA9554")) return register_address + index == 2 ? 0x00 : 0xFF;   /* power-on defaults */
    return 0xFF;
}

static bool device_answers(int address)
{
    bool ch422g = T.t_chip && !strcmp(T.t_chip, "CH422G")
                  && (address == 0x23 || address == 0x24 || address == 0x26 || address == 0x38);
    bool here = T.i2c_any_address || address == T.t_addr || ch422g;
    return here && world_rail_on() && !(T.i2c_flaky && s_bus.pass > 0 && address == T.t_addr);
}

/* SCL rose: sample what the device or probe put on SDA. */
static void scl_rose(int sda)
{
    if (s_bus.ack_bit) {
        s_bus.master_ack = sda == 0;
        return;
    }
    if (s_bus.phase == BUS_ADDRESS || s_bus.phase == BUS_WRITE) {
        s_bus.shift = (s_bus.shift << 1 | sda) & 0xFF;
    }
    s_bus.bits++;
}

/* The device's next bit on SDA while reading. */
static void put_read_bit(void)
{
    uint8_t value = register_byte(s_bus.read_index);
    s_bus.device_low = !(value >> (7 - s_bus.bits) & 1);
}

static void byte_done(void)
{
    if (s_bus.phase == BUS_ADDRESS) {
        int address = s_bus.shift >> 1;
        s_bus.reading = s_bus.shift & 1;
        s_bus.selected = device_answers(address);
        s_bus.pass += address == T.t_addr && !s_bus.reading;
        s_bus.pointer_bytes = s_bus.reading ? s_bus.pointer_bytes : 0;
    } else if (s_bus.phase == BUS_WRITE && s_bus.pointer_bytes < 2) {
        s_bus.pointer[s_bus.pointer_bytes++] = (uint8_t) s_bus.shift;
    }
    s_bus.device_low = s_bus.selected && s_bus.phase != BUS_READ;
    s_bus.ack_bit = true;
}

/* SCL fell: the device moves to its next bit, acknowledges, or stretches. */
static void scl_fell(void)
{
    if (s_bus.ack_bit) {
        bool was_address = s_bus.phase == BUS_ADDRESS;
        s_bus.ack_bit = false;
        s_bus.device_low = false;
        s_bus.bits = 0;
        s_bus.read_index += s_bus.phase == BUS_READ;
        bool refused_more = s_bus.phase == BUS_READ && !s_bus.master_ack;
        s_bus.phase = !s_bus.selected || refused_more ? BUS_IDLE : s_bus.reading ? BUS_READ : BUS_WRITE;
        s_bus.scl_held_until = was_address && s_bus.selected ? sim_now_us() + (uint64_t) T.i2c_stretch_us : 0;
    } else if (s_bus.bits == 8) {
        byte_done();
        return;
    }
    if (s_bus.phase == BUS_READ && !s_bus.ack_bit && s_bus.bits < 8) {
        put_read_bit();
    }
}

/* SDA moved while SCL was high: a STOP when it rose, a (repeated) START when it fell. */
static void start_or_stop(int sda)
{
    s_bus.phase = sda ? BUS_IDLE : BUS_ADDRESS;
    s_bus.bits = s_bus.shift = 0;
    s_bus.ack_bit = s_bus.device_low = false;
    s_bus.read_index = sda ? 0 : s_bus.read_index;
}

static void scl_changed(int sda, int scl)
{
    if (scl) {
        scl_rose(sda);
    } else {
        scl_fell();
    }
}

void i2cbus_written(int gpio)
{
    if (!modelled(gpio)) {
        return;
    }
    if (s_bus.was_low[gpio] && !master_low(gpio)) {
        s_bus.released_at[gpio] = sim_now_us();      /* the RC rise starts now */
    }
    s_bus.was_low[gpio] = master_low(gpio);
    int sda = !master_low(T.t_sda) && !s_bus.device_low, scl = !master_low(T.t_scl);
    s_bus.scl_rises += gpio == T.t_scl && scl && !s_bus.last_scl;
    if (gpio == T.t_sda && scl && s_bus.last_sda != sda) {
        start_or_stop(sda);
    } else if (gpio == T.t_scl && s_bus.phase != BUS_IDLE && scl != s_bus.last_scl) {
        scl_changed(sda, scl);
    }
    s_bus.last_sda = !master_low(T.t_sda) && !s_bus.device_low;
    s_bus.last_scl = scl;
}

void i2cbus_reset(void)
{
    memset(&s_bus, 0, sizeof s_bus);
    s_bus.last_sda = s_bus.last_scl = 1;
}
