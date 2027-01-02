/* One JSON writer and one scalar reader: `json`, lumilang.set's values, lumilang.json.stream, dev render(). @req DEV-49 @req PLG-119 @req PLG-120 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "py/objlist.h"
#include "py/objstr.h"
#include "py/parsenum.h"
#include "py/runtime.h"
#include "py/objint.h"
#include "py/smallint.h"

#include "cap_python.h"
#include "json_stream.h"
#include "python_lumilang_core.h"
#include "python_json.h"

#define DEPTH_MAX 16
/* +-WHOLE_MAX, so a 64-bit host reads as a panel: mp_parse_num_integer reads the magnitude, so a panel cannot reach -2^30. */
#define WHOLE_MAX 0x3FFFFFFFL
#if !defined(__LP64__)
_Static_assert(MP_SMALL_INT_MAX == WHOLE_MAX, "json: WHOLE_MAX is the target's small int");
#endif

static MP_NORETURN void too_deep(void)
{
    mp_raise_ValueError(MP_ERROR_TEXT("json: nested deeper than 16"));
}

/* Text into `text`, `room` bytes with the NUL; past that it raises `over`, naming room - 1. */
typedef struct { vstr_t *text; size_t room; mp_rom_error_text_t over; } bounded_t;

static void bounded_put(void *data, const char *text, size_t length)
{
    bounded_t *sink = data;
    if (sink->text->len + length >= sink->room) mp_raise_msg_varg(&mp_type_ValueError, sink->over, (int) sink->room - 1);
    vstr_add_strn(sink->text, text, length);
}

/* WIRE: compact, UTF-8 as is (the document, lumilang.render); LITERAL: lumilang.set's scalar or flat list; PYTHON: json.dumps as CPython writes it. */
typedef enum { STYLE_WIRE, STYLE_LITERAL, STYLE_PYTHON, STYLE_KEPT } style_t;   /* KEPT: lumilang.storage's, WIRE less what would not read back the same */

/* The bytes JSON escapes short, and each one's letter at the same index. */
static const char ESCAPED[] = "\"\\\n\r\t\b\f", LETTERS[] = "\"\\nrtbf";

static void write_string(const mp_print_t *print, mp_obj_t value, style_t style)
{
    size_t length = 0;
    const char *text = mp_obj_str_get_data(value, &length);
    size_t plain = 0;
    mp_print_str(print, "\"");
    for (size_t index = 0; index < length;) {
        unsigned char character = (unsigned char) text[index];
        bool ascii_only = style == STYLE_PYTHON && character >= 0x80;
        if (!ascii_only && character >= 0x20 && character != '"' && character != '\\') {
            index++;
            continue;
        }
        print->print_strn(print->data, text + plain, index - plain);
        uint32_t point = character;
        size_t step = ascii_only ? python_utf8_sequence((const byte *) text + index, length - index, &point) : 1;
        const char *named = memchr(ESCAPED, character, sizeof ESCAPED - 1);
        if (!step) {   /* not whole UTF-8: one byte as U+FFFD */
            point = 0xFFFD;
            step = 1;
        }
        if (named) {
            mp_printf(print, "\\%c", LETTERS[named - ESCAPED]);
        } else {
            if (point >= 0x10000) {   /* a surrogate pair, as CPython's ensure_ascii writes it */
                mp_printf(print, "\\u%04x", (unsigned) (0xD800 + ((point - 0x10000) >> 10)));
                point = 0xDC00 + ((point - 0x10000) & 0x3FF);
            }
            mp_printf(print, "\\u%04x", (unsigned) point);
        }
        index += step;
        plain = index;
    }
    print->print_strn(print->data, text + plain, length - plain);
    mp_print_str(print, "\"");
}

