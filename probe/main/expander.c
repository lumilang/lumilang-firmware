/*
 * The expander step (HW-84): one pin of an I2C IO expander switched briefly at the server's word, the board
 * re-read and scanned around it, and the pin put back. The chip is confirmed by what it reads before anything
 * is written, a pin something else drives is never driven, and a switch that never finished (the board reset:
 * a power latch) blacklists its pin for the session. Which pin to try is the server's call.
 */
/* @req HW-84 begin */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

#include "board_profiles.h"
#include "probe.h"

#define HOLD_DEFAULT_MS  200
#define HOLD_MIN_MS       50
#define HOLD_MAX_MS     1000
#define REREAD_MS         10
#define NAMESPACE   "probe"
#define KEY_SWITCH  "expsw"   /* the switch in flight, "0xAA:N" */
#define KEY_BLOCKED "expbl"   /* this session's blacklist, "0xAA:N,..." */
#define BLOCKED_TEXT 64       /* eight entries of "0x20:15," */

/* A register map: input, output and direction (1 = input, or 1 = output where `output_one`), a high-impedance
 * register (-1 none), and where inputs idle: `pull` +1 high, 0 unknown, -1 per the pull enable and select
 * registers (`pull_enable`, a 1 in `pull_select` an up). */
typedef struct {
    const char *name;
    int pins, input, output, direction;
    bool output_one;
    int high_z, pull, pull_enable, pull_select;
} chip_map_t;

static const chip_map_t CHIPS[] = {
    {"PCA9554", 8, 0x00, 0x01, 0x03, false, -1, 1, -1, -1},
    {"TCA9555", 16, 0x00, 0x02, 0x06, false, -1, 1, -1, -1},
    {"AW9523", 16, 0x00, 0x02, 0x04, false, -1, 0, -1, -1},
    {"CH422G", 8, -1, -1, -1, false, -1, 1, -1, -1},   /* commands, not registers: 0x24 mode, 0x38 outputs, 0x26 inputs */
    {"PI4IOE5V6408", 8, 0x0F, 0x05, 0x03, true, 0x07, -1, 0x0B, 0x0D},   /* Diodes DS40583 rev 3-5, table 2 */
};

typedef struct {
    probe_i2c_bus_t bus;
    probe_pairs_t pairs;
    const chip_map_t *chip;
    const char *chip_name;   /* as the server named it */
    int sda, scl, address, pin, level, hold_ms;
    unsigned inputs, output, direction, high_z;   /* as read before the switch */
    bool restored;
} switch_t;

static bool s_consented;

/* ---- the session's blacklist, in NVS so a reset cannot lose it ------------------------------------ */

static void stored_text(const char *key, char *out, size_t size)
{
    nvs_handle_t handle;
    out[0] = '\0';
    if (nvs_open(NAMESPACE, NVS_READONLY, &handle) == ESP_OK) {
        nvs_get_str(handle, key, out, &size);
        nvs_close(handle);
    }
}

