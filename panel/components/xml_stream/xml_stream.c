/* xml_stream.h on yxml: per depth, the set of paths whose steps so far match. Character data goes into the caller's
 * scratch while a wanted element is open, so each value is one stretch of it. @req PLG-121 */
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
    uint8_t steps[XML_STREAM_MAX_PATHS];   /* element steps of each path */
    size_t path_count;
    uint32_t attribute_paths;              /* bit p: paths[p] ends in @name */
    uint32_t matching[XML_STREAM_MAX_LEVELS + 1];   /* bit p: paths[p]'s first `depth` steps match the open elements */
    unsigned depth;
    /* The start tag being read. Whether its element is in a namespace is known only after its attributes. */
    bool tag_open, declaring, declared;
    uint32_t unqualified;                  /* paths that match it only if it is in no namespace */
    uint32_t default_namespace;            /* bit d: the element at depth d has a default namespace in scope */
    size_t tag_start;                      /* attribute values of the start tag are held from here */
    uint32_t attribute, attributes, attribute_cut;   /* paths wanting the current attribute; holding a value; a cut one */
    uint16_t attribute_at[XML_STREAM_MAX_PATHS], attribute_length[XML_STREAM_MAX_PATHS];
    char *scratch;
    size_t scratch_cap, used;
    uint32_t collecting;                   /* bit d: the element at depth d is wanted and open */
    size_t text_at[XML_STREAM_MAX_LEVELS + 1];
    size_t lost, lost_at[XML_STREAM_MAX_LEVELS + 1];   /* text bytes the scratch had no room for */
    bool failed;
    xml_stream_value_callback on_value;
    void *context;
    unsigned char stack[XML_STREAM_STACK];
};

/* The end of the XML name without a colon (NCName) at `at`, or NULL. Outside a string literal XPath takes only some
 * non-ASCII code points in a name, a table we do not hold: `literal` takes any, a plain name none. */
static const char *name_end(const char *at, bool literal)
{
    const unsigned char *byte = (const unsigned char *) at;
    for (;; byte++) {
        bool first = byte == (const unsigned char *) at;
        if ((*byte | 32) >= 'a' && (*byte | 32) <= 'z') continue;
        if (*byte == '_' || (literal && *byte >= 0x80)) continue;
        if (!first && ((*byte >= '0' && *byte <= '9') || *byte == '-' || *byte == '.')) continue;
        return first ? NULL : (const char *) byte;
    }
}

typedef struct {
    const char *name;    /* NULL for `*` */
    size_t length;
    bool any_namespace;  /* `*` and `*[local-name()='n']`; a plain name is an element in no namespace */
} step_t;

/* Reads the element step at `at`: its end, or NULL when it is none of the three. */
static const char *read_step(const char *at, step_t *step)
{
    static const char LOCAL[] = "*[local-name()=";
    *step = (step_t) { .any_namespace = true };
    if (!strncmp(at, LOCAL, sizeof LOCAL - 1)) {
        char quote = at[sizeof LOCAL - 1];
        if (quote != '\'' && quote != '"') return NULL;
        step->name = at + sizeof LOCAL;
        const char *end = name_end(step->name, true);
        if (!end || end[0] != quote || end[1] != ']') return NULL;
        step->length = (size_t) (end - step->name);
        return end + 2;
    }
    if (*at == '*') return at + 1;
    const char *end = name_end(at, false);
    if (end) *step = (step_t) { .name = at, .length = (size_t) (end - at) };
    return end;
}

/* Why the step at `at` is not one of ours. */
static const char *step_refusal(const char *at)
{
    size_t length = strcspn(at, "/");
    if (*at == '/') return "'//' (any depth) is not supported";
    if (!length) return "a path ends in a name, not in /";
    if (*at == '.') return "'.' and '..' are not supported";
    for (size_t index = 0; index < length && !memchr(at, '[', length); index++) {
        if ((unsigned char) at[index] >= 0x80) return "a non-ASCII name is written *[local-name()='name'], and only for an element";
    }
    if (*at == '@') return "an attribute is the last step, /element/@name";
    if (memchr(at, '[', length)) return "of predicates only *[local-name()='name'] is supported";
    if (memchr(at, '(', length)) return "functions are not supported";
    if (memchr(at, '|', length)) return "unions are not supported";
    const char *colon = memchr(at, ':', length);
    if (colon && colon[1] == ':') return "axes are not supported";
    if (colon) return "prefixed names are not supported, write *[local-name()='name']";
    return "a step is a name, * or *[local-name()='name']";
}

