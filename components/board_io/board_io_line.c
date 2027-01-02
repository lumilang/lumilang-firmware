/* @req HW-157 @req HW-149. The setup line's grammar, run from the schema's generated table; mirrors lumilang-tools' setup.js
 * parseLine, which the vectors hold both to. Portable C. */
#include "board_io_line.h"

#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board_io_out.h"
#include "board_io_part.h"
#include "board_io_wake.h"
#include "board_io_power.h"

typedef enum { KIND_TEXT, KIND_WORD, KIND_BOOL, KIND_INT, KIND_POWER, KIND_OUTPUTS, KIND_WAKE, KIND_PARTS, KIND_FIT, KIND_HOLDS, KIND_LIST, KIND_RGB, KIND_SENSE } kind_t;

typedef struct {
    const char        *key;
    kind_t             kind;
    int                count;    /* TEXT: the size its value stays under; LIST: most items; RGB: exactly this many */
    bool               ranged;   /* INT: the value lies in low..high */
    long long          low, high;
    bool               pins;     /* the value names GPIOs of the chip */
    const char *const *words;    /* WORD: the only values */
} field_t;

#include "board_io_line_fields.inc"

_Static_assert(BOARD_IO_LINE_FIELD_COUNT <= BOARD_IO_LINE_FIELDS_MAX, "the schema outgrew board_io_line_t");
_Static_assert(BOARD_IO_LINE_BODY_MAX < BOARD_IO_LINE_TEXT_BYTES, "the schema's line outgrew board_io_line_t");

#define KEY_SHOWN 16   /* the service words a key cut at this many characters */

static void add_problem(board_io_line_t *line, board_io_reject_t code, const char *key, size_t length)
{
    char shown[BOARD_IO_KEY_BYTES];
    length = length < KEY_SHOWN ? length : KEY_SHOWN;
    memcpy(shown, key, length);
    shown[length] = '\0';
    for (int entry = 0; entry < line->problem_count; entry++) {
        if (line->problem[entry].code == code && !strcmp(line->problem[entry].key, shown)) {
            return;
        }
    }
    if (line->problem_count < BOARD_IO_LINE_PROBLEMS) {
        line->problem[line->problem_count].code = code;
        strcpy(line->problem[line->problem_count].key, shown);
        line->problem_count++;
    }
}

static bool is_digit(char symbol) { return symbol >= '0' && symbol <= '9'; }
static bool is_hex(char symbol) { return is_digit(symbol) || (symbol >= 'a' && symbol <= 'f') || (symbol >= 'A' && symbol <= 'F'); }
static bool is_letter_or_digit(char symbol) { return is_digit(symbol) || (symbol >= 'a' && symbol <= 'z') || (symbol >= 'A' && symbol <= 'Z'); }

/* `-?` then 1-9 digits, or 0x and 1-8 hex digits: a number of a list or of a key. */
static bool integer_ok(const char *text, size_t length)
{
    size_t at = length && text[0] == '-' ? 1 : 0;
    if (length - at > 2 && text[at] == '0' && text[at + 1] == 'x') {
        size_t digits = length - at - 2;
        for (size_t digit = 0; digit < digits; digit++) {
            if (!is_hex(text[at + 2 + digit])) {
                return false;
            }
        }
        return digits <= 8;
    }
    if (length == at || length - at > 9) {
        return false;
    }
    for (size_t digit = at; digit < length; digit++) {
        if (!is_digit(text[digit])) {
            return false;
        }
    }
    return true;
}

/* The integer at the start of `text` (integer_ok's forms); it stops at a comma or colon. */
static long long integer_of(const char *text)
{
    const char *digits = text + (text[0] == '-');
    return strtoll(text, NULL, digits[0] == '0' && digits[1] == 'x' ? 16 : 10);
}

/* Each comma-separated item of `value` is an integer; the count of items, or -1. */
static int integers_counted(const char *value)
{
    int count = 0;
    for (const char *at = value;; count++) {
        size_t length = strcspn(at, ",");
        if (!integer_ok(at, length)) {
            return -1;
        }
        at += length;
        if (!*at) {
            return count + 1;
        }
        at++;
    }
}

