/*
 * The reliable I2C scan (HW-80): one suspected pair, open drain on the internal
 * pull-ups only - a line is pulled low or released, never driven high. Each line
 * is measured first, the clock follows the measured rise, every address that
 * answers is asked three times, and what has an identity is read back. The
 * record says what was measured; what it means is the server's call.
 */
/* @req HW-80 begin */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "board_fp.h"
#include "panel_map.h"
#include "board_io.h"
#include "board_io_expander_map.h"
#include "i2c_ranked.h"
#include "logic.h"
#include "probe.h"

#define HIGH_THRESHOLD_MILLIVOLTS          2300   /* 0.7 x 3.3 V */
#define LOW_MILLIVOLTS           400
#define TOUCH_WAIT_MS          60000
#define INTERRUPT_WATCH_MS       500
#define RISE_CAP_US     1000
#define STRETCH_CAP_US 10000
#define HALF_FLOOR_US     50   /* 10 kHz */
#define HALF_CEIL_US     500   /* 1 kHz */
#define REPEATS            3
#define PLAUSIBLE_MAX      8
#define RUN_MAX            4
#define KEPT_MAX          16

typedef probe_i2c_bus_t bus_t;

typedef struct {
    int millivolts, idle, rise_us;
} line_t;

static void release_to_pull(int gpio)
{
    probe_i2c_pads(gpio, -1);   /* @req HW-8: before the line can be pulled low */
    gpio_set_level(gpio, 1);
    gpio_config_t config = {.pin_bit_mask = 1ULL << gpio, .mode = GPIO_MODE_INPUT_OUTPUT_OD,
                         .pull_up_en = GPIO_PULLUP_ENABLE};
    gpio_config(&config);
    gpio_set_level(gpio, 1);
}

/* A released line reaching a logic high within `cap_us`; the time it took, or -1. */
static int rise_within(int gpio, int cap_us)
{
    for (int waited = 0; waited <= cap_us; waited++) {
        if (gpio_get_level(gpio)) {
            return waited;
        }
        esp_rom_delay_us(1);
    }
    return -1;
}

static bool up(bus_t *bus, int gpio, int cap_us)
{
    gpio_set_level(gpio, 1);
    bus->failed |= rise_within(gpio, cap_us) < 0;
    return !bus->failed;
}

static void down(int gpio)
{
    gpio_set_level(gpio, 0);
}

static void half(const bus_t *bus)
{
    esp_rom_delay_us((uint32_t) bus->half_us);
}

static void start(bus_t *bus)
{
    up(bus, bus->sda, RISE_CAP_US);
    up(bus, bus->scl, STRETCH_CAP_US);
    half(bus);
    down(bus->sda);
    half(bus);
    down(bus->scl);
    half(bus);
}

static void stop(bus_t *bus)
{
    down(bus->sda);
    half(bus);
    up(bus, bus->scl, STRETCH_CAP_US);
    half(bus);
    up(bus, bus->sda, RISE_CAP_US);
    half(bus);
}

/* One clock with SDA released or pulled; returns SDA as sampled while SCL is high. */
static int clock_bit(bus_t *bus, int bit)
{
    if (bit) {
        gpio_set_level(bus->sda, 1);
    } else {
        down(bus->sda);
    }
    half(bus);
    up(bus, bus->scl, STRETCH_CAP_US);
    int sampled = gpio_get_level(bus->sda);
    half(bus);
    down(bus->scl);
    return sampled;
}

/* A byte out; true when it was acknowledged. A released 1 that reads 0 is someone else's. */
static bool write_byte(bus_t *bus, uint8_t value)
{
    for (int bit = 7; bit >= 0 && !bus->failed; bit--) {
        int want = value >> bit & 1;
        bus->failed |= clock_bit(bus, want) != want && want;
    }
    return !bus->failed && clock_bit(bus, 1) == 0;
}

static uint8_t read_byte(bus_t *bus, bool more)
{
    uint8_t value = 0;
    for (int bit = 0; bit < 8; bit++) {
        value = (uint8_t) (value << 1 | clock_bit(bus, 1));
    }
    clock_bit(bus, more ? 0 : 1);
    return value;
}

static bool answers(bus_t *bus, uint8_t address)
{
    bus->probes++;
    start(bus);
    bool acknowledged = write_byte(bus, (uint8_t) (address << 1));
    stop(bus);
    return acknowledged && !bus->failed;
}

