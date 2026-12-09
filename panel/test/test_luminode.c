/*
 * luminode parses what cJSON parses.
 *
 * The oracle is cJSON itself, on this tree's own documents, walked in
 * lockstep. It is the same discipline `panel/test/test_fval.c` used - that
 * file is deleted now, and this is what replaced it - and for the same
 * reason: a representation is only interesting once you know it
 * holds the same document, and "the same document" is a claim you make
 * against a parser everyone already trusts rather than against a fixture
 * somebody typed.
 *
 * This claims nothing about cost. No sizes are printed and nothing here is a
 * measurement - when there is a cost claim to make it gets measured once,
 * properly, with the suite.
 */
#include <ctype.h>
#include <dirent.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "cJSON.h"
#include "lumilang_json.h"
#include "luminode.h"
#include "lumilang_imath.h"   /* lumilang_fnv64 */

#include "esp_heap_caps.h"   /* the host shim: fake_heap_spiram_free */

static int checks, failures;
static const char *current;

static void start(const char *name) { current = name; }

static void ok(int cond, const char *fmt, ...)
{
    checks++;
    if (cond) return;
    failures++;
    printf("  FAIL  [%s] ", current ? current : "(none)");
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
}

/* ------------------------------------------------------ the lockstep walk */

/* cJSON's type for a node, in luminode's vocabulary. LUMIN_INT and LUMIN_NUMBER are
 * both cJSON's Number: luminode splits them so that the firmware never needs a
 * double, and this test is the only place the two are put back together. */
static int want_type(const cJSON *c)
{
    if (cJSON_IsObject(c)) return LUMIN_OBJECT;
    if (cJSON_IsArray(c))  return LUMIN_ARRAY;
    if (cJSON_IsString(c)) return LUMIN_STRING;
    if (cJSON_IsNumber(c)) return LUMIN_INT;       /* or LUMIN_NUMBER; see below */
    if (cJSON_IsTrue(c))   return LUMIN_TRUE;
    if (cJSON_IsFalse(c))  return LUMIN_FALSE;
    if (cJSON_IsNull(c))   return LUMIN_NULL;
    return LUMIN_NONE;
}


/* A value held in the node: the number cJSON's string spells. */
static void check_node_value(const luminode_doc_t *d, uint16_t f, const char *cs,
                             const char *buf, const char *where)
{
    unsigned raw = luminode_meta(d, f) & LUMINODE_TYPE_MASK;
    uint32_t want = 0;
    if (raw == LUMINODE_STRING_HEX) {
        want = (uint32_t) strtoul(cs + 1, NULL, 16);
    } else if (raw == LUMINODE_STRING_PCT) {   /* hundredths of a percent */
        const char *cursor = cs;
        unsigned scale = 100;
        for (; *cursor >= '0' && *cursor <= '9'; cursor++) want = want * 10u + (unsigned) (*cursor - '0');
        want *= 100u;
        if (*cursor == '.')
            for (cursor++; *cursor >= '0' && *cursor <= '9' && scale > 1; cursor++) want += (unsigned) (*cursor - '0') * (scale /= 10);
    } else {
        unsigned scale = 1000;
        const char *p = cs;
        for (; *p >= '0' && *p <= '9'; p++) want = want * 10u + (unsigned) (*p - '0');
        want *= 1000u;
        if (*p == '.')
            for (p++; *p >= '0' && *p <= '9'; p++) want += (unsigned) (*p - '0') * (scale /= 10);
    }
    ok((uint32_t) luminode_int(d, f) == want, "%s: \"%s\" held as %u, wanted %u", where,
       cs, (unsigned) luminode_int(d, f), (unsigned) want);
    ok(!strcasecmp(buf, cs) || raw == LUMINODE_STRING_MM,
       "%s: \"%s\" written back as \"%s\"", where, cs, buf);
    ok(luminode_span(d, f, NULL) == NULL, "%s: a value held in the node has no span", where);
}

/* A span is a NUL-terminated run inside one pool allocation of `d`. */
static int in_pool(const luminode_doc_t *d, const char *s, unsigned len)
{
    for (unsigned k = 0; k < d->pool_chunks; k++) {
        const char *base = (const char *) ((uintptr_t) d->pool[k] & ~(uintptr_t) 1);
        if (s < base || s >= base + LUMINODE_POOL_CHUNK) continue;
        unsigned off = k * LUMINODE_POOL_CHUNK + (unsigned) (s - base);
        return off + len < d->text_len + 1u && s[len] == '\0';
    }
    return 0;
}

static void check_unescaped_string_span(const luminode_doc_t *d, uint16_t f,
                                        int n, const char *buf, const char *where)
{
    if (luminode_flags(d, f) & LUMINODE_F_ESCAPED) return;
    unsigned sl = 0;
    const char *sp = luminode_span(d, f, &sl);
    ok(sp && sl == (unsigned) n && !memcmp(sp, buf, sl),
       "%s: the raw span disagrees with the decoded string", where);
    unsigned raw = luminode_meta(d, f) & LUMINODE_TYPE_MASK;
    if (raw == LUMINODE_STRING_WORD) {
        const char *word = lumilang_value_name(luminode_vocab(d, f));
        ok(sp == word && sl == strlen(word),
           "%s: a tagged word has its generated spelling", where);
    } else ok(in_pool(d, sp, sl), "%s: a span points outside the document pool", where);
}

static void check_string(const luminode_doc_t *d, uint16_t f, const char *cs, int n,
                         const char *buf, const char *where)
{
    if (luminode_is_value(d, f)) {
        check_node_value(d, f, cs, buf, where);
        return;
    }
    ok(cs && (size_t) n == strlen(cs) && !memcmp(cs, buf, (size_t) n),
       "%s: string \"%s\" against \"%s\"", where, cs ? cs : "(null)", buf);
    check_unescaped_string_span(d, f, n, buf, where);
}

static void same(const cJSON *expected, const luminode_doc_t *document, uint16_t node, const char *where);

/* The member's own name, as the DOCUMENT spelled it. For a key the schema
 * knows this is a generated string and for one it does not it is a span
 * into the text - and the test must not be able to tell, because SPEC.md
 * section 10 promises a name either way. */
static void same_name(const cJSON *expected, const luminode_doc_t *document, uint16_t node, const char *where)
{
    char name_copy[256];
    const char *cjson_name = expected->string;
    int name_length = luminode_key_copy(document, node, name_copy, sizeof name_copy);
    if (cjson_name || name_length >= 0) {
        ok(cjson_name && name_length >= 0 && strlen(cjson_name) == (size_t) name_length
           && !memcmp(cjson_name, name_copy, (size_t) name_length),
           "%s: name \"%s\" against \"%s\"", where,
           cjson_name ? cjson_name : "(null)", name_length >= 0 ? name_copy : "(null)");
    }
    /* An UNescaped name must also be readable as a bare span - that is
     * the common path and it must never need the copy. */
    if (cjson_name && !(luminode_flags(document, node) & LUMINODE_F_KEY_ESC)) {
        unsigned span_length = 0;
        const char *span = luminode_key_span(document, node, &span_length);
        ok(span && strlen(cjson_name) == span_length && !memcmp(cjson_name, span, span_length),
           "%s: the raw key span disagrees with the name", where);
    }
}

static void same_string(const cJSON *expected, const luminode_doc_t *document, uint16_t node, const char *where)
{
    char copy[4096];
    int length = luminode_str_copy(document, node, copy, sizeof copy);
    const char *text = expected->valuestring;
    ok(length >= 0, "%s: luminode_str_copy refused a string cJSON accepted", where);
    if (length >= 0) check_string(document, node, text, length, copy, where);
}

static void same_number(const cJSON *expected, const luminode_doc_t *document, uint16_t node, const char *where)
{
    unsigned span_length = 0;
    const char *span = luminode_span(document, node, &span_length);
    char digits[64];
    ok(span && span_length < sizeof digits, "%s: a number span is unreadable", where);
    if (!span || span_length >= sizeof digits) return;
    memcpy(digits, span, span_length); digits[span_length] = 0;
    /* Exact, not epsilon: both ends run the same strtod over the same
     * digits, so anything but bit-equality is a real difference. */
    ok(expected->valuedouble == strtod(digits, NULL),
       "%s: number %.17g against %s", where, expected->valuedouble, digits);
}

/* Whether `member` is the first of its name in `object`: JSON permits a duplicate and both sides resolve to the first. */
static int first_with_name(const cJSON *object, const cJSON *member)
{
    for (const cJSON *earlier = object->child; earlier && earlier != member; earlier = earlier->next)
        if (earlier->string && !strcmp(earlier->string, member->string)) return 0;
    return 1;
}

/* The lookup path agrees with the walk. `luminode_get()` by key id is the
 * operation this whole representation exists for, so agreeing "by walk" is
 * not enough. */
static void same_lookups(const cJSON *expected, const luminode_doc_t *document, uint16_t node, const char *where)
{
    int position = 0;
    for (const cJSON *member = expected->child; member; member = member->next, position++) {
        if (!member->string) continue;
        int id = lumilang_key_id(member->string, (unsigned) strlen(member->string));
        if (id == LUMIK_UNKNOWN) continue;   /* every unknown shares one id */
        if (!first_with_name(expected, member)) continue;
        uint16_t by_id = luminode_get(document, node, id);
        uint16_t by_walk = luminode_first(document, node);
        for (int step = 0; step < position; step++) by_walk = luminode_next(document, by_walk);
        ok(by_id == by_walk, "%s: get(%s) reaches %u, not %u",
           where, member->string, by_id, by_walk);
    }
}

static void same_children(const cJSON *expected, const luminode_doc_t *document, uint16_t node, int want, const char *where)
{
    char path[512];
    int cjson_count = cJSON_GetArraySize(expected);
    unsigned luminode_count = luminode_len(document, node);
    ok((unsigned) cjson_count == luminode_count, "%s: %d children against %u", where, cjson_count, luminode_count);
    if ((unsigned) cjson_count != luminode_count) return;

    /* In order. lumilang's `children` and `each` both depend on document
     * order, so a set-equal comparison would not see a reversal. */
    int position = 0;
    uint16_t luminode_child = luminode_first(document, node);
    for (const cJSON *child = expected->child; child; child = child->next, luminode_child = luminode_next(document, luminode_child), position++) {
        if (want == LUMIN_OBJECT && child->string)
            snprintf(path, sizeof path, "%s/%s", where, child->string);
        else
            snprintf(path, sizeof path, "%s/%d", where, position);
        same(child, document, luminode_child, path);
    }
    ok(luminode_child == 0, "%s: luminode has more children than cJSON", where);
    if (want == LUMIN_OBJECT) same_lookups(expected, document, node, where);
}

static void same(const cJSON *c, const luminode_doc_t *d, uint16_t f, const char *where)
{
    int want = want_type(c), got = luminode_type(d, f);

    if (want == LUMIN_INT && got == LUMIN_NUMBER) want = LUMIN_NUMBER;   /* not an integer */
    ok(want == got, "%s: type %d against %d", where, want, got);
    if (want != got) return;

    same_name(c, d, f, where);
    switch (want) {
    case LUMIN_STRING:
        same_string(c, d, f, where);
        break;
    case LUMIN_INT:
        ok(c->valuedouble == (double) luminode_int(d, f),
           "%s: integer %.17g against %d", where, c->valuedouble, luminode_int(d, f));
        break;
    case LUMIN_NUMBER:
        same_number(c, d, f, where);
        break;
    case LUMIN_OBJECT:
    case LUMIN_ARRAY:
        same_children(c, d, f, want, where);
        break;
    default:
        break;
    }
}

/* Every span, at every depth, lies inside the document-owned pool. */
static void spans_are_inside(const luminode_doc_t *d, uint16_t f)
{
    unsigned len = 0;
    const char *s = luminode_span(d, f, &len);
    unsigned raw = luminode_meta(d, f) & LUMINODE_TYPE_MASK;
    if (s && raw == LUMINODE_STRING_WORD) {
        const char *word = lumilang_value_name(luminode_vocab(d, f));
        ok(s == word && len == strlen(word),
           "a tagged word resolves to its generated spelling");
    } else if (s) {
        ok(in_pool(d, s, len), "a span lies inside the owned pool");
    }
    for (uint16_t k = luminode_first(d, f); k; k = luminode_next(d, k))
        spans_are_inside(d, k);
}

/* A key the schema knows must resolve to an id, and that id must round-trip
 * back to the same spelling. A key it does not know must be LUMIK_UNKNOWN and
 * must still be reportable BY NAME - SPEC.md section 10. */
static void keys_resolve(const luminode_doc_t *d, uint16_t f)
{
    for (uint16_t k = luminode_first(d, f); k; k = luminode_next(d, k)) {
        int id = luminode_key(d, k);
        if (id > LUMIK_UNKNOWN) {
            const char *nm = lumilang_key_name(id);
            ok(nm != NULL, "a known key id %d has no name", id);
            ok(nm && lumilang_key_id(nm, (unsigned) strlen(nm)) == id,
               "key \"%s\" does not round-trip to its own id", nm ? nm : "?");
        } else if (id == LUMIK_UNKNOWN) {
            unsigned l = 0;
            const char *nm = luminode_key_span(d, k, &l);
            ok(nm && l > 0, "an unknown member cannot be named, so section 10 "
                            "cannot report it");
        }
        keys_resolve(d, k);
    }
}

/* ---------------------------------------------------------- the corpus --- */

static char *slurp(const char *path, size_t *len)
{
    FILE *fh = fopen(path, "rb");
    if (!fh) return NULL;
    fseek(fh, 0, SEEK_END);
    long n = ftell(fh);
    fseek(fh, 0, SEEK_SET);
    if (n < 0) { fclose(fh); return NULL; }
    char *buf = malloc((size_t) n + 1);
    if (!buf) { fclose(fh); return NULL; }
    size_t got = fread(buf, 1, (size_t) n, fh);
    fclose(fh);
    buf[got] = '\0';
    if (len) *len = got;
    return buf;
}

/* luminode drops a `_` member, so the oracle does too. */
static void drop_notes(cJSON *c)
{
    for (cJSON *k = c->child, *next; k; k = next) {
        next = k->next;
        if (cJSON_IsObject(c) && k->string && k->string[0] == '_') cJSON_Delete(cJSON_DetachItemViaPointer(c, k));
        else drop_notes(k);
    }
}

static cJSON *oracle(const char *text)
{
    cJSON *c = cJSON_Parse(text);
    if (c) drop_notes(c);
    return c;
}

static int n_docs;
static void piece_invariant(const char *name, const char *text, size_t len);
static void round_trip(const char *name, const luminode_doc_t *tree, bool as_document);

static void one_document(const char *path)
{
    size_t len = 0;
    char *text = slurp(path, &len);
    if (!text) return;

    cJSON *c = oracle(text);
    luminode_err_t err = LUMINODE_OK;
    luminode_doc_t *d = luminode_parse(text, len, &err);

    if (!c) {
        /* Not a document this test can say anything about. */
        if (d) luminode_free(d);
        free(text);
        return;
    }

    start(path);
    ok(d != NULL, "cJSON parsed it and luminode did not: %s", luminode_strerror(err));
    if (d) {
        uint16_t root = luminode_root(d);
        same(c, d, root, "$");
        spans_are_inside(d, root);
        keys_resolve(d, root);
        piece_invariant(path, text, len);
        round_trip(path, d, false);
        luminode_free(d);
        n_docs++;
        luminode_doc_t *programs = luminode_parse_document_at(text, len, &err, NULL);   /* a JSON file that is no document is refused */
        if (programs) round_trip(path, programs, true);
        luminode_free(programs);
    }
    cJSON_Delete(c);
    free(text);
}

/* lumilang/'s own npm tooling (schemacheck.js's json-schema-library
 * dependency) writes package.json/package-lock.json there, next to the
 * real documents this corpus sweep exists for - neither is one: an npm
 * lockfile's own vocabulary (resolved, integrity, engines, ...) is not in
 * luminode's closed word table, which is a real luminode limit on lumilang
 * documents, not a fault this file exists to report on unrelated JSON. */
static int is_document(const char *n)
{
    size_t l = strlen(n);
    if (l <= 5 || strcmp(n + l - 5, ".json")) return 0;
    return strcmp(n, "package.json") && strcmp(n, "package-lock.json");
}

static int join(char *out, size_t n, const char *a, const char *b)
{
    int k = snprintf(out, n, "%s/%s", a, b);
    return k > 0 && (size_t) k < n;
}

