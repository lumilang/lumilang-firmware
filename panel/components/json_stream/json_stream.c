/* @req PLG-59: json-stream on lwjson's stream parser, the one copy an image links (the lwjson component), sized here.
 * Lwjson keeps escapes raw and takes any non-delimiter run as a number: names and strings are decoded and checked here.
 * Hazard: lwjson refuses a bare root scalar, so json_stream_end() reports it unfinished. */
#include "json_stream.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "lwjson/lwjson.h"

#define STACK_ENTRIES (2 * JSON_STREAM_TOKEN_LEVELS)   /* an object level takes two: itself and its member name */
#define TEXT_BYTES    16u                             /* a string arrives in parts of up to 15 bytes */
#define NUMBER_BYTES  65u                             /* a number arrives whole, 64 bytes at most */
#define BUFFER_BYTES  (TEXT_BYTES > NUMBER_BYTES ? TEXT_BYTES : NUMBER_BYTES)
_Static_assert(STACK_ENTRIES <= UINT16_MAX && BUFFER_BYTES <= UINT16_MAX && TEXT_BYTES >= 2 && NUMBER_BYTES >= 2,
               "LwJSON's sizes are 16-bit and hold a byte and its terminator");

#define is_json_space(byte) ((byte) == ' ' || (byte) == '\t' || (byte) == '\r' || (byte) == '\n' || (byte) == '\f')   /* as lwjson's */

/* One query path, pointing into the caller's string. */
typedef struct {
    const char *text;      /* `.a.b[].c` */
    uint8_t     segments;  /* how many steps it has */
    uint8_t     matched;   /* how many of them match the parser's position */
    bool        key_equal; /* the member name arriving still equals step `matched` */
} query_path_t;

struct json_stream {
    lwjson_stream_parser_t p;
    lwjson_stream_stack_t  stack[STACK_ENTRIES];
    char                   text[BUFFER_BYTES];   /* a name, string or number as lwjson reads it */

    json_stream_value_fn on_value;
    json_stream_token_handler on_token;
    void                 *value_ctx;

    char   *scratch;
    size_t  scratch_cap;

    /* The one in-flight string value (lwjson delivers a long one in several
     * chunks, each its own event, the last flagged is_last). */
    bool    str_open;
    bool    str_trunc;
    bool    key_open;
    int     str_idx;     /* matched path index, or -1 while discarding */
    size_t  str_len;

    size_t   key_length;     /* decoded bytes of the member name arriving so far */
    uint16_t escape_unit;    /* the \u code unit being read */
    uint16_t high_unit;      /* the high surrogate waiting for its low one */
    uint8_t  escape_step;    /* 0 none, 1 after a backslash, 2-5 in a \u with step - 2 digits read */
    bool     want_low;       /* a high surrogate was read; a low one must follow */
    uint8_t  value_kind;     /* the json_stream_kind_t json_stream_value_kind() answers */
    uint8_t  options;        /* JSON_STREAM_* */
    bool     after_comma;    /* lwjson takes `,}` and `,]`; JSON does not */

    bool    started;
    bool    done;
    bool    error;

    size_t       path_count;
    query_path_t paths[];   /* path_count of them, allocated with the struct */
};

/* A step of the older spelling, /a/b/^/c; `name` is past its slash. */
static bool slash_step(const char **at, const char *name, json_path_step_t *step)
{
    size_t length = strcspn(name, "/");
    bool each = length == 1 && *name == '^';
    *step = (json_path_step_t) {each ? NULL : name, each ? 0 : length};
    *at += length ? length + 1 : 0;   /* an empty one stays where it is, so that the path does not pass for a whole one */
    return length != 0;
}

bool json_path_step(const char **at, bool first, json_path_step_t *step)
{
    const char *from = *at;
    if (*from == '/') {
        return slash_step(at, from + 1, step);
    }
    bool dot = *from == '.';
    from += dot;
    bool bracket = *from == '[';
    from += bracket;
    if (first && !dot) {
        return false;
    }
    *step = (json_path_step_t) {NULL, 0};
    if (bracket && *from == ']') {
        *at = from + 1;
        return true;
    }
    bool quoted = *from == '"';
    from += quoted;
    size_t length = quoted ? strcspn(from, "\"\\") : json_path_word(from);
    if (quoted ? from[length] != '"' || (!dot && !bracket) : !length || !dot || bracket) {
        return false;
    }
    *step = (json_path_step_t) {from, length};
    from += length + quoted;
    if (bracket && *from++ != ']') {
        return false;
    }
    *at = from;
    return true;
}