/* json's floats as repr prints them; lumilang.set's at the "%.6g" LumiLang compares local numbers by. */
static void write_float(const mp_print_t *print, mp_obj_t value, style_t style)
{
    mp_float_t number = mp_obj_get_float(value);
    bool literal = style == STYLE_LITERAL;
    if (!isfinite(number)) {
        mp_raise_ValueError(literal ? MP_ERROR_TEXT("set: a value is a finite number") : MP_ERROR_TEXT("json: a number is finite"));
    }
    if (!literal) {
        mp_obj_print_helper(print, value, PRINT_REPR);
        return;
    }
    char digits[16];
    snprintf(digits, sizeof digits, "%.6g", (double) number);
    mp_print_str(print, digits);
}

static void write_value(const mp_print_t *print, mp_obj_t value, int depth, style_t style);

static void write_object(const mp_print_t *print, mp_map_t *map, int depth, style_t style)
{
    if (depth == DEPTH_MAX) too_deep();
    size_t written = 0;
    mp_print_str(print, "{");
    for (size_t slot = 0; slot < map->alloc; slot++) {
        if (!mp_map_slot_is_filled(map, slot)) continue;
        if (!mp_obj_is_str(map->table[slot].key)) mp_raise_TypeError(MP_ERROR_TEXT("json: an object's keys are strings"));
        if (written++) print->print_strn(print->data, ", ", 1 + (style == STYLE_PYTHON));
        write_string(print, map->table[slot].key, style);
        print->print_strn(print->data, ": ", 1 + (style == STYLE_PYTHON));
        write_value(print, map->table[slot].value, depth + 1, style);
    }
    mp_print_str(print, "}");
}

static void write_array(const mp_print_t *print, mp_obj_t value, int depth, style_t style)
{
    if (depth == DEPTH_MAX) too_deep();
    size_t count = 0;
    mp_obj_t *items = NULL;
    mp_obj_get_array(value, &count, &items);
    mp_print_str(print, "[");
    for (size_t index = 0; index < count; index++) {
        if (index) print->print_strn(print->data, ", ", 1 + (style == STYLE_PYTHON));
        write_value(print, items[index], depth + 1, style);
    }
    mp_print_str(print, "]");
}

/* Whether a whole number reads back whole: the reader keeps 18 digits, and a longer one would come back a float. */
static bool whole_kept(mp_obj_t value)
{
#if MICROPY_LONGINT_IMPL == MICROPY_LONGINT_IMPL_NONE
    long long whole = MP_OBJ_SMALL_INT_VALUE(value);
#else
    long long whole = mp_obj_is_small_int(value) ? MP_OBJ_SMALL_INT_VALUE(value) : ((mp_obj_int_t *) MP_OBJ_TO_PTR(value))->val;
#endif
    return whole > -1000000000000000000LL && whole < 1000000000000000000LL;
}

/* A whole number, any width; lumilang.storage's only when it reads back whole. */
static void write_whole(const mp_print_t *print, mp_obj_t value, style_t style)
{
    if (style == STYLE_KEPT && !whole_kept(value)) mp_raise_ValueError(MP_ERROR_TEXT("storage: a whole number over 18 digits"));
#if MICROPY_LONGINT_IMPL == MICROPY_LONGINT_IMPL_NONE
    mp_printf(print, "%ld", (long) mp_obj_get_int(value));
#else
    mp_obj_print_helper(print, value, PRINT_REPR);   /* any width */
#endif
}

/* STYLE_LITERAL: a lumilang.set value, so a scalar or, at depth 0, a list of them. @req PLG-173 */
static void write_value(const mp_print_t *print, mp_obj_t value, int depth, style_t style)
{
    if (mp_obj_is_bool(value)) {
        mp_print_str(print, mp_obj_is_true(value) ? "true" : "false");
    } else if (mp_obj_is_int(value)) {
        write_whole(print, value, style);
    } else if (mp_obj_is_float(value)) {
        write_float(print, value, style);
    } else if (mp_obj_is_str(value)) {
        write_string(print, value, style);
    } else if (style == STYLE_LITERAL && (depth || !(mp_obj_is_type(value, &mp_type_list) || mp_obj_is_type(value, &mp_type_tuple)))) {
        mp_raise_TypeError(MP_ERROR_TEXT("set: a value is a number, a boolean, a string or a flat list of them"));
    } else if (value == mp_const_none) {
        mp_print_str(print, "null");
    } else if (mp_obj_is_type(value, &mp_type_dict)) {
        write_object(print, mp_obj_dict_get_map(value), depth, style);
    } else if (mp_obj_is_type(value, &mp_type_list) || mp_obj_is_type(value, &mp_type_tuple)) {
        write_array(print, value, depth, style);
    } else {
        mp_raise_TypeError(MP_ERROR_TEXT("json: dicts, lists, tuples, strings, numbers, booleans and None only"));
    }
}