/* A harness whose job includes telling a clean refusal from a crash cannot
 * itself dereference a failed allocation: an out-of-memory copy here would
 * put a NULL in `names[]` and the sort below would follow it. It is reported
 * as a failure, which is the answer, rather than ignored. */
static char *keep(const char *s)
{
    size_t n = strlen(s) + 1;
    char *c = malloc(n);                    /* not strdup: its block would skip the counter */
    if (c) memcpy(c, s, n);
    if (!c) ok(0, "out of memory collecting the corpus: \"%s\"", s);
    return c;
}

#define MAX_DOCUMENTS 512

/* The documents one level below `directory`, as kept paths added to names[]. */
static void collect_below(const char *directory, char *names[], int *count)
{
    DIR *handle = opendir(directory);
    if (!handle) return;
    struct dirent *entry;
    while ((entry = readdir(handle)) && *count < MAX_DOCUMENTS) {
        if (entry->d_name[0] == '.') continue;
        if (!is_document(entry->d_name)) continue;
        char path[512];
        if (!join(path, sizeof path, directory, entry->d_name)) continue;
        char *kept = keep(path);
        if (kept) names[(*count)++] = kept;
    }
    closedir(handle);
}

static int by_name(const void *left, const void *right)
{
    return strcmp(*(char *const *) left, *(char *const *) right);
}

static void walk_dir(const char *dir)
{
    DIR *handle = opendir(dir);
    if (!handle) return;
    char *names[MAX_DOCUMENTS];
    int count = 0;
    struct dirent *entry;
    while ((entry = readdir(handle)) && count < MAX_DOCUMENTS) {
        if (entry->d_name[0] == '.') continue;
        char path[512];
        if (!join(path, sizeof path, dir, entry->d_name)) continue;
        if (!is_document(entry->d_name)) {
            collect_below(path, names, &count);
            continue;
        }
        char *kept = keep(path);
        if (kept) names[count++] = kept;
    }
    closedir(handle);
    qsort(names, (size_t) count, sizeof names[0], by_name);
    for (int document_index = 0; document_index < count; document_index++) {
        one_document(names[document_index]);
        free(names[document_index]);
    }
}

/* ------------------------------------------------------- the hard cases --- */

static void one_literal(const char *json, const char *note)
{
    start(note);
    size_t len = strlen(json);
    cJSON *c = oracle(json);
    luminode_err_t err = LUMINODE_OK;
    luminode_doc_t *d = luminode_parse(json, len, &err);
    if (c && d) { same(c, d, luminode_root(d), "$"); }
    else if (c && !d) ok(0, "cJSON accepted \"%s\" and luminode did not (%s)",
                         json, luminode_strerror(err));
    else if (!c && d) printf("  note  luminode accepts \"%s\" and cJSON does not\n", json);
    if (c) cJSON_Delete(c);
    if (d) luminode_free(d);
}

static void escapes(void)
{
    /* No document in this tree has an escape, so the only way this path is
     * ever exercised is here. */
    static const char *const CASES[] = {
        "{\"k\":\"a\\nb\"}", "{\"k\":\"a\\tb\"}", "{\"k\":\"q\\\"q\"}",
        "{\"k\":\"back\\\\slash\"}", "{\"k\":\"sol\\/idus\"}",
        "{\"k\":\"\\u0041\"}", "{\"k\":\"\\u00e9\"}", "{\"k\":\"\\u20ac\"}",
        "{\"k\":\"\\ud83d\\ude00\"}",              /* a surrogate pair */
        "{\"\\u006b\":1}",                          /* an escaped KEY */
    };
    for (size_t i = 0; i < sizeof CASES / sizeof *CASES; i++)
        one_literal(CASES[i], "escapes, which no document in this tree has");
}

/* `text` through lumilang_json_escape() into exactly `room` bytes, on the heap so a byte past it is caught: it parses. */
static void escaped_text(const char *text, size_t room)
{
    char *piece = malloc(room), json[96];
    lumilang_json_escape(piece, room, text);
    int length = snprintf(json, sizeof json, "{\"k\":\"%s\"}", piece);
    luminode_err_t refusal = LUMINODE_OK;
    luminode_doc_t *doc = luminode_parse(json, (size_t) length, &refusal);
    ok(doc != NULL, "%02x %02x %02x in %zu bytes of room: %s", (unsigned char) text[0],
       text[0] ? (unsigned char) text[1] : 0, text[0] && text[1] ? (unsigned char) text[2] : 0, room, luminode_strerror(refusal));
    if (doc) luminode_free(doc);
    free(piece);
}

/* What the escape writes, the parser takes, whatever the bytes and however little the room. @req SEC-30 */
static void escaped_text_parses(void)
{
    static const char *const CASES[] = {
        "a\"b\\c\n\x01{}", "\xc3\xa9\xe2\x82\xac\xf0\x9f\x98\x80", "\xc0\xaf", "\xc1\xbf", "\xe0\x80\x80", "\xed\xa0\x80",
        "\xf0\x80\x80\x80", "\xf4\x90\x80\x80", "\xf5\x80\x80\x80", "ab\xc3", "ab\xe2\x82", "ab\xf0\x9f\x98", "\x80\xbf\"",
    };
    start("escaped text");
    for (size_t index = 0; index < sizeof CASES / sizeof *CASES; index++)
        for (size_t room = 1; room <= 40; room++) escaped_text(CASES[index], room);
    for (unsigned first = 1; first < 256; first++) {
        for (unsigned second = 0; second < 256; second++) {
            const char pair[3] = { (char) first, (char) second, 0 };
            escaped_text(pair, 16);
        }
    }
    /* A longer text taken a small piece at a time is the same text, and valid UTF-8 comes back as it was. */
    const char *longer = "K\xc3\xbc""che \"links\" \\ {1} \xf0\x9f\x98\x80, \xe2\x82\xac 5";
    char whole[160], pieced[160] = "", json[192], back[160] = "";
    ok(lumilang_json_escape(whole, sizeof whole, longer) == strlen(longer), "all of it was taken");
    for (const char *rest = longer; *rest;) {
        char piece[8];
        rest += lumilang_json_escape(piece, sizeof piece, rest);
        strcat(pieced, piece);
    }
    ok(!strcmp(whole, pieced), "in pieces: %s, whole: %s", pieced, whole);
    snprintf(json, sizeof json, "{\"k\":\"%s\"}", whole);
    luminode_doc_t *doc = luminode_parse(json, strlen(json), NULL);
    if (doc) luminode_str_copy(doc, luminode_first(doc, luminode_root(doc)), back, sizeof back);
    ok(doc && !strcmp(back, longer), "read back as %s", back);
    if (doc) luminode_free(doc);
}

static void shapes(void)
{
    static const char *const CASES[] = {
        "{}", "[]", "{\"a\":{}}", "{\"a\":[]}", "[[[[1]]]]",
        "{\"a\":-1}", "{\"a\":0}", "{\"a\":2147483647}", "{\"a\":-2147483648}",
        "{\"a\":2147483648}",            /* one past int32: must be LUMIN_NUMBER */
        "{\"a\":1.5}", "{\"a\":1e3}", "{\"a\":-0.0}",
        "{\"a\":true,\"b\":false,\"c\":null}",
        "{\"width\":\"fill\"}", "{\"width\":\"50%\"}", "{\"width\":\"14mm\"}", "{\"width\":\"100\"}",
        "{\"background-color\":\"#aabbcc\"}", "{\"background-color\":\"surface-1\"}", "{\"background-color\":\"#xyzzy1\"}",
        "{\"width\":\"101%\"}",
        "{\"wibble\":1}",                /* an unknown member */
    };
    for (size_t i = 0; i < sizeof CASES / sizeof *CASES; i++)
        one_literal(CASES[i], "shapes the corpus does not contain");
}

/* Every value syntax the schema states, and the near misses either side of
 * it. This is what says the generated suffix table and the word table
 * together recognise what the old per-key automaton recognised - the thing
 * that has to hold after replacing a DFA with a table and a walker. */
static void vocabularies(void)
{
    start("the generated word table and suffix table");
    struct { const char *doc; int want; } C[] = {
        /* words, under a key that admits them */
        { "{\"width\":\"fill\"}",      LUMIVV_FILL },
        { "{\"width\":\"hug\"}",       LUMIVV_HUG  },
        { "{\"type\":\"col\"}",       LUMIVV_COL  },
        { "{\"background-color\":\"accent\"}",   LUMIVV_ACCENT },
        { "{\"font\":\"title\"}",     LUMIVV_TITLE },
        { "{\"align\":\"center\"}",LUMIVV_CENTER },
        /* ...and the near misses */
        { "{\"width\":\"fillx\"}",     LUMIVV_FREE },
        { "{\"width\":\"fil\"}",       LUMIVV_FREE },
        { "{\"background-color\":\"accentt\"}",  LUMIVV_FREE },
        { "{\"width\":\"\"}",          LUMIVV_FREE },
        /* a word this key does not admit is free text, not a colour */
        { "{\"width\":\"accent\"}",    LUMIVV_FREE },
        { "{\"background-color\":\"fill\"}",     LUMIVV_FREE },
        /* dimensions, from the generated suffix table */
        { "{\"width\":\"50%\"}",       LUMIVV_PCT },
        { "{\"width\":\"1%\"}",        LUMIVV_PCT },
        { "{\"width\":\"100%\"}",      LUMIVV_PCT },
        { "{\"width\":\"101%\"}",      LUMIVV_FREE },   /* the range is the regex's */
        { "{\"width\":\"0%\"}",        LUMIVV_FREE },
        { "{\"width\":\"14mm\"}",      LUMIVV_MM },
        { "{\"width\":\"1.5mm\"}",     LUMIVV_MM },
        { "{\"gap\":\"0.9mm\"}",   LUMIVV_MM },
        { "{\"width\":\"1.mm\"}",      LUMIVV_FREE },
        { "{\"width\":\"mm\"}",        LUMIVV_FREE },
        { "{\"width\":\"14m\"}",       LUMIVV_FREE },
        { "{\"width\":\"14mmm\"}",     LUMIVV_FREE },
        { "{\"width\":\"1.5%\"}",      LUMIVV_PCT },    /* hundredths of a per cent */
        { "{\"width\":\"33.33%\"}",    LUMIVV_PCT },
        { "{\"width\":\"1.555%\"}",    LUMIVV_FREE },   /* no third decimal */
        { "{\"width\":\"100.5%\"}",    LUMIVV_FREE },   /* past the whole */
        { "{\"width\":\"100.00%\"}",   LUMIVV_PCT },
        { "{\"width\":\"0.01%\"}",     LUMIVV_PCT },
        { "{\"width\":\"100\"}",       LUMIVV_FREE },   /* a bare integer string reads as text */
        { "{\"width\":\"12x\"}",       LUMIVV_FREE },
        /* hex colour, from the generated digit count */
        { "{\"background-color\":\"#aabbcc\"}",  LUMIVV_HEX },
        { "{\"background-color\":\"#AABBCC\"}",  LUMIVV_HEX },
        { "{\"background-color\":\"#xyzzy1\"}",  LUMIVV_FREE },
        { "{\"background-color\":\"#aabbc\"}",   LUMIVV_FREE },
        { "{\"background-color\":\"#aabbccd\"}", LUMIVV_FREE },
        { "{\"background-color\":\"aabbcc\"}",   LUMIVV_FREE },
        /* a dimension key does not admit a colour, and vice versa */
        { "{\"width\":\"#aabbcc\"}",   LUMIVV_FREE },
        { "{\"background-color\":\"14mm\"}",     LUMIVV_FREE },
        /* an unknown key classifies nothing */
        { "{\"wibble\":\"fill\"}", LUMIVV_FREE },
        /* A syntax a key does not admit is free text, per key and read off the schema: a `length` (`padding`, `gap`)
         * takes no per cent, a `size` and a `limit` do. Without it `{"padding": "50%"}` was an inset of 536,870,962 px (#65). */
        { "{\"padding\":\"50%\"}",      LUMIVV_FREE },
        { "{\"gap\":\"50%\"}",      LUMIVV_FREE },
        { "{\"border-radius\":\"50%\"}",   LUMIVV_FREE },
        { "{\"border-width\":\"50%\"}", LUMIVV_FREE },
        { "{\"min-width\":\"50%\"}",    LUMIVV_PCT },   /* a min or max size takes a whole per cent (lumilang-tools#287) */
        { "{\"max-height\":\"50%\"}",    LUMIVV_PCT },
        /* ...and every one of them still takes the unit it does admit, which
         * is the half a gate that simply refused `%` everywhere would break */
        { "{\"padding\":\"7mm\"}",      LUMIVV_MM },
        { "{\"gap\":\"2mm\"}",      LUMIVV_MM },
        { "{\"border-radius\":\"3mm\"}",   LUMIVV_MM },
        { "{\"border-width\":\"1mm\"}", LUMIVV_MM },
        { "{\"min-width\":\"9mm\"}",    LUMIVV_MM },
        /* and `width`/`height`, the one domain a per cent belongs to, are untouched */
        { "{\"height\":\"50%\"}",        LUMIVV_PCT },
    };
    for (size_t i = 0; i < sizeof C / sizeof *C; i++) {
        luminode_doc_t *d = luminode_parse(C[i].doc, strlen(C[i].doc), NULL);
        ok(d != NULL, "%s did not parse", C[i].doc);
        if (!d) continue;
        uint16_t m = luminode_first(d, luminode_root(d));
        int v = luminode_vocab(d, m);
        ok(v == C[i].want, "%s: vocabulary %d, wanted %d", C[i].doc, v, C[i].want);
        luminode_free(d);
    }
}


static void compact_string_tags(void)
{
    start("word, syntax and escaped strings in an inherited array vocabulary");
    const char *json = "{\"width\":[\"fill\",\"14mm\",\"\\u0066ill\"]}";
    luminode_doc_t *d = luminode_parse(json, strlen(json), NULL);
    ok(d != NULL, "the tagged-string document parses");
    if (!d) return;
    uint16_t a = luminode_first(d, luminode_root(d));
    uint16_t word = luminode_first(d, a);
    uint16_t unit = luminode_next(d, word);
    uint16_t escaped = luminode_next(d, unit);
    ok(luminode_type(d, word) == LUMIN_STRING && luminode_vocab(d, word) == LUMIVV_FILL,
       "a closed word keeps its vocabulary through an array");
    ok(luminode_type(d, unit) == LUMIN_STRING && luminode_vocab(d, unit) == LUMIVV_MM,
       "a syntax value keeps both string type and millimetre vocabulary");
    char out[16];
    ok(luminode_is_value(d, unit) && luminode_int(d, unit) == 14000 &&
       luminode_str_copy(d, unit, out, sizeof out) == 4 && !strcmp(out, "14mm"),
       "a length is held in the node, in thousandths of a millimetre");
    ok(luminode_vocab(d, escaped) == LUMIVV_FREE &&
       luminode_str_copy(d, escaped, out, sizeof out) == 4 && !strcmp(out, "fill"),
       "an escaped word stays free text and decodes");
    luminode_free(d);
}

/* A nested array or an object in an array does not lose the key a later
 * element is read under: the pool is planned exactly as conv() reads. */
static void nested_arrays_plan_exactly(void)
{
    start("the pool plan follows conv() through nested arrays");
    const char *json = "{\"width\":[[\"fill\"],{\"id\":\"a\"},\"14mm\",[[\"hug\"]]]}";
    luminode_doc_t *d = luminode_parse(json, strlen(json), NULL);
    ok(d != NULL, "a mixed array parses");
    if (!d) return;
    ok(d->text_len == 2, "only the id is pooled (%u bytes)", d->text_len);
    luminode_free(d);
}

