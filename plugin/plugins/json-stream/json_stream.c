/* @req PLG-59
 *
 * json-stream on MaJerle/lwjson's stream parser (display-fleet#922), compiled
 * into this TU with its own limits and renamed symbols so luminode.c's copy
 * coexists. Each query path counts how many of its leading segments match the
 * parser's position; a member name is compared chunk by chunk, escapes as
 * written. lwjson keeps escapes raw and takes any run of non-delimiters as a
 * number, so this file checks both and decodes a delivered string. Hazard:
 * lwjson refuses a bare root scalar; json_stream_end() reports it unfinished.
 */
#include "json_stream.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Before the lwjson include. An object level takes two stack entries (itself and its member name). */
#define LWJSON_IGNORE_USER_OPTS
#define LWJSON_CFG_STREAM_STACK_SIZE        (2 * JSON_STREAM_MAX_LEVELS)   // namecheck: ok lwjson's own option name
#define LWJSON_CFG_STREAM_KEY_MAX_LEN       1   // namecheck: ok lwjson's own option name
#define LWJSON_CFG_STREAM_STRING_MAX_LEN    15   // namecheck: ok lwjson's own option name
#define LWJSON_CFG_STREAM_PRIMITIVE_MAX_LEN 64

#define lwjson_stream_init          js_lwjson_stream_init
#define lwjson_stream_set_user_data js_lwjson_stream_set_user_data
#define lwjson_stream_get_user_data js_lwjson_stream_get_user_data
#define lwjson_stream_reset         js_lwjson_stream_reset
#define lwjson_stream_parse         js_lwjson_stream_parse

#include "../lwjson/lwjson_stream.c"

/* One query path, pointing into the caller's string. */
typedef struct {
    const char *text;      /* "/a/b/^/c" */
    uint8_t     segments;  /* how many segments it has */
    uint8_t     matched;   /* how many of them match the parser's position */
    bool        key_equal; /* the member name arriving still equals segment `matched` */
} query_path_t;

struct json_stream {
    lwjson_stream_parser_t p;

    json_stream_value_fn on_value;
    void                 *value_ctx;

    char   *scratch;
    size_t  scratch_cap;

    /* The one in-flight string value (lwjson delivers a long one in several
     * chunks, each its own event, the last flagged is_last). */
    bool    str_open;
    int     str_idx;     /* matched path index, or -1 while discarding */
    size_t  str_len;
    bool    str_trunc;

    size_t   key_length;     /* bytes of the member name arriving so far */
    uint16_t escape_unit;    /* the \u code unit being read */
    uint8_t  escape_step;    /* 0 none, 1 after a backslash, 2-5 in a \u with step - 2 digits read */
    bool     want_low;       /* a high surrogate was read; a low one must follow */
    bool     value_string;   /* what json_stream_value_is_string() answers */
    bool     after_comma;    /* lwjson takes `,}` and `,]`; JSON does not */

    bool    started;
    bool    done;
    bool    error;

    size_t       path_count;
    query_path_t paths[];   /* path_count of them, allocated with the struct */
};

/* Segment `index` of a path that starts with '/': its first byte, its length in *length. */
static const char *segment(const char *path, size_t index, size_t *length)
{
    const char *start = path + 1;
    for (; index; index--) {
        start = strchr(start, '/') + 1;
    }
    const char *slash = strchr(start, '/');
    *length = slash ? (size_t) (slash - start) : strlen(start);
    return start;
}

/* How many segments "/a/b/^/c" has; 0 when it does not start with '/', has
 * an empty segment, or is deeper than a document this parser accepts. */
static size_t count_segments(const char *path)
{
    if (!path || path[0] != '/') {
        return 0;
    }
    size_t count = 0;
    for (const char *start = path + 1;; count++) {
        const char *slash = strchr(start, '/');
        if ((slash ? slash : start + strlen(start)) == start) {
            return 0;
        }
        if (!slash) {
            return count + 1 > LWJSON_CFG_STREAM_STACK_SIZE ? 0 : count + 1;
        }
        start = slash + 1;
    }
}

/* The parser's position as a path depth: one segment per member name and per array on its stack. */
static size_t position_depth(const lwjson_stream_parser_t *parser)
{
    size_t depth = 0;
    for (size_t level = 0; level < parser->stack_pos; level++) {
        depth += parser->stack[level].type == LWJSON_STREAM_TYPE_KEY || parser->stack[level].type == LWJSON_STREAM_TYPE_ARRAY;
    }
    return depth;
}

