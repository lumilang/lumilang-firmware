/* @req HW-288. See board_io_init_table.h. */
#include "board_io_init_table.h"

#include <stdlib.h>
#include <string.h>

#include "../../panel/main/crc32_standard.h"   /* the one CRC-32 */

enum { MAGIC_BYTES = 4, HEADER_BYTES = 8, CRC_BYTES = 4, STEP_BYTES = 3 };

static unsigned word_at(const uint8_t *bytes)
{
    return (unsigned) bytes[0] | (unsigned) bytes[1] << 8;
}

/* The steps of a body, each inside it and the limits; NULL, or why. */
static const char *steps_of(board_io_init_table_t *table)
{
    unsigned at = 0, pauses = 0;
    while (at < table->length) {
        if (table->length - at < STEP_BYTES) {
            return "a step runs past its table";
        }
        unsigned data = table->body[at + 1];
        if (data > BOARD_IO_INIT_DATA_MAX) {
            return "a command carries too many bytes";
        }
        if (data > table->length - at - STEP_BYTES) {
            return "a step runs past its table";
        }
        pauses += table->body[at + 2];
        at += STEP_BYTES + data;
        if (++table->steps > BOARD_IO_INIT_STEPS_MAX) {
            return "too many commands";
        }
    }
    return pauses > BOARD_IO_INIT_PAUSES_MS_MAX ? "the pauses add up to too long" : table->steps ? NULL : "an empty table";
}

/* The frame: magic, length, checksum. */
static const char *frame(const uint8_t *bytes, size_t length)
{
    if (!bytes || length < HEADER_BYTES + CRC_BYTES || length > BOARD_IO_INIT_RECORD_MAX || memcmp(bytes, "LIT1", MAGIC_BYTES)) {
        return "not a start-up record";
    }
    if (word_at(bytes + MAGIC_BYTES) != length) {
        return "the length is not the record's";
    }
    size_t end = length - CRC_BYTES;
    uint32_t sum = (uint32_t) word_at(bytes + end) | (uint32_t) word_at(bytes + end + 2) << 16;
    return crc32_standard(bytes, end) == sum ? NULL : "the checksum does not match";
}

static bool name_letter(uint8_t letter)
{
    return letter > 0x20 && letter < 0x7F && letter != '"' && letter != '\\';
}

/* The flags, the controller's name, the id register, the table count and the clock, from `*at`, which ends past them. */
static const char *head(const uint8_t *bytes, size_t end, size_t *at, board_io_init_record_t *record)
{
    record->flags = bytes[6];
    size_t name = bytes[7];
    if (record->flags & ~(BOARD_IO_INIT_EVEN_WINDOWS | BOARD_IO_INIT_RESET_HIGH)) {
        return "an unknown flag";
    }
    if (!name || name > BOARD_IO_INIT_NAME_MAX || end - *at < name + 4) {
        return "no controller name";
    }
    for (size_t index = 0; index < name; index++, (*at)++) {
        if (!name_letter(bytes[*at])) {
            return "no controller name";
        }
        record->controller[index] = (char) bytes[*at];
    }
    record->id_register = bytes[(*at)++];
    record->id_length = bytes[(*at)++];
    record->tables = bytes[(*at)++];
    record->clock_mhz = bytes[(*at)++];
    if (record->id_length > BOARD_IO_INIT_ID_MAX || !record->id_register != !record->id_length) {
        return "a bad id register";
    }
    bool counted = record->tables && record->tables <= BOARD_IO_INIT_TABLES_MAX && (record->id_register || record->tables == 1);
    return counted ? NULL : "a bad number of tables";
}

/* One table from `*at`, which ends past it: its id, length and steps. */
static const char *table_at(const uint8_t *bytes, size_t end, size_t *at, size_t id_length, board_io_init_table_t *table)
{
    if (end - *at < id_length + 2) {
        return "a table runs past the record";
    }
    memcpy(table->id, bytes + *at, id_length);
    *at += id_length;
    table->length = (uint16_t) word_at(bytes + *at);
    *at += 2;
    if (table->length > BOARD_IO_INIT_TABLE_MAX || table->length > end - *at) {
        return "a table is too long";
    }
    table->body = bytes + *at;
    *at += table->length;
    return steps_of(table);
}