/* A list's array read in two states: equal wherever its member sits among the others, unequal on one byte. */
static void values_compare_across_documents(void)
{
    start("luminode_same_value compares one value of two documents");
    const char *one_text = "{\"rows\":[{\"name\":\"a\",\"v\":1.5,\"big\":70000},{\"x\":\"b\"}],\"t\":\"10:20\"}";
    const char *two_text = "{\"t\":\"10:21\",\"pad\":[1,2,3],\"rows\":[{\"name\":\"a\",\"v\":1.5,\"big\":70000},{\"x\":\"b\"}]}";
    const char *three_text = "{\"rows\":[{\"name\":\"a\",\"v\":1.6,\"big\":70000},{\"x\":\"b\"}]}";
    luminode_doc_t *first = luminode_parse(one_text, strlen(one_text), NULL), *second = luminode_parse(two_text, strlen(two_text), NULL);
    luminode_doc_t *third = luminode_parse(three_text, strlen(three_text), NULL);
    ok(first && second && third, "the three states parse");
    if (first && second && third) {
        uint16_t first_rows = luminode_first(first, luminode_root(first)), second_rows = 0, third_rows = luminode_first(third, luminode_root(third));
        for (uint16_t member = luminode_first(second, luminode_root(second)); member; member = luminode_next(second, member)) second_rows = member;
        ok(luminode_same_value(first, first_rows, second, second_rows), "the same array, first member in one state and last in the other, is the same");
        ok(!luminode_same_value(first, first_rows, third, third_rows), "1.5 against 1.6 in a row is a change");
        ok(!luminode_same_value(first, first_rows, first, luminode_next(first, first_rows)), "an array against a string is a change");
    }
    luminode_free(first);
    luminode_free(second);
    luminode_free(third);
}

static void limits(void)
{
    start("the documented limits");
    /* Deeper than LUMINODE_MAX_DEPTH must be REFUSED, not overflow the stack. */
    size_t n = (LUMINODE_MAX_DEPTH + 4) * 2 + 1;
    char *deep = malloc(n + 1);
    size_t at = 0;
    for (int i = 0; i < LUMINODE_MAX_DEPTH + 4; i++) deep[at++] = '[';
    for (int i = 0; i < LUMINODE_MAX_DEPTH + 4; i++) deep[at++] = ']';
    deep[at] = 0;
    luminode_err_t err = LUMINODE_OK;
    luminode_doc_t *d = luminode_parse(deep, at, &err);
    ok(d == NULL && err == LUMINODE_E_TOO_DEEP,
       "a document nested past LUMINODE_MAX_DEPTH was not refused (err=%d)", err);
    if (d) luminode_free(d);
    free(deep);

    /* A number literal longer than LUMINODE_MAX_NUMBER is over a limit, not
     * malformed; one exactly at it is accepted. */
    for (unsigned len = LUMINODE_MAX_NUMBER; len <= LUMINODE_MAX_NUMBER + 1; len++) {
        char num[LUMINODE_MAX_NUMBER + 8];
        size_t k = 0;
        num[k++] = '[';
        num[k++] = '1';
        while (k < len + 1) num[k++] = '0';
        num[k++] = ']';
        d = luminode_parse(num, k, &err);
        ok(len == LUMINODE_MAX_NUMBER ? d != NULL : (d == NULL && err == LUMINODE_E_TOO_BIG),
           "a %u-character number (err=%d)", len, err);
        luminode_free(d);
    }

    /* And one exactly at the limit must be accepted, so the boundary is a
     * boundary and not a margin. */
    at = 0;
    deep = malloc((size_t) LUMINODE_MAX_DEPTH * 2 + 1);
    for (int i = 0; i < LUMINODE_MAX_DEPTH; i++) deep[at++] = '[';
    for (int i = 0; i < LUMINODE_MAX_DEPTH; i++) deep[at++] = ']';
    deep[at] = 0;
    d = luminode_parse(deep, at, &err);
    ok(d != NULL, "a document at exactly LUMINODE_MAX_DEPTH was refused (err=%d)", err);
    if (d) luminode_free(d);
    free(deep);
}

static void input_is_not_retained(void)
{
    start("the compact owned string pool");
    char input[] = "{\"unknown\":\"same\",\"text\":\"same\",\"n\":1.5}";
    luminode_doc_t *d = luminode_parse(input, strlen(input), NULL);
    ok(d != NULL, "the document parses");
    if (!d) return;
    ok(!in_pool(d, input, 1), "the pool is not the caller buffer");
    memset(input, 'x', sizeof input - 1);
    input[sizeof input - 1] = '\0';
    uint16_t root = luminode_root(d);
    uint16_t unknown = luminode_first(d, root);
    uint16_t text = luminode_next(d, unknown);
    uint16_t number = luminode_next(d, text);
    char buf[32];
    ok(luminode_str_copy(d, text, buf, sizeof buf) == 4 && !strcmp(buf, "same"),
       "a value survives caller-buffer reuse");
    unsigned n = 0;
    const char *name = luminode_key_span(d, unknown, &n);
    ok(name && n == 7 && !memcmp(name, "unknown", n),
       "an unknown key survives caller-buffer reuse");
    const char *literal = luminode_span(d, number, &n);
    ok(literal && n == 3 && !memcmp(literal, "1.5", n),
       "a non-integer literal survives caller-buffer reuse");
    ok(d->text_len == 19, "the pool keeps one NUL-terminated copy of \"same\" (%u bytes)", d->text_len);
    ok(literal && literal[n] == 0 && name[7] == 0, "a pooled string is NUL-terminated");
    luminode_free(d);
}

/* ------------------------------------------- what the parser must refuse --- */

static void verdict(const char *name, const char *json, size_t len, int accept)
{
    start(name);
    luminode_err_t err = LUMINODE_OK;
    luminode_doc_t *d = luminode_parse(json, len, &err);
    ok(!!d == accept, "%s: %s (%s)", name, accept ? "refused" : "accepted", luminode_strerror(err));
    luminode_free(d);
}

#define REFUSE(name, lit) verdict(name, lit, sizeof lit - 1, 0)
#define ACCEPT(name, lit) verdict(name, lit, sizeof lit - 1, 1)

/* A `_` member parses to the tree the document has without it, counts as nothing, and is still read for syntax. @req FMT-6 */
static void note_is_dropped(const char *noted, const char *plain)
{
    start(noted);
    luminode_doc_t *p = luminode_parse(plain, strlen(plain), NULL);
    luminode_err_t why = LUMINODE_OK;
    luminode_doc_t *d = luminode_parse(noted, strlen(noted), &why);
    cJSON *c = cJSON_Parse(plain);
    int good = d && p && c;
    ok(good, "%s: %s", noted, luminode_strerror(why));
    if (good) {
        same(c, d, luminode_root(d), "$");
        ok(d->n_unknown == p->n_unknown, "%s: a note was counted as an unknown key", noted);
        ok(d->n == p->n, "%s: a note made a node", noted);
    }
    luminode_free(d);
    luminode_free(p);
    if (c) cJSON_Delete(c);
}

static void notes(void)
{
    note_is_dropped("{\"_doc\":\"why\"}", "{}");
    note_is_dropped("{\"a\":1,\"_doc\":\"x\"}", "{\"a\":1}");
    note_is_dropped("{\"_doc\":\"x\",\"a\":1}", "{\"a\":1}");
    note_is_dropped("{\"a\":1,\"_1\":2,\"_2\":3,\"b\":4}", "{\"a\":1,\"b\":4}");
    note_is_dropped("{\"a\":[{\"_doc\":\"x\",\"b\":true}]}", "{\"a\":[{\"b\":true}]}");
    note_is_dropped("{\"_\":\"x\",\"a\":1}", "{\"a\":1}");
    note_is_dropped("{\"_doc\":{\"k\":[1,{\"_x\":[]},\"s\",null,false,2.5e3],\"j\":{}},\"a\":1}", "{\"a\":1}");
    note_is_dropped("{\"_doc\":[[[]]],\"a\":{\"_d\":0,\"b\":{\"$\":\"v\",\"_d\":\"n\"}}}", "{\"a\":{\"b\":{\"$\":\"v\"}}}");
    REFUSE("n_note_no_value", "{\"_a\"}");
    REFUSE("n_note_empty_value", "{\"_a\":}");
    REFUSE("n_note_then_comma_close", "{\"_a\":1,}");
    REFUSE("n_note_open_container", "{\"_a\":[1,2}");
    REFUSE("n_note_bad_number", "{\"_a\":01}");
    REFUSE("n_note_bad_number_nested", "{\"_a\":[1,-]}");
    REFUSE("n_note_bad_utf8", "{\"_a\":\"\x80\"}");
    REFUSE("n_note_bad_utf8_key", "{\"_a\":{\"\x80\":1}}");
    REFUSE("n_note_lone_surrogate", "{\"_a\":\"\\ud800\"}");
    REFUSE("n_note_missing_comma", "{\"_a\":1 \"b\":2}");
    REFUSE("n_note_formfeed", "{\"_a\":[1,\f2]}");
    ACCEPT("p_note_as_only_member", "{\"_a\":\"\"}");
    REFUSE("n_note_deeper_than_max_depth", "{\"_a\":" "[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[" "]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]" "}");
}

/* What LwJSON alone lets through, and SEC-7's UTF-8 rules, one case each. */
static void strictness(void)
{
    REFUSE("n_trailing_comma_array", "[1,]");
    REFUSE("n_trailing_comma_object", "{\"a\":1,}");
    REFUSE("n_empty_element", "[1,,2]");
    REFUSE("n_leading_comma", "[,1]");
    REFUSE("n_missing_comma", "[1 true]");
    REFUSE("n_colon_in_array", "[\"a\":1]");
    REFUSE("n_formfeed_between_tokens", "[1,\f2]");
    REFUSE("n_second_root", "{}{}");
    REFUSE("n_root_scalar", "\"text\"");
    REFUSE("n_number_minus", "[-]");
    REFUSE("n_number_leading_zero", "[01]");
    REFUSE("n_number_no_fraction", "[1.]");
    REFUSE("n_number_no_exponent", "[1e]");
    REFUSE("n_number_junk", "[1:2]");
    REFUSE("n_literal_prefix", "[tru]");
    REFUSE("n_raw_tab", "[\"a\tb\"]");
    REFUSE("n_raw_newline", "[\"a\nb\"]");
    REFUSE("n_raw_nul", "[\"a\0b\"]");
    REFUSE("n_escape_nul", "[\"a\\u0000b\"]");
    REFUSE("n_escape_nul_in_key", "{\"\\u0000\":1}");
    REFUSE("n_bad_escape", "[\"\\x41\"]");
    REFUSE("n_short_unicode_escape", "[\"\\u12\"]");
    REFUSE("n_lone_high_surrogate", "[\"\\ud800\"]");
    REFUSE("n_lone_low_surrogate", "[\"\\udc00\"]");
    REFUSE("n_high_surrogate_then_letter", "[\"\\ud800\\u0041\"]");
    REFUSE("n_utf8_truncated_at_end", "[\"a\xc3\"]");
    REFUSE("n_utf8_truncated_3byte", "[\"\xe2\x82\"]");
    REFUSE("n_utf8_lone_continuation", "[\"\x80\"]");
    REFUSE("n_utf8_overlong_2byte", "[\"\xc0\xaf\"]");
    REFUSE("n_utf8_overlong_3byte", "[\"\xe0\x80\xaf\"]");
    REFUSE("n_utf8_overlong_4byte", "[\"\xf0\x80\x80\xaf\"]");
    REFUSE("n_utf8_surrogate_encoded", "[\"\xed\xa0\x80\"]");
    REFUSE("n_utf8_above_10ffff", "[\"\xf4\x90\x80\x80\"]");
    REFUSE("n_utf8_f5_lead", "[\"\xf5\x80\x80\x80\"]");
    REFUSE("n_utf8_in_key", "{\"\xff\":1}");
    ACCEPT("y_surrogate_pair", "[\"\\ud83d\\ude00\"]");
    ACCEPT("y_utf8_2byte", "[\"\xc3\xa9\"]");
    ACCEPT("y_utf8_3byte_lowest", "[\"\xe0\xa0\x80\"]");
    ACCEPT("y_utf8_4byte", "[\"\xf0\x9f\x98\x80\"]");
    ACCEPT("y_utf8_10ffff", "[\"\xf4\x8f\xbf\xbf\"]");
    ACCEPT("y_cve_2026_29975_escaped_backslash_last", "[\"\\\\\"]");
    ACCEPT("y_cve_2026_29975_two_escaped_backslashes", "{\"k\":\"a\\\\\\\\\"}");
    ACCEPT("y_escapes", "[\"\\\"\\\\\\/\\b\\f\\n\\r\\t\"]");
}

/* A member name said twice in one object is refused, decoded first, so no two readers can disagree on which one
 * counts; each refusal counted. @req SEC-7 */
static void duplicates(void)
{
    static const char *const twice[] = {
        "{\"a\":1,\"a\":2}",
        "{\"type\":\"slider\",\"type\":\"label\"}",
        "{\"type\":\"slider\",\"ty\\u0070e\":\"label\"}",
        "{\"k\\u00e9\":1,\"k\xc3\xa9\":2}",
        "{\"a\":{\"b\":1,\"c\":{},\"b\":2}}",
        "[{\"x\":[{\"y\":1,\"y\":1}]}]",
        "{\"foo\":1,\"id\":1,\"foo\":1,\"$\":1}",
        "{\"fo\\u006f\":1,\"id\":1,\"fo\\u006f\":1,\"$\":1}",
        "{\"foo\":1,\"id\":1,\"foo\":1,\"$\":1,\"a\":1,\"b\":1,\"c\":1,\"d\":1,\"e\":1,\"f\":1}",
    };
    for (size_t i = 0; i < sizeof twice / sizeof *twice; i++) {
        unsigned before = luminode_duplicates_refused;
        luminode_err_t err = LUMINODE_OK;
        luminode_doc_t *d = luminode_parse(twice[i], strlen(twice[i]), &err);
        start(twice[i]);
        ok(!d && err == LUMINODE_E_DUPLICATE && luminode_duplicates_refused == before + 1u,
           "a repeated member name: %s, counted %u", luminode_strerror(err), luminode_duplicates_refused - before);
        luminode_free(d);
    }
    ACCEPT("y_same_name_in_two_objects", "{\"a\":{\"b\":1},\"c\":{\"b\":2},\"b\":3}");
    ACCEPT("y_note_twice", "{\"_a\":1,\"_a\":2,\"b\":3}");
    /* 6,000 distinct names, then the same with one repeated last: sorted, not compared pairwise. */
    enum { MEMBERS = 6000 };
    char *text = malloc(MEMBERS * 16u + 16u);
    size_t at = 0;
    text[at++] = '{';
    for (int member = 0; member < MEMBERS; member++)
        at += (size_t) sprintf(text + at, "%s\"m%d\":1", member ? "," : "", member);
    strcpy(text + at, "}");
    luminode_err_t err = LUMINODE_OK;
    luminode_doc_t *d = luminode_parse(text, strlen(text), &err);
    start("6000 distinct names");
    ok(d != NULL, "6000 distinct names refused: %s", luminode_strerror(err));
    luminode_free(d);
    strcpy(text + at, ",\"m17\":2}");
    d = luminode_parse(text, strlen(text), &err);
    start("6000 names, one repeated");
    ok(!d && err == LUMINODE_E_DUPLICATE, "the repeat was missed: %s", luminode_strerror(err));
    luminode_free(d);
    free(text);
}

/* A repeat among the names of an object is refused whatever order they come in, in the pairwise check and the heapsort alike. @req SEC-7 */
static void members_over_mixed_names(void)
{
    /* Every object of 2 to 5 members over three known names (one of them `$`) and three unknown ones, and 3,000 of each size
     * to 11, up to a repeat: the pairwise check and the heapsort refuse a repeat exactly when there is one. */
    static const char *const names[] = { "id", "$", "type", "foo", "bar", "q\\u0062" };   /* the last decodes to `qb` */
    unsigned long long seed = 1;
    for (unsigned members = 2; members <= 11; members++) {
        unsigned runs = members <= 5 ? 1u : 3000u;
        for (unsigned member = 0; member < members && members <= 5; member++) runs *= 6u;
        for (unsigned run = 0; run < runs; run++) {
            char text[256];
            unsigned pick[11], code = run;
            bool repeated = false;
            size_t length = 0;
            text[length++] = '{';
            for (unsigned member = 0; member < members; member++) {
                unsigned index = code % 6u;
                code /= 6u;
                if (members > 5) {
                    seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
                    index = (unsigned) (seed >> 33) % 6u;
                }
                for (unsigned before = 0; before < member; before++) repeated |= pick[before] == index;
                pick[member] = index;
                length += (size_t) sprintf(text + length, "%s\"%s\":1", member ? "," : "", names[index]);
            }
            strcpy(text + length, "}");
            luminode_err_t refusal = LUMINODE_OK;
            luminode_doc_t *tree = luminode_parse(text, strlen(text), &refusal);
            start("members over mixed names");
            ok(repeated ? (!tree && refusal == LUMINODE_E_DUPLICATE) : tree != NULL, "%s: %s", text, luminode_strerror(refusal));
            luminode_free(tree);
        }
    }
}

