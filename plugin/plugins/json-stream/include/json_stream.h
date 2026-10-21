#pragma once
/*
 * `json_stream` — pick named fields out of a JSON document as bytes arrive,
 * in memory that does not grow with the document. A `kind: "library"` plugin
 * (PLG-3), built on MaJerle/lwjson's stream parser (display-fleet#922). It
 * knows nothing about HTTP, MQTT or OTA: whoever has the bytes feeds them in
 * any-sized pieces, in order, once each, and a value or key may straddle any
 * number of calls (test_json_stream.c's boundary-split cases prove it).
 */
/*
 * PATH SYNTAX: a leading `/`, then `/`-separated segments, `^` matching any
 * array index at that position. `/device/modelName` is a nested scalar
 * (Samsung TV's :8001/api/v2/ reply); `/items/^/id` is one value per array
 * element; `/^/id` the same when the array is the document root. A `^` path
 * calls `on_value` once per element as it closes, never buffering the array.
 */
#include <stdbool.h>
#include <stddef.h>

/* How many paths one json_stream_t can track at once, and how deep the
 * document can nest before json_stream_feed() starts refusing it (a
 * refusal, not silent truncation - the same stance cap_https.h's own
 * buffer-overflow refusal takes). Both are about the *query* and the
 * document's *shape*, not its size: a five-byte reply and a five-megabyte
 * one cost the same two numbers here. Small and fixed rather than a third
 * open parameter, because no path this tree or a realistic third-party API
 * needs goes anywhere near either ceiling - PLG-58's `costs:` block is
 * where that claim is measured, not asserted. */
#define JSON_STREAM_MAX_PATHS   8
#define JSON_STREAM_MAX_LEVELS  24
#define JSON_STREAM_KEY_MAX     64

/* One resolved value. `path_index` is the caller's own index into the
 * `paths[]` array passed to json_stream_open() - which query this answers -
 * not which array element matched; a `^` path calls this once per element
 * with the same `path_index` every time. `data`/`len` point into this
 * json_stream_t's own scratch buffer and are valid only for the duration of
 * this call - copy out what you need before returning. `truncated` is true
 * when the value existed but did not fit the scratch buffer
 * json_stream_open() was given: the bytes handed over are the first
 * `len` of it, not the whole thing, and refusing to guess which
 * middle to keep is why this is a flag rather than a silently short
 * value indistinguishable from a real one. */
typedef void (*json_stream_value_fn)(void *ctx, size_t path_index,
                                     const char *data, size_t len,
                                     bool truncated);

typedef struct json_stream json_stream_t;

/* Start tracking `paths` (JPR syntax, see above; up to
 * JSON_STREAM_MAX_PATHS) against bytes that have not arrived yet.
 * `value_scratch`/`value_scratch_cap` is the one buffer a value is ever
 * copied into before `on_value` sees it - owned by the caller, must outlive
 * this json_stream_t, and is the whole of this module's per-value memory
 * cost: sized to the widest field the caller actually wants (a device name
 * is a few dozen bytes; a GraphQL blob field might be sized larger), not to
 * the document, because nothing here ever holds the document.
 *
 * Returns NULL if `n_paths` is over JSON_STREAM_MAX_PATHS, any path fails
 * to parse, or the underlying allocation failed - refuses rather than
 * tracking a subset of what was asked for. */
json_stream_t *json_stream_open(const char *const paths[], size_t n_paths,
                                char *value_scratch, size_t value_scratch_cap,
                                json_stream_value_fn on_value, void *ctx);

/* Feed the next `len` bytes of the document, in order, exactly once each -
 * this call's own buffer does not need to survive past it, and nothing
 * before it needs to either; that is the entire point. Calls `on_value`
 * zero or more times before returning. Returns false once on a malformed
 * document (not valid JSON, or nested deeper than JSON_STREAM_MAX_LEVELS)
 * and every call after; check json_stream_error() to tell that apart from
 * "fed nothing new to report yet". */
bool json_stream_feed(json_stream_t *js, const void *data, size_t len);

/* No more bytes are coming: was that a whole document? False, latching
 * json_stream_error(), when the input ran out with a container, key, string
 * or scalar still unfinished.
 *
 * This is a separate question from json_stream_feed()'s and it is the one
 * issue #488 was: every byte of `{"a":1` is legal JSON, so a body cut short
 * by a dropped connection raises nothing a lexer can see - only the missing
 * end is the fault, and only an end-of-input call can notice it. Call it
 * once, after the last feed, and only when the source really did end; a
 * caller whose own sink stopped the fetch early has a prefix on purpose and
 * nothing to ask. */
bool json_stream_end(json_stream_t *js);

/* True once json_stream_feed() has refused the document, or
 * json_stream_end() found it unfinished. Latched: stays true for the rest
 * of this json_stream_t's life. */
bool json_stream_error(const json_stream_t *js);

/* Free it. Safe to call with the answers already in hand or the document
 * only partly fed - e.g. after a caller's own sink has everything it
 * needs and stops fetching mid-response (cap_https_get_stream()'s sink
 * returning false is exactly this). */
void json_stream_close(json_stream_t *js);