/* `count` bytes from `register_bytes` (none, one or two pointer bytes); false when any part went unacknowledged. */
static bool read_registers(bus_t *bus, uint8_t address, const uint8_t *register_bytes, int register_length, uint8_t *out,
                           int count)
{
    bool ok = true;
    bus->reads++;
    if (register_length > 0) {
        start(bus);
        ok = write_byte(bus, (uint8_t) (address << 1));
        for (int index = 0; ok && index < register_length; index++) {
            ok = write_byte(bus, register_bytes[index]);
        }
    }
    start(bus);
    ok = ok && write_byte(bus, (uint8_t) (address << 1 | 1));
    for (int index = 0; ok && index < count; index++) {
        out[index] = read_byte(bus, index + 1 < count);
    }
    stop(bus);
    return ok && !bus->failed;
}

/* Id bytes: the CST816 family's from board_io (0xB6 read on one board, 0xB4/0xB5 datasheet only), ES8311's and M5PM1's from their datasheets, the
 * X-Powers PMICs' (AXP2101, AXP192, AXP202) from vendor drivers (PWR-12); any other answer stays unidentified. */
static bool expected_id(uint8_t address, uint8_t byte)
{
#if BOARD_IO_M5_EXPANDERS
    if (address == BOARD_IO_M5PM1_ADDRESS) {
        return byte == BOARD_IO_M5PM1_IDENTITY;
    }
#endif
    return address == 0x15 ? board_io_cst816_variant(byte) != 0 : address == 0x34 || address == 0x35 ? byte == 0x4A || byte == 0x03 || byte == 0x41
           : address == 0x18 && byte == 0x83;
}

/* A part's id register (board_io's table): a GT911-family product id board_io knows, the one-byte ids a byte expected_id knows. */
static bool register_identity(bus_t *bus, uint8_t address, char *text)
{
    uint8_t answer[4] = {0};
    const board_io_chip_id_t *id = board_io_chip_id_for(address);
    if (!id || !read_registers(bus, address, id->register_bytes, id->register_length, answer, id->length)) {
        return false;
    }
    bool sensible = id->text ? board_io_gt911_product(answer) > 0 : expected_id(address, answer[0]);
    if (sensible) {
        board_io_chip_id_format(id, answer, text);
    }
    return sensible;
}

/* The AW9523's id register holds its identity value (board_io's map). */
static bool aw9523(bus_t *bus, uint8_t address)
{
    const board_io_expander_map_t *map = board_io_expander_map_of(BOARD_IO_EXPANDER_AW9523);
    const uint8_t id_register = (uint8_t) map->identity_register;
    uint8_t answer = 0;
    return address >= 0x58 && address <= 0x5B && read_registers(bus, address, &id_register, 1, &answer, 1)
           && answer == map->identity_value;
}

static const char *chip_name(board_io_expander_kind_t kind)
{
    return board_io_expander_layout_of(kind)->name;
}

/* Registers `first`.. read `width` at a time (a PCA9554 never moves its pointer, a TCA9555 only within a pair). */
static bool read_each(bus_t *bus, uint8_t address, uint8_t first, int width, uint8_t *out, int count)
{
    bool ok = true;
    for (int at = 0; ok && at < count; at += width) {
        uint8_t pointer = (uint8_t) (first + at);
        ok = read_registers(bus, address, &pointer, 1, out + at, width);
    }
    return ok;
}

/* PCA/TCA9554 at its power-on defaults: output 0xFF, polarity 0x00, configuration 0xFF. */
static bool pca9554_defaults(bus_t *bus, uint8_t address)
{
    uint8_t answer[3] = {0};
    bool range = (address >= 0x20 && address <= 0x27) || (address >= 0x38 && address <= 0x3F);
    return range && read_each(bus, address, board_io_expander_layout_of(BOARD_IO_EXPANDER_TCA9554)->output_register, 1, answer, 3)
           && answer[0] == 0xFF && answer[1] == 0x00 && answer[2] == 0xFF;
}

