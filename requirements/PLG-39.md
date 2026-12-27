# PLG-39 — A bounded, query-driven read path for third-party JSON, so a plugin stops hand-rolling one

## need

Every plugin that reads a network JSON response either hand-scans it or pulls
in cJSON's full DOM, though it wants a few named leaves; neither bounds memory
by the query rather than by what the far end sent. A capability that walks the
jsmn token stream, matches a small query (a dotted path with at most one `[*]`
wildcard, such as `sets[*].id`) and copies out only what matched holds state
independent of document size. Prototypes held
about 280 B flat with 5.7x fewer instructions per element.

The query subset is narrow on purpose, set by the only two real JSON plugins:
no index, key wildcard, recursion or filter. It is separate from `luminode.c`,
whose closed key vocabulary a third party's document lacks. Prototype numbers
are a reading, not a bound (MEA-1), so the real implementation gets its own
suite. Streaming inside `cap_https` is a documented non-goal.

## accepts

- `jq_get()` resolves a dotted path with no `[*]` to a single scalar span, copies it into a caller buffer, and refuses (does not truncate) one that does not fit
- `jq_each()` resolves a path with exactly one `[*]` and invokes a callback once per array element, with the element's text copied into a caller-owned scratch buffer before the callback runs, and skips (does not truncate into) an oversized element
- a query with more than one `[*]`, or any syntax outside `key`/`.`/`[*]`, is refused at parse with a distinguishable error before any byte of the document is walked
- the walker's own held state does not grow with the size of the document being walked, on a real target build, measured the same way MEA-1/RAM-MEASURING.md asks any RAM claim to be measured
- `plugin_manager.c`'s `parse()` is re-pointed at this capability and its own `test_*`/`EXPECTATION.md` fixtures still pass, unchanged in what they assert
- `test_boundaries.py` treats this capability's header the same way it treats `cap_https.h` - declared via `requires`, not reachable through `uses`
- the cost claims are a ratchet: a suite against the real engine states the walker's held state and instruction count against a full tokenization, for the shapes the two real plugins use, and fails a build where either regresses past a stated threshold or the held state stops being flat against document size, as CAP-3's suite does

## note

Scope-checked 2026-09-11 against what JSON sizes APIs generally return. The
conclusion that true streaming is not needed rests on two integrated payloads,
a 1.3 KB device status and a 1.1 KB catalogue: real evidence for those
plugins, not for the general case, since list endpoints run 10 to 200 KB and
GraphQL responses reach megabytes. Requirements are not derived from the
current plugin set (PLG-57), so keeping `jq_get()` and `jq_each()`
whole-buffer-resident is correct for what is integrated, not a closed
question. A transport streaming past a caller-owned buffer would reintroduce
the truncation-bug class `cap_https.h` refuses by construction, or fuse
transport and query. Reopen when a plugin consumes a paginated or
GraphQL-shaped API: re-evaluate against its measured sizes.
