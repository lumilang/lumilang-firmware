/* @req AUD-1. See board_audio_config.h. */
#include "board_audio_config.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board_io_id.h"
#include "board_io_power.h"

#define PIN_MAX 54   /* the ESP32-P4's GPIO0-54 */

/* M5Stack Tab5: docs.m5stack.com Tab5 pin map and schematic p3 (2026-10-20), esp-bsp m5stack_tab5 f259a6a m5stack_tab5.h 82-88, vendor demo hal_audio.cpp 172 (slot order). */
static const struct {
    const char          *board;
    board_audio_wiring_t wiring;
} BOARDS[] = {
    {"m5stack-tab5",
     {.codec = "es8388", .codec_address = 0x10, .microphone = "es7210", .microphone_address = 0x40, .microphone_slots = 4,
      .slot_left = 0, .slot_right = 2, .slot_reference = 1, .slot_headset = 3, .i2c = {31, 32}, .i2s = {30, 27, 29, 26, 28},
      .amplifier_expander_address = 0x43, .amplifier_pin = 1, .amplifier_level = 1, .rate_hz = 16000}},
};

const board_audio_wiring_t *board_audio_for_board(const char *board_id)
{
    for (size_t row = 0; board_id && row < sizeof BOARDS / sizeof BOARDS[0]; row++) {
        if (board_io_id_equal(BOARDS[row].board, board_id)) {
            return &BOARDS[row].wiring;
        }
    }
    return NULL;
}

/* A value out of its grammar: what the key wants, or NULL when it was taken. */
typedef const char *(*key_handler_t)(board_audio_wiring_t *wiring, const char *value);

/* A whole decimal or 0x hex number in [low, high] at `text`; false for anything else, `end` after it. */
static bool number_in(const char *text, long low, long high, long *value, const char **end)
{
    char *stop;
    if (!isdigit((unsigned char) *text)) {
        return false;
    }
    *value = strtol(text, &stop, (text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) ? 16 : 10);
    *end = stop;
    return *value >= low && *value <= high;
}

/* `count` comma-separated numbers in [low, high]. */
static bool list_in(const char *text, int count, long low, long high, int *out)
{
    for (int item = 0; item < count; item++) {
        long value;
        const char *end;
        if (!number_in(text, low, high, &value, &end) || *end != (item < count - 1 ? ',' : '\0')) {
            return false;
        }
        out[item] = (int) value;
        text = end + 1;
    }
    return true;
}

/* `PART@0xAA` with PART letters and digits, folded to lower case. */
static bool part_at(const char *text, char *part, int *address, const char **after)
{
    size_t length = strcspn(text, "@");
    long value;
    if (!length || length >= BOARD_AUDIO_PART_MAX || text[length] != '@') {
        return false;
    }
    for (size_t at = 0; at < length; at++) {
        if (!isalnum((unsigned char) text[at])) {
            return false;
        }
        part[at] = (char) tolower((unsigned char) text[at]);
    }
    part[length] = '\0';
    if (!number_in(text + length + 1, 0x08, 0x77, &value, after)) {
        return false;
    }
    *address = (int) value;
    return true;
}

static const char *key_codec(board_audio_wiring_t *wiring, const char *value)
{
    const char *after;
    return part_at(value, wiring->codec, &wiring->codec_address, &after) && !*after ? NULL : "PART@0xAA, address 0x08-0x77";
}

static const char *key_microphone(board_audio_wiring_t *wiring, const char *value)
{
    const char *after;
    long slots;
    bool ok = part_at(value, wiring->microphone, &wiring->microphone_address, &after) && *after == '/'
              && number_in(after + 1, 1, BOARD_AUDIO_SLOT_MAX, &slots, &after) && !*after;
    wiring->microphone_slots = ok ? (int) slots : 0;
    return ok ? NULL : "PART@0xAA/SLOTS, 1-8 slots";
}

