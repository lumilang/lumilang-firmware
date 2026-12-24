#pragma once
/* A fake battery chip behind i2c_part.h's calls: its registers read and written as the bus would, its traffic, the next
 * transfers that fail, and the time power_monitor_wait() was asked for. @req PWR-8 @req PWR-11 @req PWR-12 @req PWR-13 @req PWR-15 */
#include <stdio.h>
#include <string.h>

#include "power_monitor.h"

typedef struct chip {
    uint8_t registers[512];
    bool low_byte_first;
    bool words;                          /* a register is a word, not a byte with the next beside it */
    int failing, failing_writes;
    int reads, writes;
    uint32_t waited, waited_since_packet;
    int packets, short_gaps;            /* two packets under 66 us apart */
    char log[160];                       /* r<first>+<count> and w<index>=<value>, each packet */
    void (*settle)(struct chip *chip);   /* before a read: what the chip did meanwhile */
    void (*written)(struct chip *chip, uint8_t index, uint8_t value);
} chip_t;

static chip_t *s_chip;   /* the one whose clock power_monitor_wait() moves */
static int fails, checks;

static void ok(int condition, const char *what)
{
    checks++;
    if (!condition) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

/* Where a transfer that starts at register `first` finds its byte `at`. */
static uint8_t *register_byte(chip_t *chip, unsigned first, size_t at)
{
    return &chip->registers[(chip->words ? 2 * first : first) + at];
}

static void packet(chip_t *chip, const char *what)
{
    if (chip->packets && chip->waited_since_packet < 66) chip->short_gaps++;
    chip->packets++;
    chip->waited_since_packet = 0;
    strncat(chip->log, what, sizeof chip->log - strlen(chip->log) - 1);
}

void power_monitor_wait(uint32_t microseconds)
{
    s_chip->waited += microseconds;
    s_chip->waited_since_packet += microseconds;
}

bool i2c_part_transfer(void *part, const uint8_t *out, size_t out_size, uint8_t *in, size_t in_size)
{
    chip_t *chip = part;
    char what[24];
    if (in_size) {
        snprintf(what, sizeof what, "r%02x+%u ", out[0], (unsigned) in_size);
        packet(chip, what);
        chip->reads++;
        if (chip->failing > 0) {
            chip->failing--;
            return false;
        }
        if (chip->settle) chip->settle(chip);
        for (size_t at = 0; at < in_size; at++) in[at] = *register_byte(chip, out[0], at);
        return true;
    }
    if (chip->failing_writes > 0) {
        chip->failing_writes--;
        return false;
    }
    chip->writes++;
    for (size_t at = 1; at < out_size; at++) {
        snprintf(what, sizeof what, "w%02x=%02x ", (unsigned) (out[0] + at - 1), out[at]);
        packet(chip, what);
        *register_byte(chip, out[0], at - 1) = out[at];
        if (chip->written) chip->written(chip, (uint8_t) (out[0] + at - 1), out[at]);
    }
    return true;
}

bool i2c_part_write_byte(void *part, uint8_t index, uint8_t value)
{
    const uint8_t bytes[2] = { index, value };
    return i2c_part_transfer(part, bytes, sizeof bytes, NULL, 0);
}

bool i2c_part_read_word(void *part, uint8_t index, uint16_t *value)
{
    uint8_t bytes[2];
    if (!i2c_part_transfer(part, &index, 1, bytes, sizeof bytes)) return false;
    *value = (uint16_t) (((chip_t *) part)->low_byte_first ? bytes[1] << 8 | bytes[0] : bytes[0] << 8 | bytes[1]);
    return true;
}

bool i2c_part_write_word(void *part, uint8_t index, uint16_t value)
{
    const uint8_t high = (uint8_t) (value >> 8), low = (uint8_t) value;
    const uint8_t bytes[3] = { index, ((chip_t *) part)->low_byte_first ? low : high, ((chip_t *) part)->low_byte_first ? high : low };
    return i2c_part_transfer(part, bytes, sizeof bytes, NULL, 0);
}

static void put_word(chip_t *chip, uint8_t index, uint16_t value)
{
    *register_byte(chip, index, !chip->low_byte_first) = (uint8_t) value;
    *register_byte(chip, index, chip->low_byte_first) = (uint8_t) (value >> 8);
}

/* Opened as power_monitor_esp.c opens it. */
static bool opened(power_monitor_t *monitor, chip_t *chip, const power_chip_t *driver, const board_io_part_t *entry)
{
    s_chip = chip;
    *monitor = (power_monitor_t) { .part = chip, .entry = entry, .chip = driver };
    return driver->start(monitor);
}

/* up/power's batt for the monitor's reading, "" for none. */
static const char *battery_of(const power_monitor_t *monitor)
{
    static char json[POWER_REPORT_JSON_MAX];
    power_report_t report = { .charging = -1, .external = -1, .fault = -1 };
    power_monitor_report(monitor, &report);
    if (!power_report_json(&report, json, sizeof json)) return "too long";
    char *battery_member = strstr(json, "\"batt\":");
    if (battery_member) battery_member[strlen(battery_member) - 1] = '\0';   /* the report's own brace */
    return battery_member ? battery_member : "";
}
