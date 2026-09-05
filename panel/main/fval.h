/*
 * fval — a parsed JSON document as a flat array of 12-byte nodes over the
 * text it was parsed from.
 *
 * WHAT THIS IS FOR, AND WHAT IT IS NOT YET
 *
 * Nothing in this tree calls it. It is landed on its own, ahead of the change
 * that uses it, because the change that uses it rewrites ~260 call sites in
 * `lumilang.c` and this is the half that can be reviewed, tested and measured
 * without touching that file at all. `~/research/reports/lumilang-parser.md`
 * carries the costing and the migration plan; this header carries the design.
 *
 * WHY, IN ONE PARAGRAPH
 *
 * lumilang retains its parsed document for the life of a screen, and it has to:
 * a virtualised `each` re-runs `build()` over its template on every scroll,
 * `fast_patch()` re-resolves its bindings against the document on every state
 * change, and a style reference is resolved by name against a top-level
 * `styles` object from any node at any depth. So the question is not how to
 * stop retaining a document - it is how to retain a smaller one. Measured on
 * an esp32c3, cJSON charges **574.8 bytes of internal DRAM per key** of a
 * dense document, of which 55% is one 40-byte struct per JSON value and 34%
 * is a separate heap allocation for every object key and every string value,
 * averaging 4.9 bytes each and costing a 16-byte TLSF block each. The
 * representation below is 12 bytes per value in ONE allocation and copies no
 * strings at all.
 *
 * **What that saves does not depend on the document's whitespace, and the
 * ratio does.** Both representations carry the text; only the structure over
 * it differs. So the saving is exactly
 *
 *     32 bytes per value + 16 bytes per string - 12
 *
 * (the last is the array's unused index-0 sentinel), and
 * `panel/test/test_fval.c` asserts that closed form against the measured
 * totals rather than trusting it. The RATIO is that saving divided by a total
 * that includes the text, so it moves with how the document was serialised:
 * **2.94x over the 26 `*.lumi.json` as committed** - which is how they are
 * stored, pretty-printed - and **3.45x over the same documents minified**,
 * which is the form `~/research/reports/lumilang-parser.md` costed and the form
 * the panel's own compiled-in screens are already in. Quote whichever matches
 * the document you mean, and quote the saving when you mean the bytes.
 *
 * THE THREE DECISIONS THAT SHAPE THE API
 *
 * 1. **A handle is an index, not a pointer.** `fval_t` is a `uint16_t` into
 *    the node array, and 0 means "nothing" so that `if (!v)` reads the way
 *    `if (!node)` did. That is what makes the array relocatable and what
 *    keeps a stored reference 2 bytes instead of 4 - `lumilang.c`'s fast-path
 *    table holds 32 of them and gets smaller, not bigger, which is the one
 *    thing the note above `lumip_entry_t` asks whoever frees the document to
 *    solve. Every accessor therefore takes the document too; that is the
 *    price of the index and it is deliberate.
 *
 * 2. **Strings are never copied.** The parser decodes escapes in place and
 *    writes a NUL over the closing quote, so `fval_str()` returns a pointer
 *    into the text. A decoded string is never longer than its source (`\n`
 *    is two bytes in and one out, `\uXXXX` is six in and at most three out),
 *    so the terminator always fits inside the span it replaces. The
 *    consequence is the API's one sharp edge: **`fval_parse()` takes
 *    ownership of a mutable buffer and destroys it as JSON.** It is no longer
 *    re-parseable and no longer comparable with `strcmp`, which is why
 *    `fval_text_len()` and `fval_text_hash()` exist - they are taken before
 *    the first byte is punched, and together they are what a caller uses to
 *    ask "is this the same document I already have".
 *
 * 3. **Numbers are parsed on read.** A node stores where the number starts,
 *    and `fval_num()` runs `strtod` there. That is the one place this design
 *    spends CPU to buy bytes, and it can afford to: parsing is 2.08% of a
 *    lumilang build and key lookup 3.93% (`~/research/reports/lumilang-cpu-delta.md`),
 *    and `lumilang.c` reads a number in 26 places against 72 object lookups.
 *    It also removes cJSON's `case_insensitive_strcmp` from the lookup path,
 *    which is where most of that 3.93% went; that is a side effect, not the
 *    case for this change. The case for this change is bytes.
 *
 * WHAT IT COSTS TO PARSE
 *
 * Two passes over the text: one that counts values and one that fills the
 * array. The alternative is to size the array from the text length and shrink
 * it, and on this part that is the wrong trade - an upper bound of one value
 * per two characters is 6x the text in transient internal DRAM, 36 KB for a
 * 6 KB document, on a board with 36-47 KB free. Counting first costs a second
 * scan and allocates exactly once, exactly right. The two passes are the same
 * function in two modes, so the count cannot drift from the fill.
 *
 * It also means the ceiling is checked before a byte is allocated, which is
 * what `cJSON_Parse` cannot do: `lumilang.c`'s `parse_doc()` parses the whole
 * document and only then counts it against `lumilang_max_nodes()`, so a 6 KB
 * document spends about 49 KB of internal DRAM reaching a ceiling that exists
 * to protect the panel from it.
 *
 * LIMITS, STATED RATHER THAN DISCOVERED
 *
 *   - a document is at most FVAL_MAX_TEXT bytes and FVAL_MAX_VALUES values,
 *     because offsets and handles are 16-bit. `SIM_LINE_MAX` is 6,144 and
 *     `lumilang_max_nodes()` is under a hundred, so neither is a limit anybody
 *     meets; both are refusals, never truncations.
 *   - nesting is capped at FVAL_MAX_DEPTH. The parser is recursive and the cap
 *     is what makes its stack use bounded by a constant rather than by input.
 *   - `fval_num()` runs `strtod` on the document's own bytes, so it reads the
 *     decimal point of the current locale. cJSON rewrites the separator into
 *     the locale's before its own `strtod` and so does not. In the "C" locale
 *     - which is ESP-IDF's, and every host tier here - the two are identical,
 *     and `panel/test/test_fval.c` compares them value for value to say so.
 *     A build that calls `setlocale()` for a comma locale would make them
 *     differ, and nothing in this tree does.
 *   - object keys are compared with `strcmp`. JSON keys are case-sensitive and
 *     lumilang's are lower-case ASCII; cJSON's own lookup is case-INsensitive,
 *     which is a difference this file states rather than hides. No document in
 *     this tree has two keys differing only in case - `panel/test/test_fval.c`
 *     checks that, so the difference cannot start mattering unnoticed.
 *
 * @req CAP-3 - the system heap is the account lumilang's abstraction is paid out
 * of, and this is the change that shrinks the bill rather than moving it.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A handle to one value. 0 is "nothing", so `if (!v)` reads like `if (!p)`. */
