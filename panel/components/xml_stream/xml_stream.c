/* xml_stream.h on yxml: per depth, the set of paths whose segments so far match; a value collected into the caller's
 * scratch from its element's start (or attribute's) to its end. @req PLG-121 */
#include "xml_stream.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* yxml's one file in this unit, as json_stream.c carries lwjson; its own code is not held to this tree's warnings. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#pragma GCC diagnostic ignored "-Wsign-compare"
#include "yxml.c"
#pragma GCC diagnostic pop

#define XML_STREAM_STACK 512   /* yxml's names: every open element's and the current attribute's, NUL-separated */

struct xml_stream {
    yxml_t parser;
    const char *const *paths;
    uint8_t segments[XML_STREAM_MAX_PATHS];
    size_t path_count;
    uint32_t matching[XML_STREAM_MAX_LEVELS + 1];   /* bit p: paths[p]'s first `depth` segments match the open elements */
    unsigned depth;
    char *scratch;
    size_t scratch_cap, used;
    unsigned collecting;   /* the depth whose text goes into the scratch, 0 for none */
    unsigned interrupted;  /* a wanted element whose value a wanted child took: delivered empty and truncated */
    bool truncated, failed;
    xml_stream_value_callback on_value;
    void *context;
    unsigned char stack[XML_STREAM_STACK];
};

/* Segment `index` (0-based) of `path` and its length. */
static const char *segment(const char *path, unsigned index, size_t *length)
{
    const char *at = path + 1;
    while (index--) at = strchr(at, '/') + 1;
    const char *end = strchr(at, '/');
    *length = end ? (size_t) (end - at) : strlen(at);
    return at;
}

static bool name_matches(const char *want, size_t want_length, const char *name)
{
    const char *colon = strchr(name, ':');
    const char *local = colon ? colon + 1 : name;
    return (want_length == 1 && want[0] == '^') || (strlen(local) == want_length && !memcmp(local, want, want_length));
}

/* A path's segment count, or 0 when it does not parse or is too deep. */
static size_t path_segments(const char *path)
{
    size_t count = 0;
    if (!path || path[0] != '/' || !path[1]) return 0;
    for (const char *at = path; at; at = strchr(at + 1, '/')) {
        if (at[1] == '/' || at[1] == '\0') return 0;
        count++;
    }
    size_t last_length;
    const char *last = segment(path, (unsigned) count - 1, &last_length);
    bool attribute = last[0] == '@';
    if (attribute && (count < 2 || last_length < 2)) return 0;
    return count - attribute > XML_STREAM_MAX_LEVELS ? 0 : count;
}

bool xml_stream_path_parses(const char *path)
{
    return path_segments(path) != 0;
}

xml_stream_t *xml_stream_open(const char *const paths[], size_t path_count, char *scratch, size_t scratch_room,
                              xml_stream_value_callback on_value, void *context)
{
    if (!path_count || path_count > XML_STREAM_MAX_PATHS || !scratch || !scratch_room || !on_value) return NULL;
    xml_stream_t *stream = calloc(1, sizeof *stream);
    if (!stream) return NULL;
    for (size_t index = 0; index < path_count; index++) {
        size_t count = path_segments(paths[index]);
        if (!count) {
            free(stream);
            return NULL;
        }
        stream->segments[index] = (uint8_t) count;
    }
    stream->paths = paths;
    stream->path_count = path_count;
    stream->matching[0] = path_count == 32 ? UINT32_MAX : (UINT32_C(1) << path_count) - 1;
    stream->scratch = scratch;
    stream->scratch_cap = scratch_room;
    stream->on_value = on_value;
    stream->context = context;
    yxml_init(&stream->parser, stream->stack, sizeof stream->stack);
    return stream;
}

static void add(xml_stream_t *stream, const char *bytes)
{
    for (; *bytes; bytes++) {
        if (stream->used < stream->scratch_cap) stream->scratch[stream->used++] = *bytes;
        else stream->truncated = true;
    }
}

/* The scratch now belongs to `depth` (an element, or an attribute of the element at `depth`). */
static void begin(xml_stream_t *stream, unsigned depth)
{
    if (stream->collecting && stream->collecting != depth) stream->interrupted = stream->collecting;
    stream->collecting = depth;
    stream->used = 0;
    stream->truncated = false;
}