/* Reads a whole path: NULL and its counts, or why it is refused. */
static const char *read_path(const char *path, unsigned *steps, bool *attribute)
{
    *steps = 0;
    *attribute = false;
    if (!path || *path != '/') return "a path starts with /";
    if (strchr(path, '^')) return "'^' is the old spelling of any element, XPath writes *";
    for (const char *at = path; *at;) {
        at++;
        const char *end;
        if (*at == '@' && *steps && (end = name_end(at + 1, false)) && !*end) {
            *attribute = true;
            break;
        }
        step_t step;
        end = read_step(at, &step);
        if (!end || (*end && *end != '/')) return step_refusal(at);
        at = end;
        ++*steps;
    }
    return *steps > XML_STREAM_MAX_LEVELS ? "a path is at most 16 elements deep" : NULL;
}

/* Step `index` (0-based) of a path read_path() took. */
static const char *step_of(const char *path, unsigned index, step_t *step)
{
    const char *at = read_step(path + 1, step);
    while (index--) at = read_step(at + 1, step);
    return at;   /* "" or the '/' before the next step or the attribute */
}

const char *xml_stream_path_refusal(const char *path)
{
    unsigned steps;
    bool attribute;
    return read_path(path, &steps, &attribute);
}

xml_stream_t *xml_stream_open(const char *const paths[], size_t path_count, char *scratch, size_t scratch_room,
                              xml_stream_value_callback on_value, void *context)
{
    if (!path_count || path_count > XML_STREAM_MAX_PATHS || !scratch || !scratch_room || !on_value) return NULL;
    xml_stream_t *stream = calloc(1, sizeof *stream);
    if (!stream) return NULL;
    for (size_t index = 0; index < path_count; index++) {
        unsigned steps;
        bool attribute;
        if (read_path(paths[index], &steps, &attribute)) {
            free(stream);
            return NULL;
        }
        stream->steps[index] = (uint8_t) steps;
        if (attribute) stream->attribute_paths |= UINT32_C(1) << index;
    }
    stream->paths = paths;
    stream->path_count = path_count;
    stream->matching[0] = path_count == 32 ? UINT32_MAX : (UINT32_C(1) << path_count) - 1;
    stream->scratch = scratch;
    stream->scratch_cap = scratch_room < UINT16_MAX ? scratch_room : UINT16_MAX;
    stream->on_value = on_value;
    stream->context = context;
    yxml_init(&stream->parser, stream->stack, sizeof stream->stack);
    return stream;
}

/* The paths of `matching[depth]` whose last element step is the element at `depth`. */
static uint32_t ending_here(const xml_stream_t *stream)
{
    uint32_t ends = 0;
    for (size_t index = 0; index < stream->path_count; index++) {
        if (stream->steps[index] == stream->depth) ends |= UINT32_C(1) << index;
    }
    return ends & stream->matching[stream->depth];
}

static void deliver(xml_stream_t *stream, size_t index, size_t at, size_t length, bool truncated)
{
    stream->on_value(stream->context, index, stream->scratch + at, length, truncated);
}

/* The start tag is over: the element's namespace is settled, so are its matches, and its attributes go out. */
static void finish_tag(xml_stream_t *stream)
{
    if (!stream->tag_open) return;
    stream->tag_open = false;
    if (stream->default_namespace >> stream->depth & 1) stream->matching[stream->depth] &= ~stream->unqualified;
    uint32_t ends = ending_here(stream);
    for (size_t index = 0; index < stream->path_count; index++) {
        uint32_t bit = UINT32_C(1) << index;
        if (ends & stream->attributes & bit)
            deliver(stream, index, stream->attribute_at[index], stream->attribute_length[index], stream->attribute_cut & bit);
    }
    stream->used = stream->tag_start;
    if (ends & ~stream->attribute_paths) {
        stream->collecting |= UINT32_C(1) << stream->depth;
        stream->text_at[stream->depth] = stream->used;
        stream->lost_at[stream->depth] = stream->lost;
    }
}

