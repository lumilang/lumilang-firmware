/* lumilang.json.stream / lumilang.xml.stream: json_stream (PLG-59) and xml_stream (PLG-121) for a dev session, one shape.
 * @req PLG-121 */
#include <string.h>

#include "py/nlr.h"
#include "py/objlist.h"
#include "py/objstr.h"
#include "py/parsenum.h"
#include "py/runtime.h"

#include "json_stream.h"
#include "python_dev.h"
#include "xml_stream.h"

#define STREAM_OPEN_MAX 4u      /* streams open at once in a session */
#define STREAM_PATHS_MAX 32u    /* xml_stream's own limit, held for json too */
#define STREAM_SCRATCH_MIN 16
#define STREAM_SCRATCH_MAX 4096

/* No finaliser in this port: a stream dropped unclosed is freed here when the session's VM ends. */
static struct {
    void *handle;
    bool xml;
} s_open[STREAM_OPEN_MAX];

typedef struct {
    mp_obj_base_t base;
    int slot;            /* index into s_open, -1 once closed */
    bool xml;
    mp_obj_t paths;      /* the path strs, kept alive: the parser reads them in place */
    const char **path_text;
    char *scratch;
    mp_obj_t found;      /* this feed's (index, value, truncated) tuples */
    size_t fed;          /* bytes fed, for the error's offset */
} stream_object_t;

static const mp_obj_type_t json_stream_type;
static const mp_obj_type_t xml_stream_type;

static const char *grammar(const stream_object_t *stream)
{
    return stream->xml ? "xml" : "json";
}

static void release(stream_object_t *stream)
{
    if (stream->slot < 0) return;
    if (stream->xml) xml_stream_close(s_open[stream->slot].handle);
    else json_stream_close(s_open[stream->slot].handle);
    s_open[stream->slot].handle = NULL;
    stream->slot = -1;
}

void python_dev_stream_release_all(void)
{
    for (size_t slot = 0; slot < STREAM_OPEN_MAX; slot++) {
        if (!s_open[slot].handle) continue;
        if (s_open[slot].xml) xml_stream_close(s_open[slot].handle);
        else json_stream_close(s_open[slot].handle);
        s_open[slot].handle = NULL;
    }
}

/* A JSON literal as its Python value: true, false, null, an int or a float. */
static mp_obj_t json_literal(const char *data, size_t length)
{
    if (length == 4 && !memcmp(data, "true", 4)) return mp_const_true;
    if (length == 5 && !memcmp(data, "false", 5)) return mp_const_false;
    if (length == 4 && !memcmp(data, "null", 4)) return mp_const_none;
    if (memchr(data, '.', length) || memchr(data, 'e', length) || memchr(data, 'E', length)) {
        return mp_parse_num_float(data, length, false, NULL);
    }
    return mp_parse_num_integer(data, length, 10, NULL);
}

static void found(stream_object_t *stream, size_t index, mp_obj_t value, bool truncated)
{
    mp_obj_t items[3] = { MP_OBJ_NEW_SMALL_INT(index), value, mp_obj_new_bool(truncated) };
    mp_obj_list_append(stream->found, mp_obj_new_tuple(3, items));
}

static void on_json(void *context, size_t path_index, const char *data, size_t length, bool truncated)
{
    stream_object_t *stream = context;
    bool text = truncated || json_stream_value_is_string(s_open[stream->slot].handle);
    found(stream, path_index, text ? mp_obj_new_str(data, length) : json_literal(data, length), truncated);
}

static void on_xml(void *context, size_t path_index, const char *data, size_t length, bool truncated)
{
    found(context, path_index, mp_obj_new_str(data, length), truncated);
}

static const char *parsed_path(bool xml, size_t index, mp_obj_t object)
{
    const char *path = mp_obj_str_get_str(object);
    if (!(xml ? xml_stream_path_parses(path) : json_stream_path_parses(path))) {
        mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("%s: path %u does not parse: '%s'"), xml ? "xml" : "json", (unsigned) index, path);
    }
    return path;
}