/* x0,x1,y0,y1,swap with each axis spanning 400 counts (xpt2046_fit.h xpt_cal_ok). */
static bool fit_ok(const char *value)
{
    if (integers_counted(value) != 5) {
        return false;
    }
    long long number[5];
    const char *at = value;
    for (int item = 0; item < 5; item++, at += strcspn(at, ",") + 1) {
        number[item] = integer_of(at);
    }
    return llabs(number[1] - number[0]) >= 400 && llabs(number[3] - number[2]) >= 400 && (number[4] == 0 || number[4] == 1);
}

static bool text_ok(const field_t *field, const char *value)
{
    size_t length = strlen(value);
    if (length < 1 || length > 64 || length >= (size_t) field->count) {
        return false;
    }
    for (size_t at = 0; at < length; at++) {
        if (value[at] < 0x21 || value[at] > 0x7e || value[at] == '"' || value[at] == '\\') {
            return false;
        }
    }
    return true;
}

static bool word_ok(const field_t *field, const char *value)
{
    for (const char *const *word = field->words; *word; word++) {
        if (!strcmp(*word, value)) {
            return true;
        }
    }
    return false;
}

static bool integer_field_ok(const field_t *field, const char *value)
{
    return integer_ok(value, strlen(value))
           && (!field->ranged || (integer_of(value) >= field->low && integer_of(value) <= field->high));
}

/* The kinds that hold a text of pairs the board_io_power.c parsers read, strictly. */
static bool pairs_ok(kind_t kind, const char *value)
{
    int pins[BOARD_IO_POWER_MAX], levels[BOARD_IO_POWER_MAX];
    board_io_expander_hold_t holds[BOARD_IO_HOLD_MAX];
    if (!*value) {
        return false;
    }
    return kind == KIND_POWER ? board_io_power_parse(value, pins, levels) > 0 : board_io_expander_holds_parse(value, holds) > 0;
}

/* The kinds a board_io parser reads whole: out=, wake=, part= and the battery readings (HW-183). */
static bool entries_ok(kind_t kind, const char *value)
{
    switch (kind) {
    case KIND_OUTPUTS: {
        board_io_out_t outputs[BOARD_IO_OUT_MAX];
        return board_io_out_parse(value, outputs) > 0;
    }
    case KIND_WAKE: {
        board_io_wake_t rows[BOARD_IO_WAKE_MAX];
        return board_io_wake_parse(value, rows) > 0;
    }
    case KIND_PARTS: {
        board_io_part_t parts[BOARD_IO_PART_MAX];
        return board_io_part_parse(value, parts) > 0;
    }
    case KIND_SENSE: {
        board_io_sense_t facts[BOARD_IO_SENSE_FACTS];
        return board_io_sense_parse(value, facts) > 0;
    }
    default:
        return false;
    }
}

static bool value_ok(const field_t *field, const char *value)
{
    int count;
    switch (field->kind) {
    case KIND_WORD:
        return word_ok(field, value);
    case KIND_BOOL:
        return !strcmp(value, "0") || !strcmp(value, "1");
    case KIND_INT:
        return integer_field_ok(field, value);
    case KIND_POWER:
    case KIND_HOLDS:
        return pairs_ok(field->kind, value);
    case KIND_FIT:
        return fit_ok(value);
    case KIND_LIST:
    case KIND_RGB:
        count = integers_counted(value);
        return count > 0 && (field->kind == KIND_RGB ? count == field->count : count <= field->count);
    default:
        return field->kind == KIND_TEXT ? text_ok(field, value) : entries_ok(field->kind, value);
    }
}

static int field_index(const char *key, size_t length)
{
    for (int index = 0; index < BOARD_IO_LINE_FIELD_COUNT; index++) {
        if (strlen(FIELDS[index].key) == length && !strncmp(FIELDS[index].key, key, length)) {
            return index;
        }
    }
    return -1;
}

