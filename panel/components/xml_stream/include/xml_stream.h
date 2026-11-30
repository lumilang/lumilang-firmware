#pragma once
/* `xml_stream`: json_stream's shape (PLG-59) for XML, on yxml (deps/yxml.json). Bytes are fed in any-sized pieces, in
 * order, once each; a name, value or entity may straddle calls; memory does not grow with the document. @req PLG-121 */
/* PATH SYNTAX: `/`-separated element names matched by local name (a device's `s:` or `u:` prefix is ignored); `^` is
 * any element; a last `@name` is an attribute. `/root/device/serviceList/service/controlURL` answers once per service,
 * as it closes. A value is its element's own text and CDATA, entities resolved to UTF-8; a child's text is not in it. */
#include <stdbool.h>
#include <stddef.h>

/* Elements deep a document may nest before it is refused: json_stream's limit. */
#define XML_STREAM_MAX_LEVELS 16
/* Paths one xml_stream_t tracks. */
#define XML_STREAM_MAX_PATHS 32

/* One resolved value, as json_stream_value_fn: `path_index` indexes the paths given to xml_stream_open(). Hazard:
 * `data`/`length` point into the scratch buffer and last only for this call. `truncated`: the value did not fit the
 * scratch, or a wanted child element interrupted it, and `data` is its first `length` bytes. */
typedef void (*xml_stream_value_callback)(void *context, size_t path_index, const char *data, size_t length, bool truncated);

typedef struct xml_stream xml_stream_t;

/* Whether xml_stream_open() takes this path: it tells a refused path apart from no memory. */
bool xml_stream_path_parses(const char *path);

/* Start tracking `paths`: one allocation, a fixed few hundred bytes. Hazard: the path strings and `scratch`
 * are the caller's and must outlive this xml_stream_t. NULL when a path does not parse, is deeper than
 * XML_STREAM_MAX_LEVELS, there are more than XML_STREAM_MAX_PATHS, or on no memory. */
xml_stream_t *xml_stream_open(const char *const paths[], size_t path_count, char *scratch, size_t scratch_room,
                              xml_stream_value_callback on_value, void *context);

/* Feed the next `length` bytes, calling `on_value` zero or more times. False once on a malformed document (a syntax
 * error, an unknown entity, a mismatched end tag, a name over the tokenizer's stack, nested deeper than
 * XML_STREAM_MAX_LEVELS) and on every call after. */
bool xml_stream_feed(xml_stream_t *stream, const void *data, size_t length);

/* No more bytes are coming: was that a whole document? False, latching xml_stream_error(), when it was cut. */
bool xml_stream_end(xml_stream_t *stream);

/* True once a feed refused the document or xml_stream_end() found it unfinished. Latched. */
bool xml_stream_error(const xml_stream_t *stream);

/* Free it, whatever was fed. */
void xml_stream_close(xml_stream_t *stream);
