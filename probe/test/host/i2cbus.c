/* A bit-level I2C bus (HW-80) on every truth's touch pair, driven by the probe's own pin writes: wired-AND lines
 * that rise T.i2c_rise_us after a release where a pull-up exists. T.i2c_model marks the scan-only truths. Beside
 * the touch part, an IO expander (HW-84) and a touch part held in reset until a strap (HW-85). */
#include <string.h>

#include "sim.h"

typedef enum { BUS_IDLE, BUS_ADDRESS, BUS_WRITE, BUS_READ } phase_t;

static struct {
    phase_t phase;
    int bits, shift, pointer_bytes, read_index, pass, scl_rises, address, written;
    bool selected, reading, ack_bit, device_low, master_ack;
    uint8_t pointer[2];
    uint64_t released_at[64], scl_held_until;
    bool was_low[64];
    int last_sda, last_scl;
    /* @req HW-84: the expander's registers (AW9523's id at 0x10), the CH422G's mode and outputs */
    uint8_t expander[0x20], ch422g_mode, ch422g_out;
    /* data bytes written after each address byte: what a part without a pointer register would take as its port */
    unsigned writes[128];
    /* @req HW-85: the address a reset latched (-1: held in reset), and RST as last seen */
    int strapped, reset_level;
} s_bus;