/* JSONTestSuite's must-accept that luminode refuses by design: a document is an
 * object or an array, a member name is said once, and NUL is never a character (SEC-7). */
static const char *const Y_REFUSED[] = {
    "y_object_duplicated_key.json", "y_object_duplicated_key_and_value.json",
    "y_object_escaped_null_in_key.json", "y_string_null_escape.json",
    "y_string_space.json", "y_structure_lonely_false.json", "y_structure_lonely_int.json",
    "y_structure_lonely_negative_real.json", "y_structure_lonely_null.json",
    "y_structure_lonely_string.json", "y_structure_lonely_true.json",
    "y_structure_string_empty.json",
};

static int y_refused_by_design(const char *n)
{
    for (size_t i = 0; i < sizeof Y_REFUSED / sizeof *Y_REFUSED; i++)
        if (!strcmp(n, Y_REFUSED[i])) return 1;
    return 0;
}

/* nst/JSONTestSuite: every n_ refused, every y_ accepted but the list above,
 * and an implementation-defined i_ accepted only when it is a number. */
static void conformance(const char *dir)
{
    DIR *dh = opendir(dir);
    char path[512];
    struct dirent *e;
    int files = 0;
    ok(dh != NULL, "JSONTestSuite is not at %s", dir);
    while (dh && (e = readdir(dh))) {
        const char *n = e->d_name;
        size_t len;
        if (!is_document(n) || !join(path, sizeof path, dir, n)) continue;
        char *text = slurp(path, &len);
        if (!text) continue;
        luminode_err_t err = LUMINODE_OK;
        luminode_doc_t *d = luminode_parse(text, len, &err);
        start(n);
        if (n[0] == 'n') ok(!d, "an n_ file was accepted");
        if (n[0] == 'y') ok(!!d != y_refused_by_design(n), "a y_ file: %s", luminode_strerror(err));
        if (n[0] == 'i' && d) ok(!strncmp(n, "i_number_", 9), "an i_ file other than a number was accepted");
        piece_invariant(n, text, len);
        if (d) round_trip(n, d, false);
        luminode_free(d);
        free(text);
        files++;
    }
    if (dh) closedir(dh);
    ok(files >= 300, "JSONTestSuite: only %d files at %s", files, dir);
    printf("JSONTestSuite: %d files\n", files);
}

/* ------------------------------------------ hostile shapes, in linear time --- */

static double cpu_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
    return (double) t.tv_sec * 1e3 + (double) t.tv_nsec / 1e6;
}

/* No instruction counter reaches a CI pod, so the budget is CPU time with a
 * wide margin: a linear parse of 64 KB is a few ms, jsmn's quadratic close
 * scan was seconds. */
#define BUDGET_MS 150.0

static void within_budget(const char *name, char *doc, size_t len, luminode_err_t want)
{
    start(name);
    luminode_err_t err = LUMINODE_OK;
    double t0 = cpu_ms();
    luminode_doc_t *d = luminode_parse(doc, len, &err);
    double ms = cpu_ms() - t0;
    ok(want == LUMINODE_OK ? d != NULL : (d == NULL && err == want), "%s: %s", name, luminode_strerror(err));
    ok(ms < BUDGET_MS, "%s took %.1f ms of CPU, over %.0f", name, ms, BUDGET_MS);
    printf("  %-22s %6zu bytes %7.2f ms  %s\n", name, len, ms, luminode_strerror(err));
    luminode_free(d);
    free(doc);
}

static char *repeat(const char *head, const char *unit, size_t n, const char *mid,
                    const char *tail_unit, size_t m, size_t *len)
{
    size_t cap = strlen(head) + strlen(unit) * n + strlen(mid) + strlen(tail_unit) * m + 1;
    char *s = malloc(cap), *o = s;
    if (!s) { ok(0, "out of memory building a hostile document"); exit(1); }
    o += sprintf(o, "%s", head);
    for (size_t i = 0; i < n; i++) o += sprintf(o, "%s", unit);
    o += sprintf(o, "%s", mid);
    for (size_t i = 0; i < m; i++) o += sprintf(o, "%s", tail_unit);
    *len = (size_t) (o - s);
    return s;
}

static void adversarial(void)
{
    size_t len;
    char *s = repeat("", "[", 32767, "", "]", 32767, &len);
    within_budget("32K deep arrays", s, len, LUMINODE_E_TOO_DEEP);
    s = repeat("", "{\"a\":", 10000, "1", "}", 10000, &len);
    within_budget("10K deep objects", s, len, LUMINODE_E_TOO_DEEP);
    s = repeat("[1", ",1", 31999, "]", "", 0, &len);
    within_budget("64 KB of [1,1,...]", s, len, LUMINODE_OK);
    s = malloc(65536);
    if (!s) return;
    len = (size_t) sprintf(s, "{");
    for (int i = 0; i < 6000; i++) len += (size_t) sprintf(s + len, "%s\"k%d\":0", i ? "," : "", i);
    len += (size_t) sprintf(s + len, "}");
    within_budget("6,000 keys", s, len, LUMINODE_OK);
    s = repeat("[\"", "x", 65000, "\"]", "", 0, &len);
    within_budget("one 65,000-byte string", s, len, LUMINODE_OK);
}

/* ------------------------------------------------ pieces, as MQTT cuts them --- */

/* `text` fed in pieces of `piece` bytes: the document, or NULL and where. */
static luminode_doc_t *in_pieces(const char *text, size_t len, size_t piece, luminode_err_t *err,
                              luminode_pos_t *where)
{
    luminode_stream_t *s = luminode_stream_new();
    for (size_t at = 0; s && at < len; at += piece)
        luminode_stream_feed(s, text + at, len - at < piece ? len - at : piece);
    return luminode_stream_finish_at(s, err, where);
}

/* Pieces of 1..64 bytes and of 1024 build the document the whole text does,
 * and refuse what it refuses (perhaps for another reason: a stream meets a
 * depth error before it learns the text is too long). */
static void piece_invariant(const char *name, const char *text, size_t len)
{
    luminode_err_t e0 = LUMINODE_OK, e = LUMINODE_OK;
    luminode_pos_t w0, w;
    luminode_doc_t *whole = luminode_parse_at(text, len, &e0, &w0);
    start(name);
    for (size_t piece = 1; piece <= 1024; piece = piece == 64 ? 1024 : piece + 1) {
        luminode_doc_t *d = in_pieces(text, len, piece, &e, &w);
        ok(!!d == !!whole && (!d || luminode_same(d, whole))
           && (e != e0 || (w.line == w0.line && w.col == w0.col && w.offset == w0.offset)),
           "%zu-byte pieces disagree with the whole text", piece);
        luminode_free(d);
    }
    luminode_free(whole);
}

/* CVE-2026-29975: a string ending in an escaped backslash ends, however the
 * stream is cut. */
static void cve_2026_29975_split(void)
{
    static const char *const CASES[] = { "[\"\\\\\"]", "{\"k\":\"a\\\\\\\\\"}" };
    for (size_t c = 0; c < sizeof CASES / sizeof *CASES; c++) {
        size_t len = strlen(CASES[c]);
        start(CASES[c]);
        for (size_t cut = 0; cut <= len; cut++) {
            luminode_err_t err = LUMINODE_OK;
            double t0 = cpu_ms();
            luminode_stream_t *s = luminode_stream_new();
            luminode_stream_feed(s, CASES[c], cut);
            luminode_stream_feed(s, CASES[c] + cut, len - cut);
            luminode_doc_t *d = luminode_stream_finish(s, &err);
            ok(d != NULL && cpu_ms() - t0 < BUDGET_MS, "cut at %zu: %s", cut, luminode_strerror(err));
            luminode_free(d);
        }
    }
}

/* Pool blocks pad only at their ends: 450 distinct 130-byte strings (59 KB of
 * pool) fit, in about the bytes they need. */
static void pool_padding(void)
{
    char *s = malloc(65536);
    size_t len = 1;
    start("pool padding");
    if (!s) return;
    s[0] = '[';
    for (int i = 0; i < 450; i++) {
        len += (size_t) sprintf(s + len, "%s\"%04d", i ? "," : "", i);
        memset(s + len, 'x', 126);
        len += 126;
        s[len++] = '"';
    }
    s[len++] = ']';
    luminode_err_t err = LUMINODE_OK;
    luminode_doc_t *d = luminode_parse(s, len, &err);
    ok(d && d->text_len < 450 * 131 + 2048, "450 strings of 130 bytes: %s, pool %u", luminode_strerror(err), d ? d->text_len : 0);
    luminode_free(d);
    free(s);
}

/* The text is never held, so its length is not a limit: 200 KB streamed
 * whose tree is 3,000 values and one pooled string parses. @req CAP-6 */
static void long_text(void)
{
    static const char item[] = "\"a repeated string\",            \n";
    luminode_stream_t *s = luminode_stream_new();
    luminode_err_t err = LUMINODE_OK;
    size_t fed = 0;
    start("more than 64 KiB of text");
    luminode_stream_feed(s, "[", 1);
    for (int i = 0; i < 6000; i++) { luminode_stream_feed(s, item, sizeof item - 1); fed += sizeof item - 1; }
    luminode_stream_feed(s, "0]", 2);
    luminode_doc_t *d = luminode_stream_finish(s, &err);
    ok(d && fed > 65536 && d->n == 6003 && d->text_len == 18,
       "%zu bytes: %s, %u nodes, pool %u", fed, luminode_strerror(err), d ? d->n : 0, d ? d->text_len : 0);
    luminode_free(d);
}

/* A heap of `s_heap` bytes that the counting allocator below draws down. */
static size_t s_heap = SIZE_MAX;
static long s_live, s_peak;
static size_t fake_heap(void) { return s_heap - (size_t) s_live; }

/* Memory refuses while the bytes arrive: the chunk that would dip below the
 * reserve is refused, nothing built is kept, and a later stream is fine. */
static void memory(void)
{
    static const char doc[] = "[\"0123456789abcdef\",1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,"
                              "21,22,23,24,25,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40]";
    size_t (*real)(void) = luminode_heap_free;
    luminode_heap_free = fake_heap;
    start("memory below the reserve");
    s_heap = LUMINODE_HEAP_RESERVE + (size_t) s_live + 2048;   /* the stream, then less than a node chunk */
    luminode_stream_t *s = luminode_stream_new();
    s_heap = LUMINODE_HEAP_RESERVE + (size_t) s_live + 100;
    bool fed = s && luminode_stream_feed(s, doc, sizeof doc - 1);
    luminode_err_t err = LUMINODE_OK;
    luminode_doc_t *d = luminode_stream_finish(s, &err);
    ok(s && !fed && !d && err == LUMINODE_E_NOMEM, "a chunk below the reserve is refused (err=%d)", err);
    s_heap = LUMINODE_HEAP_RESERVE + (size_t) s_live;
    ok(luminode_stream_new() == NULL, "with no room above the reserve no stream starts");
    luminode_heap_free = real;
    d = luminode_parse(doc, sizeof doc - 1, &err);
    ok(d != NULL, "with room again the same document parses");
    luminode_free(d);
}

static int s_reclaims;
static size_t s_gives;
static size_t reclaim_fake(size_t need) { (void) need; s_reclaims++; s_heap += s_gives; return s_gives; }

/* Short of the reserve, the reclaim hook is asked once and the check retried;
 * a reclaim that frees nothing still refuses, and nothing built is kept. @req UI-71 */
static void reclaimed(void)
{
    static const char doc[] = "[\"0123456789abcdef\",1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20]";
    size_t (*real)(void) = luminode_heap_free;
    luminode_heap_free = fake_heap;
    luminode_heap_reclaim = reclaim_fake;
    start("a short reserve reclaims once");
    long before = s_live;
    s_heap = LUMINODE_HEAP_RESERVE + (size_t) s_live;
    s_gives = 8192;
    s_reclaims = 0;
    luminode_stream_t *s = luminode_stream_new();
    ok(s != NULL && s_reclaims == 1, "a stream starts once a reclaim frees room (asked %d times)", s_reclaims);
    luminode_err_t err = LUMINODE_OK;
    bool fed = s && luminode_stream_feed(s, doc, sizeof doc - 1);
    luminode_free(luminode_stream_finish(s, &err));
    ok(fed && err == LUMINODE_OK && s_live == before, "and the document parses, every byte given back (%s)",
       luminode_strerror(err));
    s_heap = LUMINODE_HEAP_RESERVE + (size_t) s_live;
    s_gives = 0;
    s_reclaims = 0;
    ok(luminode_stream_new() == NULL && s_reclaims == 1, "a reclaim that frees nothing refuses after one ask (%d)",
       s_reclaims);
    luminode_heap_reclaim = NULL;
    luminode_heap_free = real;
}

static size_t psram_reclaim(size_t need) { fake_heap_spiram_free += need; return need; }

/* Whether a small document is built with `above` bytes of PSRAM free over the
 * reserve, `reclaim` asked when that is short. */
static bool psram_builds(size_t above, size_t (*reclaim)(size_t), luminode_err_t *why)
{
    static const char arr[] = "[\"psram\",{\"id\":\"a\"},[1,2,3]]";
    fake_heap_spiram_free = LUMINODE_HEAP_RESERVE + above;
    luminode_heap_reclaim = reclaim;
    luminode_doc_t *d = luminode_parse(arr, sizeof arr - 1, why);
    bool built = d != NULL;
    luminode_free(d);
    luminode_heap_reclaim = NULL;
    fake_heap_spiram_free = 0;
    return built;
}

/* On a board with PSRAM a document lives there: it is built with no internal
 * RAM above the reserve, and refused - never spilt inside - once PSRAM nears
 * its own reserve, after the reclaim hook is asked. @req CAP-6 */
static void in_psram(void)
{
    luminode_err_t why = LUMINODE_OK;
    start("a document in PSRAM");
    fake_heap_internal_free = LUMINODE_HEAP_RESERVE;
    ok(psram_builds(4096, NULL, &why), "built with internal RAM at its reserve (%s)", luminode_strerror(why));
    fake_heap_internal_free = SIZE_MAX;
    long held = s_live;
    ok(!psram_builds(8, NULL, &why) && why == LUMINODE_E_NOMEM && s_live == held,
       "refused at PSRAM's reserve though internal RAM is free (%s)", luminode_strerror(why));
    ok(psram_builds(8, psram_reclaim, &why), "short of PSRAM, what the reclaim hook frees there is used (%s)",
       luminode_strerror(why));
}

/* ------------------------------------------------ where a refusal is --- */

static void refused_at(const char *json, size_t len, unsigned line, unsigned col)
{
    luminode_err_t err = LUMINODE_OK;
    luminode_pos_t at;
    start(json);
    luminode_doc_t *d = luminode_parse_at(json, len, &err, &at);
    ok(!d && at.line == line && at.col == col,
       "refused at %u:%u (offset %zu), want %u:%u", at.line, at.col, at.offset, line, col);
    luminode_free(d);
}

#define REFUSED_AT(lit, line, col) refused_at(lit, sizeof lit - 1, line, col)

/* The line and byte column a refusal names, for the log line and the report
 * that say which byte broke a document. */
static void positions(void)
{
    REFUSED_AT("{\"a\":1,}", 1, 8);
    REFUSED_AT("{\n  \"a\": [1 2]\n}", 2, 11);
    REFUSED_AT("[\"ab\tc\"]", 1, 5);
    REFUSED_AT("{\"k\":\"x\xff\"}", 1, 8);
    REFUSED_AT("[01]", 1, 2);
    REFUSED_AT("{\"a\":1", 1, 7);
    REFUSED_AT("{\n\"a\":\n\"b\\q\"}", 3, 3);
}

/* ------------------------------------------- a refusal gives every byte back --- */

/* Every allocation, counted: bytes live now. The size rides in a header. */
void *__real_malloc(size_t n);
void *__real_calloc(size_t a, size_t b);
void *__real_realloc(void *p, size_t n);
void  __real_free(void *p);
#define HDR 16

void *__wrap_malloc(size_t n)
{
    unsigned char *p = __real_malloc(n + HDR);
    if (!p) return NULL;
    *(size_t *) p = n;
    s_live += (long) n;
    if (s_live > s_peak) s_peak = s_live;
    return p + HDR;
}