size_t python_json_write(void *value, char *out, size_t room)
{
    vstr_t text;
    vstr_init_fixed_buf(&text, room, out);
    bounded_t sink = { &text, room, MP_ERROR_TEXT("json: over %d bytes") };
    mp_print_t print = { &sink, bounded_put };
    out[0] = '\0';
    write_value(&print, (mp_obj_t) value, 0, STYLE_WIRE);
    vstr_null_terminated_str(&text);
    return text.len;
}

void python_json_kept(void *value, vstr_t *out, size_t room)
{
    bounded_t sink = { out, room, MP_ERROR_TEXT("json: over %d bytes") };
    mp_print_t print = { &sink, bounded_put };
    write_value(&print, (mp_obj_t) value, 0, STYLE_KEPT);
}

void python_literal_text(mp_obj_t value, vstr_t *out)
{
    bounded_t sink = { out, CAP_PYTHON_LITERAL_MAX + 1, MP_ERROR_TEXT("set: a value is at most %d bytes as JSON text, escapes included") };
    mp_print_t print = { &sink, bounded_put };
    write_value(&print, value, 0, STYLE_LITERAL);
}

/* GC-safe only on the C stack, which the collector scans: never malloc it. */
typedef struct {
    mp_obj_t open[DEPTH_MAX + 1];   /* open[0]: the array the text is wrapped in, so a bare scalar parses */
    size_t   count;                 /* containers open, the wrapper included */
    mp_obj_t name;
    vstr_t   text;
    size_t   at, length;
} builder_t;

static MP_NORETURN void broke(size_t at)
{
    mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("json: breaks at byte %d"), (int) at);
}

/* json_stream checked the text: exactly true, false or null by its first byte, else a JSON number. */
void *python_json_scalar(const char *text, size_t length)
{
    if (*text == 't') return mp_const_true;
    if (*text == 'f') return mp_const_false;
    if (*text == 'n') return mp_const_none;
    if (memchr(text, '.', length) || memchr(text, 'e', length) || memchr(text, 'E', length))
        return mp_parse_num_float(text, length, false, NULL);
    nlr_buf_t unwind;
    if (nlr_push(&unwind) == 0) {   /* catches the target's OverflowError past a small int */
#if MICROPY_LONGINT_IMPL == MICROPY_LONGINT_IMPL_NONE
        mp_int_t whole = MP_OBJ_SMALL_INT_VALUE(mp_parse_num_integer(text, length, 10, NULL));
        nlr_pop();
        if (whole >= -WHOLE_MAX && whole <= WHOLE_MAX) return MP_OBJ_NEW_SMALL_INT(whole);
#else   /* a session's: past a small int it is an object, not a raise, and still read as a float */
        mp_obj_t parsed = mp_parse_num_integer(text, length, 10, NULL);
        nlr_pop();
        if (mp_obj_is_small_int(parsed) && MP_OBJ_SMALL_INT_VALUE(parsed) >= -WHOLE_MAX && MP_OBJ_SMALL_INT_VALUE(parsed) <= WHOLE_MAX) return parsed;
#endif
    }
    return mp_parse_num_float(text, length, false, NULL);
}

static void add(builder_t *builder, mp_obj_t value)
{
    mp_obj_t parent = builder->open[builder->count - 1];
    if (mp_obj_is_type(parent, &mp_type_dict)) {
        mp_obj_dict_store(parent, builder->name, value);
    } else {
        if (builder->count == 1 && ((mp_obj_list_t *) MP_OBJ_TO_PTR(parent))->len) broke(builder->at);   /* a second root */
        mp_obj_list_append(parent, value);
    }
}