/* @req HW-84. TCA9555/XL95xx at its defaults: outputs 0xFF 0xFF, polarity 0x00 0x00, configuration 0xFF 0xFF. */
static bool tca9555_defaults(bus_t *bus, uint8_t address)
{
    static const uint8_t DEFAULTS[6] = {0xFF, 0xFF, 0x00, 0x00, 0xFF, 0xFF};
    uint8_t answer[6] = {0};
    return address >= 0x20 && address <= 0x27 && read_each(bus, address, board_io_expander_layout_of(BOARD_IO_EXPANDER_XL9535)->output_register, 2, answer, 6)
           && !memcmp(answer, DEFAULTS, sizeof DEFAULTS);
}

/* @req HW-161. MCP23017 (0x20-0x27) after a reset, DS20001952D table 3-3: IODIRA/B 0xFF, then IPOL, GPINTEN, DEFVAL, INTCON and both
 * IOCON 0x00, read in A/B pairs. A TCA9555 or PCAL6416A at its defaults reads 0xFF at 0x02 (its output latch); a PCA9554 is named first. */
static bool mcp23017_defaults(bus_t *bus, uint8_t address)
{
    static const uint8_t DEFAULTS[12] = {0xFF, 0xFF};
    const board_io_expander_layout_t *layout = board_io_expander_layout_of(BOARD_IO_EXPANDER_MCP23017);
    uint8_t answer[12] = {0};
    return layout && address >= 0x20 && address <= 0x27
           && read_each(bus, address, layout->direction_register, 2, answer, (int) sizeof answer) && !memcmp(answer, DEFAULTS, sizeof DEFAULTS);
}

/* @req HW-84. PI4IOE5V6408 (0x43, 0x44): its Device ID and Control register reads manufacturer 101, firmware 000. */
static bool diodes_expander(bus_t *bus, uint8_t address)
{
    static const uint8_t ID_REGISTER = BOARD_IO_DIODES_ID_REGISTER;
    uint8_t answer = 0;
    return (address == 0x43 || address == 0x44) && read_registers(bus, address, &ID_REGISTER, 1, &answer, 1)
           && board_io_diodes_identity(answer);
}

/* @req HW-84. The expander a register read confirms at `address`, or NULL; the 16-bit part is asked first. Only after
 * expander.go: the defaults reads write pointer bytes. */
static const char *expander_name(bus_t *bus, uint8_t address)
{
    return aw9523(bus, address) ? chip_name(BOARD_IO_EXPANDER_AW9523) : diodes_expander(bus, address) ? chip_name(BOARD_IO_EXPANDER_PI4IOE5V6408)
           : tca9555_defaults(bus, address) ? chip_name(BOARD_IO_EXPANDER_XL9535)
           : pca9554_defaults(bus, address) ? chip_name(BOARD_IO_EXPANDER_TCA9554)
           : mcp23017_defaults(bus, address) ? chip_name(BOARD_IO_EXPANDER_MCP23017) : NULL;
}

/* A PCF8574 drives its port from any written byte and a CH422G takes it as its mode: no pointer byte to these until a board is selected. */
static bool pointer_unproven(uint8_t address)
{
    return (address >= 0x20 && address <= 0x27) || (address >= 0x38 && address <= 0x3F);
}

/* What the identity read says about `address`, or NULL; no pointer byte goes to a part that may lack one (DEC-142). */
static const char *identity(bus_t *bus, uint8_t address, char *text, char register_text[8])
{
    register_text[0] = '\0';
    if (pointer_unproven(address)) {
        return NULL;
    }
    if (register_identity(bus, address, text)) {
        snprintf(register_text, 8, "%.7s", text);
        return text;
    }
    return aw9523(bus, address) ? chip_name(BOARD_IO_EXPANDER_AW9523) : diodes_expander(bus, address) ? chip_name(BOARD_IO_EXPANDER_PI4IOE5V6408) : NULL;
}

/* The line under the internal pull-up, and its rise from a released low. */
static void measure_line(int gpio, line_t *out)
{
    const bfp_hal_t *hal = probe_pin_hal();
    bool moved = false;
    out->idle = hal->read_pull(hal->ctx, gpio, true, &moved);
    out->millivolts = hal->read_millivolts(hal->ctx, gpio, true, false);
    release_to_pull(gpio);
    down(gpio);
    esp_rom_delay_us(20);
    gpio_set_level(gpio, 1);
    out->rise_us = rise_within(gpio, RISE_CAP_US);
}