/* The paths in `wanted` that end in an element (or, with `attribute`, in the current attribute) get the scratch. */
static void deliver(xml_stream_t *stream, uint32_t wanted, bool attribute)
{
    for (size_t index = 0; index < stream->path_count; index++) {
        if (!(wanted & (UINT32_C(1) << index))) continue;
        size_t length;
        const char *last = segment(stream->paths[index], stream->segments[index] - 1u, &length);
        if ((last[0] == '@') != attribute) continue;
        if (attribute && !name_matches(last + 1, length - 1, stream->parser.attr)) continue;
        stream->on_value(stream->context, index, stream->scratch, stream->used, stream->truncated);
    }
}

/* The paths of `matching` that end at `depth` with an element, or with an attribute of it. */
static uint32_t ending_at(const xml_stream_t *stream, uint32_t matching, unsigned depth, bool attribute)
{
    uint32_t ends = 0;
    for (size_t index = 0; index < stream->path_count; index++) {
        if (!(matching & (UINT32_C(1) << index))) continue;
        size_t length;
        const char *last = segment(stream->paths[index], stream->segments[index] - 1u, &length);
        bool is_attribute = last[0] == '@';
        if (is_attribute == attribute && stream->segments[index] == depth + (attribute ? 1u : 0u)) ends |= UINT32_C(1) << index;
    }
    return ends;
}

static void element_start(xml_stream_t *stream)
{
    if (++stream->depth > XML_STREAM_MAX_LEVELS) {
        stream->failed = true;
        return;
    }
    uint32_t matching = 0, parent = stream->matching[stream->depth - 1];
    for (size_t index = 0; index < stream->path_count; index++) {
        if (!(parent & (UINT32_C(1) << index)) || stream->segments[index] < stream->depth) continue;
        size_t length;
        const char *want = segment(stream->paths[index], stream->depth - 1, &length);
        if (want[0] != '@' && name_matches(want, length, stream->parser.elem)) matching |= UINT32_C(1) << index;
    }
    stream->matching[stream->depth] = matching;
    if (ending_at(stream, matching, stream->depth, false)) begin(stream, stream->depth);
}

static void element_end(xml_stream_t *stream)
{
    uint32_t ends = ending_at(stream, stream->matching[stream->depth], stream->depth, false);
    if (ends && stream->interrupted == stream->depth) {
        stream->used = 0;
        stream->truncated = true;
        deliver(stream, ends, false);
        stream->interrupted = 0;
    } else if (ends && stream->collecting == stream->depth) {
        deliver(stream, ends, false);
    }
    if (stream->collecting == stream->depth) stream->collecting = 0;
    stream->depth--;
}

static void attribute_end(xml_stream_t *stream)
{
    uint32_t ends = ending_at(stream, stream->matching[stream->depth], stream->depth, true);
    if (ends) deliver(stream, ends, true);
    if (ends && !ending_at(stream, stream->matching[stream->depth], stream->depth, false)) stream->collecting = 0;
    if (stream->collecting == stream->depth) {   /* the element's own text starts after its attributes */
        stream->used = 0;
        stream->truncated = false;
    }
}

static void token(xml_stream_t *stream, yxml_ret_t token)
{
    bool attribute_wanted = token >= YXML_ATTRSTART && token <= YXML_ATTRVAL && ending_at(stream, stream->matching[stream->depth], stream->depth, true);
    switch (token) {
    case YXML_ELEMSTART:
        element_start(stream);
        break;
    case YXML_CONTENT:
        if (stream->collecting == stream->depth) add(stream, stream->parser.data);
        break;
    case YXML_ELEMEND:
        element_end(stream);
        break;
    case YXML_ATTRSTART:
        if (attribute_wanted) begin(stream, stream->depth);
        break;
    case YXML_ATTRVAL:
        if (attribute_wanted) add(stream, stream->parser.data);
        break;
    case YXML_ATTREND:
        attribute_end(stream);
        break;
    default:
        break;
    }
}

bool xml_stream_feed(xml_stream_t *stream, const void *data, size_t length)
{
    const unsigned char *bytes = data;
    for (size_t index = 0; index < length && !stream->failed; index++) {
        yxml_ret_t result = yxml_parse(&stream->parser, bytes[index]);
        if (result < 0) stream->failed = true;
        else if (result != YXML_OK) token(stream, result);
    }
    return !stream->failed;
}

bool xml_stream_end(xml_stream_t *stream)
{
    if (!stream->failed && yxml_eof(&stream->parser) != YXML_OK) stream->failed = true;
    return !stream->failed;
}

bool xml_stream_error(const xml_stream_t *stream)
{
    return stream->failed;
}

void xml_stream_close(xml_stream_t *stream)
{
    free(stream);
}