/* stream(paths, scratch=1024): paths is a list or tuple of 1 to 32 path strs. */
static mp_obj_t stream_open(bool xml, size_t count, const mp_obj_t *positional, mp_map_t *keywords)
{
    enum { PATHS, SCRATCH };
    static const mp_arg_t allowed[] = {
        { MP_QSTR_paths, MP_ARG_REQUIRED | MP_ARG_OBJ, { .u_obj = MP_OBJ_NULL } },
        { MP_QSTR_scratch, MP_ARG_KW_ONLY | MP_ARG_INT, { .u_int = 1024 } },
    };
    mp_arg_val_t values[MP_ARRAY_SIZE(allowed)];
    mp_arg_parse_all(count, positional, keywords, MP_ARRAY_SIZE(allowed), allowed, values);
    const char *name = xml ? "xml" : "json";
    size_t path_count;
    mp_obj_t *paths;
    mp_obj_get_array(values[PATHS].u_obj, &path_count, &paths);
    if (!path_count || path_count > STREAM_PATHS_MAX) mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("%s: 1 to 32 paths"), name);
    mp_int_t scratch = values[SCRATCH].u_int;
    if (scratch < STREAM_SCRATCH_MIN || scratch > STREAM_SCRATCH_MAX) {
        mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("%s: scratch is 16 to 4096 bytes"), name);
    }
    int slot = -1;
    for (size_t index = 0; index < STREAM_OPEN_MAX && slot < 0; index++) {
        if (!s_open[index].handle) slot = (int) index;
    }
    if (slot < 0) mp_raise_msg_varg(&mp_type_OSError, MP_ERROR_TEXT("%s: 4 streams are open; close one"), name);
    stream_object_t *stream = mp_obj_malloc(stream_object_t, xml ? &xml_stream_type : &json_stream_type);
    stream->slot = -1;
    stream->xml = xml;
    stream->paths = mp_obj_new_tuple(path_count, paths);
    stream->path_text = m_new(const char *, path_count);
    for (size_t index = 0; index < path_count; index++) stream->path_text[index] = parsed_path(xml, index, paths[index]);
    stream->scratch = m_new(char, (size_t) scratch);
    stream->found = mp_const_none;
    stream->fed = 0;
    void *handle = xml ? (void *) xml_stream_open(stream->path_text, path_count, stream->scratch, (size_t) scratch, on_xml, stream)
                       : (void *) json_stream_open(stream->path_text, path_count, stream->scratch, (size_t) scratch, on_json, stream);
    if (!handle) mp_raise_msg_varg(&mp_type_MemoryError, MP_ERROR_TEXT("%s: no memory for a stream"), name);
    s_open[slot].handle = handle;
    s_open[slot].xml = xml;
    stream->slot = slot;
    return MP_OBJ_FROM_PTR(stream);
}

static mp_obj_t json_open(size_t count, const mp_obj_t *positional, mp_map_t *keywords)
{
    return stream_open(false, count, positional, keywords);
}
static MP_DEFINE_CONST_FUN_OBJ_KW(json_open_obj, 1, json_open);   // namecheck: ok MicroPython's macro

static mp_obj_t xml_open(size_t count, const mp_obj_t *positional, mp_map_t *keywords)
{
    return stream_open(true, count, positional, keywords);
}
static MP_DEFINE_CONST_FUN_OBJ_KW(xml_open_obj, 1, xml_open);   // namecheck: ok MicroPython's macro

static stream_object_t *open_stream(mp_obj_t self)
{
    stream_object_t *stream = MP_OBJ_TO_PTR(self);
    if (stream->slot < 0) mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("%s: the stream is closed"), grammar(stream));
    return stream;
}