/* Nine clocks and a STOP for a device left mid-byte holding SDA. */
static void recover(bus_t *bus)
{
    for (int clock = 0; clock < 9 && !gpio_get_level(bus->sda); clock++) {
        down(bus->scl);
        half(bus);
        up(bus, bus->scl, STRETCH_CAP_US);
        half(bus);
    }
    stop(bus);
}

/* Low at idle: a digital 0 that the ADC, where there is one, puts near ground. */
static bool held_low(const line_t *line)
{
    return line->idle == 0 && line->millivolts < LOW_MILLIVOLTS;
}

/* Released, yet below a logic high under the pull-up: a clamp into an unpowered part, or a divider. */
static bool clamped(const line_t *line)
{
    return line->millivolts >= 0 && line->millivolts < HIGH_THRESHOLD_MILLIVOLTS;
}

/* SCL is never held by a device left mid-byte, so both lines low is a clamp, not a stuck bus. */
static const char *low_kind(const line_t *sda, const line_t *scl, const char *outcome)
{
    if (!outcome || (strcmp(outcome, "stuck_low") && strcmp(outcome, "clamped"))) {
        return NULL;
    }
    bool partial = (sda->millivolts >= LOW_MILLIVOLTS && clamped(sda)) || (scl->millivolts >= LOW_MILLIVOLTS && clamped(scl));
    if (partial || (sda->idle == 0 && scl->idle == 0)) {
        return "clamp";
    }
    return sda->idle == 0 && sda->millivolts < LOW_MILLIVOLTS ? "stuck" : "unknown";
}

/* Why the lines refuse a scan, or NULL. A stuck-low SDA acknowledges every address. */
static const char *lines_refuse(bus_t *bus, line_t *sda, line_t *scl, bool *recovered)
{
    measure_line(bus->sda, sda);
    measure_line(bus->scl, scl);
    if (held_low(sda) && !held_low(scl)) {
        recover(bus);
        *recovered = gpio_get_level(bus->sda) == 1;
        if (*recovered) {
            measure_line(bus->sda, sda);
        }
    }
    if ((held_low(sda) && !*recovered) || held_low(scl)) {
        return "stuck_low";
    }
    if (clamped(sda) || clamped(scl)) {
        return "clamped";
    }
    return (sda->rise_us < 0 || scl->rise_us < 0) ? "no_rise" : NULL;
}

/* Every address 0x08-0x77 once; each that answered, twice more. */
static int scan(bus_t *bus, uint8_t *kept)
{
    int count = 0;
    for (int address = 0x08; address <= 0x77 && !bus->failed; address++) {
        bool every = answers(bus, (uint8_t) address);
        for (int repeat = 1; every && repeat < REPEATS; repeat++) {
            every = answers(bus, (uint8_t) address);
        }
        if (every && count < KEPT_MAX + 1) {
            kept[count++] = (uint8_t) address;
        }
    }
    return count;
}

/* @req HW-148. START and the address byte alone for each listed address; true at the first ACK. */
static bool short_answers(bus_t *bus, const uint8_t *list, int count)
{
    for (int index = 0; index < count && !bus->failed; index++) {
        if (answers(bus, list[index])) {
            return true;
        }
    }
    return false;
}

typedef struct {
    const uint8_t *list;   /* the short list asked, NULL when none was */
    int  listed;
    bool silent;           /* nothing on it answered */
} first_pass_t;

/* @req HW-148. The short list the options ask for: the server's, else the compiled one. */
static first_pass_t first_pass(bus_t *bus, const probe_i2c_scan_options_t *options)
{
    first_pass_t pass = {0};
    if (options && options->mode == PROBE_I2C_SHORT) {
        bool given = options->short_count > 0;
        pass.list = given ? options->short_list : I2C_RANKED;
        pass.listed = given ? options->short_count : I2C_RANKED_COUNT;
        pass.silent = !short_answers(bus, pass.list, pass.listed);
    }
    return pass;
}

static bool kept_has(const uint8_t *kept, int count, uint8_t address)
{
    for (int index = 0; index < count; index++) {
        if (kept[index] == address) {
            return true;
        }
    }
    return false;
}