size_t json_path_word(const char *text)
{
    size_t length = 0;
    for (;; length++) {
        char lower = (char) (text[length] | 0x20);
        bool digit = text[length] >= '0' && text[length] <= '9';
        if (!(lower >= 'a' && lower <= 'z') && text[length] != '_' && !(digit && length)) {
            return (unsigned char) text[length] < 0x80 ? length : 0;   /* `größe` is no plain name, nor is its `gr` */
        }
    }
}

/* Step `index` of a path that parses. */
static json_path_step_t step_at(const char *path, size_t index)
{
    json_path_step_t step;
    json_path_step(&path, true, &step);
    while (index--) {
        json_path_step(&path, false, &step);
    }
    return step;
}

/* How many steps `.a.b[].c` has; 0 when it is no path of ours, `.` alone, or deeper than a document this parser accepts. */
static size_t count_segments(const char *path)
{
    json_path_step_t step;
    size_t count = 0;
    while (path && json_path_step(&path, count == 0, &step)) {
        count++;
    }
    return !path || *path || count > 2 * JSON_STREAM_MAX_LEVELS ? 0 : count;
}

bool json_stream_path_parses(const char *path)
{
    return count_segments(path) != 0;
}

/* The parser's position as a path depth: one step per member name and per array on its stack. */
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

/* The path whose every step matches the position the value sits at, or -1. */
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

/* An array is about to be pushed: a path whose next step is `[]` matches one deeper. */
static void on_array(json_stream_t *js)
{
    size_t depth = settle(js);
    for (size_t index = 0; index < js->path_count; index++) {
        query_path_t *path = &js->paths[index];
        if (path->matched == depth && depth < path->segments && !step_at(path->text, depth).name) {
            path->matched++;
        }
    }
}

/* A hex digit's value, or 16 for any other byte. */
static unsigned hex_digit(char byte)
{
    char lower = (char) (byte | 0x20);
    return byte >= '0' && byte <= '9' ? (unsigned) (byte - '0')
         : lower >= 'a' && lower <= 'f' ? (unsigned) (lower - 'a' + 10) : 16;
}

/* `point` as UTF-8 into `out`; how many bytes. */
static int utf8_put(unsigned long point, char *out)
{
    if (point < 0x80) {
        out[0] = (char) point;
        return 1;
    }
    int count = point < 0x800 ? 2 : point < 0x10000 ? 3 : 4;
    for (int at = count - 1; at > 0; at--, point >>= 6) {
        out[at] = (char) (0x80 | (point & 0x3F));
    }
    static const unsigned char lead[] = {0, 0, 0xC0, 0xE0, 0xF0};
    out[0] = (char) (lead[count] | point);
    return count;
}

/* What `\byte` stands for, or 0 where JSON allows no such escape. */
static char simple_escape(char byte)
{
    for (const char *pair = "\"\"\\\\//b\bf\fn\nr\rt\t"; *pair; pair += 2) {
        if (*pair == byte) {
            return pair[1];
        }
    }
    return 0;
}

/* A \u code unit just completed: -1 for a lone low or an unpaired high
 * surrogate, 0 while a high one waits, else the bytes it decodes to. */
static int code_unit(json_stream_t *js, char *out)
{
    unsigned unit = js->escape_unit;
    bool low = unit >= 0xDC00 && unit <= 0xDFFF;
    if (js->want_low != low) {
        return -1;
    }
    js->want_low = unit >= 0xD800 && unit <= 0xDBFF;
    if (js->want_low) {
        js->high_unit = (uint16_t) unit;
        return 0;
    }
    return utf8_put(low ? 0x10000 + ((unsigned long) (js->high_unit - 0xD800) << 10) + (unit - 0xDC00) : unit, out);
}