/* Forget what the parser has popped since the last event: no path matches deeper than the position. */
static size_t settle(json_stream_t *js)
{
    size_t depth = position_depth(&js->p);
    for (size_t index = 0; index < js->path_count; index++) {
        if (js->paths[index].matched > depth) {
            js->paths[index].matched = (uint8_t) depth;
        }
    }
    return depth;
}

/* The path whose every segment matches the position the value sits at, or -1. */
static int match_current(json_stream_t *js)
{
    size_t depth = settle(js);
    for (size_t index = 0; index < js->path_count; index++) {
        if (js->paths[index].matched == depth && js->paths[index].segments == depth) {
            return (int) index;
        }
    }
    return -1;
}

/* An array is about to be pushed: a path whose next segment is `^` matches one deeper. */
static void on_array(json_stream_t *js)
{
    size_t depth = settle(js), length;
    for (size_t index = 0; index < js->path_count; index++) {
        query_path_t *path = &js->paths[index];
        if (path->matched == depth && depth < path->segments
            && *segment(path->text, depth, &length) == '^' && length == 1) {
            path->matched++;
        }
    }
}

/* One chunk of a member name; on its last, a path whose next segment equals the whole name matches one deeper. */
static void on_key_chunk(json_stream_t *js, const lwjson_stream_parser_t *parser)
{
    size_t depth = settle(js), length;
    bool first = js->key_length == 0;
    for (size_t index = 0; index < js->path_count; index++) {
        query_path_t *path = &js->paths[index];
        if (path->matched != depth || depth >= path->segments) {
            continue;
        }
        const char *name = segment(path->text, depth, &length);
        path->key_equal = (first || path->key_equal) && js->key_length + parser->data.str.buff_pos <= length
                          && !memcmp(name + js->key_length, parser->data.str.buff, parser->data.str.buff_pos);
        if (parser->data.str.is_last && path->key_equal
            && js->key_length + parser->data.str.buff_pos == length && !(length == 1 && name[0] == '^')) {
            path->matched++;
        }
    }
    js->key_length = parser->data.str.is_last ? 0 : js->key_length + parser->data.str.buff_pos;
}

/* A hex digit's value, or 16 for any other byte. */
static unsigned hex_digit(char byte)
{
    char lower = (char) (byte | 0x20);
    return byte >= '0' && byte <= '9' ? (unsigned) (byte - '0')
         : lower >= 'a' && lower <= 'f' ? (unsigned) (lower - 'a' + 10) : 16;
}

/* One byte of a string or key body against JSON's escape grammar, as cJSON
 * reads it: \u code units pair into surrogates or are refused. False on a
 * byte that breaks it. */
static bool escape_byte(json_stream_t *js, char byte)
{
    if (js->escape_step == 0) {
        js->escape_step = byte == '\\';
        return byte == '\\' || !js->want_low;
    }
    if (js->escape_step == 1) {
        js->escape_step = byte == 'u' ? 2 : 0;
        js->escape_unit = 0;
        return byte == 'u' || (!js->want_low && byte && strchr("\"\\/bfnrt", byte));
    }
    unsigned digit = hex_digit(byte);
    if (digit == 16) {
        return false;
    }
    js->escape_unit = (uint16_t) (js->escape_unit * 16 + digit);
    if (++js->escape_step < 6) {
        return true;
    }
    js->escape_step = 0;
    bool low = js->escape_unit >= 0xDC00 && js->escape_unit <= 0xDFFF;
    if (js->want_low != low) {
        return false;
    }
    js->want_low = js->escape_unit >= 0xD800 && js->escape_unit <= 0xDBFF;
    return true;
}

/* A string or key chunk's bytes through escape_byte(); its last chunk must
 * not end inside an escape or after an unpaired high surrogate. */
static bool escapes_valid(json_stream_t *js, const lwjson_stream_parser_t *parser)
{
    for (size_t offset = 0; offset < parser->data.str.buff_pos; offset++) {
        if (!escape_byte(js, parser->data.str.buff[offset])) {
            return false;
        }
    }
    return !parser->data.str.is_last || (js->escape_step == 0 && !js->want_low);
}

static unsigned hex_unit(const char *text)
{
    unsigned unit = 0;
    for (int digit = 0; digit < 4; digit++) {
        unit = unit * 16 + hex_digit(text[digit]);
    }
    return unit;
}

/* Resolve the escapes of an already-checked string in place, to UTF-8; an
 * escape cut by a truncated capture is dropped. The decoded length. */