/* The CH422G answers at all its addresses at once; other parts may share the bus. */
static bool ch422g(const uint8_t *kept, int count)
{
    bool every = true;
    for (int index = 0; index < BOARD_IO_CH422G_ADDRESS_COUNT; index++) {
        every = every && kept_has(kept, count, board_io_ch422g_address(index));
    }
    return every;
}

/* Above the bound, or a run of neighbours: a dense bus, or a line answering for nobody (told apart by KEPT_MAX). */
static bool implausible(const uint8_t *kept, int count)
{
    int run = 1;
    for (int index = 1; index < count && run < RUN_MAX; index++) {
        run = kept[index] == kept[index - 1] + 1 ? run + 1 : 1;
    }
    return count > PLAUSIBLE_MAX || run >= RUN_MAX;
}

/* @req HW-148. The record's phase (short: nobody answered the list, short_full, full), the list asked and the address bytes sent. */
static void pass_json(const char *pass, const uint8_t *list, int count, int probes, char *json, size_t size)
{
    int used = snprintf(json, size, "\"phase\":\"%s\",", pass);
    if (list) {
        used += snprintf(json + used, size - (size_t) used, "\"short\":\"");
        for (int index = 0; index < count; index++) {
            used += snprintf(json + used, size - (size_t) used, "%s%02x", index ? "," : "", list[index]);
        }
        used += snprintf(json + used, size - (size_t) used, "\",");
    }
    snprintf(json + used, size - (size_t) used, "\"probes\":%d,", probes);
}

static void report(const bus_t *bus, const line_t *sda, const line_t *scl, const char *outcome, bool recovered,
                   const char *found, const char *first, const char *asked, int ms)
{
    const char *low = low_kind(sda, scl, outcome);
    probe_emitf("{\"t\":\"i2cscan\",\"sda\":%d,\"scl\":%d,\"outcome\":\"%s\",%s%s%s\"sda_mv\":%d,\"scl_mv\":%d,"
                "\"sda_rise_us\":%d,\"scl_rise_us\":%d,\"recovered\":%s,\"half_us\":%d,\"hz\":%d,%s%s%s\"ms\":%d}",
                bus->sda, bus->scl, outcome, low ? "\"low\":\"" : "", low ? low : "", low ? "\"," : "", sda->millivolts,
                scl->millivolts, sda->rise_us, scl->rise_us, recovered ? "true" : "false", bus->half_us,
                bus->half_us ? 500000 / bus->half_us : 0, found, first, asked, ms);
}

static bool ch422g_address(uint8_t address)
{
    for (int index = 0; index < BOARD_IO_CH422G_ADDRESS_COUNT; index++) {
        if (address == board_io_ch422g_address(index)) {
            return true;
        }
    }
    return false;
}

static const char *skip_reason(bool grouped, uint8_t address)
{
    return grouped ? "address_group" : pointer_unproven(address) ? "no_pointer_proven" : "no_id_register";
}

/* Appends `"0xNN":"value"` to the body of a JSON object, or just `"0xNN"` to an array's when `value` is NULL. */
static void add_listed(char *json, size_t size, uint8_t address, const char *value)
{
    size_t used = strlen(json);
    snprintf(json + used, size - used, value ? "%s\"0x%02X\":\"%s\"" : "%s\"0x%02X\"", used ? "," : "", address, value);
}

/* `"0xNN":"ok|none|skipped"` into `outcomes`; a read never tried (`outcome` NULL) says why in `reasons`. */
static void add_read_outcome(char outcomes[136], char reasons[200], uint8_t address, const char *outcome, bool grouped)
{
    add_listed(outcomes, 136, address, outcome ? outcome : "skipped");
    if (!outcome) {
        add_listed(reasons, 200, address, skip_reason(grouped, address));
    }
}

/* A bare one-byte read (no pointer written) of the AHT20's status at 0x38; the byte is evidence, not an identity. */
static void bare_status(bus_t *bus, uint8_t address, bool known, char *json, size_t size)
{
    uint8_t status = 0;
    if (address == 0x38 && !known && read_registers(bus, address, NULL, 0, &status, 1)) {
        snprintf(json, size, "\"bare\":{\"0x38\":\"%02x\"},", status);   /* AHT20 datasheet status word: not verified */
    }
}