/* One byte of a string or name body against JSON's escape grammar, as cJSON
 * reads it. -1 on a byte that breaks it, else how many decoded bytes it
 * completes into `out`. */
static int escape_byte(json_stream_t *js, char byte, char *out)
{
    if (js->escape_step == 0) {
        js->escape_step = byte == '\\';
        out[0] = byte;
        return byte == '\\' ? 0 : js->want_low ? -1 : 1;
    }
    if (js->escape_step == 1) {
        js->escape_step = byte == 'u' ? 2 : 0;
        js->escape_unit = 0;
        out[0] = simple_escape(byte);
        return byte == 'u' ? 0 : out[0] && !js->want_low ? 1 : -1;
    }
    unsigned digit = hex_digit(byte);
    if (digit == 16) {
        return -1;
    }
    js->escape_unit = (uint16_t) (js->escape_unit * 16 + digit);
    if (++js->escape_step < 6) {
        return 0;
    }
    js->escape_step = 0;
    return code_unit(js, out);
}

/* The longest a chunk decodes to: the chunk, plus a code point an escape begun in the last chunk completes. */
#define DECODED_CHUNK_MAX (TEXT_BYTES - 1u + 4u)

/* A string or name chunk, escapes resolved into `out`: its decoded length, or
 * -1 on a bad escape or a last chunk ending inside one. */
static int decode_chunk(json_stream_t *js, const lwjson_stream_parser_t *parser, char *out)
{
    int length = 0;
    for (size_t offset = 0; offset < parser->data.str.buff_pos; offset++) {
        int count = escape_byte(js, parser->data.str.buff[offset], out + length);
        if (count < 0) {
            return -1;
        }
        length += count;
    }
    return parser->data.str.is_last && (js->escape_step || js->want_low) ? -1 : length;
}

/* One chunk of a member name; on its last, a path whose next step is
 * the whole decoded name matches one deeper. */