static void element_start(xml_stream_t *stream)
{
    finish_tag(stream);
    if (++stream->depth > XML_STREAM_MAX_LEVELS) {
        stream->failed = true;
        return;
    }
    const char *name = stream->parser.elem, *colon = strchr(name, ':');
    const char *local = colon ? colon + 1 : name;
    size_t local_length = strlen(local);
    uint32_t matching = 0, unqualified = 0, parent = stream->matching[stream->depth - 1];
    for (size_t index = 0; index < stream->path_count; index++) {
        uint32_t bit = UINT32_C(1) << index;
        if (!(parent & bit) || stream->steps[index] < stream->depth) continue;
        step_t step;
        step_of(stream->paths[index], stream->depth - 1, &step);
        if (step.name && (step.length != local_length || memcmp(step.name, local, local_length))) continue;
        if (!step.any_namespace) {
            if (colon) continue;
            unqualified |= bit;
        }
        matching |= bit;
    }
    stream->matching[stream->depth] = matching;
    stream->unqualified = unqualified;
    uint32_t here = UINT32_C(1) << stream->depth;
    stream->default_namespace = (stream->default_namespace & ~here) | ((stream->default_namespace << 1) & here);
    stream->tag_open = true;
    stream->tag_start = stream->used;
    stream->attributes = stream->attribute_cut = 0;
}

static void element_end(xml_stream_t *stream)
{
    finish_tag(stream);
    uint32_t here = UINT32_C(1) << stream->depth;
    if (stream->collecting & here) {
        uint32_t ends = ending_here(stream) & ~stream->attribute_paths;
        size_t at = stream->text_at[stream->depth];
        for (size_t index = 0; index < stream->path_count; index++) {
            if (ends & (UINT32_C(1) << index))
                deliver(stream, index, at, stream->used - at, stream->lost != stream->lost_at[stream->depth]);
        }
        stream->collecting &= ~here;
        if (!stream->collecting) stream->used = 0;
    }
    stream->depth--;
}

/* Appends to the scratch; how many bytes of `bytes` had no room. */
static size_t add(xml_stream_t *stream, const char *bytes)
{
    size_t lost = 0;
    for (; *bytes; bytes++) {
        if (stream->used < stream->scratch_cap) stream->scratch[stream->used++] = *bytes;
        else lost++;
    }
    return lost;
}

/* The paths wanting the attribute that starts. A namespace declaration is no attribute in XPath. */
static void attribute_start(xml_stream_t *stream)
{
    const char *name = stream->parser.attr;
    stream->attribute = 0;
    stream->declaring = !strcmp(name, "xmlns");
    stream->declared = false;
    if (stream->declaring) return;
    uint32_t wanted = ending_here(stream) & stream->attribute_paths;
    for (size_t index = 0; index < stream->path_count; index++) {
        if (!(wanted & (UINT32_C(1) << index))) continue;
        step_t step;
        const char *rest = step_of(stream->paths[index], stream->steps[index] - 1u, &step);
        if (!strcmp(rest + 2, name)) stream->attribute |= UINT32_C(1) << index;   /* rest is "/@name" */
    }
    for (size_t index = 0; index < stream->path_count; index++) {
        if (stream->attribute & (UINT32_C(1) << index)) stream->attribute_at[index] = (uint16_t) stream->used;
    }
}

static void attribute_value(xml_stream_t *stream)
{
    stream->declared = true;
    if (stream->attribute && add(stream, stream->parser.data)) stream->attribute_cut |= stream->attribute;
}

static void attribute_end(xml_stream_t *stream)
{
    if (stream->declaring) {   /* xmlns="" takes the default namespace away */
        uint32_t here = UINT32_C(1) << stream->depth;
        stream->default_namespace = (stream->default_namespace & ~here) | (stream->declared ? here : 0);
    }
    for (size_t index = 0; index < stream->path_count; index++) {
        if (stream->attribute & (UINT32_C(1) << index))
            stream->attribute_length[index] = (uint16_t) (stream->used - stream->attribute_at[index]);
    }
    stream->attributes |= stream->attribute;
    stream->attribute = 0;
}

static void token(xml_stream_t *stream, yxml_ret_t token)
{
    switch (token) {
    case YXML_ELEMSTART:
        element_start(stream);
        break;
    case YXML_CONTENT:
        finish_tag(stream);
        if (stream->collecting) stream->lost += add(stream, stream->parser.data);
        break;
    case YXML_ELEMEND:
        element_end(stream);
        break;
    case YXML_ATTRSTART:
        attribute_start(stream);
        break;
    case YXML_ATTRVAL:
        attribute_value(stream);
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