/* The addresses as `"confirmed"`, `"acked_only"`, `"id_read"` (ok, none, skipped) and `"id_why"`, each kept one into `out`. */
static void found_json(bus_t *bus, const uint8_t *kept, int count, char *json, size_t size, probe_i2c_found_t *out)
{
    char confirmed[160] = "", acked[96] = "", outcomes[136] = "", reasons[200] = "", bare[32] = "", text[24], register_text[8];
    bool chip = ch422g(kept, count);
    for (int index = 0; index < count; index++) {
        uint8_t at = kept[index];
        bool grouped = chip && ch422g_address(at);
        int reads_before = bus->reads;
        const char *name = grouped ? "CH422G" : identity(bus, at, text, register_text);
        bool tried = bus->reads != reads_before;
        bare_status(bus, at, grouped || name, bare, sizeof bare);
        register_text[0] = grouped ? '\0' : register_text[0];
        add_listed(name ? confirmed : acked, name ? sizeof confirmed : sizeof acked, at, name);
        add_read_outcome(outcomes, reasons, at, tried ? (name ? "ok" : "none") : NULL, grouped);
        if (index < PROBE_I2C_FOUND_MAX) {
            out->address[index] = kept[index];
            memcpy(out->identity[index], register_text, sizeof register_text);
        }
    }
    out->count = count < PROBE_I2C_FOUND_MAX ? count : PROBE_I2C_FOUND_MAX;
    int used = snprintf(json, size, "\"confirmed\":{%s},\"acked_only\":[%s],", confirmed, acked);
    if (count > 0) {
        snprintf(json + used, size - (size_t) used, "%s\"id_read\":{%s},%s%s%s", bare, outcomes,
                 reasons[0] ? "\"id_why\":{" : "", reasons, reasons[0] ? "}," : "");
    }
}

/* `"seen":["0xNN",...],` for an implausible bus; nothing above KEPT_MAX, where a line acknowledging every address is the likelier cause. */
static void seen_json(const uint8_t *kept, int count, char *json, size_t size)
{
    char list[KEPT_MAX * 7] = "";
    for (int index = 0; index < count && count <= KEPT_MAX; index++) {
        add_listed(list, sizeof list, kept[index], NULL);
    }
    if (list[0]) {
        snprintf(json, size, "\"seen\":[%s],", list);
    }
}

/* Level changes on an INT candidate while the finger is held, polled every 20 us with a tick's yield each 10 ms. */
static int interrupt_edges(int gpio)
{
    gpio_config_t input = {.pin_bit_mask = 1ULL << gpio, .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE};
    gpio_config(&input);
    int last = gpio_get_level(gpio), edges = 0;
    for (int millisecond = 0; millisecond < INTERRUPT_WATCH_MS; millisecond++) {
        for (int poll = 0; poll < 50; poll++) {
            int level = gpio_get_level(gpio);
            edges += level != last;
            last = level;
            esp_rom_delay_us(20);
        }
        if (millisecond % 10 == 9) {
            vTaskDelay(1);
        }
    }
    probe_release_one(gpio);
    return edges;
}

/* The touch ask and the INT watch as the record's `"touch":...,` fields; nothing without options. */
static void ask_touch(const probe_i2c_scan_options_t *options, char *json, size_t size)
{
    json[0] = '\0';
    if (!options || !options->touch) {
        return;
    }
    static const probe_option_t TOUCHING[] = {
        {"ready", "I am touching it now"},
        {"skip",  "Skip this"},
    };
    int answer = probe_ask("i2c.touch", "Press and HOLD a finger on the screen, keep it there for about five seconds, "
                           "then let go", PROBE_UI_BUTTONS, TOUCHING, 2, TOUCH_WAIT_MS);
    const char *touch = answer == 0 ? "held" : answer == 1 ? "skipped" : "timeout";
    int used = snprintf(json, size, "\"touch\":\"%s\",", touch);
    if (options->interrupt_gpio >= 0 && answer == 0) {
        snprintf(json + used, size - (size_t) used, "\"int\":%d,\"int_edges\":%d,\"int_watch_ms\":%d,",
                 options->interrupt_gpio, interrupt_edges(options->interrupt_gpio), INTERRUPT_WATCH_MS);
    }
}