static const char *parse(const uint8_t *bytes, size_t length, board_io_init_record_t *record)
{
    const char *why = frame(bytes, length);
    if (why) {
        return why;
    }
    size_t end = length - CRC_BYTES, at = HEADER_BYTES;
    why = head(bytes, end, &at, record);
    for (int index = 0; !why && index < record->tables; index++) {
        why = table_at(bytes, end, &at, record->id_length, &record->table[index]);
    }
    return why ? why : at == end ? NULL : "bytes after the last table";
}

const char *board_io_init_record_parse(const uint8_t *bytes, size_t length, board_io_init_record_t *record)
{
    memset(record, 0, sizeof *record);
    const char *why = parse(bytes, length, record);
    if (why) {
        memset(record, 0, sizeof *record);
    }
    return why;
}

int board_io_init_record_pick(const board_io_init_record_t *record, const uint8_t *id)
{
    if (!record->id_register) {
        return record->tables ? 0 : -1;
    }
    for (int index = 0; id && index < record->tables; index++) {
        if (!memcmp(record->table[index].id, id, record->id_length)) {
            return index;
        }
    }
    return -1;
}

void board_io_init_record_commands(const board_io_init_table_t *table, board_io_lcd_command_t *out)
{
    const uint8_t *step = table->body;
    for (int index = 0; index < table->steps; index++) {
        out[index] = (board_io_lcd_command_t) {.command = step[0], .data = step[1] ? step + STEP_BYTES : NULL, .length = step[1],
                                               .delay_ms = step[2]};
        step += STEP_BYTES + step[1];
    }
}

static int nibble(char letter)
{
    return letter >= '0' && letter <= '9' ? letter - '0' : letter >= 'a' && letter <= 'f' ? letter - 'a' + 10
         : letter >= 'A' && letter <= 'F' ? letter - 'A' + 10 : -1;
}

/* A decimal of at most 4 digits and one space after it; -1 for anything else. */
static int number(const char **text)
{
    int value = 0, digits = 0;
    for (; **text >= '0' && **text <= '9' && digits < 5; (*text)++, digits++) {
        value = value * 10 + (**text - '0');
    }
    if (!digits || digits > 4 || **text != ' ') {
        return -1;
    }
    (*text)++;
    return value;
}

static void drop(board_io_init_feed_t *feed)
{
    free(feed->bytes);
    *feed = (board_io_init_feed_t) {0};
}

/* The line's bytes appended; NULL, or why not. */
static const char *take(board_io_init_feed_t *feed, const char *args)
{
    int offset = number(&args), total = offset < 0 ? -1 : number(&args);
    if (total < HEADER_BYTES + CRC_BYTES || total > BOARD_IO_INIT_RECORD_MAX) {
        return "a line is <offset> <total> <hex>, a record at most 4096 bytes";
    }
    if (!offset) {
        drop(feed);
        feed->bytes = malloc((size_t) total);
        feed->total = (uint16_t) total;
        if (!feed->bytes) {
            return "no memory";
        }
    }
    if (!feed->bytes || offset != feed->got || total != feed->total) {
        return "a line is missing; send the record again from offset 0";
    }
    size_t digits = strlen(args);
    if (!digits || digits % 2 || digits / 2 > (size_t) (feed->total - feed->got)) {
        return "the bytes are cut short or too many";
    }
    for (size_t index = 0; index < digits; index += 2) {
        int high = nibble(args[index]), low = nibble(args[index + 1]);
        if (high < 0 || low < 0) {
            return "not hex";
        }
        feed->bytes[feed->got++] = (uint8_t) (high << 4 | low);
    }
    return NULL;
}

board_io_init_fed_t board_io_init_feed(board_io_init_feed_t *feed, const char *args, const char **why)
{
    *why = NULL;
    if (!strcmp(args, "clear")) {
        drop(feed);
        return BOARD_IO_INIT_CLEARED;
    }
    *why = take(feed, args);
    if (!*why && feed->got < feed->total) {
        return BOARD_IO_INIT_MORE;
    }
    board_io_init_record_t record;
    *why = *why ? *why : board_io_init_record_parse(feed->bytes, feed->total, &record);
    if (*why) {
        drop(feed);
        return BOARD_IO_INIT_REFUSED;
    }
    return BOARD_IO_INIT_COMPLETE;
}