static void on_key_chunk(json_stream_t *js, const lwjson_stream_parser_t *parser, const char *decoded, int count)
{
    size_t depth = settle(js), arrived = (size_t) count;
    bool first = !js->key_open;
    for (size_t index = 0; index < js->path_count; index++) {
        query_path_t *path = &js->paths[index];
        if (path->matched != depth || depth >= path->segments) {
            continue;
        }
        json_path_step_t step = step_at(path->text, depth);
        path->key_equal = step.name && (first || path->key_equal) && js->key_length + arrived <= step.length
                          && !memcmp(step.name + js->key_length, decoded, arrived);
        if (parser->data.str.is_last && path->key_equal && js->key_length + arrived == step.length) {
            path->matched++;
        }
    }
    js->key_open = !parser->data.str.is_last;
    js->key_length = js->key_open ? js->key_length + arrived : 0;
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
static void on_string_chunk(json_stream_t *js, const lwjson_stream_parser_t *parser, const char *decoded, int count)
{
    if (!js->str_open) {
        js->str_open = true;
        js->str_idx = match_current(js);
        js->str_len = 0;
        js->str_trunc = false;
    }
    if (js->str_idx >= 0) {
        capture(js, decoded, (size_t) count, &js->str_trunc, &js->str_len);
    }
    if (parser->data.str.is_last) {
        if (js->str_idx >= 0 && js->on_value) {
            js->value_kind = JSON_STREAM_STRING;
            js->on_value(js->value_ctx, (size_t) js->str_idx, js->scratch, js->str_len, js->str_trunc);
        }
        js->str_open = false;
    }
}

/* A primitive (true/false/null/number) arrives whole, its text in prim.buff. */
static void on_primitive(json_stream_t *js, const lwjson_stream_parser_t *parser, lwjson_stream_type_t type)
{
    int path_index = match_current(js);
    if (path_index < 0 || !js->on_value) {
        return;
    }
    size_t length = 0;
    bool truncated = false;
    capture(js, parser->data.prim.buff, parser->data.prim.buff_pos, &truncated, &length);
    js->value_kind = type == LWJSON_STREAM_TYPE_NUMBER ? JSON_STREAM_NUMBER : JSON_STREAM_LITERAL;
    js->on_value(js->value_ctx, (size_t) path_index, js->scratch, length, truncated);
}

/* An object or array opening where a path ends, under JSON_STREAM_CONTAINERS; lwjson calls before it pushes. */
static void on_container(json_stream_t *js, lwjson_stream_type_t type)
{
    int path_index = match_current(js);
    if (path_index < 0 || !js->on_value || !(js->options & JSON_STREAM_CONTAINERS)) {
        return;
    }
    bool object = type == LWJSON_STREAM_TYPE_OBJECT;
    js->value_kind = object ? JSON_STREAM_OBJECT : JSON_STREAM_ARRAY;
    js->scratch[0] = object ? '{' : '[';
    js->on_value(js->value_ctx, (size_t) path_index, js->scratch, 1, false);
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

_Static_assert(LWJSON_STREAM_TYPE_FALSE == LWJSON_STREAM_TYPE_TRUE + 1 && LWJSON_STREAM_TYPE_NULL == LWJSON_STREAM_TYPE_TRUE + 2
               && LWJSON_STREAM_TYPE_NUMBER == LWJSON_STREAM_TYPE_TRUE + 3, "emit_token: lwjson's literals run TRUE..NUMBER");

static void emit_token(json_stream_t *js, const lwjson_stream_parser_t *parser, lwjson_stream_type_t type,
                       const char *decoded, int count)
{
    static const signed char TOKENS[] = {
        [LWJSON_STREAM_TYPE_OBJECT] = JSON_STREAM_TOKEN_OBJECT, [LWJSON_STREAM_TYPE_OBJECT_END] = JSON_STREAM_TOKEN_CLOSE,
        [LWJSON_STREAM_TYPE_ARRAY] = JSON_STREAM_TOKEN_ARRAY, [LWJSON_STREAM_TYPE_ARRAY_END] = JSON_STREAM_TOKEN_CLOSE,
        [LWJSON_STREAM_TYPE_KEY] = JSON_STREAM_TOKEN_NAME, [LWJSON_STREAM_TYPE_STRING] = JSON_STREAM_TOKEN_STRING,
        [LWJSON_STREAM_TYPE_NUMBER] = JSON_STREAM_TOKEN_NUMBER, [LWJSON_STREAM_TYPE_TRUE] = JSON_STREAM_TOKEN_TRUE,
        [LWJSON_STREAM_TYPE_FALSE] = JSON_STREAM_TOKEN_FALSE, [LWJSON_STREAM_TYPE_NULL] = JSON_STREAM_TOKEN_NULL,
    };
    bool text = type == LWJSON_STREAM_TYPE_KEY || type == LWJSON_STREAM_TYPE_STRING;
    bool literal = type >= LWJSON_STREAM_TYPE_TRUE;
    js->on_token(js->value_ctx, (json_stream_token_t) TOKENS[type], text ? decoded : parser->data.prim.buff,
                 text ? (size_t) count : literal ? parser->data.prim.buff_pos : 0, !text || parser->data.str.is_last);
}

/* A name or string chunk arrives decoded. */
static void on_parsed(json_stream_t *js, const lwjson_stream_parser_t *parser, lwjson_stream_type_t type,
                      const char *decoded, int count)
{
    if (type == LWJSON_STREAM_TYPE_OBJECT || type == LWJSON_STREAM_TYPE_ARRAY) {
        js->started = true;
        js->error = containers_open(parser) >= (js->on_token ? JSON_STREAM_TOKEN_LEVELS : JSON_STREAM_MAX_LEVELS);
        if (!js->error) {
            on_container(js, type);
        }
        if (type == LWJSON_STREAM_TYPE_ARRAY) {
            on_array(js);
        }
    } else if (type == LWJSON_STREAM_TYPE_KEY) {
        on_key_chunk(js, parser, decoded, count);
    } else if (type == LWJSON_STREAM_TYPE_STRING) {
        on_string_chunk(js, parser, decoded, count);
    } else if (type == LWJSON_STREAM_TYPE_NUMBER && !number_valid(parser->data.prim.buff, parser->data.prim.buff_pos)) {
        js->error = true;   /* lwjson takes any run of non-delimiters as a number */
    } else if (type == LWJSON_STREAM_TYPE_TRUE || type == LWJSON_STREAM_TYPE_FALSE
               || type == LWJSON_STREAM_TYPE_NULL || type == LWJSON_STREAM_TYPE_NUMBER) {
        on_primitive(js, parser, type);
    }
    /* OBJECT_END / ARRAY_END need no path work: settle() reads the popped stack at the next event. */
}

static void on_event(lwjson_stream_parser_t *p, lwjson_stream_type_t type)
{
    json_stream_t *js = p->user_data;
    char decoded[DECODED_CHUNK_MAX];
    int count = 0;
    if (!js->error && (type == LWJSON_STREAM_TYPE_KEY || type == LWJSON_STREAM_TYPE_STRING)) {
        count = decode_chunk(js, p, decoded);
        js->error = count < 0;
    }
    if (js->error) {
        return;
    }
    on_parsed(js, p, type, decoded, count);
    if (js->on_token && !js->error) {
        emit_token(js, p, type, decoded, count);
    }
}

/* One allocation: the parser and `path_count` paths, filled by the caller. */
static json_stream_t *allocate(size_t path_count, void *context)
{
    json_stream_t *js = calloc(1, sizeof(*js) + path_count * sizeof(query_path_t));
    if (js) {
        js->value_ctx = context;
        js->str_idx = -1;
        lwjson_stream_init(&js->p, on_event, js->stack, STACK_ENTRIES, js->text, TEXT_BYTES, NUMBER_BYTES);
        lwjson_stream_set_user_data(&js->p, js);
    }
    return js;
}

json_stream_t *json_stream_open(const char *const paths[], size_t n_paths,
                                char *value_scratch, size_t value_scratch_cap,
                                json_stream_value_fn on_value, void *ctx)
{
    if (!value_scratch || value_scratch_cap == 0 || (n_paths && !paths)
        || n_paths > (SIZE_MAX - sizeof(json_stream_t)) / sizeof(query_path_t)) {
        return NULL;
    }
    json_stream_t *js = allocate(n_paths, ctx);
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
    js->scratch = value_scratch;
    js->scratch_cap = value_scratch_cap;
    return js;
}

json_stream_t *json_stream_open_tokens(json_stream_token_handler on_token, void *context)
{
    json_stream_t *js = on_token ? allocate(0, context) : NULL;
    if (js) {
        js->on_token = on_token;
    }
    return js;
}

/* One byte through lwjson: false when it refuses the document. */
static bool feed_byte(json_stream_t *js, char byte)
{
    if (js->p.parse_state != LWJSON_STREAM_STATE_PARSING_STRING && !is_json_space(byte)) {
        if (js->after_comma && (byte == '}' || byte == ']')) {
            return false;
        }
        js->after_comma = byte == ',';
    }
    lwjsonr_t result = lwjson_stream_parse(&js->p, byte);
    if (js->error) {
        return false;   /* too deep, or an escape or a number on_event() refused */
    }
    if (result == lwjsonSTREAMINPROG) {
        js->done = false;   /* content after a completed document */
    } else if (result == lwjsonSTREAMDONE) {
        js->started = true;
        js->done = true;
    }
    return result == lwjsonSTREAMINPROG || result == lwjsonSTREAMWAITFIRSTCHAR || result == lwjsonSTREAMDONE;
}

bool json_stream_feed(json_stream_t *js, const void *data, size_t length)
{
    if (!js || js->error) {
        return false;
    }
    const char *bytes = data;
    for (size_t at = 0; at < length && !(js->done && (js->options & JSON_STREAM_FIRST_DOCUMENT)); at++) {
        if (!feed_byte(js, bytes[at])) {
            js->error = true;
            return false;
        }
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
    return js && js->value_kind == JSON_STREAM_STRING;
}

json_stream_kind_t json_stream_value_kind(const json_stream_t *js)
{
    return js ? (json_stream_kind_t) js->value_kind : JSON_STREAM_LITERAL;
}

void json_stream_options(json_stream_t *js, unsigned options)
{
    if (js) {
        js->options |= (uint8_t) options;
    }
}

bool json_stream_error(const json_stream_t *js)
{
    return js && js->error;
}

void json_stream_close(json_stream_t *js)
{
    free(js);
}