/* Half a clock from the slower line's rise: five rises, 50-500 us. */
static int half_period(const line_t *sda, const line_t *scl)
{
    int slower = sda->rise_us > scl->rise_us ? sda->rise_us : scl->rise_us;
    return slower * 5 < HALF_FLOOR_US ? HALF_FLOOR_US : slower * 5 > HALF_CEIL_US ? HALF_CEIL_US : slower * 5;
}

/* @req HW-84. The scan's line checks and clock, for a caller that reads and writes registers. */
const char *probe_i2c_open(probe_i2c_bus_t *bus, int sda_gpio, int scl_gpio)
{
    line_t sda = {0}, scl = {0};
    bool recovered = false;
    *bus = (probe_i2c_bus_t) {.sda = sda_gpio, .scl = scl_gpio, .half_us = HALF_FLOOR_US};
    if (probe_pin_is_dangerous(sda_gpio) || probe_pin_is_dangerous(scl_gpio) || sda_gpio == scl_gpio) {
        return "reserved or held";
    }
    const char *refused = lines_refuse(bus, &sda, &scl, &recovered);
    bus->half_us = refused ? bus->half_us : half_period(&sda, &scl);
    if (refused) {
        probe_i2c_close(bus);
    }
    return refused;
}

bool probe_i2c_read(probe_i2c_bus_t *bus, uint8_t address, int register_byte, uint8_t *out, int count)
{
    uint8_t pointer = (uint8_t) register_byte;
    return read_registers(bus, address, &pointer, register_byte < 0 ? 0 : 1, out, count);
}

bool probe_i2c_write(probe_i2c_bus_t *bus, uint8_t address, const uint8_t *bytes, int count)
{
    start(bus);
    bool ok = write_byte(bus, (uint8_t) (address << 1));
    for (int index = 0; ok && index < count; index++) {
        ok = write_byte(bus, bytes[index]);
    }
    stop(bus);
    return ok && !bus->failed;
}

bool probe_i2c_answers(probe_i2c_bus_t *bus, uint8_t address)
{
    return answers(bus, address);
}

const char *probe_i2c_expander(probe_i2c_bus_t *bus, uint8_t address)
{
    return expander_name(bus, address);
}

void probe_i2c_close(probe_i2c_bus_t *bus)
{
    probe_release_one(bus->sda);
    probe_release_one(bus->scl);
}

void probe_i2c_scan(int sda_gpio, int scl_gpio, const probe_i2c_scan_options_t *options, probe_i2c_found_t *found)
{
    char asked[96], json[700] = "", pass[130] = "";
    ask_touch(options, asked, sizeof asked);
    TickType_t began = xTaskGetTickCount();
    bus_t bus = {.sda = sda_gpio, .scl = scl_gpio, .half_us = HALF_FLOOR_US};
    line_t sda = {0}, scl = {0};
    bool recovered = false;
    uint8_t kept[KEPT_MAX + 1];
    *found = (probe_i2c_found_t) {0};
    const char *outcome = lines_refuse(&bus, &sda, &scl, &recovered);
    if (!outcome) {
        bus.half_us = half_period(&sda, &scl);
        first_pass_t first = first_pass(&bus, options);
        int count = first.silent ? 0 : scan(&bus, kept);
        found->short_only = first.silent && !bus.failed;
        if (options && options->mode != PROBE_I2C_PLAIN) {
            pass_json(found->short_only ? "short" : first.list ? "short_full" : "full", first.list, first.listed, bus.probes,
                      pass, sizeof pass);
        }
        outcome = bus.failed ? "contention" : implausible(kept, count) ? "implausible" : "ok";
        if (!strcmp(outcome, "ok")) {
            found_json(&bus, kept, count, json, sizeof json, found);
        } else if (!strcmp(outcome, "implausible")) {
            seen_json(kept, count, json, sizeof json);
        }
    }
    found->outcome = outcome;
    probe_i2c_close(&bus);
    report(&bus, &sda, &scl, outcome, recovered, json, pass, asked, (int) ((xTaskGetTickCount() - began) * portTICK_PERIOD_MS));
}