/* feed(chunk): the values this str or bytes chunk completes; ValueError, closing the stream, on a malformed document. */
static mp_obj_t stream_feed(mp_obj_t self, mp_obj_t chunk)
{
    stream_object_t *stream = open_stream(self);
    size_t length;
    const char *data = mp_obj_str_get_data(chunk, &length);
    stream->found = mp_obj_new_list(0, NULL);
    bool good = false;
    nlr_buf_t jump;
    if (nlr_push(&jump) == 0) {
        good = stream->xml ? xml_stream_feed(s_open[stream->slot].handle, data, length)
                           : json_stream_feed(s_open[stream->slot].handle, data, length);
        nlr_pop();
    } else {
        release(stream);   /* a value's allocation failed mid-feed: the parser's state is lost */
        nlr_jump(jump.ret_val);
    }
    stream->fed += length;
    mp_obj_t values = stream->found;
    stream->found = mp_const_none;
    if (!good) {
        release(stream);
        mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("%s: the document is malformed by byte %d"), grammar(stream), (int) stream->fed);
    }
    return values;
}
static MP_DEFINE_CONST_FUN_OBJ_2(stream_feed_obj, stream_feed);   // namecheck: ok MicroPython's macro

/* end(): the source ended; ValueError, closing the stream, when the document was cut. */
static mp_obj_t stream_end(mp_obj_t self)
{
    stream_object_t *stream = open_stream(self);
    bool whole = stream->xml ? xml_stream_end(s_open[stream->slot].handle) : json_stream_end(s_open[stream->slot].handle);
    release(stream);
    if (!whole) mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("%s: the document ends unfinished at byte %d"), grammar(stream), (int) stream->fed);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(stream_end_obj, stream_end);   // namecheck: ok MicroPython's macro

/* close(): frees the parser; a stream stopped early on purpose is closed, not ended. */
static mp_obj_t stream_close(mp_obj_t self)
{
    release(MP_OBJ_TO_PTR(self));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(stream_close_obj, stream_close);   // namecheck: ok MicroPython's macro

static const mp_rom_map_elem_t stream_locals_table[] = {
    { MP_ROM_QSTR(MP_QSTR_feed), MP_ROM_PTR(&stream_feed_obj) },
    { MP_ROM_QSTR(MP_QSTR_end), MP_ROM_PTR(&stream_end_obj) },
    { MP_ROM_QSTR(MP_QSTR_close), MP_ROM_PTR(&stream_close_obj) },
};
static MP_DEFINE_CONST_DICT(stream_locals, stream_locals_table);   // namecheck: ok MicroPython's macro

static MP_DEFINE_CONST_OBJ_TYPE(json_stream_type, MP_QSTR_json_stream, MP_TYPE_FLAG_NONE, locals_dict, &stream_locals);   // namecheck: ok MicroPython's macro
static MP_DEFINE_CONST_OBJ_TYPE(xml_stream_type, MP_QSTR_xml_stream, MP_TYPE_FLAG_NONE, locals_dict, &stream_locals);   // namecheck: ok MicroPython's macro

static const mp_rom_map_elem_t json_globals_table[] = {
    { MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR_json) },
    { MP_ROM_QSTR(MP_QSTR_stream), MP_ROM_PTR(&json_open_obj) },
};
static MP_DEFINE_CONST_DICT(json_globals, json_globals_table);   // namecheck: ok MicroPython's macro
const mp_obj_module_t json_stream_module = { .base = { &mp_type_module }, .globals = (mp_obj_dict_t *) &json_globals };

static const mp_rom_map_elem_t xml_globals_table[] = {
    { MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR_xml) },
    { MP_ROM_QSTR(MP_QSTR_stream), MP_ROM_PTR(&xml_open_obj) },
};
static MP_DEFINE_CONST_DICT(xml_globals, xml_globals_table);   // namecheck: ok MicroPython's macro
const mp_obj_module_t xml_stream_module = { .base = { &mp_type_module }, .globals = (mp_obj_dict_t *) &xml_globals };
