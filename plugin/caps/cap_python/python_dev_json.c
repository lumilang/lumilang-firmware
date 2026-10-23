/* JSON both ways for lumilang.render() and lumilang.document(): the port's ROM level has no `json` module, and a document is
 * a dict to the script. Depth-bounded both ways (LUMILANG_MAX_DEPTH is far below 32), never recursing past it. Scanned
 * and compiled only under PANEL_DEV_PYTHON=1. @req DEV-49 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "py/objlist.h"
#include "py/objstr.h"
#include "py/runtime.h"

#include "python_dev.h"

#define DEPTH_MAX 32

typedef struct { char *out; size_t used, room; } writer_t;

static void put(writer_t *writer, const char *text, size_t length)
{
    if (writer->used + length + 1 > writer->room)
        mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("render: the document is over %d bytes as JSON"), (int) writer->room - 1);
    memcpy(writer->out + writer->used, text, length);
    writer->used += length;
    writer->out[writer->used] = '\0';
}

static void put_string(writer_t *writer, const char *text, size_t length)
{
    put(writer, "\"", 1);
    for (size_t index = 0; index < length; index++) {
        unsigned char c = (unsigned char) text[index];
        char escaped[8];
        if (c == '"' || c == '\\') {
            escaped[0] = '\\';
            escaped[1] = (char) c;
            put(writer, escaped, 2);
        } else if (c < 0x20) {
            put(writer, escaped, (size_t) snprintf(escaped, sizeof escaped, "\\u%04x", c));
        } else {
            put(writer, (const char *) &c, 1);
        }
    }
    put(writer, "\"", 1);
}

static void write_value(writer_t *writer, mp_obj_t value, int depth);

static void write_dict(writer_t *writer, mp_obj_t value, int depth)
{
    mp_map_t *map = mp_obj_dict_get_map(value);
    bool first = true;
    put(writer, "{", 1);
    for (size_t slot = 0; slot < map->alloc; slot++) {
        if (!mp_map_slot_is_filled(map, slot)) continue;
        if (!mp_obj_is_str(map->table[slot].key)) mp_raise_TypeError(MP_ERROR_TEXT("render: an object's keys are strings"));
        if (!first) put(writer, ",", 1);
        first = false;
        size_t length = 0;
        const char *key = mp_obj_str_get_data(map->table[slot].key, &length);
        put_string(writer, key, length);
        put(writer, ":", 1);
        write_value(writer, map->table[slot].value, depth + 1);
    }
    put(writer, "}", 1);
}

static void write_list(writer_t *writer, mp_obj_t value, int depth)
{
    size_t count = 0;
    mp_obj_t *items = NULL;
    mp_obj_get_array(value, &count, &items);
    put(writer, "[", 1);
    for (size_t index = 0; index < count; index++) {
        if (index) put(writer, ",", 1);
        write_value(writer, items[index], depth + 1);
    }
    put(writer, "]", 1);
}

/* None, a bool, an int, a finite float or a str; false when `value` is none of them. */
static bool write_scalar(writer_t *writer, mp_obj_t value)
{
    char number[32];
    if (value == mp_const_none) {
        put(writer, "null", 4);
    } else if (mp_obj_is_bool(value)) {
        mp_obj_is_true(value) ? put(writer, "true", 4) : put(writer, "false", 5);
    } else if (mp_obj_is_int(value)) {
        put(writer, number, (size_t) snprintf(number, sizeof number, "%ld", (long) mp_obj_get_int(value)));
    } else if (mp_obj_is_float(value)) {
        double real = (double) mp_obj_get_float(value);
        if (!isfinite(real)) mp_raise_ValueError(MP_ERROR_TEXT("render: a number is finite"));
        put(writer, number, (size_t) snprintf(number, sizeof number, "%.9g", real));
    } else if (mp_obj_is_str(value)) {
        size_t length = 0;
        const char *text = mp_obj_str_get_data(value, &length);
        put_string(writer, text, length);
    } else {
        return false;
    }
    return true;
}

static void write_value(writer_t *writer, mp_obj_t value, int depth)
{
    if (depth > DEPTH_MAX) mp_raise_ValueError(MP_ERROR_TEXT("render: nested deeper than 32"));
    if (write_scalar(writer, value)) return;
    if (mp_obj_is_type(value, &mp_type_dict)) {
        write_dict(writer, value, depth);
    } else if (mp_obj_is_type(value, &mp_type_list) || mp_obj_is_type(value, &mp_type_tuple)) {
        write_list(writer, value, depth);
    } else {
        mp_raise_TypeError(MP_ERROR_TEXT("render: a document holds dicts, lists, strings, numbers, booleans and None"));
    }
}

size_t python_dev_json_write(void *value, char *out, size_t room)
{
    writer_t writer = { out, 0, room };
    out[0] = '\0';
    write_value(&writer, (mp_obj_t) value, 0);
    return writer.used;
}

/* ------------------------------------------------------------------------------------------------ reading -- */

typedef struct { const char *text; size_t at, length; } reader_t;

static MP_NORETURN void broke(reader_t *reader)
{
    mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("document: JSON breaks at byte %d"), (int) reader->at);
}

static void blank(reader_t *reader)
{
    while (reader->at < reader->length && reader->text[reader->at] && strchr(" \t\r\n", reader->text[reader->at])) reader->at++;
}

static bool word(reader_t *reader, const char *literal)
{
    size_t length = strlen(literal);
    if (reader->length - reader->at < length || memcmp(reader->text + reader->at, literal, length)) return false;
    reader->at += length;
    return true;
}