typedef uint16_t fval_t;
#define FVAL_NONE ((fval_t) 0)

/* A parsed document: the node array and the text, two allocations. */
typedef struct fval_doc fval_doc_t;

typedef enum {
    LUMIV_NONE = 0,
    LUMIV_NULL,
    LUMIV_FALSE,
    LUMIV_TRUE,
    LUMIV_NUMBER,
    LUMIV_STRING,
    LUMIV_ARRAY,
    LUMIV_OBJECT,
} fval_type_t;

/* 16-bit offsets and handles; see "LIMITS" above. One below the representable
 * maximum because 0 is spent on FVAL_NONE. */
#define FVAL_MAX_TEXT    65535u
#define FVAL_MAX_VALUES  65534u
#define FVAL_MAX_DEPTH   32

/* Parse `text` in place and take ownership of it.
 *
 * `text` must be a NUL-terminated buffer obtained from `malloc`, and it is
 * DESTROYED as JSON: escapes are decoded in place and strings are terminated
 * over their closing quotes. `fval_free()` frees it. On failure the buffer is
 * NOT freed and is left partially punched - the caller still owns it and
 * should free it, but must not read it as JSON.
 *
 * Returns NULL for malformed JSON, for a document past any of the limits
 * above, or for lack of memory. It does not say which: this is the same
 * contract `cJSON_Parse` offers, and `lumilang.c` treats every one of those the
 * same way. */
fval_doc_t *fval_parse(char *text);

/* Free the node array and the text. NULL-safe. */
void fval_free(fval_doc_t *d);