static bool same_word_folded(const char *key, size_t length, const char *word)
{
    if (strlen(word) != length) {
        return false;
    }
    for (size_t at = 0; at < length; at++) {
        char symbol = key[at] >= 'A' && key[at] <= 'Z' ? (char) (key[at] + 32) : key[at];
        if (symbol != word[at]) {
            return false;
        }
    }
    return true;
}

static bool secret_token(const char *word)
{
    static const char *const TOKENS[] = {"wifi", "ssid", "pass", "password", "passwd", "psk", "secret", "token", "key", "apikey",
        "api", "ota", "mqtt", "broker", "host", "hostname", "ip", "mac", "user", "username", "email", "url", "nvs", "cert", "auth"};
    for (size_t token = 0; token < sizeof TOKENS / sizeof TOKENS[0]; token++) {
        if (!strcmp(word, TOKENS[token])) {
            return true;
        }
    }
    return false;
}

/* Secret-like: one of its words (camelCase and separators split them) is a credential's name. Mirrors secretKey in
 * lumilang-tools' index.js and secret_key in its Python twin. */
static bool secret_key(const char *key, size_t length)
{
    char word[12];
    size_t used = 0;
    for (size_t at = 0; at <= length; at++) {
        char symbol = at < length ? key[at] : '\0';
        bool upper = symbol >= 'A' && symbol <= 'Z';
        bool camel = upper && at > 0 && (is_digit(key[at - 1]) || (key[at - 1] >= 'a' && key[at - 1] <= 'z'));
        if (!is_letter_or_digit(symbol) || camel) {
            word[used] = '\0';
            if (used && secret_token(word)) {
                return true;
            }
            used = 0;
        }
        if (is_letter_or_digit(symbol) && used < sizeof word - 1) {
            word[used++] = upper ? (char) (symbol + 32) : symbol;
        }
    }
    return false;
}

static bool id_ok(const char *id)
{
    size_t length = strlen(id);
    for (size_t at = 0; at < length; at++) {
        if (!is_letter_or_digit(id[at]) && !strchr(":_.-", id[at])) {
            return false;
        }
    }
    return length >= 1 && length <= 31;
}

static void read_word(board_io_line_t *line, char *word)
{
    char *equals = strchr(word, '=');
    bool keyed = equals && equals > word;
    size_t length = keyed ? (size_t) (equals - word) : strlen(word);
    const char *value = keyed ? equals + 1 : "";
    int index = field_index(word, length);
    if (keyed) {
        *equals = '\0';
    }
    if (same_word_folded(word, length, "mac") || same_word_folded(word, length, "ssid") || same_word_folded(word, length, "pass")) {
        add_problem(line, BOARD_IO_REJECT_FORBIDDEN_KEY, word, length);
    } else if (index < 0) {
        add_problem(line, secret_key(word, length) ? BOARD_IO_REJECT_FORBIDDEN_KEY : BOARD_IO_REJECT_UNKNOWN_KEY, word, length);
    } else if (line->value[index]) {
        add_problem(line, BOARD_IO_REJECT_REPEATED_KEY, word, length);
    } else if (!value_ok(&FIELDS[index], value)) {
        add_problem(line, BOARD_IO_REJECT_SYNTAX, word, length);
    } else {
        line->value[index] = value;
    }
}

/* The refusal the chip gives the first `most` GPIOs of `value` (a list, or pwr's GPIO:level pairs): absent beats reserved; a
 * coprocessor's own lines are exempt from reserved. */
static board_io_reject_t pin_refusal(const char *value, int most, board_io_pin_classify_t classify, void *context, bool reserved_refused)
{
    board_io_reject_t refusal = BOARD_IO_REJECT_NONE;
    for (const char *at = value; *at && most-- > 0; at += strcspn(at, ",") + (at[strcspn(at, ",")] ? 1 : 0)) {
        long long gpio = integer_of(at);
        board_io_pin_class_t found = gpio < 0 ? BOARD_IO_PIN_FREE : gpio > 0xFFFF ? BOARD_IO_PIN_ABSENT : classify(context, (int) gpio);
        if (found == BOARD_IO_PIN_ABSENT) {
            return BOARD_IO_REJECT_PIN_ABSENT;
        }
        if (found == BOARD_IO_PIN_RESERVED && reserved_refused) {
            refusal = BOARD_IO_REJECT_PIN_RESERVED;
        }
    }
    return refusal;
}