static int hex4(reader_t *reader)
{
    if (reader->length - reader->at < 4) broke(reader);
    char digits[5] = {0};
    memcpy(digits, reader->text + reader->at, 4);
    char *end;
    long value = strtol(digits, &end, 16);
    if (*end) broke(reader);
    reader->at += 4;
    return (int) value;
}

static mp_obj_t read_string(reader_t *reader)
{
    vstr_t text;
    vstr_init(&text, 16);
    reader->at++;   /* the quote */
    for (;;) {
        if (reader->at >= reader->length) broke(reader);
        char c = reader->text[reader->at++];
        if (c == '"') break;
        if (c != '\\') {
            vstr_add_byte(&text, (byte) c);
            continue;
        }
        if (reader->at >= reader->length) broke(reader);
        char escape = reader->text[reader->at++];
        static const char ESCAPES[] = "\"\\/bfnrt", REPLACE[] = "\"\\/\b\f\n\r\t";
        const char *plain = escape ? strchr(ESCAPES, escape) : NULL;   /* strchr finds the terminator too */
        if (plain) {
            vstr_add_byte(&text, (byte) REPLACE[plain - ESCAPES]);
        } else if (escape == 'u') {
            unsigned code = (unsigned) hex4(reader);
            if (code >= 0xD800 && code < 0xDC00 && word(reader, "\\u")) code = 0x10000 + ((code - 0xD800) << 10) + ((unsigned) hex4(reader) - 0xDC00);
            /* UTF-8 by hand: the port's ROM level has no unicode strings, and the renderer reads UTF-8. */
            if (code < 0x80) {
                vstr_add_byte(&text, (byte) code);
            } else if (code < 0x800) {
                vstr_add_byte(&text, (byte) (0xC0 | code >> 6));
                vstr_add_byte(&text, (byte) (0x80 | (code & 0x3F)));
            } else if (code < 0x10000) {
                vstr_add_byte(&text, (byte) (0xE0 | code >> 12));
                vstr_add_byte(&text, (byte) (0x80 | ((code >> 6) & 0x3F)));
                vstr_add_byte(&text, (byte) (0x80 | (code & 0x3F)));
            } else {
                vstr_add_byte(&text, (byte) (0xF0 | code >> 18));
                vstr_add_byte(&text, (byte) (0x80 | ((code >> 12) & 0x3F)));
                vstr_add_byte(&text, (byte) (0x80 | ((code >> 6) & 0x3F)));
                vstr_add_byte(&text, (byte) (0x80 | (code & 0x3F)));
            }
        } else {
            broke(reader);
        }
    }
    return mp_obj_new_str_from_vstr(&text);
}

static mp_obj_t read_value(reader_t *reader, int depth);

static mp_obj_t read_object(reader_t *reader, int depth)
{
    mp_obj_t dict = mp_obj_new_dict(0);
    reader->at++;
    blank(reader);
    if (word(reader, "}")) return dict;
    for (;;) {
        blank(reader);
        if (reader->at >= reader->length || reader->text[reader->at] != '"') broke(reader);
        mp_obj_t key = read_string(reader);
        blank(reader);
        if (!word(reader, ":")) broke(reader);
        mp_obj_dict_store(dict, key, read_value(reader, depth + 1));
        blank(reader);
        if (word(reader, "}")) return dict;
        if (!word(reader, ",")) broke(reader);
    }
}

static mp_obj_t read_array(reader_t *reader, int depth)
{
    mp_obj_t list = mp_obj_new_list(0, NULL);
    reader->at++;
    blank(reader);
    if (word(reader, "]")) return list;
    for (;;) {
        mp_obj_list_append(list, read_value(reader, depth + 1));
        blank(reader);
        if (word(reader, "]")) return list;
        if (!word(reader, ",")) broke(reader);
    }
}

/* An int while it fits a small int, else a float. */
static mp_obj_t read_number(reader_t *reader)
{
    size_t start = reader->at;
    bool real = false;
    while (reader->at < reader->length && reader->text[reader->at] && strchr("+-0123456789.eE", reader->text[reader->at])) {
        real |= strchr(".eE", reader->text[reader->at]) != NULL;
        reader->at++;
    }
    if (reader->at == start || reader->at - start > 30) broke(reader);
    char number[32];
    memcpy(number, reader->text + start, reader->at - start);
    number[reader->at - start] = '\0';
    char *end;
    if (!real) {
        long long whole = strtoll(number, &end, 10);
        if (!*end && whole >= -0x3FFFFFFFLL && whole <= 0x3FFFFFFFLL) return mp_obj_new_int((mp_int_t) whole);
    }
    double value = strtod(number, &end);
    if (*end) broke(reader);
    return mp_obj_new_float((mp_float_t) value);
}

static mp_obj_t read_value(reader_t *reader, int depth)
{
    if (depth > DEPTH_MAX) mp_raise_ValueError(MP_ERROR_TEXT("document: nested deeper than 32"));
    blank(reader);
    if (reader->at >= reader->length) broke(reader);
    char c = reader->text[reader->at];
    if (c == '"') return read_string(reader);
    if (c == '{') return read_object(reader, depth);
    if (c == '[') return read_array(reader, depth);
    if (word(reader, "true")) return mp_const_true;
    if (word(reader, "false")) return mp_const_false;
    if (word(reader, "null")) return mp_const_none;
    return read_number(reader);
}

void *python_dev_json_read(const char *text, size_t length)
{
    reader_t reader = { text, 0, length };
    mp_obj_t value = read_value(&reader, 0);
    blank(&reader);
    if (reader.at != length) broke(&reader);
    return value;
}
