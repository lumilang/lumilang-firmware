#pragma once
/*
 * `json_stream` — pick named fields out of a JSON document as bytes arrive,
 * in memory that does not grow with the document. A panel component that
 * panel/main and plugins share (PLG-59), on MaJerle/lwjson's stream parser. It
 * knows nothing about HTTP, MQTT or OTA: whoever has the bytes feeds them in
 * any-sized pieces, in order, once each, and a value or key may straddle any
 * number of calls (test_json_stream.c's boundary-split cases prove it).
 */
/*
 * PATHS are jq's (https://jqlang.org/manual/): `.device.modelName` is a nested scalar; `.items[].id` one value per
 * element; `.[].id` the same when the array is the document root; `."odd name"` and `.["odd name"]` a name that is no
 * plain word, without backslashes. `[]` calls `on_value` once per element as it closes, never buffering the array.
 * Unlike jq, `[]` finds nothing in an object, so an object never passes for a list, and a missing name is not
 * reported as null. Any other jq (`.[0]`, `.a?`, `|`) is refused at the open. The older "/items/^/id" is still read.
 */
#include <stdbool.h>
#include <stddef.h>

/* Arrays and objects deep a document may nest before it is refused (DEV-21). */
#define JSON_STREAM_MAX_LEVELS  16

/* One resolved value. `path_index` indexes the `paths[]` given to
 * json_stream_open(): which query this answers, the same for every element a
 * `[]` path matches. Hazard: `data`/`len` point into the scratch buffer and
 * last only for this call. `truncated`: the value did not fit the scratch,
 * and `data` is its first `len` bytes, never a silently short value. */
typedef void (*json_stream_value_fn)(void *ctx, size_t path_index,
                                     const char *data, size_t len,
                                     bool truncated);
/* A string value arrives with its escapes resolved to UTF-8 (a `\u0000` is a NUL inside `len`); a number, `true`,
 * `false` or `null` as its literal text. A member name is matched with its escapes resolved. */

typedef struct json_stream json_stream_t;

/* Whether json_stream_open() takes this path: it tells a refused path apart from no memory. */
bool json_stream_path_parses(const char *path);

/* One step of a path: into the member `name`, or with NULL into each element (`[]`). */
typedef struct {
    const char *name;
    size_t      length;
} json_path_step_t;

/* Reads the step at *at and moves *at past it; `first` where the path starts. False, *at as it was, when none starts
 * here: the path ended, or this is something else. */
bool json_path_step(const char **at, bool first, json_path_step_t *step);

/* How many bytes at `text` make a plain name, 0 for none: letters, `_` and, after the first, digits. */
size_t json_path_word(const char *text);

/* Start tracking `paths` (syntax above): one allocation, a fixed few hundred bytes plus one entry per
 * path. Hazard: the path strings are read in place and `value_scratch` - the one buffer a value is copied
 * into, sized to the widest field wanted - is the caller's; both must outlive this json_stream_t. NULL when
 * a path does not parse or is deeper than any accepted document, or on no memory; never a subset. */
json_stream_t *json_stream_open(const char *const paths[], size_t n_paths,
                                char *value_scratch, size_t value_scratch_cap,
                                json_stream_value_fn on_value, void *ctx);

/* Feed the next `len` bytes of the document, in order, exactly once each -
 * this call's own buffer does not need to survive past it, and nothing
 * before it needs to either; that is the entire point. Calls `on_value`
 * zero or more times before returning. Returns false once on a malformed
 * document (not valid JSON - a bad escape or number anywhere included - or
 * nested deeper than JSON_STREAM_MAX_LEVELS)
 * and every call after; check json_stream_error() to tell that apart from
 * "fed nothing new to report yet". */
bool json_stream_feed(json_stream_t *js, const void *data, size_t len);

/* No more bytes are coming: was that a whole document? False, latching
 * json_stream_error(), when a container, key, string or scalar is unfinished:
 * every byte of a body cut short (`{"a":1`, issue #488) is legal, so only this
 * call sees the missing end. Call it once, after the last feed, and only when
 * the source really ended; a caller that stopped the fetch early has a prefix
 * on purpose. */
bool json_stream_end(json_stream_t *js);

/* python_json.c's 16, its wrapper array, and one more so its own depth refusal comes first. */
#define JSON_STREAM_TOKEN_LEVELS  18

typedef enum {
    JSON_STREAM_TOKEN_OBJECT, JSON_STREAM_TOKEN_ARRAY, JSON_STREAM_TOKEN_CLOSE, JSON_STREAM_TOKEN_NAME,
    JSON_STREAM_TOKEN_STRING, JSON_STREAM_TOKEN_NUMBER, JSON_STREAM_TOKEN_TRUE, JSON_STREAM_TOKEN_FALSE,
    JSON_STREAM_TOKEN_NULL,
} json_stream_token_t;

/* Names and strings in decoded UTF-8 pieces, `last` on the final; numbers as checked text; `data` dies on return. */
typedef void (*json_stream_token_handler)(void *context, json_stream_token_t token, const char *data, size_t length,
                                          bool last);

/* Every token of the document instead of picked paths; fed, ended and closed as above. NULL on no memory. */
json_stream_t *json_stream_open_tokens(json_stream_token_handler on_token, void *context);

/* Inside `on_value` only: whether the value being delivered was a JSON string. */
bool json_stream_value_is_string(const json_stream_t *js);

/* What a delivered value is. */
typedef enum {
    JSON_STREAM_LITERAL,   /* true, false or null */
    JSON_STREAM_NUMBER,
    JSON_STREAM_STRING,
    JSON_STREAM_OBJECT,
    JSON_STREAM_ARRAY,
} json_stream_kind_t;

/* Inside `on_value` only: what the value being delivered is. */
json_stream_kind_t json_stream_value_kind(const json_stream_t *js);

/* A path that ends at an object or array is told `{` or `[` (one byte) as it opens. */
#define JSON_STREAM_CONTAINERS     1u
/* Bytes after the first whole document are ignored, never read as a second one or refused. */
#define JSON_STREAM_FIRST_DOCUMENT 2u

/* Turn on JSON_STREAM_* options, before the first feed. A stream opened without them reads as it always did. */
void json_stream_options(json_stream_t *js, unsigned options);

/* True once json_stream_feed() has refused the document, or
 * json_stream_end() found it unfinished. Latched: stays true for the rest
 * of this json_stream_t's life. */
bool json_stream_error(const json_stream_t *js);

/* Free it. Safe to call with the answers already in hand or the document
 * only partly fed - e.g. after a caller's own sink has everything it
 * needs and stops fetching mid-response (cap_https_get_stream()'s sink
 * returning false is exactly this). */
void json_stream_close(json_stream_t *js);