static const char *key_slot_map(board_audio_wiring_t *wiring, const char *value)
{
    int slots[4];
    if (!list_in(value, 4, -1, BOARD_AUDIO_SLOT_MAX - 1, slots)) {
        return "LEFT,RIGHT,REFERENCE,HEADSET, slot 0-7 or -1";
    }
    wiring->slot_left = slots[0], wiring->slot_right = slots[1], wiring->slot_reference = slots[2], wiring->slot_headset = slots[3];
    return NULL;
}

static const char *key_bus(board_audio_wiring_t *wiring, const char *value)
{
    return list_in(value, 2, 0, PIN_MAX, wiring->i2c) ? NULL : "SDA,SCL, GPIO 0-54";
}

static const char *key_i2s(board_audio_wiring_t *wiring, const char *value)
{
    return list_in(value, 5, 0, PIN_MAX, wiring->i2s) ? NULL : "MCLK,BCLK,LRCLK,DOUT,DIN, GPIO 0-54";
}

static const char *key_amplifier_expander(board_audio_wiring_t *wiring, const char *value)
{
    board_io_expander_hold_t hold;
    if (board_io_expander_holds_parse(value, &hold) != 1) {
        return "0xAA:PIN:LEVEL, one expander output";
    }
    wiring->amplifier_expander_address = hold.address, wiring->amplifier_pin = hold.pin, wiring->amplifier_level = hold.level;
    return NULL;
}

static const char *key_amplifier_gpio(board_audio_wiring_t *wiring, const char *value)
{
    const char *after;
    long gpio = 0, level = 0;
    bool ok = number_in(value, 0, PIN_MAX, &gpio, &after) && *after == ':' && number_in(after + 1, 0, 1, &level, &after) && !*after;
    wiring->amplifier_expander_address = 0, wiring->amplifier_pin = (int) gpio, wiring->amplifier_level = (int) level;
    return ok ? NULL : "GPIO:LEVEL";
}

static const char *key_allowed(board_audio_wiring_t *wiring, const char *value)
{
    wiring->allowed_at_start = value[0] == '1';
    return (value[0] == '0' || value[0] == '1') && !value[1] ? NULL : "0 or 1";
}

static const char *key_rate(board_audio_wiring_t *wiring, const char *value)
{
    const char *after;
    long rate = 0;
    wiring->rate_hz = number_in(value, 8000, 48000, &rate, &after) && !*after ? (int) rate : 0;
    return wiring->rate_hz ? NULL : "8000-48000";
}

static const struct {
    const char    *key;
    key_handler_t  handler;
} KEYS[] = {
    {"acodec", key_codec}, {"amic", key_microphone}, {"amicmap", key_slot_map}, {"abus", key_bus}, {"ai2s", key_i2s},
    {"aamp", key_amplifier_expander}, {"aampg", key_amplifier_gpio}, {"arate", key_rate}, {"aon", key_allowed},
};
enum { KEY_CODEC, KEY_MICROPHONE, KEY_SLOT_MAP, KEY_BUS, KEY_I2S, KEY_AMPLIFIER_EXPANDER, KEY_AMPLIFIER_GPIO, KEY_RATE, KEY_ALLOWED, KEY_COUNT };
_Static_assert(sizeof KEYS / sizeof KEYS[0] == KEY_COUNT, "a key without its place");

static int reject(char *reason, size_t size, const char *key, const char *why)
{
    snprintf(reason, size, "%s: %s", key, why);
    return -1;
}