void __wrap_free(void *q)
{
    if (!q) return;
    unsigned char *p = (unsigned char *) q - HDR;
    s_live -= (long) *(size_t *) p;
    __real_free(p);
}

void *__wrap_calloc(size_t a, size_t b)
{
    if (b && a > (size_t) -1 / b) return NULL;
    void *p = __wrap_malloc(a * b);
    if (p) memset(p, 0, a * b);
    return p;
}

void *__wrap_realloc(void *q, size_t n)
{
    if (!q) return __wrap_malloc(n);
    unsigned char *p = (unsigned char *) q - HDR;
    size_t old = *(size_t *) p;
    unsigned char *r = __real_realloc(p, n + HDR);
    if (!r) return NULL;
    *(size_t *) r = n;
    s_live += (long) n - (long) old;
    if (s_live > s_peak) s_peak = s_live;
    return r + HDR;
}

/* The heap a parse of `text` peaks at above what was live, whole or in two pieces; the tree kept in `*d`. */
static long parse_peak(const char *text, size_t len, bool pieces, luminode_doc_t **d)
{
    long base = s_live;
    s_peak = s_live;
    luminode_stream_t *s = pieces ? luminode_stream_new() : NULL;
    if (s) luminode_stream_feed(s, text, len / 2), luminode_stream_feed(s, text + len / 2, len - len / 2);
    *d = pieces ? luminode_stream_finish(s, NULL) : luminode_parse(text, len, NULL);
    return s_peak - base;
}

/* Names whose FNV-1a hashes share their low bits, past the table's growth: each is pooled once, so a value naming a key
 * points at the key's own text, as class lookups by address need. @req CAP-5 */
static void colliding_names_pool_once(void)
{
    enum { FILLERS = 200, NAMES = 48 };
    static char text[16384];
    char names[NAMES][12];
    int length = snprintf(text, sizeof text, "{\"fill\":[");
    for (int filler = 0; filler < FILLERS; filler++) length += snprintf(text + length, sizeof text - (size_t) length, "%s\"f%d\"", filler ? "," : "", filler);
    length += snprintf(text + length, sizeof text - (size_t) length, "],\"keys\":{");
    for (unsigned candidate = 0, found = 0; found < NAMES; candidate++) {
        snprintf(names[found], sizeof names[found], "k%u", candidate);
        uint32_t hash = 2166136261u;
        for (const char *letter = names[found]; *letter; letter++) hash = (hash ^ (uint8_t) *letter) * 16777619u;
        if ((hash & 1023u) == 5u) found++;
    }
    for (int name = 0; name < NAMES; name++) length += snprintf(text + length, sizeof text - (size_t) length, "%s\"%s\":0", name ? "," : "", names[name]);
    length += snprintf(text + length, sizeof text - (size_t) length, "},\"values\":[");
    for (int name = 0; name < NAMES; name++) length += snprintf(text + length, sizeof text - (size_t) length, "%s\"%s\"", name ? "," : "", names[name]);
    length += snprintf(text + length, sizeof text - (size_t) length, "]}");
    start("colliding names pool once");
    luminode_doc_t *document = luminode_parse(text, (size_t) length, NULL);
    ok(document != NULL, "the document parses");
    if (!document) return;
    uint16_t keys = luminode_next(document, luminode_first(document, luminode_root(document)));
    uint16_t key = luminode_first(document, keys), value = luminode_first(document, luminode_next(document, keys));
    int shared = 0;
    for (; key && value; key = luminode_next(document, key), value = luminode_next(document, value)) {
        unsigned key_length = 0, value_length = 0;
        const char *key_text = luminode_key_span(document, key, &key_length), *value_text = luminode_span(document, value, &value_length);
        shared += key_text && key_text == value_text;
    }
    ok(shared == NAMES, "%d of %d names point at one pooled copy", shared, NAMES);
    luminode_free(document);
}

/* `count` distinct 40-byte strings in one array, parsed: NULL once the pool refuses them. */
static luminode_doc_t *strings_parsed(int count)
{
    static char text[1 << 17];
    size_t length = (size_t) snprintf(text, sizeof text, "[");
    for (int index = 0; index < count; index++) length += (size_t) snprintf(text + length, sizeof text - length, "%s\"pad%036d\"", index ? "," : "", index);
    length += (size_t) snprintf(text + length, sizeof text - length, "]");
    return luminode_parse(text, length, NULL);
}

/* The pool is refused only when a string no longer fits under LUMINODE_MAX_POOL: its last block takes the room left rather
 * than a whole doubling that would pass the limit. @req CAP-5 */
static void the_pool_fills_to_its_limit(void)
{
    int low = 0, high = 3000;
    while (low < high) {
        int middle = (low + high + 1) / 2;
        luminode_doc_t *document = strings_parsed(middle);
        if (document) low = middle; else high = middle - 1;
        luminode_free(document);
    }
    luminode_doc_t *document = strings_parsed(low);
    unsigned pooled = document ? document->text_len : 0u;
    start("the pool fills to its limit");
    ok(pooled + 41u > LUMINODE_MAX_POOL, "%d strings fit, pool %u B: another 41 B string would still fit under %u B", low, pooled, LUMINODE_MAX_POOL);
    luminode_free(document);
}

/* A text parsed whole takes a first pool block no longer than the text, not a whole chunk: a short state's parse
 * peaks lower by the rest of the chunk, and builds the tree the pieces build (#3139). @req CAP-6 */
static void a_whole_text_bounds_its_pool(void)
{
    static const char st[] = "{\"time\":\"12:00:01\",\"note\":\"Tuesday\"}";
    luminode_doc_t *a, *b;
    long whole = parse_peak(st, sizeof st - 1, false, &a), cut = parse_peak(st, sizeof st - 1, true, &b);
    start("a whole text bounds its pool");
    ok(a && b && luminode_same(a, b), "the same tree whole and in pieces");
    ok(cut - whole == (long) (LUMINODE_POOL_CHUNK - sizeof st), "peak %ld B whole, %ld B in pieces (want %ld less)", whole, cut,
       (long) (LUMINODE_POOL_CHUNK - sizeof st));
    luminode_free(a);
    luminode_free(b);
    static const char esc[] = "{\"\\n\\n\\n\\n\\n\\n\\n\\n\\n\\n\":0,\"\\t\\t\\t\\t\\t\\t\\t\\t\":1}";
    parse_peak(esc, sizeof esc - 1, false, &a);
    parse_peak(esc, sizeof esc - 1, true, &b);
    ok(a && b && luminode_same(a, b) && b->text_len > sizeof esc, "a text whose escaped names pool past its length (%u B of %zu) "
       "widens its first block and builds the tree the pieces build", b ? b->text_len : 0, sizeof esc - 1);
    luminode_free(a);
    luminode_free(b);
}

/* `text` refused whole, in two pieces cut at every byte, and a byte at a
 * time - and the heap back where it started each time. */
static void gives_back(const char *name, const char *text, size_t len, luminode_err_t want)
{
    start(name);
    for (size_t cut = 0; cut <= len + 1; cut++) {
        long before = s_live;
        luminode_stream_t *s = luminode_stream_new();
        if (cut > len) for (size_t i = 0; s && i < len; i++) luminode_stream_feed(s, text + i, 1);
        else if (s) { luminode_stream_feed(s, text, cut); luminode_stream_feed(s, text + cut, len - cut); }
        luminode_err_t err = LUMINODE_OK;
        luminode_doc_t *d = luminode_stream_finish(s, &err);
        ok(!d && err != LUMINODE_OK && (!want || err == want), "cut %zu: %s", cut, luminode_strerror(err));
        luminode_free(d);
        ok(s_live == before, "cut %zu (%s): %ld bytes kept after the refusal", cut, luminode_strerror(err),
           s_live - before);
        if (s_live != before || len > 4096) break;   /* one failure says it; big texts: whole only */
    }
}

static char *values(size_t n, size_t *len)
{
    char *s = malloc(n * 2 + 2);
    size_t k = 0;
    s[k++] = '[';
    for (size_t i = 0; i < n; i++) { s[k++] = '0'; s[k++] = ','; }
    s[k - 1] = ']';
    *len = k;
    return s;
}

static char *distinct(size_t n, size_t each, size_t *len)
{
    char *s = malloc(n * (each + 3) + 2);
    size_t k = 0;
    s[k++] = '[';
    for (size_t i = 0; i < n; i++) {
        k += (size_t) sprintf(s + k, "\"%06zu", i);
        memset(s + k, 'x', each - 6);
        k += each - 6;
        s[k++] = '"';
        s[k++] = ',';
    }
    s[k - 1] = ']';
    *len = k;
    return s;
}

/* Grammar, SEC-7, a format limit and the memory reserve: each refusal frees
 * the parser, every node chunk and pool block, and the dedup table. */
static void refusals_free_everything(void)
{
    static const char grammar[] = "{\"root\":{\"type\":\"label\",\"text\":\"hello\"},\"a\":[1,2,],\"b\":1}";
    static const char sec7[] = "{\"root\":{\"type\":\"label\",\"text\":\"he\xc0\xafllo\"}}";
    static const char unended[] = "{\"root\":{\"type\":\"label\",\"text\":\"hello\"}";
    gives_back("a grammar refusal frees everything", grammar, sizeof grammar - 1, LUMINODE_E_SYNTAX);
    gives_back("a SEC-7 refusal frees everything", sec7, sizeof sec7 - 1, LUMINODE_E_SYNTAX);
    gives_back("a document that never ends frees everything", unended, sizeof unended - 1, LUMINODE_E_SYNTAX);
    size_t len;
    char *s = values(LUMINODE_MAX_NODES + 1, &len);
    gives_back("past LUMINODE_MAX_NODES frees everything", s, len, LUMINODE_E_TOO_BIG);
    free(s);
    s = distinct(700, 100, &len);
    gives_back("past LUMINODE_MAX_POOL frees everything", s, len, LUMINODE_E_TOO_BIG);
    free(s);
    s = values(2000, &len);
    size_t (*real)(void) = luminode_heap_free;
    luminode_heap_free = fake_heap;
    s_heap = LUMINODE_HEAP_RESERVE + (size_t) s_live + 4096;
    gives_back("the memory reserve frees everything", s, len, LUMINODE_E_NOMEM);
    luminode_heap_free = real;
    s_heap = SIZE_MAX;
    free(s);
}

/* ---------------------------------------------- written back, and merged --- */

typedef struct { char *p; size_t n, cap; } grow_t;

static bool grow_sink(void *ctx, const char *p, size_t n)
{
    grow_t *g = ctx;
    if (g->n + n + 1 > g->cap) {
        size_t cap = (g->n + n + 1) * 2;
        char *t = realloc(g->p, cap);
        if (!t) return false;
        g->p = t;
        g->cap = cap;
    }
    memcpy(g->p + g->n, p, n);
    g->n += n;
    g->p[g->n] = '\0';
    return true;
}

/* A merge raises the members' events with no text: its tree is the one a streamed parse of the written text builds,
 * merged with nothing and with itself. @req CAP-6 */
static void merge_is_its_text(const luminode_doc_t *doc, const grow_t *written, bool document)
{
    if (!written->p || luminode_type(doc, luminode_root(doc)) != LUMIN_OBJECT) return;
    luminode_stream_t *stream = luminode_stream_new();
    if (stream && document) luminode_stream_document(stream);
    if (stream) luminode_stream_feed(stream, written->p, written->n);
    luminode_err_t refusal = LUMINODE_OK;
    luminode_doc_t *text = luminode_stream_finish(stream, &refusal), *alone = luminode_merge(doc, NULL, true, NULL),
                *self = luminode_merge(doc, doc, true, NULL);
    ok(text && alone && luminode_same(alone, text), "merged with nothing it is not its text's tree: %s",
       text ? "differs" : luminode_strerror(refusal));
    ok(text && self && luminode_same(self, text), "merged with itself it is not its text's tree");
    luminode_free(text);
    luminode_free(alone);
    luminode_free(self);
}

/* What luminode_write() says parses back to the same document; a `document` parse's value programs as their strings. */
static void round_trip(const char *name, const luminode_doc_t *tree, bool as_document)
{
    grow_t g = { 0 };
    bool wrote = luminode_write(tree, grow_sink, &g);
    luminode_err_t err = LUMINODE_OK;
    luminode_doc_t *back = !wrote ? NULL : as_document ? luminode_parse_document_at(g.p, g.n, &err, NULL) : luminode_parse(g.p, g.n, &err);
    start(name);
    ok(back && luminode_same(tree, back), "written back it is not the same document%s: %s", as_document ? " (value programs)" : "",
       back ? "differs" : luminode_strerror(err));
    luminode_free(back);
    merge_is_its_text(tree, &g, as_document);
    free(g.p);
}

static luminode_doc_t *doc_of(const char *json)
{
    return json ? luminode_parse(json, strlen(json), NULL) : NULL;
}

static void merged_is(const char *base, const char *over, bool keep_nulls, const char *want)
{
    luminode_doc_t *b = doc_of(base), *o = doc_of(over), *w = doc_of(want);
    luminode_err_t err = LUMINODE_OK;
    luminode_doc_t *m = luminode_merge(b, o, keep_nulls, &err);
    grow_t g = { 0 };
    if (m) luminode_write(m, grow_sink, &g);
    start(want);
    ok(m && w && luminode_same(m, w), "%s over %s: %s", over ? over : "NULL", base ? base : "NULL",
       m ? g.p : luminode_strerror(err));
    free(g.p);
    luminode_free(b);
    luminode_free(o);
    luminode_free(w);
    luminode_free(m);
}

static bool merge_refused_as(const char *base, const char *over, luminode_err_t want)
{
    luminode_doc_t *b = doc_of(base), *o = doc_of(over);
    luminode_err_t err = LUMINODE_OK;
    luminode_doc_t *m = luminode_merge(b, o, false, &err);
    bool refused = !m && err == want;
    luminode_free(b);
    luminode_free(o);
    luminode_free(m);
    return refused;
}

static bool refused_merge(const char *base, const char *over)
{
    return merge_refused_as(base, over, LUMINODE_E_SYNTAX);
}

static bool refuse_sink(void *ctx, const char *p, size_t n)
{
    (void) p;
    return (*(size_t *) ctx += n) < 8;
}

/* What a merge writes is a document the parser takes: no two members of one object share a decoded name. */
static void merge_parses_back(const char *base, const char *over)
{
    luminode_doc_t *base_doc = doc_of(base), *over_doc = doc_of(over);
    luminode_err_t refusal = LUMINODE_OK, again = LUMINODE_OK;
    luminode_doc_t *merged = luminode_merge(base_doc, over_doc, false, &refusal), *back = NULL;
    grow_t written = { 0 };
    if (merged && luminode_write(merged, grow_sink, &written)) back = luminode_parse(written.p, written.n, &again);
    start("an escaped name in a merge");
    ok(back != NULL, "%s over %s is written as %s, which the parser refuses: %s", over, base,
       written.p ? written.p : "(nothing)", merged ? luminode_strerror(again) : luminode_strerror(refusal));
    free(written.p);
    luminode_free(back);
    luminode_free(base_doc);
    luminode_free(over_doc);
    luminode_free(merged);
}

/* `{"aaa...":2}` with a name that decodes to `decoded` bytes, its first byte written as an escape when `escaped`. */
static void long_name_object(char *text, size_t room, unsigned decoded, bool escaped)
{
    int used = snprintf(text, room, "{\"%s", escaped ? "\\u0061" : "a");
    memset(text + used, 'a', decoded - 1u);
    snprintf(text + used + decoded - 1u, room - (size_t) used - decoded + 1u, "\":2}");
}

/* A member name with an escape in it is matched on raw bytes; a merge matches it on what it decodes to, so a patch's
 * `"ty\u0070e"` replaces the base's `"type"` and is not a second one. @req SEC-7 @req CAP-6 */