static bool modelled(int gpio)
{
    return (T.i2c_model || T.t_sda >= 0) && (gpio == T.t_sda || gpio == T.t_scl);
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

/* ---- the expander (HW-84) --------------------------------------------------------------------------- */

static bool expander_is(const char *chip)
{
    return T.expander_chip && !strcmp(T.expander_chip, chip);
}

static bool expander_at(int address)
{
    bool ch422g = expander_is("CH422G") && (address == 0x23 || address == 0x24 || address == 0x26 || address == 0x38);
    return ch422g || (T.expander_chip && address == T.expander_address);
}

/* Output and direction registers by chip; direction 1 is input on all of them but the PI4IOE5V6408's. */
static void expander_registers(int *output, int *direction)
{
    bool diodes = expander_is("PI4IOE5V6408"), banked = expander_is("MCP23017");   /* MCP23017 at IOCON.BANK 0 */
    *output = expander_is("PCA9554") ? 0x01 : diodes ? 0x05 : banked ? 0x14 : 0x02;
    *direction = expander_is("PCA9554") || diodes ? 0x03 : expander_is("AW9523") ? 0x04 : banked ? 0x00 : 0x06;
}

/* True when the chip drives `pin` as an output; its level into *level. */
static bool expander_output(int pin, int *level)
{
    if (expander_is("CH422G")) {
        *level = s_bus.ch422g_out >> pin & 1;
        return s_bus.ch422g_mode & 1;
    }
    int output, direction;
    expander_registers(&output, &direction);
    *level = s_bus.expander[output + pin / 8] >> pin % 8 & 1;
    if (expander_is("PI4IOE5V6408")) {   /* 1 is an output, unless its high-impedance bit floats it */
        return (s_bus.expander[0x03] >> pin & 1) && !(s_bus.expander[0x07] >> pin & 1);
    }
    return T.expander_chip && !(s_bus.expander[direction + pin / 8] >> pin % 8 & 1);
}

/* Where an undriven pin rests: the PI4IOE5V6408's pull as its registers set it, the MCP23017's GPPU, else the chip's pull-up. */
static int expander_rest(int pin)
{
    if (expander_is("MCP23017")) {
        return s_bus.expander[0x0C + pin / 8] >> pin % 8 & 1;
    }
    if (expander_is("PI4IOE5V6408")) {
        return (s_bus.expander[0x0B] >> pin & 1) && (s_bus.expander[0x0D] >> pin & 1);
    }
    return !expander_is("AW9523");
}

bool i2cbus_expander_drives(int pin, int level)
{
    int got = 0;
    return expander_output(pin, &got) && got == level;
}

/* What an input register reads for pins 8*port..: the chip's output, another part, or the pull-up. */
static uint8_t expander_inputs(int port)
{
    uint8_t value = 0;
    for (int bit = 0; bit < 8; bit++) {
        int pin = port * 8 + bit, level = 1;
        if (!expander_output(pin, &level)) {
            level = T.expander_driven >> pin & 1 ? (int) (T.expander_driven_levels >> pin & 1) : expander_rest(pin);
        }
        value |= (uint8_t) (level << bit);
    }
    return value;
}

/* The register a read's `index`th byte comes from: PCA9554 repeats, TCA9555 toggles in its pair, AW9523 and MCP23017 count. */
static int expander_pointer(int index)
{
    int first = s_bus.pointer[0];
    bool fixed = expander_is("PCA9554") || expander_is("PI4IOE5V6408");
    return fixed ? first : expander_is("TCA9555") ? (index & 1 ? first ^ 1 : first) : first + index;
}

static uint8_t expander_read(int index)
{
    if (expander_is("CH422G")) {
        return s_bus.address == 0x26 ? expander_inputs(0) : 0xFF;
    }
    int at = expander_pointer(index) & 0x1F;
    bool diodes = expander_is("PI4IOE5V6408");
    bool banked = expander_is("MCP23017");
    bool input = expander_is("PCA9554") ? at == 0 : diodes ? at == 0x0F : banked ? at == 0x12 || at == 0x13 : at <= 1;
    return input ? expander_inputs(diodes ? 0 : banked ? at - 0x12 : at) : s_bus.expander[at];
}

static void expander_write(uint8_t value)
{
    if (expander_is("CH422G")) {
        s_bus.ch422g_mode = s_bus.address == 0x24 ? value : s_bus.ch422g_mode;
        s_bus.ch422g_out = s_bus.address == 0x38 ? value : s_bus.ch422g_out;
    } else if (s_bus.written == 0) {
        s_bus.pointer[0] = value;
    } else {
        s_bus.expander[expander_pointer(s_bus.written - 1) & 0x1F] = value;
    }
    int level = 0;
    if (T.expander_latch_pin >= 0 && expander_output(T.expander_latch_pin, &level)) {
        simulated_board_reset();   /* the pin cut the board's own supply */
    }
}

static void expander_defaults(void)
{
    memset(s_bus.expander, 0, sizeof s_bus.expander);
    int output, direction;
    expander_registers(&output, &direction);
    int ports = expander_is("PCA9554") ? 1 : 2;
    memset(s_bus.expander + output, 0xFF, (size_t) ports);
    memset(s_bus.expander + direction, 0xFF, (size_t) ports);
    s_bus.expander[0x10] = expander_is("AW9523") ? 0x23 : 0;
    if (expander_is("PI4IOE5V6408")) {   /* Diodes DS40583 table 2: id 0xA2, all inputs on pull-downs, outputs floating */
        memset(s_bus.expander, 0, sizeof s_bus.expander);
        s_bus.expander[0x01] = 0xA2;
        s_bus.expander[0x07] = s_bus.expander[0x0B] = 0xFF;
    }
    if (expander_is("MCP23017")) {   /* DS20001952D table 3-3: IODIR 0xFF, every other register 0 */
        memset(s_bus.expander, 0, sizeof s_bus.expander);
        s_bus.expander[0x00] = s_bus.expander[0x01] = 0xFF;
    }
    s_bus.ch422g_mode = 0;
    s_bus.ch422g_out = 0xFF;
}

/* ---- the touch part --------------------------------------------------------------------------------- */

/* The AHT20's status word, which a bare read gets and a register read does not. */
static bool aht20_status(void)
{
    return T.t_chip && !strcmp(T.t_chip, "AHT20") && s_bus.pointer_bytes == 0;
}

/* Register `pointer` of the truth's chip, as its identity read returns it. */
static uint8_t register_byte(int index)
{
    if (expander_at(s_bus.address)) {
        return expander_read(index);
    }
    if (aht20_status()) {
        return 0x1C;   /* calibrated, idle */
    }
    int register_address = s_bus.pointer_bytes == 2 ? s_bus.pointer[0] << 8 | s_bus.pointer[1] : s_bus.pointer[0];
    const char *chip = T.t_chip ? T.t_chip : "";
    static const struct {
        const char *chip;
        int         register_address;
        uint8_t     value;
    } IDENTITIES[] = {{"CST816", 0xA7, 0xB5}, {"FT6236", 0xA8, 0x11}, {"AW9523", 0x10, 0x23}, {"M5PM1", 0x00, 0x50},
                      {"AXP192", 0x03, 0x03}, {"AXP202", 0x03, 0x41}, {"AXP2101", 0x03, 0x4A}};   /* @req PWR-12: the X-Powers IC type */
    if (!strcmp(chip, "GT911") && register_address == 0x8140) return (uint8_t) "9110"[index & 3];
    for (size_t entry = 0; entry < sizeof IDENTITIES / sizeof IDENTITIES[0]; entry++) {
        if (!strcmp(chip, IDENTITIES[entry].chip) && register_address == IDENTITIES[entry].register_address) return IDENTITIES[entry].value;
    }
    if (!strcmp(chip, "PCA9554")) return register_address == 2 ? 0x00 : 0xFF;   /* power-on defaults, no increment */
    return 0xFF;
}

/* The touch part's address now: as the truth says, or as its last reset strapped it (HW-85). */
static int touch_address(void)
{
    return T.touch_reset >= 0 ? s_bus.strapped : T.t_addr;
}

static bool also_answers(int address)
{
    for (int index = 0; index < T.i2c_also_count; index++) {
        if (T.i2c_also[index] == address) {
            return true;
        }
    }
    return false;
}

static bool device_answers(int address)
{
    bool ch422g = T.t_chip && !strcmp(T.t_chip, "CH422G")
                  && (address == 0x23 || address == 0x24 || address == 0x26 || address == 0x38);
    bool here = T.i2c_any_address || address == touch_address() || ch422g || also_answers(address);
    return expander_at(address) || (here && world_rail_on() && !(T.i2c_flaky && s_bus.pass > 0 && address == T.t_addr));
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
        s_bus.address = address;
        s_bus.written = 0;
        s_bus.pass += address == T.t_addr && !s_bus.reading;
        s_bus.pointer_bytes = s_bus.reading ? s_bus.pointer_bytes : 0;
    } else if (s_bus.phase == BUS_WRITE && expander_at(s_bus.address)) {
        s_bus.writes[s_bus.address & 0x7F]++;
        expander_write((uint8_t) s_bus.shift);
        s_bus.written++;
    } else if (s_bus.phase == BUS_WRITE && s_bus.pointer_bytes < 2) {
        s_bus.writes[s_bus.address & 0x7F]++;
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
    s_bus.pointer_bytes = sda ? 0 : s_bus.pointer_bytes;   /* a STOP forgets the pointer */
}

static void scl_changed(int sda, int scl)
{
    if (scl) {
        scl_rose(sda);
    } else {
        scl_fell();
    }
}

/* @req HW-85. RST held low keeps the part in reset; its rise latches INT's level as the address. */
static void reset_written(void)
{
    int level = g_gpio.mode[T.touch_reset] != GM_INPUT ? g_gpio.out[T.touch_reset] : 0;   /* a pull-down when released */
    if (level && !s_bus.reset_level) {
        int interrupt = T.t_int >= 0 && g_gpio.mode[T.t_int] != GM_INPUT ? g_gpio.out[T.t_int] : 0;
        s_bus.strapped = interrupt ? 0x14 : 0x5D;
    } else if (!level) {
        s_bus.strapped = -1;
    }
    s_bus.reset_level = level;
}

void i2cbus_written(int gpio)
{
    if (T.touch_reset >= 0 && gpio == T.touch_reset) {
        reset_written();
    }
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

unsigned i2cbus_writes(int address)
{
    unsigned total = 0;
    for (int at = 0; at < 128; at++) {
        total += address < 0 || at == address ? s_bus.writes[at] : 0;
    }
    return total;
}

void i2cbus_reset(void)
{
    memset(&s_bus, 0, sizeof s_bus);
    s_bus.last_sda = s_bus.last_scl = 1;
    s_bus.strapped = -1;
    expander_defaults();
}
