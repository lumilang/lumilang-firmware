#pragma once
/*
 * `json_stream` — pick named fields out of a JSON document as bytes arrive,
 * in memory that does not grow with the document.
 *
 * This is not a capability (PLG-3/plugin.schema.json's `kind`): it opens no
 * socket and touches no hardware, so it has no manifest to gate. It is a
 * plain shared library, the same shape upnp-av (plugin/plugins/upnp-av) is
 * for SSDP/SOAP - a `kind: "library"` plugin whose whole reason to exist is
 * the header it `provides`, built once and linked once into any image that
 * REQUIRES it (PLG-3), never vendored per consumer the way panel/main/jsmn
 * is (that header is private to the `main` IDF component and cannot be
 * reused outside it - the mistake this placement exists to not repeat).
 *
 * It knows nothing about HTTP, MQTT, OTA or any other source of bytes.
 * Whoever has them - cap_https's own streaming read (cap_https.h,
 * cap_https_get_stream()), an MQTT payload assembled across packets, an OTA
 * manifest read off flash a block at a time - hands them to json_stream_feed()
 * in whatever pieces they arrive in, in order, once each. Nothing here
 * assumes a piece boundary falls anywhere sensible: a field's value, or its
 * key, may straddle two, three, or a hundred calls, and the result is
 * identical to feeding the whole document in one call. See
 * `test_json_stream.c`'s `test_boundary_split_*` cases, which feed one byte
 * at a time through a buffer poisoned between calls and check the answer is
 * still byte-exact.
 *
 * WHAT IT IS BUILT ON. `third_party/jsonsl/` is mnunberg/jsonsl (MIT,
 * unmaintained since 2017 but complete for this), chosen and measured in
 * `~/research/json-streaming-eval.md`: it does not buffer the document
 * itself (this file's own `span_t`-style reassembly is what makes a value
 * survive past the chunk it arrived in), and it carries an undocumented
 * built-in JSONPointer-style matcher (`jsonsl_jpr_*`, gated
 * `#ifndef JSONSL_NO_JPR`, on by default) that fuses the streaming and the
 * field-selection halves of this problem into one library. Its own matching
 * routine had two real bugs, both found and fixed in the vendored copy
 * while building this file's own multi-path test (see the two comments in
 * `third_party/jsonsl/jsonsl.c` next to `jsonsl_jpr_match_state()`, not
 * reported upstream since the project has taken no commits since
 * 2012-2015): a `memset` sized with `sizeof(int)` against a `size_t*`
 * array, silent on a 32-bit target but real on a 64-bit host the moment two
 * or more paths are tracked at once; and a slot-compaction step that
 * forwarded the wrong path's index once a match had been compacted twice,
 * which surfaces only with a query that nests an array wildcard two levels
 * below another matched query - exactly this file's own array-path test.
 * Neither was visible testing one path at a time, which is what makes them
 * worth naming here rather than leaving them for the next reader to
 * rediscover the hard way.
 *
 * PATH SYNTAX. Paths are jsonsl's own JPR syntax, used directly rather than
 * translated through a second dialect this file would then have to keep in
 * sync: a leading `/`, then `/`-separated segments, with `^` standing for
 * "any array index at this position". A few shapes real third-party APIs
 * actually send (PLG-57: single-object replies, paginated lists, and
 * everything between):
 *
 *     /device/modelName        a scalar leaf inside a nested object
 *                              (Samsung TV's :8001/api/v2/ reply)
 *     /items/^/id              one value per element of a top-level array
 *                              named "items" (a typical pagination shape)
 *     /^/id                    the same, when the array itself is the
 *                              document root (no wrapping object at all)
 *
 * A `^` path calls `on_value` once per matching element, in document order,
 * as each one closes - not once at the end with all of them, which would
 * need memory proportional to how many the far end sent.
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