static void escaped_names_merge(void)
{
    merged_is("{\"n\":1,\"type\":\"a\"}", "{\"ty\\u0070e\":\"b\"}", false, "{\"n\":1,\"ty\\u0070e\":\"b\"}");
    merged_is("{\"n\":1}", "{\"\\u006e\":2}", false, "{\"\\u006e\":2}");
    merged_is("{\"\\u006e\":1}", "{\"n\":2}", false, "{\"n\":2}");
    merged_is("{\"\\u006e\":1}", "{\"\\u006E\":2}", false, "{\"\\u006E\":2}");
    merged_is("{\"n\":1,\"k\":2}", "{\"\\u006e\":null}", false, "{\"k\":2}");
    merged_is("{\"k1\":1,\"k2\":2}",
              "{\"a\":1,\"b\":2,\"c\":3,\"d\":4,\"e\":5,\"f\":6,\"g\":7,\"h\":8,\"\\u006b1\":9}", false,
              "{\"\\u006b1\":9,\"k2\":2,\"a\":1,\"b\":2,\"c\":3,\"d\":4,\"e\":5,\"f\":6,\"g\":7,\"h\":8}");
    merge_parses_back("{\"type\":\"a\"}", "{\"ty\\u0070e\":\"b\"}");
    merge_parses_back("{\"caf\\u00e9\":1}", "{\"caf\xc3\xa9\":2}");
    /* a name is compared decoded in 63 bytes and a NUL: 63 still match, 64 are refused on either side, never matched on the spelling */
    char plain[96], escaped[96];
    long_name_object(plain, sizeof plain, 63, false);
    long_name_object(escaped, sizeof escaped, 63, true);
    merged_is(plain, escaped, false, escaped);
    long_name_object(escaped, sizeof escaped, 64, true);
    start("an escaped name of 64 bytes in a merge");
    ok(merge_refused_as("{\"n\":1}", escaped, LUMINODE_E_TOO_BIG), "in the patch it is refused, not merged by its spelling");
    ok(merge_refused_as(escaped, "{\"n\":1}", LUMINODE_E_TOO_BIG), "in the base it is refused as well");
}

/* A state and a patch are merged as trees, never as text. @req CAP-6 */
static void merging(void)
{
    merged_is("{\"a\":1,\"b\":\"x\"}", "{\"b\":null,\"c\":[1,{\"d\":2}]}", false,
              "{\"a\":1,\"c\":[1,{\"d\":2}]}");
    merged_is("{\"a\":1,\"b\":2}", "{\"b\":\"two\",\"z\":0}", false, "{\"a\":1,\"b\":\"two\",\"z\":0}");
    merged_is("{\"a\":1}", "{\"a\":null,\"b\":null}", true, "{\"a\":null,\"b\":null}");
    merged_is(NULL, "{\"k\":\"v,}\",\"n\":null}", false, "{\"k\":\"v,}\"}");
    merged_is("{\"k\":[1,2]}", NULL, false, "{\"k\":[1,2]}");
    merged_is(NULL, NULL, false, "{}");
    merged_is("{}", "{}", false, "{}");   /* an object with no member reads as empty to the name check */
    merged_is("{}", "{\"a\":1}", false, "{\"a\":1}");
    merged_is("{\"a\":1}", "{}", false, "{\"a\":1}");
    merged_is("{\"text\":\"a\\n\\u00e9\",\"width\":\"50%\",\"color\":\"#ABCDEF\"}", "{\"x\":1.5e3}", false,
              "{\"text\":\"a\\n\\u00e9\",\"width\":\"50%\",\"color\":\"#abcdef\",\"x\":1.5e3}");
    /* past 8 members the patch is named in a heap table: base order kept, a null removes, the rest in patch order */
    merged_is("{\"k1\":1,\"id\":\"a\",\"k2\":2,\"k3\":3}",
              "{\"k9\":9,\"k3\":null,\"id\":\"b\",\"k8\":8,\"k7\":7,\"k6\":6,\"k5\":5,\"k4\":4,\"width\":10,\"k1\":0}",
              false, "{\"k1\":0,\"id\":\"b\",\"k2\":2,\"k9\":9,\"k8\":8,\"k7\":7,\"k6\":6,\"k5\":5,\"k4\":4,"
                     "\"width\":10}");
    escaped_names_merge();
    start("merging what is not an object");
    ok(refused_merge("[1]", NULL), "a base that is not an object is refused");
    ok(refused_merge("{}", "[1]"), "a patch that is not an object is refused");
    luminode_doc_t *d = doc_of("{\"a\":\"0123456789\"}");
    size_t seen = 0;
    ok(!luminode_write(d, refuse_sink, &seen), "a sink that refuses a piece fails the write");
    luminode_free(d);
}

/* A merge that meets the reserve anywhere refuses, and gives back every byte
 * it took; with room it is the merge. */
static void merge_gives_back(void)
{
    size_t len;
    char *s = distinct(60, 40, &len);
    char *obj = malloc(len + 16);
    snprintf(obj, len + 16, "{\"list\":%.*s}", (int) len, s);
    /* one patch named on the stack, one in a heap table the refusal gives back too */
    static const char *const patches[] = {
        "{\"n\":1}", "{\"n\":1,\"p\":2,\"q\":3,\"r\":4,\"s\":5,\"t\":6,\"u\":7,\"v\":8,\"w\":9}"
    };
    luminode_doc_t *base = doc_of(obj), *over = NULL;
    size_t (*real)(void) = luminode_heap_free;
    luminode_heap_free = fake_heap;
    start("a merge below the reserve");
    int refused = 0, made = 0;
    for (size_t room = 0, patch = 0; room < 16384; room += 97, patch ^= 1u) {
        luminode_free(over);
        luminode_heap_free = real;
        over = doc_of(patches[patch]);
        luminode_heap_free = fake_heap;
        long before = s_live;
        s_heap = LUMINODE_HEAP_RESERVE + (size_t) s_live + room;
        luminode_err_t err = LUMINODE_OK;
        luminode_doc_t *m = luminode_merge(base, over, false, &err);
        if (m) made++;
        else { refused++; ok(err == LUMINODE_E_NOMEM, "room %zu: %s", room, luminode_strerror(err)); }
        luminode_free(m);
        ok(s_live == before, "room %zu: %ld bytes kept", room, s_live - before);
        if (s_live != before) break;
    }
    luminode_heap_free = real;
    s_heap = SIZE_MAX;
    ok(refused && made, "neither side of the reserve was reached (%d refused, %d made)", refused, made);
    luminode_free(base);
    luminode_free(over);
    free(obj);
    free(s);
}

static void the_generated_tables_match_the_schema(void)
{
    start("the generated tables");
    ok(LUMILANG_N_KEYS > 0 && LUMIK__COUNT == LUMILANG_N_KEYS + 2,
       "LUMIK__COUNT (%d) and LUMILANG_N_KEYS (%d) disagree", LUMIK__COUNT, LUMILANG_N_KEYS);
    ok(LUMIVV__COUNT == LUMILANG_N_VALUES + LUMILANG_N_SYNTAXES + 1,
       "LUMIVV__COUNT (%d) does not account for %d words and %d non-word syntaxes",
       LUMIVV__COUNT, LUMILANG_N_VALUES, LUMILANG_N_SYNTAXES);
    /* A value word must resolve as a value and, when it is also a key, as a
     * key - the twelve overlapping words are why there is one table. */
    ok(lumilang_value_id(LUMIK_WIDTH, "fill", 4) == LUMIVV_FILL, "a word did not resolve as a value");
    ok(lumilang_key_id("wrap", 4) == LUMIK_WRAP, "\"wrap\" did not resolve as a key");
    ok(lumilang_value_id(LUMIK_TEXT_OVERFLOW, "wrap", 4) == LUMIVV_WRAP,
       "\"wrap\" did not resolve as a value under a key that admits it");
    ok(lumilang_key_id("children", 8) == LUMIK_CHILDREN, "a key the schema names is unknown");
    ok(lumilang_key_id("nosuchkey", 9) == LUMIK_UNKNOWN, "a key the schema does not name resolved");
    ok(lumilang_key_id("", 0) == LUMIK_UNKNOWN, "the empty key resolved");
    /* Span-safety: the same bytes with more after them must still resolve, and
     * a prefix must not. This is what makes gperf usable on a slice. */
    ok(lumilang_key_id("childrenXXXX", 8) == LUMIK_CHILDREN, "gperf is not span-safe");
    ok(lumilang_key_id("childre", 7) != LUMIK_CHILDREN, "a prefix resolved to the whole key");
    for (int i = LUMIK_UNKNOWN + 1; i < LUMIK__COUNT; i++) {
        const char *nm = lumilang_key_name(i);
        ok(nm && lumilang_key_id(nm, (unsigned) strlen(nm)) == i,
           "key id %d does not round-trip", i);
    }
}

/* `{"pad": [1, ...], "at": [AT]}` with the item in `at` the last node of the first chunk. */
static char *pad_doc(const char *at)
{
    size_t cap = 64 + 2 * LUMINODE_NODE_CHUNK + strlen(at);
    char *s = malloc(cap);
    size_t n = (size_t) snprintf(s, cap, "{\"pad\":[");
    for (unsigned k = 0; k + 5 < LUMINODE_NODE_CHUNK; k++) n += (size_t) snprintf(s + n, cap - n, k ? ",1" : "1");
    snprintf(s + n, cap - n, "],\"at\":[%s]}", at);
    return s;
}

/* `{"points": [[0,99], [1,98], ...] TAIL}`, `pairs` of them. */
static char *pairs_doc(unsigned pairs, const char *tail)
{
    size_t cap = 32 + 12 * (size_t) pairs + strlen(tail);
    char *s = malloc(cap);
    size_t n = (size_t) snprintf(s, cap, "{\"points\":[");
    for (unsigned k = 0; k < pairs; k++) n += (size_t) snprintf(s + n, cap - n, "%s[%u,%u]", k ? "," : "", k % 100, 99 - k % 100);
    snprintf(s + n, cap - n, "]%s}", tail);
    return s;
}

/* Values past 16 bits take a second node: read whole, stepped over by luminode_next(), across a chunk, and counted
 * against LUMINODE_MAX_NODES. */
static void wide_values(void)
{
    start("wide_values");
    static const char doc[] = "{\"a\":[1,70000,-40000,32767,-32768,2147483647,-2147483648,{\"id\":\"x\"}],"
                              "\"background-color\":\"#ff8800\",\"width\":\"70mm\",\"height\":\"65.535mm\"}";
    static const int32_t want[] = { 1, 70000, -40000, 32767, -32768, 2147483647, (-2147483647 - 1) };
    luminode_err_t err;
    luminode_doc_t *d = luminode_parse(doc, sizeof doc - 1, &err);
    ok(d != NULL, "parses: %s", luminode_strerror(err));
    if (!d) return;
    uint16_t a = luminode_get(d, luminode_root(d), LUMIK_UNKNOWN), k = luminode_first(d, a);
    ok(luminode_len(d, a) == 8, "eight items: %u", luminode_len(d, a));
    for (unsigned i = 0; i < 7 && k; i++, k = luminode_next(d, k))
        ok(luminode_type(d, k) == LUMIN_INT && luminode_int(d, k) == want[i], "item %u: %ld", i, (long) luminode_int(d, k));
    ok(k && luminode_type(d, k) == LUMIN_OBJECT && luminode_get(d, k, LUMIK_ID), "the object after them");
    uint16_t c = luminode_get(d, luminode_root(d), LUMIK_BACKGROUND_COLOR), w = luminode_get(d, luminode_root(d), LUMIK_WIDTH);
    uint16_t h = luminode_get(d, luminode_root(d), LUMIK_HEIGHT);
    ok(luminode_is_value(d, c) && luminode_int(d, c) == 0xff8800, "a colour: %lx", (long) luminode_int(d, c));
    ok(luminode_is_value(d, w) && luminode_int(d, w) == 70000 && luminode_int(d, h) == 65535, "millimetres either side of 16 bits");
    ok(d->n == 2u + (1u + 8u + 4u + 1u) + 2u + 2u + 1u, "%u nodes: one more for each wide value", d->n);
    luminode_free(d);

}

/* A wide value whose high half is the first node of the next chunk, and one that does not fit under LUMINODE_MAX_NODES. */
static void wide_edges(void)
{
    start("wide_edges");
    luminode_err_t err;
    luminode_doc_t *d;
    char *pad = pad_doc("70000,3");
    d = luminode_parse(pad, strlen(pad), &err);
    uint16_t at = d ? luminode_get(d, luminode_root(d), LUMIK_AT) : 0, x = at ? luminode_first(d, at) : 0;
    ok(x && luminode_int(d, x) == 70000 && luminode_int(d, luminode_next(d, x)) == 3 && (x >> LUMINODE_NODE_SHIFT) != ((x + 1u) >> LUMINODE_NODE_SHIFT),
       "a wide value across a chunk edge: %u", x);
    luminode_free(d);
    free(pad);

    /* the last node a document may have is not room for a wide value */
    for (unsigned n = LUMINODE_MAX_NODES - 2u; n <= LUMINODE_MAX_NODES - 1u; n++) {
        size_t len;
        char *v = values(n, &len), *s = malloc(len + 8);
        memcpy(s, v, len - 2);
        memcpy(s + len - 2, "70000]", 6);
        d = luminode_parse(s, len + 4, &err);
        ok(n == LUMINODE_MAX_NODES - 2u ? d && d->n == LUMINODE_MAX_NODES + 1u : !d && err == LUMINODE_E_TOO_BIG,
           "%u values, the last wide: %s", n, luminode_strerror(err));
        luminode_free(d);
        free(v);
        free(s);
    }
}

/* `n` bytes of `text` parsed as the panel parses them, `points` packed. */
static luminode_doc_t *parse_packed(const char *text, size_t n)
{
    luminode_pack_points = true;
    luminode_doc_t *d = luminode_parse(text, n, NULL);
    luminode_pack_points = false;
    return d;
}

/* What a packed document must look like: `pairs` packed (0: left as it was), the member after `points` still reached. */
static void packed_shape(const char *doc, const luminode_doc_t *plain, const luminode_doc_t *d, unsigned pairs)
{
    uint16_t pts = luminode_get(d, luminode_root(d), LUMIK_POINTS), id = luminode_get(d, luminode_root(d), LUMIK_ID);
    unsigned len = 0;
    const char *sp = id ? luminode_span(d, id, &len) : NULL;
    ok(!pts || luminode_packed(d, pts) == (pairs > 0), "%s: packed as expected", doc);
    if (!pairs) {
        ok(d->n == plain->n && d->text_len == plain->text_len, "%s: an unpacked document is the same size, pool too", doc);
        return;
    }
    luminode_doc_t *rest = doc_of("{\"id\":\"x\"}");
    ok(rest && d->text_len == rest->text_len, "%s: no coordinate's text reached the pool (%u B, %u without points)", doc,
       d->text_len, rest ? rest->text_len : 0u);
    luminode_free(rest);
    ok((unsigned) (plain->n - d->n) == 2u * pairs && luminode_first(d, pts) == 0, "%s: the nodes it leaves", doc);
    ok(luminode_packed_len(d, pts) == pairs && sp && len == 1 && sp[0] == 'x', "%s: its length, and the member after it", doc);
}

/* `doc` parsed with the packing off and on; `pairs` of them must pack (0: none), and its writing must survive a re-parse. */
static void packed_case(const char *doc, unsigned pairs, bool first)
{
    luminode_err_t err;
    luminode_pack_points = false;
    luminode_doc_t *plain = luminode_parse(doc, strlen(doc), &err);
    luminode_doc_t *d = parse_packed(doc, strlen(doc)), *back = NULL;
    grow_t g = { 0 }, again = { 0 };
    ok(plain && d, "%s parses both ways", doc);
    if (plain && d) {
        packed_shape(doc, plain, d, pairs);
        luminode_write(d, grow_sink, &g);
        back = parse_packed(g.p, g.n);
        if (back) luminode_write(back, grow_sink, &again);
        ok(again.p && !strcmp(g.p, again.p), "%s written back writes the same: %s", doc, g.p);
        grow_t was = { 0 };
        luminode_write(plain, grow_sink, &was);
        ok(pairs || (was.p && !strcmp(g.p, was.p)), "%s: unpacked, every number keeps the text it was read as: %s", doc, g.p);
        free(was.p);
        uint16_t x = 0, y = 0;
        if (first) luminode_packed_pair(d, luminode_get(d, luminode_root(d), LUMIK_POINTS), 2, &x, &y);
        ok(!first || (x == 1250 && y == 3333 && strstr(g.p, "[12.50,33.33],[7,0.10]")), "two decimals when it has any, pair 2: %s", g.p);
    }
    free(g.p);
    free(again.p);
    luminode_free(back);
    luminode_free(plain);
    luminode_free(d);
}

/* An item of an unpacked `points` holding a packed `points` of its own: the inner data nodes are not pending numbers
 * (x 55.00 is the payload layout of one), so the outer array's close leaves them as they were. */