/* Each space-separated word of the line, read in place. */
static void read_words(board_io_line_t *line)
{
    for (char *at = line->text; *at;) {
        for (; *at == ' '; at++) {
            *at = '\0';
        }
        char *word = at;
        at += strcspn(at, " ");
        if (*at) {
            *at++ = '\0';
        }
        if (*word) {
            read_word(line, word);
        }
    }
}

#define ENTRY_PINS_MAX (BOARD_IO_OUT_MAX * 3 + BOARD_IO_WAKE_MAX)
_Static_assert(BOARD_IO_PART_MAX * BOARD_IO_PART_PINS <= ENTRY_PINS_MAX, "a part's interrupt, own bus pair and rail, for every entry");

/* The GPIOs an `out=`, `wake=`, `part=` or battery value names, already parsed whole: how many, or -1 for any other kind. */
static int entry_pins(kind_t kind, const char *value, int pins[ENTRY_PINS_MAX])
{
    int count = 0;
    if (kind == KIND_OUTPUTS) {
        board_io_out_t entries[BOARD_IO_OUT_MAX];
        for (int entry = 0, outputs = board_io_out_parse(value, entries); entry < outputs; entry++) {
            for (int slot = 0; slot < entries[entry].pin_count; slot++) pins[count++] = entries[entry].pins[slot];
        }
    } else if (kind == KIND_WAKE) {
        board_io_wake_t rows[BOARD_IO_WAKE_MAX];
        for (int row = 0, sources = board_io_wake_parse(value, rows); row < sources; row++) {
            if (rows[row].pin >= 0) pins[count++] = rows[row].pin;
        }
    } else if (kind == KIND_PARTS) {
        board_io_part_t entries[BOARD_IO_PART_MAX];
        for (int entry = 0, parts = board_io_part_parse(value, entries); entry < parts; entry++) {
            for (int pin = 0; pin < BOARD_IO_PART_PINS; pin++) {
                if (entries[entry].pins[pin] >= 0) pins[count++] = entries[entry].pins[pin];
            }
        }
    } else if (kind == KIND_SENSE) {
        board_io_sense_t facts[BOARD_IO_SENSE_FACTS];
        for (int fact = 0, items = board_io_sense_parse(value, facts); fact < items; fact++) {
            if (facts[fact].form == BOARD_IO_SENSE_PIN) pins[count++] = facts[fact].pin;
        }
    } else {
        return -1;
    }
    return count;
}

/* The refusal the chip gives the GPIOs of an entry value. */
static board_io_reject_t entry_refusal(const int *pins, int count, board_io_pin_classify_t classify, void *context)
{
    board_io_reject_t refusal = BOARD_IO_REJECT_NONE;
    for (int slot = 0; slot < count; slot++) {
        board_io_pin_class_t found = classify(context, pins[slot]);
        if (found == BOARD_IO_PIN_ABSENT) {
            return BOARD_IO_REJECT_PIN_ABSENT;
        }
        refusal = found == BOARD_IO_PIN_RESERVED ? BOARD_IO_REJECT_PIN_RESERVED : refusal;
    }
    return refusal;
}

/* @req HW-88 @req DEV-70: a co-processor's declared lines are the board's own, never refused as reserved. */
static bool coprocessor_field(const char *key)
{
    return !strcmp(key, "sdio") || !strcmp(key, "colink");
}

/* @req HW-42: knob= ends in the changes a click, which are no GPIO. */
static int gpios_named(const char *key)
{
    return strcmp(key, "knob") ? INT_MAX : 2;
}