static size_t decode_escapes(char *text, size_t length)
{
    size_t out = 0, at = 0;
    while (at < length) {
        if (text[at] != '\\') {
            text[out++] = text[at++];
            continue;
        }
        if (at + 1 >= length) {
            break;
        }
        char kind = text[at + 1];
        if (kind != 'u') {
            const char *pair = strchr("b\bf\fn\nr\rt\t", kind);
            text[out++] = pair ? pair[1] : kind;
            at += 2;
            continue;
        }
        if (at + 6 > length) {
            break;
        }
        unsigned long point = hex_unit(text + at + 2);
        if (point >= 0xD800 && point <= 0xDBFF) {
            if (at + 12 > length) {
                break;
            }
            point = 0x10000 + ((point - 0xD800) << 10) + (hex_unit(text + at + 8) - 0xDC00);
            at += 6;
        }
        at += 6;
        if (point < 0x80) {
            text[out++] = (char) point;
        } else if (point < 0x800) {
            text[out++] = (char) (0xC0 | point >> 6);
            text[out++] = (char) (0x80 | (point & 0x3F));
        } else if (point < 0x10000) {
            text[out++] = (char) (0xE0 | point >> 12);
            text[out++] = (char) (0x80 | (point >> 6 & 0x3F));
            text[out++] = (char) (0x80 | (point & 0x3F));
        } else {
            text[out++] = (char) (0xF0 | point >> 18);
            text[out++] = (char) (0x80 | (point >> 12 & 0x3F));
            text[out++] = (char) (0x80 | (point >> 6 & 0x3F));
            text[out++] = (char) (0x80 | (point & 0x3F));
        }
    }
    return out;
}

static size_t digit_run(const char *text, size_t length, size_t at)
{
    while (at < length && text[at] >= '0' && text[at] <= '9') {
        at++;
    }
    return at;
}

/* RFC 8259's number grammar; lwjson takes any run of non-delimiters. */
static bool number_valid(const char *text, size_t length)
{
    size_t at = length && text[0] == '-';
    if (at >= length || text[at] < '0' || text[at] > '9') {
        return false;
    }
    at = text[at] == '0' ? at + 1 : digit_run(text, length, at);
    if (at < length && text[at] == '.') {
        size_t end = digit_run(text, length, ++at);
        if (end == at) {
            return false;
        }
        at = end;
    }
    if (at < length && (text[at] | 0x20) == 'e') {
        at++;
        if (at < length && (text[at] == '+' || text[at] == '-')) {
            at++;
        }
        size_t end = digit_run(text, length, at);
        if (end == at) {
            return false;
        }
        at = end;
    }
    return at == length;
}

/* Copy one value chunk into scratch, bounded, flagging truncation. */
static void capture(json_stream_t *js, const char *src, size_t n, bool *trunc,
                    size_t *len)
{
    size_t room = js->scratch_cap - *len;
    if (n > room) {
        n = room;
        *trunc = true;
    }
    memcpy(js->scratch + *len, src, n);
    *len += n;
}

/* A string value arrives as one or more chunks, the last flagged is_last.
 * Decide the match on the first chunk; the stack does not move across the rest. */
static void on_string_chunk(json_stream_t *js, const lwjson_stream_parser_t *p)
{
    if (!js->str_open) {
        js->str_open = true;
        js->str_idx = match_current(js);
        js->str_len = 0;
        js->str_trunc = false;
    }
    if (js->str_idx >= 0) {
        capture(js, p->data.str.buff, p->data.str.buff_pos, &js->str_trunc,
                &js->str_len);
    }
    if (p->data.str.is_last) {
        if (js->str_idx >= 0 && js->on_value) {
            js->value_string = true;
            js->on_value(js->value_ctx, (size_t) js->str_idx, js->scratch,
                         decode_escapes(js->scratch, js->str_len), js->str_trunc);
        }
        js->str_open = false;
    }
}

/* A primitive (true/false/null/number) arrives whole, its text in prim.buff. */
static void on_primitive(json_stream_t *js, const lwjson_stream_parser_t *p)
{
    int idx = match_current(js);
    if (idx < 0 || !js->on_value) {
        return;
    }
    size_t len = 0;
    bool trunc = false;
    capture(js, p->data.prim.buff, p->data.prim.buff_pos, &trunc, &len);
    js->value_string = false;
    js->on_value(js->value_ctx, (size_t) idx, js->scratch, len, trunc);
}

/* Containers open on the stack now, before this one is pushed. */
static size_t containers_open(const lwjson_stream_parser_t *parser)
{
    size_t open = 0;
    for (size_t level = 0; level < parser->stack_pos; level++) {
        open += parser->stack[level].type == LWJSON_STREAM_TYPE_OBJECT || parser->stack[level].type == LWJSON_STREAM_TYPE_ARRAY;
    }
    return open;
}