static void on_token(void *context, json_stream_token_t token, const char *data, size_t length, bool last)
{
    builder_t *builder = context;
    if (token == JSON_STREAM_TOKEN_NAME || token == JSON_STREAM_TOKEN_STRING) {
        vstr_add_strn(&builder->text, data, length);
        if (!last) return;
        mp_obj_t text = mp_obj_new_str(builder->text.buf, builder->text.len);
        vstr_reset(&builder->text);
        if (token == JSON_STREAM_TOKEN_NAME) builder->name = text;
        else add(builder, text);
    } else if (token == JSON_STREAM_TOKEN_OBJECT || token == JSON_STREAM_TOKEN_ARRAY) {
        if (builder->count > DEPTH_MAX) too_deep();
        mp_obj_t container = token == JSON_STREAM_TOKEN_OBJECT ? mp_obj_new_dict(0) : mp_obj_new_list(0, NULL);
        if (builder->count) add(builder, container);
        builder->open[builder->count++] = container;
    } else if (token == JSON_STREAM_TOKEN_CLOSE) {
        if (builder->count == 1 && builder->at < builder->length) broke(builder->at);   /* the text closed the wrapper */
        builder->count--;
    } else {
        add(builder, (mp_obj_t) python_json_scalar(data, length));
    }
}

typedef struct {
    nlr_jump_callback_node_t node;
    json_stream_t *stream;
} held_stream_t;

static void stream_close(void *held) { json_stream_close(((held_stream_t *) held)->stream); }

void *python_json_read(const char *text, size_t length)
{
    builder_t builder = { .length = length };
    vstr_init(&builder.text, 16);
    json_stream_t *stream = json_stream_open_tokens(on_token, &builder);
    held_stream_t held = { .stream = stream };
    if (!stream) mp_raise_msg(&mp_type_MemoryError, MP_ERROR_TEXT("json: no memory for the parser"));
    nlr_push_jump_callback(&held.node, stream_close);   /* a raise and a stop of the script both run it */
    json_stream_feed(stream, "[", 1);
    for (; builder.at < length; builder.at++) {   /* a byte at a time: a refusal names its offset */
        if (!json_stream_feed(stream, text + builder.at, 1)) broke(builder.at);
    }
    if (!json_stream_feed(stream, "]", 1) || !json_stream_end(stream)) broke(length);
    mp_obj_list_t *root = MP_OBJ_TO_PTR(builder.open[0]);
    if (!root->len) broke(length);
    nlr_pop_jump_callback(true);
    return root->items[0];
}

static mp_obj_t json_loads(mp_obj_t text)
{
    size_t length = 0;
    const char *data = mp_obj_str_get_data(text, &length);
    return (mp_obj_t) python_json_read(data, length);
}
static MP_DEFINE_CONST_FUN_OBJ_1(json_loads_obj, json_loads);   // namecheck: ok MicroPython's macro

static mp_obj_t json_dumps(mp_obj_t value)
{
    vstr_t text;
    mp_print_t print;
    vstr_init_print(&text, 64, &print);
    write_value(&print, value, 0, STYLE_PYTHON);
    return mp_obj_new_str_from_vstr(&text);
}
static MP_DEFINE_CONST_FUN_OBJ_1(json_dumps_obj, json_dumps);   // namecheck: ok MicroPython's macro

static const mp_rom_map_elem_t json_globals_table[] = {
    { MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR_json) },
    { MP_ROM_QSTR(MP_QSTR_loads), MP_ROM_PTR(&json_loads_obj) },
    { MP_ROM_QSTR(MP_QSTR_dumps), MP_ROM_PTR(&json_dumps_obj) },
};
static MP_DEFINE_CONST_DICT(json_globals, json_globals_table);   // namecheck: ok MicroPython's macro

const mp_obj_module_t json_module = { .base = { &mp_type_module }, .globals = (mp_obj_dict_t *) &json_globals };
MP_REGISTER_MODULE(MP_QSTR_json, json_module);