static void nested_packed_is_not_pending(void)
{
    static const char *const doc = "{\"points\":[[{\"points\":[[55,7],[55.5,0.5]]},1.5]]}";
    grow_t g = { 0 };
    luminode_doc_t *d = parse_packed(doc, strlen(doc));
    if (d) luminode_write(d, grow_sink, &g);
    ok(g.p && strstr(g.p, "[[55,7],[55.50,0.50]]") && strstr(g.p, ",1.5]"), "a packed inner points survives its outer array's close: %s",
       g.p);
    free(g.p);
    luminode_free(d);
}

/* `points` of literal pairs packed one to a data node: the cases that pack, the ones that must not, and the way back. */
static void packed_points(void)
{
    start("packed_points");
    packed_case("{\"points\":[[0,0],[100,50],[12.5,33.33],[7,0.1]],\"id\":\"x\"}", 4, true);
    packed_case("{\"points\":[[\"\",\"\"]],\"id\":\"x\"}", 0, false);           /* text, no coordinate */
    packed_case("{\"points\":[[\"50\",\"50\"]],\"id\":\"x\"}", 0, false);       /* a quoted number */
    packed_case("{\"points\":[[1,2]],\"id\":\"x\"}", 1, false);
    packed_case("{\"points\":[[0,0],[101,5]],\"id\":\"x\"}", 0, false);          /* past 100 */
    packed_case("{\"points\":[[0,0],[-1,5]],\"id\":\"x\"}", 0, false);           /* below 0 */
    packed_case("{\"points\":[[0,0],[1.234,5]],\"id\":\"x\"}", 0, false);        /* three decimals */
    packed_case("{\"points\":[[0,0],[1,2,3]],\"id\":\"x\"}", 0, false);          /* not a pair */
    packed_case("{\"points\":[[0,0],{\"x\":1,\"y\":2}],\"id\":\"x\"}", 0, false); /* an object item */
    packed_case("{\"points\":[[0,0],[{\"expr\":\"a\"},1]],\"id\":\"x\"}", 0, false); /* an expression */
    packed_case("{\"points\":[],\"id\":\"x\"}", 0, false);
    packed_case("{\"hit\":{\"shape\":\"poly\",\"points\":[[0,0],[10,10],[0,10]]},\"id\":\"x\"}", 0, false);
    /* decimals read as coordinates, then the array does not pack: one and two decimals come back as written */
    packed_case("{\"points\":[[12.5,0.05],[100.0,0.10],[1,2,3]],\"id\":\"x\"}", 0, false);
    packed_case("{\"points\":[[1.5,2.25],[{\"expr\":\"a\"},1]],\"id\":\"x\"}", 0, false);
    packed_case("{\"points\":[[1.5,2.25],[101,0.5]],\"id\":\"x\"}", 0, false);
    packed_case("{\"hit\":{\"shape\":\"poly\",\"points\":[[0.5,0],[10.25,10],[0,10]]},\"id\":\"x\"}", 0, false);
    nested_packed_is_not_pending();
    packed_case("{\"n\":1.5,\"points\":[[1.5,0.5],[1.5,0.5],[1,2,3]],\"id\":\"x\"}", 0, false);   /* text shared with a number before */

    /* many pairs, so the data nodes cross a node chunk */
    unsigned many = 2 * LUMINODE_NODE_CHUNK;
    char *big = pairs_doc(many, ",\"id\":\"x\"");
    luminode_doc_t *d = parse_packed(big, strlen(big));
    uint16_t pts = d ? luminode_get(d, luminode_root(d), LUMIK_POINTS) : 0, x = 0, y = 0;
    if (pts) luminode_packed_pair(d, pts, many - 1, &x, &y);
    ok(pts && luminode_packed_len(d, pts) == many && x == (many - 1) % 100 * 100 && y == (99 - (many - 1) % 100) * 100
       && d->n == 4u + many, "%u pairs pack: the last is %u %u, %u nodes", many, x, y, d ? d->n : 0u);
    luminode_free(d);
    free(big);

    /* pairs that end the document fill two chunks as nodes and one packed, so the second is given back */
    unsigned fewer = LUMINODE_NODE_CHUNK / 2;
    big = pairs_doc(fewer, "");
    d = parse_packed(big, strlen(big));
    ok(d && d->n == 3u + fewer && d->node_chunks == 1u, "a packed array that ends the document leaves one chunk: %u nodes, %u chunks",
       d ? d->n : 0u, d ? d->node_chunks : 0u);
    luminode_free(d);
    free(big);
}

/* The member at `path`, "key" or "key.key", from the root; 0 if there is none. */
static uint16_t member_at(const luminode_doc_t *d, const char *path)
{
    uint16_t h = luminode_root(d);
    for (const char *p = path; h && *p;) {
        const char *dot = strchr(p, '.');
        size_t n = dot ? (size_t) (dot - p) : strlen(p);
        uint16_t k = luminode_first(d, h);
        unsigned len = 0;
        for (const char *key; k; k = luminode_next(d, k))
            if ((key = luminode_key_span(d, k, &len)) && len == n && !memcmp(key, p, n)) break;
        h = k;
        p += n + (dot != NULL);
    }
    return h;
}

/* `json` with the members at `paths` dropped writes as `want` does. */
static void drops_to(const char *json, const char *const *paths, const char *want, const char *what)
{
    luminode_doc_t *d = parse_packed(json, strlen(json)), *w = parse_packed(want, strlen(want));
    if (!d || !w) { ok(0, "%s: a fixture did not parse", what); luminode_free(d); luminode_free(w); return; }
    grow_t g = { 0 }, e = { 0 };
    unsigned before = d->n, gone = 0;
    uint8_t *bits = calloc((d->n + 7u) / 8u, 1);
    for (int i = 0; paths[i]; i++) {
        uint16_t h = member_at(d, paths[i]);
        if (h) bits[h >> 3] |= (uint8_t) (1u << (h & 7u));
    }
    gone = luminode_drop(d, bits);
    luminode_write(d, grow_sink, &g);
    luminode_write(w, grow_sink, &e);
    ok(g.p && e.p && !strcmp(g.p, e.p) && gone == before - d->n && (!paths[0] || gone), "%s: %s, want %s (%u nodes dropped)",
       what, g.p, e.p, gone);
    free(bits);
    free(g.p);
    free(e.p);
    luminode_free(d);
    luminode_free(w);
}

/* Members dropped and the nodes after them moved down: what is written back is the document without them. */
/* The walk luminode_find_name() replaces at the root, as the reference: the first member named `pre` then `name`. */
static uint16_t walked(const luminode_doc_t *d, uint16_t obj, const char *pre, const char *name)
{
    char want[64];
    snprintf(want, sizeof want, "%s%s", pre, name);
    for (uint16_t k = luminode_first(d, obj); k; k = luminode_next(d, k)) {
        unsigned kl = 0;
        const char *ks = luminode_key_span(d, k, &kl);
        if (ks && kl == strlen(want) && !memcmp(ks, want, kl)) return k;
    }
    return 0;
}

/* @req CAP-3: a state root's members found by name through its hash, as the walk finds them, also after a drop. */
static void names_index(void)
{
    start("luminode_find_name");
    static const char doc[] = "{\"t0\":0,\"t1\":1,\"t2\":2,\"t3\":3,\"t4\":4,\"t5\":5,\"t6\":6,\"t7\":7,\"t8\":8,\"t9\":9,"
                              "\"a.v\":10,\"width\":11,\"\":13,\"u0\":14,\"u1\":15,\"u2\":16,\"u3\":17,"
                              "\"inner\":{\"q\":1,\"r\":2}}";
    luminode_doc_t *d = luminode_parse(doc, strlen(doc), NULL);
    if (!d) { ok(0, "the fixture did not parse"); return; }
    uint16_t root = luminode_root(d), inner = walked(d, root, "", "inner");
    static const char *const names[][2] = { { "", "t0" }, { "", "t9" }, { "a.", "v" }, { "a", ".v" }, { "", "width" },
                                            { "", "t3" }, { "", "" }, { "", "t99" }, { "a.", "w" }, { "", "inner" }, { "", "u3" } };
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        uint16_t got = luminode_find_name(d, root, names[i][0], (unsigned) strlen(names[i][0]), names[i][1], (unsigned) strlen(names[i][1]));
        ok(got == walked(d, root, names[i][0], names[i][1]), "'%s%s' at the root: %u, the walk %u", names[i][0], names[i][1],
           got, walked(d, root, names[i][0], names[i][1]));
    }
    static const char other[] = "{\"v0\":0,\"v1\":1,\"v2\":2,\"v3\":3,\"v4\":4,\"v5\":5,\"v6\":6,\"v7\":7,\"v8\":8,"
                                "\"v9\":9,\"va\":10,\"vb\":11,\"vc\":12,\"vd\":13,\"ve\":14,\"vf\":15,\"t9\":16}";
    luminode_doc_t *o = luminode_parse(other, strlen(other), NULL);
    ok(o && luminode_find_name(o, luminode_root(o), "", 0, "t9", 2) == walked(o, luminode_root(o), "", "t9")
       && luminode_find_name(d, root, "", 0, "t9", 2) == walked(d, root, "", "t9"), "two big roots read in turn each answer their own");
    luminode_free(o);
    ok(luminode_find_name(d, inner, "", 0, "r", 1) == walked(d, inner, "", "r"), "a nested object is walked");
    uint8_t bits[64] = { 0 };
    uint16_t t1 = walked(d, root, "", "t1");
    bits[t1 >> 3] |= (uint8_t) (1u << (t1 & 7u));
    luminode_drop(d, bits);
    ok(!luminode_find_name(d, root, "", 0, "t1", 2) && luminode_find_name(d, root, "", 0, "t9", 2) == walked(d, root, "", "t9"),
       "after a drop the index follows the moved handles");
    luminode_free(d);
    static const char small[] = "{\"a\":1,\"b\":2}";
    d = luminode_parse(small, strlen(small), NULL);
    ok(d && luminode_find_name(d, luminode_root(d), "", 0, "b", 1) == walked(d, luminode_root(d), "", "b"),
       "a small root is walked");
    luminode_free(d);
}

static void dropping(void)
{
    start("luminode_drop");
    static const char doc[] = "{\"a\":1,\"b\":[1,[2,3]],\"c\":{\"d\":3,\"e\":\"x\"},\"f\":70000,\"mystery\":{\"k\":1},"
                              "\"points\":[[1,2],[3.5,4]],\"g\":true}";
    drops_to(doc, (const char *const[]) { NULL }, doc, "nothing marked");
    drops_to(doc, (const char *const[]) { "b", NULL },
             "{\"a\":1,\"c\":{\"d\":3,\"e\":\"x\"},\"f\":70000,\"mystery\":{\"k\":1},\"points\":[[1,2],[3.5,4]],\"g\":true}",
             "an array subtree");
    drops_to(doc, (const char *const[]) { "g", "c.e", NULL },
             "{\"a\":1,\"b\":[1,[2,3]],\"c\":{\"d\":3},\"f\":70000,\"mystery\":{\"k\":1},\"points\":[[1,2],[3.5,4]]}",
             "the last member, and an inner object's last");
    drops_to(doc, (const char *const[]) { "f", "a", "c.d", NULL },
             "{\"b\":[1,[2,3]],\"c\":{\"e\":\"x\"},\"mystery\":{\"k\":1},\"points\":[[1,2],[3.5,4]],\"g\":true}",
             "a wide value and the first members, an unknown member and packed pairs moved down");
    drops_to(doc, (const char *const[]) { "c.d", "c.e", "mystery", NULL },
             "{\"a\":1,\"b\":[1,[2,3]],\"c\":{},\"f\":70000,\"points\":[[1,2],[3.5,4]],\"g\":true}",
             "every member of an object, and an unknown one");
    /* across node chunks: the members after a dropped one span three chunks and the last is given back */
    char *big = pairs_doc(2 * LUMINODE_NODE_CHUNK, ",\"id\":\"x\"");
    big[0] = ' ';
    size_t n = strlen(big) + 160;
    char *with = malloc(n), *want = malloc(n);
    snprintf(with, n, "{\"at\":[50,50,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30],%s", big + 1);
    snprintf(want, n, "{%s", big + 1);
    drops_to(with, (const char *const[]) { "at", NULL }, want, "33 nodes, across chunks");
    free(big);
    free(with);
    free(want);
}

/* Memory short at every point of a parse whose coordinates are written to the pool only when their array closes
 * unpacked: each budget either parses to the same document or refuses with every byte given back. The pool's first
 * block is taken there, so some budget refuses inside that write. @req DEV-21 @req DEV-22 */
static void pending_numbers_short_of_memory(void)
{
    start("pending numbers short of memory");
    static const char doc[] = "{\"points\":[[0.01,0.02],[0.03,0.04],[0.05,0.06],[0.07,0.08],[1.5,2.5],[1,2,3]]}";
    luminode_err_t err;
    luminode_doc_t *want = luminode_parse(doc, sizeof doc - 1, &err);
    grow_t w = { 0 };
    if (want) luminode_write(want, grow_sink, &w);
    size_t (*real)(void) = luminode_heap_free;
    luminode_heap_free = fake_heap;
    luminode_pack_points = true;
    int refused = 0, parsed = 0;
    for (size_t room = 0; room < 16384 && !parsed; room += 16) {
        long before = s_live;
        s_heap = LUMINODE_HEAP_RESERVE + (size_t) s_live + room;
        luminode_doc_t *d = luminode_parse(doc, sizeof doc - 1, &err);
        if (d) {
            grow_t g = { 0 };
            luminode_write(d, grow_sink, &g);
            ok(w.p && g.p && !strcmp(w.p, g.p), "%zu B above the reserve: the same document: %s", room, g.p);
            free(g.p);
            parsed = 1;
        } else {
            refused++;
            ok(err == LUMINODE_E_NOMEM && s_live == before, "%zu B above the reserve: refused (%s), %ld B kept", room,
               luminode_strerror(err), s_live - before);
        }
        luminode_free(d);
    }
    luminode_pack_points = false;
    luminode_heap_free = real;
    s_heap = SIZE_MAX;
    ok(want && refused && parsed, "refused %d times, then parsed", refused);
    free(w.p);
    luminode_free(want);
}

/* lumiv_dbl() reads a number's span in place, so every one the parser admits must end in a NUL in the pool. */
static void long_numbers(void)
{
    start("long_numbers");
    char doc[200] = "{\"n\":0.";
    memset(doc + strlen(doc), '0', LUMINODE_MAX_NUMBER - 5);
    strcpy(doc + strlen(doc), "1}");
    luminode_err_t err;
    luminode_doc_t *d = luminode_parse(doc, strlen(doc), &err);
    uint16_t n = d ? luminode_first(d, luminode_root(d)) : 0;
    unsigned len = 0;
    const char *sp = n ? luminode_span(d, n, &len) : NULL;
    ok(sp && len == LUMINODE_MAX_NUMBER - 2 && sp[len] == '\0', "a %u-character number ends in a NUL: %u", LUMINODE_MAX_NUMBER - 2, len);
    luminode_free(d);
}

static void note_moved(void *context, const char *name, unsigned length)
{
    char *out = context;
    size_t at = strlen(out);
    snprintf(out + at, 256 - at, "%s%.*s", at ? "," : "", (int) length, name);
}

/* luminode_members_moved over `was` and `now`: "names,moved" as the callback heard them, or "walk" when it gave up. */
static const char *moved_of(const char *was, const char *now)
{
    static char out[256];
    out[0] = 0;
    luminode_doc_t *was_doc = doc_of(was), *now_doc = doc_of(now);
    bool walked = was_doc && now_doc && luminode_members_moved(was_doc, now_doc, note_moved, out);
    luminode_free(was_doc);
    luminode_free(now_doc);
    return walked ? out : "walk";
}

/* @req CAP-3: a server state's top-level members that moved since the held one, each named as its written-out key
 * (escapes kept, as a state read compares them), none passed over. */