/* What lwjson takes and JSON does not: a bad escape in a string or name, a number outside RFC 8259. */
static bool token_valid(json_stream_t *js, const lwjson_stream_parser_t *parser, lwjson_stream_type_t type)
{
    if (type == LWJSON_STREAM_TYPE_STRING || type == LWJSON_STREAM_TYPE_KEY) {
        return escapes_valid(js, parser);
    }
    return type != LWJSON_STREAM_TYPE_NUMBER || number_valid(parser->data.prim.buff, parser->data.prim.buff_pos);
}

static void on_event(lwjson_stream_parser_t *p, lwjson_stream_type_t type)
{
    json_stream_t *js = lwjson_stream_get_user_data(p);
    if (js->error) {
        return;
    }
    if (!token_valid(js, p, type)) {
        js->error = true;
    } else if (type == LWJSON_STREAM_TYPE_OBJECT || type == LWJSON_STREAM_TYPE_ARRAY) {
        js->started = true;
        js->error = containers_open(p) >= JSON_STREAM_MAX_LEVELS;
        if (type == LWJSON_STREAM_TYPE_ARRAY) {
            on_array(js);
        }
    } else if (type == LWJSON_STREAM_TYPE_KEY) {
        on_key_chunk(js, p);
    } else if (type == LWJSON_STREAM_TYPE_STRING) {
        on_string_chunk(js, p);
    } else if (type == LWJSON_STREAM_TYPE_TRUE || type == LWJSON_STREAM_TYPE_FALSE
               || type == LWJSON_STREAM_TYPE_NULL || type == LWJSON_STREAM_TYPE_NUMBER) {
        on_primitive(js, p);
    }
    /* OBJECT_END / ARRAY_END need nothing: settle() reads the popped stack at the next event. */
}

json_stream_t *json_stream_open(const char *const paths[], size_t n_paths,
                                char *value_scratch, size_t value_scratch_cap,
                                json_stream_value_fn on_value, void *ctx)
{
    if (!value_scratch || value_scratch_cap == 0 || (n_paths && !paths)
        || n_paths > (SIZE_MAX - sizeof(json_stream_t)) / sizeof(query_path_t)) {
        return NULL;
    }
    json_stream_t *js = calloc(1, sizeof(*js) + n_paths * sizeof(query_path_t));
    if (!js) {
        return NULL;
    }
    for (size_t i = 0; i < n_paths; i++) {
        size_t segments = count_segments(paths[i]);
        if (!segments) {
            free(js);
            return NULL;
        }
        js->paths[i].text = paths[i];
        js->paths[i].segments = (uint8_t) segments;
    }
    js->path_count = n_paths;
    js->on_value = on_value;
    js->value_ctx = ctx;
    js->scratch = value_scratch;
    js->scratch_cap = value_scratch_cap;
    js->str_idx = -1;
    lwjson_stream_init(&js->p, on_event);
    lwjson_stream_set_user_data(&js->p, js);
    return js;
}

bool json_stream_feed(json_stream_t *js, const void *data, size_t len)
{
    if (!js || js->error) {
        return false;
    }
    const char *b = data;
    for (size_t i = 0; i < len; i++) {
        if (js->p.parse_state != LWJSON_STREAM_STATE_PARSING_STRING && !prv_is_space_char_ext(b[i])) {
            if (js->after_comma && (b[i] == '}' || b[i] == ']')) {
                js->error = true;
                return false;
            }
            js->after_comma = b[i] == ',';
        }
        lwjsonr_t r = lwjson_stream_parse(&js->p, b[i]);
        if (js->error) {
            return false;   /* too deep, or an escape or a number on_event() refused */
        }
        if (r == lwjsonSTREAMINPROG || r == lwjsonSTREAMWAITFIRSTCHAR) {
            if (r == lwjsonSTREAMINPROG) {
                js->done = false;   /* content after a completed document */
            }
            continue;
        }
        if (r == lwjsonSTREAMDONE) {
            js->started = true;
            js->done = true;
            continue;
        }
        js->error = true;
        return false;
    }
    return true;
}

bool json_stream_end(json_stream_t *js)
{
    if (!js) {
        return false;
    }
    if (!js->error && (!js->started || !js->done)) {
        js->error = true;
    }
    return !js->error;
}

bool json_stream_value_is_string(const json_stream_t *js)
{
    return js && js->value_string;
}

bool json_stream_error(const json_stream_t *js)
{
    return js && js->error;
}

void json_stream_close(json_stream_t *js)
{
    free(js);
}
