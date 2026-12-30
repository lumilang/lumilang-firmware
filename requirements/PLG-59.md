# PLG-59 — A byte-stream, query-driven JSON reader, independent of any one source of bytes

## need

PLG-39 reads a JSON reply by the shape of the query but keeps the whole
document resident. PLG-57 says why that cannot be the end: real APIs range
from a few KB to GraphQL with no ceiling, and a fixed buffer is always a bet
against that (PLG-19, display-fleet#456). A measured answer
(the JSON streaming evaluation): `jsonsl`, a non-buffering lexer with a
JSONPointer-style matcher, at 4,624 B of flash and about 960 B of RAM, against
yajl's 7,632 B and a hidden 2 KB allocation.

This module is deliberately independent of `cap_https` (the owner corrected a
draft that folded it in): it is fed bytes from anywhere (PLG-58's streaming
mode, an MQTT payload, a manifest read off flash) and answers with the values
a caller's queries resolved to. It is one component in every panel image
(`panel/components/json_stream/`), read by panel/main and plugins alike, so no
consumer vendors a copy.

## accepts

- `json_stream.h` (`panel/components/json_stream/`) publishes `json_stream_open()`, `_feed()`, `_error()` and `_close()`: a caller names any number of paths in jq's syntax (`.device.modelName`, `.items[].id`, `.["odd key"]`; anything else of jq is refused at the open), feeds bytes in whatever pieces arrive, and gets a callback per resolved value (once per scalar, once per element, or per value of an object, for `[]`, in document order) without holding the whole document
- Held state is bounded by the query (path count, nesting depth, one
  caller-sized value scratch buffer) and not by the document: measured on
  a real esp32c3 build and stated as this entry's `costs:` block, the same
  discipline PLG-39/CAP-3 hold their own claims to.
- An open is one allocation sized to its query: a fixed part plus one entry per path (`costs:` holds the figure), the path strings read in place and no member names held; eleven paths in one open read a document at every chunk size (`test_json_stream.c`).
- A document nested `JSON_STREAM_MAX_LEVELS` (16) arrays or objects deep is read and one level deeper is refused, DEV-21's ceiling for a JSON message; `test_json_stream.c` checks both sides for arrays, objects and the two mixed.
- idle cost is zero: `json_stream_t` and the parser's own state are heap-allocated by `json_stream_open()` and freed by `json_stream_close()`, the one value-scratch buffer is a caller's stack variable scoped to one fetch, and no file in the module declares a static or global holding parse state (checked by grep), unlike `tv_info()`'s old permanent `static char body[4096]`
- A value or an object key that spans an arbitrary chunk boundary is
  reassembled correctly - proven, not asserted, by
  `plugin/test/test_json_stream.c` feeding a real document through every
  possible chunk size from one byte up to the whole document, through a
  buffer poisoned between calls so a stale-pointer bug would show garbage
  rather than silently pass.
- A value that does not fit the caller's scratch buffer is reported with
  a `truncated` flag, never silently short and indistinguishable from a
  real short value - the same refuse-don't-truncate stance `cap_https.h`
  takes for its own buffer.
- Malformed JSON is refused (`json_stream_feed()` returns `false`,
  `json_stream_error()` latches), not read as far as it happens to parse.
- `plugin/test/fuzz_json_stream.c` feeds any bytes through `json_stream_open()`, `_feed()` and `_end()` with eight
  paths under ASan+UBSan, once whole and once in input-chosen chunks, and aborts when the two passes report different
  values, truncation flags or end results; seeded with the JSONTestSuite corpus and the display-fleet#922 input
  (`python3 tools/fuzzcheck.py json_stream`).
- One copy: `panel/components/json_stream/` is the only file defining `json_stream_open()`, and
  samsung-proto and https-json each `REQUIRES json_stream`, a plugin naming
  `json_stream.h` in its `uses`; its flash per chip against the plugin it replaced is in `costs:`.
- `json_stream_open_tokens()` hands a caller every token of a whole document in order (containers, decoded names and strings in pieces, checked numbers and literals) under the same grammar checks, nested up to `JSON_STREAM_TOKEN_LEVELS` (18); `python_json.c`'s `json.loads` is its reader (PLG-119)
- A member name matches a path segment after its escapes are resolved (`"d\u0069gits"` is `digits`), split
  across chunks at any byte (`test_json_stream.c`).
- A string value arrives decoded to UTF-8, `json_stream_value_is_string()` tells it from a literal, and a bad escape, lone surrogate, non-RFC number or trailing comma refuses the document; samsung-proto decides as cJSON did on real replies and their truncations (`test_samsung_proto.c`).
- Opt-in, `JSON_STREAM_CONTAINERS` tells a path ending at an object or array `{` or `[`, `JSON_STREAM_FIRST_DOCUMENT` ignores bytes after the first document, `json_stream_value_kind()` names a value's type; without them a stream reads as before (`test_json_stream.c`).

## note

The lexer is MaJerle/lwjson (display-fleet#2952). The chunk-boundary and
bounded-state accepts were first evidenced only at a 200-byte document;
`test_large_document_bounded_state()` now feeds a document over 14,336 B (the
largest fixed reply buffer used, the bar of PLG-58's test) through the same
64-byte scratch at several chunk sizes and the queried fields resolve
byte-correct. Small-document cases still cover malformed JSON and truncation.

The paths were `/items/^/id`, JSON Pointer with a `^` of our own, until PLG-193 made them jq's.