static void members_moved(void)
{
    start("luminode_members_moved");
    static const char *const cases[][3] = {
        { "{\"a\":1,\"b\":\"x\",\"c\":true}", "{\"a\":1,\"b\":\"x\",\"c\":true}", "" },
        { "{\"a\":1,\"b\":\"x\",\"c\":true}", "{\"a\":2,\"b\":\"x\",\"c\":true}", "a" },
        { "{\"a\":1,\"b\":\"x\",\"c\":true}", "{\"a\":1,\"b\":\"y\",\"c\":false}", "b,c" },
        { "{\"a\":1,\"b\":\"x\"}", "{\"a\":\"1\",\"b\":\"x\"}", "a" },
        { "{\"a\":70000,\"b\":1.5}", "{\"a\":70001,\"b\":1.5}", "a" },
        { "{\"a\":70000,\"b\":1.5}", "{\"a\":70000,\"b\":1.25}", "b" },
        { "{\"a\":[1,2,{\"q\":3}],\"b\":{\"r\":[4]}}", "{\"a\":[1,2,{\"q\":3}],\"b\":{\"r\":[5]}}", "b" },
        { "{\"a\":[1,2,{\"q\":3}],\"b\":{\"r\":[4]}}", "{\"a\":[1,2,{\"q\":4}],\"b\":{\"r\":[4]}}", "a" },
        { "{\"a\":[1,2],\"b\":1}", "{\"a\":[1,2,3],\"b\":1}", "a" },
        { "{\"a\":{},\"b\":1}", "{\"a\":[],\"b\":1}", "a" },
        { "{\"a\":null,\"b\":1}", "{\"a\":false,\"b\":1}", "a" },
        { "{\"a\":1}", "{\"a\":1,\"b\":2,\"c\":3}", "b,c" },
        { "{\"a\":1,\"b\":2,\"c\":3}", "{\"a\":1}", "b,c" },
        { "{\"q\\\"x\":1,\"s\\u00e9\":\"\\\"hi\\\"\"}", "{\"q\\\"x\":2,\"s\\u00e9\":\"\\\"hi\\\"\"}", "q\\\"x" },
        { "{\"q\\\"x\":1,\"s\\u00e9\":\"\\\"hi\\\"\"}", "{\"q\\\"x\":1,\"s\\u00e9\":\"\\\"ho\\\"\"}", "s\\u00e9" },
        { "{\"a\":\"10px\",\"b\":\"#ff0000\",\"c\":\"50%\"}", "{\"a\":\"11px\",\"b\":\"#ff0000\",\"c\":\"50%\"}", "a" },
        { "{\"a\":\"10px\",\"b\":\"#ff0000\",\"c\":\"50%\"}", "{\"a\":\"10px\",\"b\":\"#ff0001\",\"c\":\"40%\"}", "b,c" },
        { "{\"a\":\"a long string that is pooled\"}", "{\"a\":\"a long string that is pooleD\"}", "a" },
        { "{\"a\":1,\"b\":2}", "{\"b\":2,\"a\":1}", "walk" },
        { "{\"a\":1,\"b\":2}", "{\"a\":1,\"c\":2}", "walk" },
        { "[1,2]", "{\"a\":1}", "walk" },
        { "{\"a\":1}", "7", "walk" },
    };
    for (size_t case_index = 0; case_index < sizeof cases / sizeof cases[0]; case_index++) {
        const char *const *pair = cases[case_index];
        const char *got = moved_of(pair[0], pair[1]);
        ok(!strcmp(got, pair[2]), "%s -> %s: moved '%s', want '%s'", pair[0], pair[1], got, pair[2]);
    }
    /* every pair of corpus-like states differing in one member names that member, and only it */
    char was[2048], now[2048];
    for (int moving = 0; moving < 40; moving++) {
        size_t was_used = 0, now_used = 0;
        was_used += (size_t) snprintf(was + was_used, sizeof was - was_used, "{");
        now_used += (size_t) snprintf(now + now_used, sizeof now - now_used, "{");
        for (int member = 0; member < 40; member++) {
            const char *comma = member ? "," : "";
            const char *value = member % 3 ? "\"v\"" : "1";
            was_used += (size_t) snprintf(was + was_used, sizeof was - was_used, "%s\"m%d\":%s", comma, member, value);
            now_used += (size_t) snprintf(now + now_used, sizeof now - now_used, "%s\"m%d\":%s", comma, member,
                                          member == moving ? "[0]" : value);
        }
        snprintf(was + was_used, sizeof was - was_used, "}");
        snprintf(now + now_used, sizeof now - now_used, "}");
        char want[16];
        snprintf(want, sizeof want, "m%d", moving);
        const char *got = moved_of(was, now);
        ok(!strcmp(got, want), "one of 40 members moved (m%d): '%s'", moving, got);
    }
}

/* A document's old read forms, refused with one reason where they stand; the references VALUE_REFERENCES keeps (luminode.c),
 * and an old form carrying `min`, `max` or `ease`, read as before; state is no document; a root member (a script) holding
 * braces stays text. @req FMT-29 */
static void value_programs_write_back(void);
static void long_value_programs_write_back(void);
static void braces_outside_the_value_roots_stay_text(void);
static void millimetres_round_half_up_past_three_decimals(void);
static void old_value_forms(void)
{
    static const char *const refused[] = {
        "\"text\":{\"$\":\"t\"}",
        "\"text\":{\"expr\":\"t + 1\"}",
        "\"text\":{\"expr\":\"{t}\"}",
        "\"hidden\":{\"$\":\"x\",\"eq\":1}",
        "\"checked\":{\"$\":\"on\",\"eq\":1}",
        "\"src\":{\"$\":\"lock\",\"then\":\"mdi:lock\",\"else\":\"mdi:lock-open\"}",
        "\"width\":{\"$\":\"x\",\"min\":0,\"gt\":3}",
        "\"text\":[\"T \",{\"$\":\"t\"}]",
        "\"while\":[{\"$\":\"open\",\"opacity\":0.5}]",
        "\"binding\":{\"a\":{\"expr\":\"x * 2\"}}",
        "\"value\":{\"expr\":\"x\"}",
        "\"at\":{\"angle\":{\"$\":\"a\"}}",
    };
    static const char *const kept[] = {
        "\"value\":{\"$\":\"v\"}",
        "\"checked\":{\"$\":\"c\"}",
        "\"src\":{\"$\":\"s\"}",
        "\"each\":{\"$\":\"rows\"}",
        "\"on\":{\"tap\":{\"emit\":{\"$\":\"verb\"}},\"change\":{\"$\":\"x\"}}",
        "\"binding\":{\"a\":{\"$\":\"arr\"},\"b\":{\"$\":\"brr\",\"ease\":{\"duration\":200}}}",
        "\"width\":{\"$\":\"x\",\"min\":0,\"max\":10}",
        "\"rotate\":{\"expr\":\"x * 2\",\"ease\":{\"duration\":200}}",
        "\"text\":\"T {t}\",\"hidden\":\"{x == 1}\"",
    };
    char text[512];
    for (size_t i = 0; i < sizeof refused / sizeof *refused; i++) {
        start(refused[i]);
        snprintf(text, sizeof text, "{\"lumilang\":1,\"root\":{\"type\":\"label\",%s}}", refused[i]);
        luminode_err_t err = LUMINODE_OK;
        luminode_pos_t at = { 0, 0, 0 };
        luminode_doc_t *d = luminode_parse_document_at(text, strlen(text), &err, &at);
        ok(!d && err == LUMINODE_E_OLD_FORM && at.line == 1 && at.col > 37, "an old read form: %s at column %u", luminode_strerror(err), at.col);
        luminode_free(d);
        d = luminode_parse(text, strlen(text), &err);   /* the same text as state: no document, nothing refused */
        ok(d != NULL, "as state: %s", luminode_strerror(err));
        luminode_free(d);
    }
    for (size_t i = 0; i < sizeof kept / sizeof *kept; i++) {
        start(kept[i]);
        snprintf(text, sizeof text, "{\"lumilang\":1,\"root\":{\"type\":\"slider\",%s}}", kept[i]);
        luminode_err_t err = LUMINODE_OK;
        luminode_doc_t *d = luminode_parse_document_at(text, strlen(text), &err, &(luminode_pos_t) { 0, 0, 0 });
        ok(d != NULL, "a reference or a kept option: %s", luminode_strerror(err));
        luminode_free(d);
    }
    {
        static const char root_member[] = "{\"lumilang\":1,\"script\":\"print('{x}')\",\"root\":{\"type\":\"label\",\"text\":\"{t}\"}}";
        start("a root member with braces");
        luminode_err_t error = LUMINODE_OK;
        luminode_doc_t *document = luminode_parse_document_at(root_member, sizeof root_member - 1, &error, &(luminode_pos_t) { 0, 0, 0 });
        ok(document != NULL, "parsed: %s", luminode_strerror(error));
        uint16_t script = document ? luminode_find_name(document, luminode_root(document), "", 0, "script", 6) : 0;
        uint16_t text = document ? luminode_get(document, luminode_get(document, luminode_root(document), LUMIK_ROOT), LUMIK_TEXT) : 0;
        ok(document && script && luminode_type(document, script) == LUMIN_STRING, "the script, a root member, stays text");
        ok(document && text && luminode_type(document, text) == LUMIN_PROGRAM && !strcmp(luminode_program(document, text), "{t}"),
           "a node's string with a brace is one value program node");
        luminode_free(document);
    }
}

/* lumilang_fnv64 is standard FNV-1a 64 from the standard basis: the published vectors, and a split feed lands where one
 * pass does (plug_doc.c streams a document in pieces and must reach lumilang.c's identity). */
static void fnv64_vectors(void)
{
    start("fnv64");
    ok(LUMILANG_FNV64_BASIS == 0xCBF29CE484222325ULL, "fnv64 basis is the standard one");
    ok(lumilang_fnv64(LUMILANG_FNV64_BASIS, "", 0) == 0xCBF29CE484222325ULL, "fnv64 of nothing is the basis");
    ok(lumilang_fnv64(LUMILANG_FNV64_BASIS, "a", 1) == 0xAF63DC4C8601EC8CULL, "fnv64 of a");
    ok(lumilang_fnv64(LUMILANG_FNV64_BASIS, "foobar", 6) == 0x85944171F73967E8ULL, "fnv64 of foobar");
    ok(lumilang_fnv64(lumilang_fnv64(LUMILANG_FNV64_BASIS, "foo", 3), "bar", 3) == lumilang_fnv64(LUMILANG_FNV64_BASIS, "foobar", 6), "fnv64 split feed");
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);   /* LeakSanitizer exits without flushing */
    the_generated_tables_match_the_schema();
    limits();
    input_is_not_retained();
    vocabularies();
    nested_arrays_plan_exactly();
    values_compare_across_documents();
    compact_string_tags();
    escapes();
    escaped_text_parses();
    shapes();
    strictness();
    duplicates();
    members_over_mixed_names();
    notes();
    adversarial();
    cve_2026_29975_split();
    memory();
    in_psram();
    a_whole_text_bounds_its_pool();
    colliding_names_pool_once();
    the_pool_fills_to_its_limit();
    reclaimed();
    fnv64_vectors();
    refusals_free_everything();
    merging();
    merge_gives_back();
    pool_padding();
    positions();
    long_text();
    wide_values();
    wide_edges();
    packed_points();
    pending_numbers_short_of_memory();
    dropping();
    names_index();
    long_numbers();
    members_moved();
    old_value_forms();
    value_programs_write_back();
    long_value_programs_write_back();
    braces_outside_the_value_roots_stay_text();
    millimetres_round_half_up_past_three_decimals();

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--jsontestsuite") && i + 1 < argc) conformance(argv[++i]);
        else walk_dir(argv[i]);
    }

    printf("\nfnode against cJSON: %d document(s), %d check(s), %d failure(s)",
           n_docs, checks, failures);
    printf("\n");
    return failures ? 1 : 0;
}

/* A value program written back is the string it was read from: escapes and UTF-8 decoded once, written escaped again. */
static void value_programs_write_back(void)
{
    static const struct { const char *json, *text; } cases[] = {
        { "{\"lumilang\":1,\"root\":{\"type\":\"label\",\"text\":\"{'a \\\"b\\\" \\\\ c\\n' + t}\"}}", "{'a \"b\" \\ c\n' + t}" },
        { "{\"lumilang\":1,\"root\":{\"type\":\"label\",\"text\":\"{'a \\\\{b\\\\' ' + t + '\\u00b0'}\"}}", "{'a \\{b\\' ' + t + '\u00b0'}" },
        { "{\"lumilang\":1,\"root\":{\"type\":\"label\",\"text\":\"{'°C ' + t}\"}}", "{'°C ' + t}" },
    };
    for (size_t index = 0; index < sizeof cases / sizeof *cases; index++) {
        start(cases[index].json);
        luminode_err_t error = LUMINODE_OK;
        luminode_doc_t *document = luminode_parse_document_at(cases[index].json, strlen(cases[index].json), &error, NULL);
        uint16_t text = document ? luminode_get(document, luminode_get(document, luminode_root(document), LUMIK_ROOT), LUMIK_TEXT) : 0;
        ok(text && luminode_program(document, text) && !strcmp(luminode_program(document, text), cases[index].text),
           "one value program node holding the decoded text: %s", luminode_strerror(error));
        if (document) round_trip(cases[index].json, document, true);
        luminode_free(document);
    }
}

/* A text of 300 B is past the decode buffer: with an escape it is kept raw, flagged, and written back as read. */
static void long_value_programs_write_back(void)
{
    for (int escaped = 0; escaped < 2; escaped++) {
        char long_text[400];
        int length = snprintf(long_text, sizeof long_text, "{\"lumilang\":1,\"root\":{\"type\":\"label\",\"text\":\"{'%s%0290d' + t}\"}}",
                              escaped ? "\\\\" : "", 0);
        const char *name = escaped ? "a 300-byte value with an escape" : "a 300-byte value";
        start(name);
        luminode_err_t error = LUMINODE_OK;
        luminode_doc_t *document = luminode_parse_document_at(long_text, (size_t) length, &error, NULL);
        uint16_t text = document ? luminode_get(document, luminode_get(document, luminode_root(document), LUMIK_ROOT), LUMIK_TEXT) : 0;
        ok(text && luminode_program(document, text) && !(luminode_meta(document, text) & LUMINODE_F_ESCAPED) == !escaped,
           "a program, flagged raw only with its escape: %s", luminode_strerror(error));
        if (document) round_trip(name, document, true);
        luminode_free(document);
    }
}

/* A brace outside root, components, layers, classes and `on` stays text. */
static void braces_outside_the_value_roots_stay_text(void)
{
    static const char outside[] = "{\"lumilang\":1,\"globals\":{\"x\":\"{y}\"},\"meta\":{\"title\":\"{z}\"},\"root\":{\"type\":\"label\",\"text\":\"{t}\"}}";
    start("braces in globals and meta");
    luminode_err_t error = LUMINODE_OK;
    luminode_doc_t *document = luminode_parse_document_at(outside, sizeof outside - 1, &error, NULL);
    unsigned programs = 0, strings = 0;
    for (uint16_t node = 1; document && node < luminode_end(document, luminode_root(document)); node = luminode_step(document, node)) {
        programs += luminode_program(document, node) != NULL;
        strings += luminode_type(document, node) == LUMIN_STRING;
    }
    ok(document && programs == 1 && strings >= 3, "only root's brace is a program: %u program(s), %u string(s), %s", programs, strings,
       luminode_strerror(error));
    luminode_free(document);
}

/* Millimetres past three decimals round half up into the node; past INT32_MAX thousandths they are held there. */
static void millimetres_round_half_up_past_three_decimals(void)
{
    static const struct { const char *text; int32_t milli; } lengths[] = {
        { "{\"width\":\"1.2345mm\"}", 1235 }, { "{\"width\":\"1.2344999mm\"}", 1234 }, { "{\"width\":\"0.0005mm\"}", 1 },
        { "{\"width\":\"2147483.647mm\"}", 2147483647 }, { "{\"width\":\"9999999mm\"}", 2147483647 },
    };
    for (size_t index = 0; index < sizeof lengths / sizeof *lengths; index++) {
        start(lengths[index].text);
        luminode_err_t error = LUMINODE_OK;
        luminode_doc_t *document = luminode_parse(lengths[index].text, strlen(lengths[index].text), &error);
        uint16_t width = document ? luminode_get(document, luminode_root(document), LUMIK_WIDTH) : 0;
        ok(width && luminode_vocab(document, width) == LUMIVV_MM && luminode_is_value(document, width) && luminode_int(document, width) == lengths[index].milli,
           "held as %d thousandths: %s", (int) lengths[index].milli, luminode_strerror(error));
        luminode_free(document);
    }
}