static void check_pins(board_io_line_t *line, board_io_pin_classify_t classify, void *context)
{
    for (int index = 0; index < BOARD_IO_LINE_FIELD_COUNT; index++) {
        if (!FIELDS[index].pins || !line->value[index]) {
            continue;
        }
        int pins[ENTRY_PINS_MAX], count = entry_pins(FIELDS[index].kind, line->value[index], pins);
        board_io_reject_t refusal = count >= 0
            ? entry_refusal(pins, count, classify, context)
            : pin_refusal(line->value[index], gpios_named(FIELDS[index].key), classify, context, !coprocessor_field(FIELDS[index].key));
        if (refusal != BOARD_IO_REJECT_NONE) {
            add_problem(line, refusal, FIELDS[index].key, strlen(FIELDS[index].key));
        }
    }
}

static bool pin_stated(const board_io_line_t *line, const char *key)
{
    const char *value = board_io_line_value(line, key);
    return value && strtol(value, NULL, 0) >= 0;
}

/* @req HW-281. tsck and tmosi give the touch chip an SPI bus of its own, whole or refused: both, its data line and its chip select. */
static void check_touch_bus(board_io_line_t *line)
{
    static const char *const KEYS[] = {"tsck", "tmosi", "tmiso", "tcs"};
    if (!pin_stated(line, "tsck") && !pin_stated(line, "tmosi")) {
        return;
    }
    for (size_t at = 0; at < sizeof KEYS / sizeof *KEYS; at++) {
        bool said = false;   /* a key refused for its value is not also missing */
        for (int entry = 0; entry < line->problem_count; entry++) {
            said = said || (line->problem[entry].code == BOARD_IO_REJECT_SYNTAX && !strcmp(line->problem[entry].key, KEYS[at]));
        }
        if (!said && !pin_stated(line, KEYS[at])) {
            add_problem(line, BOARD_IO_REJECT_MISSING, KEYS[at], strlen(KEYS[at]));
        }
    }
}

board_io_verdict_t board_io_line_parse(const char *text, board_io_pin_classify_t classify, void *context,
                                       board_io_line_t *line)
{
    memset(line, 0, sizeof *line);
    size_t length = text ? strnlen(text, BOARD_IO_LINE_BODY_MAX + 1) : BOARD_IO_LINE_BODY_MAX + 1;
    bool plain = length <= BOARD_IO_LINE_BODY_MAX;
    for (size_t at = 0; plain && at < length; at++) {
        plain = text[at] >= 0x20 && text[at] <= 0x7e;
    }
    if (!plain) {
        add_problem(line, BOARD_IO_REJECT_SYNTAX, "", 0);
        return line->problem[0];
    }
    memcpy(line->text, text, length + 1);
    read_words(line);
    const char *id = board_io_line_value(line, "id");
    if (!id || !id_ok(id)) {
        add_problem(line, BOARD_IO_REJECT_MISSING, "id", 2);
    }
    if (id && id[0]) {   /* a line without it changes only the fields it names */
        check_touch_bus(line);
    }
    if (classify) {
        check_pins(line, classify, context);
    }
    return line->problem_count ? line->problem[0] : (board_io_verdict_t) {BOARD_IO_REJECT_NONE, ""};
}

const char *board_io_line_value(const board_io_line_t *line, const char *key)
{
    int index = field_index(key, strlen(key));
    return index < 0 ? NULL : line->value[index];
}

int board_io_line_write(const board_io_line_t *line, char *out, size_t size)
{
    size_t used = 0;
    if (line->problem_count || size == 0) {
        return -1;
    }
    for (int index = 0; index < BOARD_IO_LINE_FIELD_COUNT; index++) {
        if (!line->value[index]) {
            continue;
        }
        int wrote = snprintf(out + used, size - used, "%s%s=%s", used ? " " : "", FIELDS[index].key, line->value[index]);
        if (wrote < 0 || (size_t) wrote >= size - used) {
            return -1;
        }
        used += (size_t) wrote;
    }
    out[used] = '\0';
    return (int) used;
}