/* The document's outermost value. FVAL_NONE only for a NULL document. */
fval_t fval_root(const fval_doc_t *d);

/* ------------------------------------------------------------- shape --- */

fval_type_t fval_type(const fval_doc_t *d, fval_t v);

static inline bool fval_is_object(const fval_doc_t *d, fval_t v) { return fval_type(d, v) == LUMIV_OBJECT; }
static inline bool fval_is_array (const fval_doc_t *d, fval_t v) { return fval_type(d, v) == LUMIV_ARRAY;  }
static inline bool fval_is_string(const fval_doc_t *d, fval_t v) { return fval_type(d, v) == LUMIV_STRING; }
static inline bool fval_is_number(const fval_doc_t *d, fval_t v) { return fval_type(d, v) == LUMIV_NUMBER; }
static inline bool fval_is_null  (const fval_doc_t *d, fval_t v) { return fval_type(d, v) == LUMIV_NULL;   }
static inline bool fval_is_true  (const fval_doc_t *d, fval_t v) { return fval_type(d, v) == LUMIV_TRUE;   }
static inline bool fval_is_bool  (const fval_doc_t *d, fval_t v)
{
    fval_type_t t = fval_type(d, v);
    return t == LUMIV_TRUE || t == LUMIV_FALSE;
}

/* ------------------------------------------------------------ access --- */

/* A member of an object, by name. FVAL_NONE if `v` is not an object or has no
 * such key. Case-SENSITIVE - see "LIMITS" above. */
fval_t fval_get(const fval_doc_t *d, fval_t v, const char *key);

/* Element `i` of an array (or member `i` of an object), zero-based. */
fval_t fval_at(const fval_doc_t *d, fval_t v, int i);

/* Members or elements. 0 for anything that is not a container. */
int fval_size(const fval_doc_t *d, fval_t v);

/* Iteration:  for (fval_t k = fval_first(d, v); k; k = fval_next(d, k)) */
fval_t fval_first(const fval_doc_t *d, fval_t v);
fval_t fval_next(const fval_doc_t *d, fval_t v);

/* The string a LUMIV_STRING carries, NUL-terminated, pointing into the text.
 * NULL for any other type - never a pointer to "" that a caller could mistake
 * for an empty string that was really there. */
const char *fval_str(const fval_doc_t *d, fval_t v);

/* Its length, without a second walk. 0 for any other type. */
int fval_strlen(const fval_doc_t *d, fval_t v);

/* The number a LUMIV_NUMBER carries. 0 for any other type, which is what every
 * caller in `lumilang.c` already substitutes for a missing one. */
double fval_num(const fval_doc_t *d, fval_t v);

/* The name of an object member, NUL-terminated. NULL for an array element or
 * for the root, which have no name. */
const char *fval_name(const fval_doc_t *d, fval_t v);

/* --------------------------------------------------- what it is holding --- */

/* Everything this document occupies on the heap: the node array plus the
 * text, and nothing else - there is no third allocation. This is the figure
 * the report's ratio is measured against, so it is API rather than a debug
 * aid. */
size_t fval_bytes(const fval_doc_t *d);

/* How many values the document holds, and how many of them are strings or
 * object names - i.e. exactly the two counts that price a cJSON tree
 * (one 40-byte node per value, one heap allocation per name and per string).
 * Exposed so a test can state the comparison rather than assert a constant. */
int fval_values(const fval_doc_t *d);
int fval_strings(const fval_doc_t *d);

/* The length of the text as it arrived, and a hash of it, both taken BEFORE
 * the parse punched a single byte.
 *
 * These exist because the in-place parse takes `strcmp` away, and `lumilang.c`
 * uses `strcmp` on the retained text for one thing: deciding that an incoming
 * document is the one already on the glass. Length plus a 64-bit FNV-1a is
 * the replacement, and it is a weaker statement than the comparison it
 * replaces - two different documents of the same length can collide, and the
 * consequence of a collision is a stale screen. Whoever migrates that call
 * site owes it an explicit sentence saying they accept that; it is not
 * something to discover from this header. */
size_t   fval_text_len(const fval_doc_t *d);
uint64_t fval_text_hash(const fval_doc_t *d);