/* One `key=value` word of `length` characters at `word`, taken into `wiring`; -1 with the reason when it is not whole. `seen` marks the keys met. */
static int word_take(const char *word, size_t length, board_audio_wiring_t *wiring, bool *seen, char *reason, size_t size)
{
    const char *equals = memchr(word, '=', length);
    char key[16], value[64];
    if (!equals || equals == word || equals == word + length - 1) {
        return reject(reason, size, "word", "not key=value");
    }
    if ((size_t) (equals - word) >= sizeof key || (size_t) (word + length - equals - 1) >= sizeof value) {
        return reject(reason, size, "word", "too long");
    }
    memcpy(key, word, (size_t) (equals - word));
    key[equals - word] = '\0';
    memcpy(value, equals + 1, (size_t) (word + length - equals - 1));
    value[word + length - equals - 1] = '\0';
    for (int known = 0; known < KEY_COUNT; known++) {
        if (strcmp(KEYS[known].key, key)) {
            continue;
        }
        if (seen[known]) {
            return reject(reason, size, key, "repeated");
        }
        seen[known] = true;
        const char *why = KEYS[known].handler(wiring, value);
        return why ? reject(reason, size, key, why) : 0;
    }
    return reject(reason, size, key, "unknown key");
}

static void wiring_defaults(board_audio_wiring_t *wiring)
{
    memset(wiring, 0, sizeof *wiring);
    wiring->slot_left = wiring->slot_right = wiring->slot_reference = wiring->slot_headset = wiring->amplifier_pin = -1;
    wiring->i2c[0] = wiring->i2c[1] = -1;
    for (int pin = 0; pin < 5; pin++) {
        wiring->i2s[pin] = -1;
    }
    wiring->rate_hz = 16000;
}

/* What the keys together must give: a part to drive, both buses, one amplifier switch, a GPIO named once. NULL when whole, else the key and reason. */
static const char *whole_problem(const board_audio_wiring_t *wiring, const bool *seen, const char **key)
{
    int pins[7] = {wiring->i2c[0], wiring->i2c[1], wiring->i2s[0], wiring->i2s[1], wiring->i2s[2], wiring->i2s[3], wiring->i2s[4]};
    *key = "aamp";
    if (seen[KEY_AMPLIFIER_EXPANDER] && seen[KEY_AMPLIFIER_GPIO]) {
        return "an expander output and a GPIO both";
    }
    *key = "acodec";
    if (!seen[KEY_CODEC] && !seen[KEY_MICROPHONE]) {
        return "neither acodec nor amic";
    }
    *key = seen[KEY_BUS] ? "ai2s" : "abus";
    if (!seen[KEY_BUS] || !seen[KEY_I2S]) {
        return "missing";
    }
    *key = "pins";
    for (int first = 0; first < 7; first++) {
        for (int second = first + 1; second < 7; second++) {
            if (pins[first] == pins[second]) {
                return "a GPIO is named twice";
            }
        }
    }
    return NULL;
}

/* The microphone's slots: a left one inside the frame, none beyond it, none twice. */
static const char *slots_problem(const board_audio_wiring_t *wiring)
{
    int slot[4] = {wiring->slot_left, wiring->slot_right, wiring->slot_reference, wiring->slot_headset};
    if (slot[0] < 0 || slot[0] >= wiring->microphone_slots) {
        return "no left slot in the frame";
    }
    for (int first = 0; first < 4; first++) {
        if (slot[first] >= wiring->microphone_slots) {
            return "a slot beyond the frame";
        }
        for (int second = first + 1; second < 4; second++) {
            if (slot[first] >= 0 && slot[first] == slot[second]) {
                return "a slot named twice";
            }
        }
    }
    return NULL;
}

int board_audio_line_parse(const char *body, board_audio_wiring_t *wiring, char *reason, size_t reason_size)
{
    bool seen[KEY_COUNT] = {false};
    wiring_defaults(wiring);
    if (!body || strlen(body) > 255) {
        return reject(reason, reason_size, "line", "empty or over 255 characters");
    }
    for (const char *at = body; *at;) {
        at += strspn(at, " ");
        size_t length = strcspn(at, " ");
        if (length && word_take(at, length, wiring, seen, reason, reason_size)) {
            return -1;
        }
        at += length;
    }
    const char *key, *problem = whole_problem(wiring, seen, &key);
    if (!problem && wiring->microphone[0]) {
        key = "amicmap";
        problem = slots_problem(wiring);
    }
    return problem ? reject(reason, reason_size, key, problem) : 0;
}