/* Why a scan may not touch these pins, or NULL. */
static const char *scan_refused(int sda_gpio, int scl_gpio, int interrupt_gpio)
{
    const char *skipped = probe_i2c_skip_reason(sda_gpio, scl_gpio);
    if (skipped) {
        return skipped;
    }
    bool interrupt_bad = interrupt_gpio >= 0 && (probe_pin_is_dangerous(interrupt_gpio) || interrupt_gpio == sda_gpio
                                                 || interrupt_gpio == scl_gpio);
    return probe_panel_is_up() || probe_pin_is_dangerous(sda_gpio) || probe_pin_is_dangerous(scl_gpio)
                   || sda_gpio == scl_gpio || probe_safe_mode() || interrupt_bad
               ? "a pin is reserved or held, the two are one, int is one of them, a panel is up, or safe mode"
               : NULL;
}

int probe_i2c_scan_pair(int sda_gpio, int scl_gpio)
{
    const char *refused = scan_refused(sda_gpio, scl_gpio, -1);
    if (refused) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"i2cscan refused: %s\",\"sda\":%d,\"scl\":%d}", refused, sda_gpio,
                    scl_gpio);
        return -1;
    }
    probe_i2c_found_t found;
    probe_i2c_scan(sda_gpio, scl_gpio, NULL, &found);
    return strcmp(found.outcome, "ok") ? -1 : found.count;
}

static bool option_int(const char *word, const char *key, int *out)
{
    size_t length = strlen(key);
    char *end = NULL;
    if (strncmp(word, key, length)) {
        return false;
    }
    long value = strtol(word + length, &end, 10);
    if (end == word + length || *end) {
        return false;
    }
    *out = (int) value;
    return true;
}

/* @req HW-148. `addrs=5d,14,...`: up to 16 distinct hex addresses in 0x08-0x77, kept in the order given. */
static bool option_addresses(const char *word, probe_i2c_scan_options_t *options)
{
    if (strncmp(word, "addrs=", 6)) {
        return false;
    }
    for (const char *at = word + 6; *at;) {
        char *end = NULL;
        long value = strtol(at, &end, 16);
        if (end == at || value < 0x08 || value > 0x77 || (*end && *end != ',')) {
            return false;
        }
        bool repeated = false;
        for (int index = 0; index < options->short_count; index++) {
            repeated = repeated || options->short_list[index] == value;
        }
        if (!repeated && options->short_count >= PROBE_I2C_SHORT_MAX) {
            return false;
        }
        if (!repeated) {
            options->short_list[options->short_count++] = (uint8_t) value;
        }
        at = *end ? end + 1 : end;
    }
    return options->short_count > 0;
}

typedef struct {
    int sda, scl, touch, full, count;
} scan_words_t;

/* The command's words into `out` and `options`; false for a word it does not know. */
static bool read_words(char *words, scan_words_t *out, probe_i2c_scan_options_t *options)
{
    int words_read = 0;
    bool usable = true;
    *out = (scan_words_t) {.sda = -1, .scl = -1};
    for (char *word = strtok(words, " "); word; word = strtok(NULL, " "), words_read++) {
        int *position = words_read == 0 ? &out->sda : words_read == 1 ? &out->scl : NULL;
        usable = usable && (position ? option_int(word, "", position)
                                     : option_int(word, "touch=", &out->touch) || option_int(word, "int=", &options->interrupt_gpio)
                                           || option_int(word, "full=", &out->full) || option_addresses(word, options));
    }
    out->count = words_read;
    return usable;
}

static bool words_in_range(const scan_words_t *read, const probe_i2c_scan_options_t *options)
{
    return read->count >= 2 && read->touch >= 0 && read->touch <= 1 && read->full >= 0 && read->full <= 1
           && !(read->full && options->short_count);
}

void probe_i2c_scan_command(char *words)
{
    probe_i2c_scan_options_t options = {.interrupt_gpio = -1};
    scan_words_t read;
    if (!read_words(words, &read, &options) || !words_in_range(&read, &options)) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"usage: i2cscan <sda> <scl> [touch=1] [int=G] [addrs=HEX,...|full=1]\"}");
        return;
    }
    options.touch = read.touch == 1;
    options.mode = read.full ? PROBE_I2C_FULL : PROBE_I2C_SHORT;
    int sda = read.sda, scl = read.scl;
    const char *refused = scan_refused(sda, scl, options.interrupt_gpio);
    if (refused) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"i2cscan refused: %s\",\"sda\":%d,\"scl\":%d}", refused, sda, scl);
        return;
    }
    probe_i2c_found_t found;
    probe_i2c_scan(sda, scl, &options, &found);
}
/* @req end */