/* `text` under `key`, or the key gone when `text` is NULL; false when NVS would not take it. */
static bool store_text(const char *key, const char *text)
{
    nvs_handle_t handle;
    if (nvs_open(NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) {
        return false;
    }
    esp_err_t result = text ? nvs_set_str(handle, key, text) : nvs_erase_key(handle, key);
    result = result == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : result;
    result = result == ESP_OK ? nvs_commit(handle) : result;
    nvs_close(handle);
    return result == ESP_OK;
}

static bool blacklisted(int address, int pin)
{
    char blocked[BLOCKED_TEXT], entry[16];
    stored_text(KEY_BLOCKED, blocked, sizeof blocked);
    snprintf(entry, sizeof entry, "0x%02X:%d", address, pin);
    for (char *at = strstr(blocked, entry); at; at = strstr(at + 1, entry)) {
        char after = at[strlen(entry)];
        if ((at == blocked || at[-1] == ',') && (after == ',' || after == '\0')) {
            return true;
        }
    }
    return false;
}

void probe_expander_boot(void)
{
    char flight[16], blocked[BLOCKED_TEXT];
    stored_text(KEY_SWITCH, flight, sizeof flight);
    if (!flight[0]) {
        return;
    }
    stored_text(KEY_BLOCKED, blocked, sizeof blocked);
    size_t used = strlen(blocked);
    bool room = used + strlen(flight) + 2 <= sizeof blocked;
    if (room) {
        snprintf(blocked + used, sizeof blocked - used, "%s%s", used ? "," : "", flight);
    }
    bool kept = room && store_text(KEY_BLOCKED, blocked);
    store_text(KEY_SWITCH, NULL);
    probe_emitf("{\"t\":\"expander\",\"blacklisted\":\"%s\",\"kept\":%s,\"why\":\"the board reset while this "
                "expander pin was switched: a power latch, so it is never switched again this session\"}",
                flight, kept ? "true" : "false");
}

/* ---- reading and writing the chip ------------------------------------------------------------------ */

static const chip_map_t *chip_named(const char *name)
{
    for (size_t index = 0; name && index < sizeof CHIPS / sizeof CHIPS[0]; index++) {
        if (!strcmp(CHIPS[index].name, name)) {
            return &CHIPS[index];
        }
    }
    return NULL;
}

/* A register pair (or one register on an 8-pin chip) as one number, low port first. */
static bool read_port(switch_t *job, int first, unsigned *out)
{
    uint8_t bytes[2] = {0, 0};
    bool ok = probe_i2c_read(&job->bus, (uint8_t) job->address, first, bytes, job->chip->pins / 8);
    *out = bytes[0] | (unsigned) bytes[1] << 8;
    return ok;
}

static bool write_port(switch_t *job, int first, unsigned value)
{
    uint8_t bytes[3] = {(uint8_t) first, (uint8_t) value, (uint8_t) (value >> 8)};
    return probe_i2c_write(&job->bus, (uint8_t) job->address, bytes, 1 + job->chip->pins / 8);
}

static bool read_inputs(switch_t *job, unsigned *out)
{
    if (job->chip->input >= 0) {
        return read_port(job, job->chip->input, out);
    }
    uint8_t levels = 0;
    bool ok = probe_i2c_read(&job->bus, 0x26, -1, &levels, 1);
    *out = levels;
    return ok;
}

/* The chip at the address reads as `job->chip` now: its id, its defaults, or the CH422G's four addresses. */
static bool confirmed(switch_t *job)
{
    if (job->chip->input >= 0) {
        const char *name = probe_i2c_expander(&job->bus, (uint8_t) job->address);
        return name && !strcmp(name, job->chip->name);
    }
    static const uint8_t CH422G[] = {0x23, 0x24, 0x26, 0x38};
    bool every = true;
    for (size_t index = 0; index < sizeof CH422G && every; index++) {
        every = probe_i2c_answers(&job->bus, CH422G[index]);
    }
    return every;
}

/* Where the pin's input idles: +1 high, -1 low, 0 unknown (no pull, or one this chip does not say). */
static int idle_level(switch_t *job, unsigned bit, bool *read)
{
    unsigned enabled = 0, select = 0;
    if (job->chip->pull >= 0) {
        return job->chip->pull;
    }
    *read = *read && read_port(job, job->chip->pull_enable, &enabled) && read_port(job, job->chip->pull_select, &select);
    return !(enabled & bit) ? 0 : (select & bit) ? 1 : -1;
}

/* The output, direction and high-impedance registers as they are before the switch; false on a missed read. */
static bool read_state(switch_t *job)
{
    job->high_z = 0;
    if (job->chip->input < 0) {
        job->direction = 0xFF;   /* a CH422G starts with every IO pin an input */
        return true;
    }
    return read_port(job, job->chip->output, &job->output) && read_port(job, job->chip->direction, &job->direction)
           && (job->chip->high_z < 0 || read_port(job, job->chip->high_z, &job->high_z));
}

/* Why an input resting on a pull at `idle` may not be switched; NULL when it may. */
static const char *input_refused(const switch_t *job, unsigned bit, int idle)
{
    unsigned others = job->chip->input < 0 ? 0xFFu : bit;   /* a CH422G drives all eight */
    if (!idle) {
        return "an input with no pull on this chip, so whether something drives it cannot be read";
    }
    if (idle < 0) {
        return job->inputs & bit ? "an input reading high against its pull-down: something else drives it" : NULL;
    }
    return (job->inputs & others) != others ? "an input reading low against its pull-up: something else drives it" : NULL;
}

/* Why the pin may not be switched, from two input reads and the chip's state; NULL when it may. */
static const char *pin_refused(switch_t *job)
{
    unsigned again = 0, bit = 1u << job->pin;
    bool read = read_inputs(job, &job->inputs);
    vTaskDelay(pdMS_TO_TICKS(REREAD_MS));
    read = read && read_inputs(job, &again) && read_state(job);
    int idle = idle_level(job, bit, &read);
    if (!read) {
        return "a register read went unacknowledged";
    }
    if ((job->inputs ^ again) & bit) {
        return "its input toggles: something else drives it";
    }
    bool output = (job->chip->output_one ? (job->direction & bit) != 0 : !(job->direction & bit)) && !(job->high_z & bit);
    if (output) {
        return (job->inputs ^ job->output) & bit ? "an output reading against its own level: something else drives it" : NULL;
    }
    return input_refused(job, bit, idle);
}

/* A CH422G's switch: all eight IO pins at the levels they read with this one at the server's, or all inputs again. */
static bool ch422g_change(switch_t *job, bool apply)
{
    unsigned bit = 1u << job->pin;
    uint8_t levels = (uint8_t) (apply ? (job->inputs & ~bit) | (job->level ? bit : 0) : 0xFF);
    uint8_t mode = apply ? 0x01 : 0x00;   /* IO_OE: every IO pin an output, or none */
    return apply ? probe_i2c_write(&job->bus, 0x38, &levels, 1) && probe_i2c_write(&job->bus, 0x24, &mode, 1)
                 : probe_i2c_write(&job->bus, 0x24, &mode, 1) && probe_i2c_write(&job->bus, 0x38, &levels, 1);
}

/* A register chip's switch: the level, then the output's drive, then the direction, and put back the other way
 * round. */
static bool register_change(switch_t *job, bool apply)
{
    const chip_map_t *chip = job->chip;
    unsigned bit = 1u << job->pin, level = (job->output & ~bit) | (job->level ? bit : 0);
    unsigned direction = chip->output_one ? job->direction | bit : job->direction & ~bit;
    if (apply) {
        return write_port(job, chip->output, level) && (chip->high_z < 0 || write_port(job, chip->high_z, job->high_z & ~bit))
               && write_port(job, chip->direction, direction);
    }
    return write_port(job, chip->direction, job->direction) && (chip->high_z < 0 || write_port(job, chip->high_z, job->high_z))
           && write_port(job, chip->output, job->output);
}

/* probe_change_t: the pin to the server's level, or put back. */
static unsigned long long switch_change(void *context, bool apply)
{
    switch_t *job = context;
    bool ok = !probe_i2c_open(&job->bus, job->sda, job->scl)
              && (job->chip->input < 0 ? ch422g_change(job, apply) : register_change(job, apply));
    job->restored = apply || ok;
    probe_emitf("{\"t\":\"%s\",\"expander\":\"0x%02X\",\"pin\":%d,\"ok\":%s}", apply ? "driving" : "released",
                job->address, job->pin, ok ? "true" : "false");
    probe_i2c_close(&job->bus);
    return 0;
}

/* ---- the command ---------------------------------------------------------------------------------- */

static bool switch_word(void *target, const char *key, char *value)
{
    switch_t *job = target;
    char *end = NULL;
    long number = strtol(value, &end, 0);
    bool whole = end != value && !*end;
    if (!strcmp(key, "chip")) {
        job->chip_name = value;
        return true;
    }
    if (!strcmp(key, "pairs")) {
        return probe_pairs_parse(&job->pairs, value);
    }
    int *slot = !strcmp(key, "sda") ? &job->sda : !strcmp(key, "scl") ? &job->scl : !strcmp(key, "addr") ? &job->address
              : !strcmp(key, "pin") ? &job->pin : !strcmp(key, "level") ? &job->level : !strcmp(key, "hold") ? &job->hold_ms : NULL;
    if (slot && whole) {
        *slot = (int) number;
    }
    return slot && whole;
}

static bool bus_given(const switch_t *job)
{
    return job->address >= 0x08 && job->address <= 0x77 && job->sda >= 0 && job->scl >= 0 && job->sda != job->scl;
}

/* Why the switch may not run, before anything touches the bus; NULL when it may. */
static const char *job_refused(const switch_t *job)
{
    if (!job->chip) {
        return job->chip_name && !strcmp(job->chip_name, "CH32V003") ? "a CH32V00x has no register map this probe trusts"
                                                 : "not a chip this probe has a register map for";
    }
    if (job->pin < 0 || job->pin >= job->chip->pins || (job->level != 0 && job->level != 1)) {
        return "a pin the chip lacks, or a level other than 0 or 1";
    }
    if (job->hold_ms < HOLD_MIN_MS || job->hold_ms > HOLD_MAX_MS) {
        return "a hold outside 50-1000 ms";
    }
    return !bus_given(job) ? "no bus or no 7-bit address"
           : blacklisted(job->address, job->pin) ? "blacklisted: the board reset while it was switched" : NULL;
}

static bool consented(void)
{
    static const probe_option_t GO[] = {
        {"go", "Switch expander pins, one at a time"},
        {"stop", "Not now"},
    };
    s_consented = s_consented || probe_ask("expander.go", "Switch IO expander pins one at a time, each for a moment, "
                                           "to find what powers the screen or touch? A pin that cuts the board's own "
                                           "power resets it; that pin is then never tried again",
                                           PROBE_UI_BUTTONS, GO, 2, 120000) == 0;
    return s_consented;
}

static void refuse(const char *why, const switch_t *job)
{
    probe_emitf("{\"t\":\"err\",\"msg\":\"expander refused: %s\",\"addr\":\"0x%02X\",\"pin\":%d}", why, job->address,
                job->pin);
}

/* Reads the pin's neighbourhood, records the switch in flight, switches, measures and puts it back. */
static void run_switch(switch_t *job)
{
    const char *why = probe_i2c_open(&job->bus, job->sda, job->scl);
    why = why ? why : !confirmed(job) ? "the chip at that address does not read as the one named" : pin_refused(job);
    probe_i2c_close(&job->bus);
    char flight[16];
    snprintf(flight, sizeof flight, "0x%02X:%d", job->address, job->pin);
    why = why ? why : !consented() ? "expander.go was not answered yes" : !store_text(KEY_SWITCH, flight)
              ? "NVS would not record the switch, so a reset could not be told from a latch" : NULL;
    if (why) {
        refuse(why, job);
        return;
    }
    probe_effect_t effect;
    char pairs[PROBE_PAIRS_MAX * 10];
    probe_effect_measure(&job->pairs, job->hold_ms, switch_change, job, &effect);
    store_text(KEY_SWITCH, NULL);
    probe_pairs_json(&job->pairs, pairs, sizeof pairs);
    probe_emitf("{\"t\":\"expander_step\",\"addr\":\"0x%02X\",\"chip\":\"%s\",\"pin\":%d,\"level\":%d,\"hold_ms\":%d,"
                "\"inputs\":\"0x%04X\",\"pairs\":[%s],\"changed\":[%s],\"came_back\":[%s],\"returned\":%s,"
                "\"kept_before\":[%s],\"kept_during\":[%s],\"restored\":%s}", job->address, job->chip->name, job->pin,
                job->level, job->hold_ms, job->inputs, pairs, effect.changed, effect.came_back,
                effect.returned ? "true" : "false", effect.kept_before, effect.kept_during, job->restored ? "true" : "false");
}

void probe_expander_command(char *words)
{
    char blocked[BLOCKED_TEXT];
    if (!strcmp(words, "clear")) {
        store_text(KEY_BLOCKED, NULL);
    }
    if (!words[0] || !strcmp(words, "clear")) {
        stored_text(KEY_BLOCKED, blocked, sizeof blocked);
        probe_emitf("{\"t\":\"expander\",\"blacklist\":\"%s\"}", blocked);
        return;
    }
    switch_t job = {.sda = -1, .scl = -1, .address = -1, .pin = -1, .level = -1, .hold_ms = HOLD_DEFAULT_MS};
    bool ok = probe_words_parse(words, switch_word, &job);
    job.chip = chip_named(job.chip_name);
    const char *why = !ok || probe_safe_mode() || probe_panel_is_up() ? "usage: expander [clear] | expander sda=S scl=C "
                      "addr=A chip=K pin=N level=0|1 [hold=MS] [pairs=SDA/SCL,...] - not while a panel is up or in safe mode"
                    : job_refused(&job);
    if (why) {
        refuse(why, &job);
        return;
    }
    run_switch(&job);
}
/* @req end */
