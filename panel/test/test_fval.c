/*
 * fval against cJSON, value for value, on every document in the tree.
 *
 *     python3 panel/test/test_fval.py
 *
 * WHY THE ORACLE IS cJSON AND NOT A TABLE OF EXPECTATIONS
 *
 * `panel/main/fval.c` exists to replace cJSON inside `lumilang.c`, so the only
 * assertion worth making about it is the one the replacement rests on: given
 * the same bytes, it produces the same tree. A table of hand-written
 * expectations would test what I believed about twenty-six documents; walking
 * both parsers in lockstep tests what those documents actually contain, and it
 * keeps testing it when somebody adds a twenty-seventh.
 *
 * So this file links BOTH parsers and compares them: type for type, key for
 * key, string for string, number for number, child for child, in order. It
 * does not link LVGL and it does not link lumilang - fval has no dependency on
 * either, which is itself worth keeping true.
 *
 * WHAT ELSE IS IN HERE, AND WHY EACH ONE EARNS ITS PLACE
 *
 *   - **the escape cases**, because in-place decoding is the one clever thing
 *     in the parser and the fixtures in this tree contain no escapes at all,
 *     so the real documents cannot exercise it;
 *   - **the malformed cases**, because a parser that accepts more than the
 *     format is one two implementations can disagree about, and `fval_parse()`
 *     checks JSON's number grammar itself rather than deferring to `strtod`;
 *   - **the in-place invariant**, asserted directly: a decoded string must
 *     start inside the buffer it came from and end no later than its own
 *     closing quote. That is the property that makes copying unnecessary, and
 *     it is checked rather than argued;
 *   - **the case-sensitivity difference**, because `fval_get()` uses `strcmp`
 *     and `cJSON_GetObjectItem()` does not. Two keys differing only in case
 *     would make the two disagree, so this asserts no document in the tree has
 *     any - which turns a silent divergence into a failing test the day one
 *     appears;
 *   - **the size comparison**, printed rather than asserted. It is the
 *     measurement `~/research/reports/lumilang-parser.md` projected and this is
 *     where it stops being a projection. It is not a budget: a threshold here
 *     would be a second, worse copy of the ratchet in
 *     `panel/test/lvglcmp/suite.py`, and the report says which number matters.
 *
 * @req CAP-3
 */
#include <dirent.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>   /* strcasecmp, for the one difference from cJSON */

#include "cJSON.h"
#include "fval.h"

static int checks, fails;
static const char *current;

static void start(const char *what) { current = what; }

static void ok(int cond, const char *fmt, ...)
{
    checks++;
    if (cond) return;
    fails++;
    va_list ap;
    printf("  FAIL  [%s] ", current ? current : "(none)");
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
}

/* ------------------------------------------------------ the comparison --- */

/* Every difference the two parsers could have, checked in one walk.
 *
 * `where` is a JSON-pointer-ish path built as the walk descends, because "a
 * type differs" is not an actionable failure and "a type differs at
 * /root/children/3/text" is. */
static void same(const cJSON *c, const fval_doc_t *d, fval_t f, const char *where)
{
    char path[512];

    if (!c || !f) {
        ok(!c && !f, "%s: one parser has a value and the other does not "
                     "(cJSON %s, fval %s)", where, c ? "yes" : "no", f ? "yes" : "no");
        return;
    }

    /* Type. Written as an explicit mapping rather than a cast, because the
     * two enumerations agreeing today is not a reason to depend on it. */
    fval_type_t want =
        cJSON_IsObject(c) ? LUMIV_OBJECT :
        cJSON_IsArray(c)  ? LUMIV_ARRAY  :
        cJSON_IsString(c) ? LUMIV_STRING :
        cJSON_IsNumber(c) ? LUMIV_NUMBER :
        cJSON_IsTrue(c)   ? LUMIV_TRUE   :
        cJSON_IsFalse(c)  ? LUMIV_FALSE  :
        cJSON_IsNull(c)   ? LUMIV_NULL   : LUMIV_NONE;
    fval_type_t got = fval_type(d, f);
    ok(want == got, "%s: type %d against %d", where, (int) want, (int) got);
    if (want != got) return;

    /* The member's own name. */
    const char *cname = c->string;
    const char *fname = fval_name(d, f);
    if (cname || fname) {
        ok(cname && fname && !strcmp(cname, fname),
           "%s: name \"%s\" against \"%s\"", where,
           cname ? cname : "(null)", fname ? fname : "(null)");
    }

    switch (want) {
    case LUMIV_STRING: {
        const char *cs = c->valuestring, *fs = fval_str(d, f);
        ok(cs && fs && !strcmp(cs, fs), "%s: string \"%s\" against \"%s\"",
           where, cs ? cs : "(null)", fs ? fs : "(null)");
        ok(fs && (int) strlen(fs) == fval_strlen(d, f),
           "%s: fval_strlen disagrees with the string it returned", where);
        break;
    }
    case LUMIV_NUMBER: {
        double cn = c->valuedouble, fn = fval_num(d, f);
        /* Exact, not epsilon: both end in the same `strtod` on the same
         * digits, so anything but bit-equality is a real difference. */
        ok(cn == fn, "%s: number %.17g against %.17g", where, cn, fn);
        break;
    }
    case LUMIV_OBJECT:
    case LUMIV_ARRAY: {
        int cn = cJSON_GetArraySize(c), fn = fval_size(d, f);
        ok(cn == fn, "%s: %d children against %d", where, cn, fn);
        if (cn != fn) break;

        /* In order, because lumilang's `each` and `children` both depend on the
         * document's order and a set-equal comparison would not see a
         * reversal. */
        int i = 0;
        fval_t fk = fval_first(d, f);
        for (const cJSON *ck = c->child; ck; ck = ck->next, fk = fval_next(d, fk), i++) {
            if (want == LUMIV_OBJECT && ck->string)
                snprintf(path, sizeof path, "%s/%s", where, ck->string);
            else
                snprintf(path, sizeof path, "%s/%d", where, i);
            same(ck, d, fk, path);
        }
        ok(fk == FVAL_NONE, "%s: fval has more children than cJSON", where);

        /* And the two lookup paths agree with the walk: `fval_at()` by index
         * on both, `fval_get()` by name on an object. These are the two
         * accessors `lumilang.c` reaches for most (72 lookups, 5 index reads),
         * so agreeing "by walk" is not enough. */
        for (int j = 0; j < fn; j++) {
            const cJSON *cj = cJSON_GetArrayItem(c, j);
            fval_t fj = fval_at(d, f, j);
            ok((cj != NULL) == (fj != FVAL_NONE), "%s: item %d presence differs", where, j);
            /* Only for the FIRST member with this name: JSON permits a
             * duplicate key and both parsers resolve a name to the first
             * one, so asserting it for a later duplicate would be asserting
             * something neither of them claims. */
            if (want == LUMIV_OBJECT && cj && cj->string) {
                int first = 1;
                for (const cJSON *e = c->child; e && e != cj; e = e->next)
                    if (e->string && !strcmp(e->string, cj->string)) first = 0;
                if (first) {
                    fval_t byname = fval_get(d, f, cj->string);
                    ok(byname == fj, "%s: get(\"%s\") does not reach item %d",
                       where, cj->string, j);
                }
            }
        }
        break;
    }
    default:
        break;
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

/* No document in this tree may have two keys differing only in case, because
 * `fval_get()` is case-sensitive and `cJSON_GetObjectItem()` is not. If one
 * ever does, the two parsers stop agreeing and this is the line that says so
 * - which is the whole reason the difference is acceptable. */
static void no_case_collisions(const cJSON *c, const char *where)
{
    if (!cJSON_IsObject(c) && !cJSON_IsArray(c)) return;
    for (const cJSON *a = c->child; a; a = a->next) {
        for (const cJSON *b = a->next; b; b = b->next) {
            if (a->string && b->string && strcasecmp(a->string, b->string) == 0
                && strcmp(a->string, b->string) != 0) {
                ok(0, "%s: keys \"%s\" and \"%s\" differ only in case",
                   where, a->string, b->string);
            }
        }
        no_case_collisions(a, where);
    }
}

/* Every decoded string must live inside the buffer it was parsed from, and
 * must be terminated no later than the source literal it replaced. That is
 * the invariant that makes "no string is ever copied" safe, and it is checked
 * here because checking it inside the parser would cost something per string
 * on the device. */
static void in_place(const fval_doc_t *d, fval_t f, const char *text, size_t len)
{
    const char *s = fval_str(d, f);
    if (s) {
        int n = fval_strlen(d, f);
        ok(s >= text && s < text + len, "a decoded string points outside its buffer");
        ok(s + n < text + len,
           "a decoded string's terminator would fall outside its buffer");
        /* And the terminator is actually there. Checking only the position
         * would pass on a string whose closing quote was never overwritten,
         * which is the exact regression this is here to catch. */
        ok(s + n < text + len && s[n] == '\0',
           "a decoded string is not NUL-terminated where its length says it is");
    }
    for (fval_t k = fval_first(d, f); k; k = fval_next(d, k))
        in_place(d, k, text, len);
}

typedef struct { int docs, values, strings; size_t cjson_target, fval_bytes; } tally_t;

/* Two of them. The corpus is every `.json` under the roots the runner names -
 * the schema, the theme, the recorded tree dumps - because more shapes is a
 * better identity test. But the ratio `~/research/reports/lumilang-parser.md`
 * quotes is over the documents lumilang actually renders, so those are tallied
 * separately and the report's number stays checkable against this output
 * rather than against a wider set that happens to include a JSON Schema. */
static void add(tally_t *t, int values, int strings, size_t cj, size_t fv)
{
    t->docs++;
    t->values += values;
    t->strings += strings;
    t->cjson_target += cj;
    t->fval_bytes += fv;
}

static void one_document(const char *path, tally_t *t, tally_t *faces)
{
    size_t len = 0;
    char *original = slurp(path, &len);
    if (!original) { ok(0, "%s: cannot be read", path); return; }

    /* Two buffers, because fval destroys the one it is given and cJSON must
     * see the bytes as they were. */
    char *for_fval = malloc(len + 1);
    if (!for_fval) { free(original); ok(0, "%s: out of memory", path); return; }
    memcpy(for_fval, original, len + 1);

    start(path);
    cJSON *c = cJSON_Parse(original);
    fval_doc_t *d = fval_parse(for_fval);

    ok((c != NULL) == (d != NULL), "%s: cJSON %s and fval %s disagree on whether "
       "this is JSON", path, c ? "accepts" : "refuses", d ? "accepts" : "refuses");

    if (c && d) {
        same(c, d, fval_root(d), "");
        no_case_collisions(c, path);
        in_place(d, fval_root(d), for_fval, len + 1);

        ok(fval_text_len(d) == len, "%s: text length %zu against %zu",
           path, len, fval_text_len(d));
        ok(fval_text_hash(d) != 0, "%s: the text hash was never taken", path);

        /* What each representation costs, on the target's block sizes.
         * cJSON: one 40-byte node per value in a 44-byte TLSF block, one
         * allocation per object name and per string value in a 16-byte block
         * (none of them asks for more than nine bytes), plus the text lumilang
         * retains anyway. fval: what it actually holds, asked directly. */
        int values = fval_values(d), strings = fval_strings(d);
        size_t cj = (size_t) values * 44 + (size_t) strings * 16 + len + 1;
        size_t fv = fval_bytes(d);
        add(t, values, strings, cj, fv);
        if (strstr(path, ".lumi.json")) add(faces, values, strings, cj, fv);
        printf("  %-52s %6zu %5d %5d %8zu %7zu %7zu  %.2fx\n",
               strrchr(path, '/') ? strrchr(path, '/') + 1 : path,
               len, values, strings, cj, fv, cj - fv,
               (double) cj / (double) fv);
    }

    if (c) cJSON_Delete(c);
    if (d) fval_free(d); else free(for_fval);
    free(original);
}

/* `<a>/<b>`, or nothing at all. A path that does not fit is skipped rather
 * than silently shortened - a truncated path names a different file, and the
 * one thing worse than not testing a document is testing the wrong one.
 * (It also keeps the compiler quiet: `snprintf` of two fixed-size arrays into
 * a third is exactly what `-Wformat-truncation` is for, and the honest fix is
 * to handle the truncation rather than to widen the buffer until the warning
 * stops.) */
/* `.json` at the END of the name. `strstr` would also take `.jsonl`, which
 * is a different format that both parsers correctly refuse - agreeing about
 * a file neither can read is not evidence of anything. */
static bool is_json(const char *name)
{
    size_t n = strlen(name);
    return n > 5 && !strcmp(name + n - 5, ".json");
}

static bool join(char *out, size_t n, const char *a, const char *b)
{
    int k = snprintf(out, n, "%s/%s", a, b);
    if (k < 0 || (size_t) k >= n) { out[0] = '\0'; return false; }
    return true;
}

static void walk_dir(const char *dir, tally_t *t, tally_t *faces)
{
    DIR *dh = opendir(dir);
    if (!dh) return;
    char path[512];
    struct dirent *e;
    /* Collected and sorted, so the printed table is stable between runs and a
     * diff of two runs is a diff of the numbers. */
    char *names[512];
    int n = 0;
    while ((e = readdir(dh)) && n < 512) {
        if (e->d_name[0] == '.') continue;
        if (!join(path, sizeof path, dir, e->d_name)) continue;
        if (is_json(e->d_name)) { names[n++] = strdup(path); continue; }
        /* One level of nesting is all this tree has under the roots the
         * runner passes; a full recursion would also sweep build trees. */
        DIR *sub = opendir(path);
        if (!sub) continue;
        struct dirent *se;
        while ((se = readdir(sub)) && n < 512) {
            if (se->d_name[0] == '.') continue;
            if (!is_json(se->d_name)) continue;
            char p2[512];
            if (join(p2, sizeof p2, path, se->d_name)) names[n++] = strdup(p2);
        }
        closedir(sub);
    }
    closedir(dh);
    for (int i = 0; i < n; i++)
        for (int j = i + 1; j < n; j++)
            if (strcmp(names[i], names[j]) > 0) {
                char *tmp = names[i]; names[i] = names[j]; names[j] = tmp;
            }
    for (int i = 0; i < n; i++) { one_document(names[i], t, faces); free(names[i]); }
}

/* ------------------------------------------------------- the hard cases --- */

static void a_document_the_fixtures_do_not_contain(void)
{
    start("escapes, which no document in this tree has");

    static const struct { const char *json, *want; } CASES[] = {
        { "{\"k\":\"a\\nb\"}",            "a\nb"        },
        { "{\"k\":\"a\\\"b\"}",           "a\"b"        },
        { "{\"k\":\"a\\\\b\"}",           "a\\b"        },
        { "{\"k\":\"a\\/b\"}",            "a/b"         },
        { "{\"k\":\"\\b\\f\\r\\t\"}",     "\b\f\r\t"    },
        { "{\"k\":\"\\u0041\"}",          "A"           },
        { "{\"k\":\"\\u00e9\"}",          "\xc3\xa9"    },   /* e-acute, 2 bytes */
        { "{\"k\":\"\\u20ac\"}",          "\xe2\x82\xac"},   /* euro, 3 bytes    */
        { "{\"k\":\"\\ud83d\\ude00\"}",   "\xf0\x9f\x98\x80" }, /* U+1F600, 4    */
        { "{\"k\":\"\"}",                 ""            },
        { "{\"\\n\":\"v\"}",              "v"           },   /* an escaped KEY   */
    };

    for (unsigned i = 0; i < sizeof CASES / sizeof CASES[0]; i++) {
        char *buf = strdup(CASES[i].json);
        fval_doc_t *d = fval_parse(buf);
        ok(d != NULL, "%s: refused", CASES[i].json);
        if (!d) { free(buf); continue; }
        fval_t v = fval_at(d, fval_root(d), 0);
        const char *got = fval_str(d, v);
        ok(got && !strcmp(got, CASES[i].want), "%s: decoded \"%s\"",
           CASES[i].json, got ? got : "(null)");
        ok(got && (int) strlen(got) == fval_strlen(d, v),
           "%s: length disagrees with the bytes", CASES[i].json);

        /* And cJSON decodes it the same way, which is the point. */
        cJSON *c = cJSON_Parse(CASES[i].json);
        ok(c != NULL, "%s: cJSON refused it", CASES[i].json);
        if (c) {
            const cJSON *cv = cJSON_GetArrayItem(c, 0);
            ok(cv && cv->valuestring && got && !strcmp(cv->valuestring, got),
               "%s: cJSON decoded \"%s\"", CASES[i].json,
               cv && cv->valuestring ? cv->valuestring : "(null)");
            cJSON_Delete(c);
        }
        fval_free(d);
    }
}

static void what_is_not_json(void)
{
    start("malformed input is refused, by both");

    static const char *BAD[] = {
        "",  "{", "}", "[", "]", "{\"a\"}", "{\"a\":}", "{:1}", "{\"a\":1,}",
        "[1,]", "[1 2]", "{\"a\":1}{", "\"unterminated", "{\"a\":01}",
        "{\"a\":+1}", "{\"a\":.5}", "{\"a\":1.}", "{\"a\":1e}", "{\"a\":--1}",
        "tru", "nul", "{\"a\":\"\\q\"}", "{\"a\":\"\\u00\"}",
        "{\"a\":\"\\ud83d\"}",                       /* a lone high surrogate */
        "{\"a\":\"\\udc00\\ud83d\"}",                /* the pair, reversed    */
        "{a:1}", "[,1]",
    };

    for (unsigned i = 0; i < sizeof BAD / sizeof BAD[0]; i++) {
        char *buf = strdup(BAD[i]);
        fval_doc_t *d = fval_parse(buf);
        ok(d == NULL, "\"%s\" was accepted", BAD[i]);
        if (d) fval_free(d); else free(buf);

        /* Recorded, not asserted equal. Two parsers refusing the same things
         * is what this file wants, and where cJSON is the more permissive of
         * the two that is a difference worth printing rather than a failure:
         * fval is only ever handed documents this project produced. */
        cJSON *c = cJSON_Parse(BAD[i]);
        if (c) { printf("  note  cJSON accepts \"%s\" and fval does not\n", BAD[i]);
                 cJSON_Delete(c); }
    }
}

static void the_stated_limits(void)
{
    start("the limits in fval.h are refusals, never truncations");

    /* Deeper than FVAL_MAX_DEPTH. Built rather than written out, so the
     * constant and the test cannot drift apart. */
    int deep = FVAL_MAX_DEPTH + 4;
    char *buf = malloc((size_t) deep * 2 + 8);
    ok(buf != NULL, "out of memory building the deep case");
    if (!buf) return;
    int at = 0;
    for (int i = 0; i < deep; i++) buf[at++] = '[';
    for (int i = 0; i < deep; i++) buf[at++] = ']';
    buf[at] = '\0';
    fval_doc_t *d = fval_parse(buf);
    ok(d == NULL, "a document %d deep was accepted", deep);
    if (d) fval_free(d); else free(buf);

    /* And one just inside it parses, so the cap is a cap and not an
     * off-by-one that refuses everything interesting. */
    int shallow = FVAL_MAX_DEPTH - 1;
    buf = malloc((size_t) shallow * 2 + 8);
    if (!buf) return;
    at = 0;
    for (int i = 0; i < shallow; i++) buf[at++] = '[';
    for (int i = 0; i < shallow; i++) buf[at++] = ']';
    buf[at] = '\0';
    d = fval_parse(buf);
    ok(d != NULL, "a document %d deep was refused", shallow);
    if (d) fval_free(d); else free(buf);
}

/* The limits, from both sides.
 *
 * `83,056 checks passed without catching an off-by-one on the value ceiling`
 * is the argument for this function existing: every document in the tree is
 * three orders of magnitude below the limits, so the corpus can say nothing
 * about them at all. A limit nothing sits on is a limit nobody has tested.
 *
 * The text ceiling is the one that can be exercised, and it is exercised
 * exactly: a document of precisely FVAL_MAX_TEXT bytes must parse, and the
 * same document one byte longer must be refused.
 *
 * The VALUE ceiling cannot be reached, and that is worth asserting rather
 * than working around. The densest JSON is an array of one-character numbers
 * - `[1,1,...,1]`, two bytes per value - so a document within FVAL_MAX_TEXT
 * can hold at most about half FVAL_MAX_TEXT values, which is far below
 * FVAL_MAX_VALUES. The check below states that relationship, so that raising
 * one ceiling without looking at the other fails here instead of silently
 * making a 16-bit handle overflow reachable. */
static void the_two_ceilings(void)
{
    start("the text ceiling, from both sides");

    /* "[" + "1," * n + "1" + "]" is 2n + 3 bytes and n + 2 values. */
    size_t n = (FVAL_MAX_TEXT - 3) / 2;
    size_t len = 2 * n + 3;
    ok(len == FVAL_MAX_TEXT, "the probe is %zu bytes, not FVAL_MAX_TEXT", len);

    char *buf = malloc(len + 2);
    ok(buf != NULL, "out of memory building the ceiling probe");
    if (!buf) return;
    size_t at = 0;
    buf[at++] = '[';
    for (size_t i = 0; i < n; i++) { buf[at++] = '1'; buf[at++] = ','; }
    buf[at++] = '1';
    buf[at++] = ']';
    buf[at] = '\0';
    ok(at == FVAL_MAX_TEXT, "the probe came out %zu bytes", at);

    /* One byte under the ceiling on the values axis too, so this says
     * something about the text limit and not about the value limit. */
    ok(n + 2 < FVAL_MAX_VALUES, "the ceiling probe would hit the value limit first");

    char *copy = strdup(buf);
    fval_doc_t *d = copy ? fval_parse(copy) : NULL;
    ok(d != NULL, "a document of exactly FVAL_MAX_TEXT bytes was refused");
    if (d) {
        ok((size_t) fval_values(d) == n + 2,
           "the ceiling probe holds %d values, expected %zu", fval_values(d), n + 2);
        ok(fval_size(d, fval_root(d)) == (int) (n + 1),
           "the ceiling probe's array has the wrong length");
        ok(fval_num(d, fval_at(d, fval_root(d), (int) n)) == 1.0,
           "the ceiling probe's last element did not read back");
        ok(fval_text_len(d) == FVAL_MAX_TEXT, "the ceiling probe's text length");
        fval_free(d);
    } else if (copy) {
        free(copy);
    }

    /* One byte over, and it must be refused rather than truncated. A space
     * inside the array keeps it valid JSON, so the ONLY reason to refuse it
     * is the length. */
    char *over = malloc(len + 3);
    if (over) {
        memcpy(over, buf, len + 1);
        memmove(over + 2, over + 1, len);      /* open a gap after the '[' */
        over[1] = ' ';
        over[len + 1] = '\0';
        ok(strlen(over) == FVAL_MAX_TEXT + 1u, "the over-ceiling probe is %zu bytes",
           strlen(over));
        fval_doc_t *o = fval_parse(over);
        ok(o == NULL, "a document one byte over FVAL_MAX_TEXT was accepted");
        if (o) fval_free(o); else free(over);
    }
    free(buf);

    start("the value ceiling is unreachable inside the text ceiling");
    /* Two bytes is the least a value can occupy in the densest possible
     * document, so this is the most values FVAL_MAX_TEXT can carry. */
    ok(FVAL_MAX_TEXT / 2 + 2 < FVAL_MAX_VALUES,
       "FVAL_MAX_TEXT can carry up to ~%u values, which reaches FVAL_MAX_VALUES "
       "(%u) - a 16-bit handle can now overflow and claim() is the only guard",
       (unsigned) (FVAL_MAX_TEXT / 2 + 2), (unsigned) FVAL_MAX_VALUES);
    /* And the ceiling itself is representable: claim() hands out indices up to
     * FVAL_MAX_VALUES, and fval_parse() stores count = values + 1. */
    ok((unsigned long) FVAL_MAX_VALUES + 1 <= 65535UL,
       "count = FVAL_MAX_VALUES + 1 does not fit the uint16_t it is stored in");
}

static void the_things_lumilang_will_ask(void)
{
    start("the accessors answer the way lumilang.c's cJSON calls do");

    char *buf = strdup("{\"lumilang\":1,\"s\":\"x\",\"t\":true,\"f\":false,"
                       "\"n\":null,\"a\":[10,20],\"o\":{\"in\":\"deep\"}}");
    fval_doc_t *d = fval_parse(buf);
    ok(d != NULL, "the probe document parses");
    if (!d) { free(buf); return; }
    fval_t r = fval_root(d);

    ok(fval_is_object(d, r), "the root is an object");
    ok(fval_size(d, r) == 7, "the root has 7 members, not %d", fval_size(d, r));
    ok(fval_num(d, fval_get(d, r, "lumilang")) == 1.0, "lumilang is 1");
    ok(!strcmp(fval_str(d, fval_get(d, r, "s")), "x"), "s is \"x\"");
    ok(fval_is_true(d, fval_get(d, r, "t")), "t is true");
    ok(fval_is_bool(d, fval_get(d, r, "f")), "f is a bool");
    ok(!fval_is_true(d, fval_get(d, r, "f")), "f is not true");
    ok(fval_is_null(d, fval_get(d, r, "n")), "n is null");
    ok(fval_size(d, fval_get(d, r, "a")) == 2, "a has two elements");
    ok(fval_num(d, fval_at(d, fval_get(d, r, "a"), 1)) == 20.0, "a[1] is 20");
    ok(!strcmp(fval_str(d, fval_get(d, fval_get(d, r, "o"), "in")), "deep"),
       "o.in is \"deep\"");

    /* The absent cases, which `lumilang.c` relies on far more than the present
     * ones: `P()` asks for a key that is usually not there. */
    ok(fval_get(d, r, "nope") == FVAL_NONE, "an absent key is FVAL_NONE");
    ok(fval_get(d, r, "LUMILANG") == FVAL_NONE, "lookup is case-sensitive");
    ok(fval_str(d, fval_get(d, r, "lumilang")) == NULL, "a number has no string");
    ok(fval_num(d, fval_get(d, r, "s")) == 0.0, "a string has no number");
    ok(fval_at(d, fval_get(d, r, "a"), 9) == FVAL_NONE, "an index past the end");
    ok(fval_get(d, FVAL_NONE, "lumilang") == FVAL_NONE, "a lookup on nothing");
    ok(fval_size(d, fval_get(d, r, "s")) == 0, "a string has no children");
    ok(fval_name(d, r) == NULL, "the root has no name");
    ok(!strcmp(fval_name(d, fval_get(d, r, "s")), "s"), "a member knows its name");

    fval_free(d);
}

static void the_same_bytes_hash_the_same(void)
{
    start("the text hash is a property of the bytes, not of the parse");

    char *a = strdup("{\"a\":1,\"b\":\"two\"}");
    char *b = strdup("{\"a\":1,\"b\":\"two\"}");
    char *c = strdup("{\"a\":1,\"b\":\"twp\"}");
    fval_doc_t *da = fval_parse(a), *db = fval_parse(b), *dc = fval_parse(c);
    ok(da && db && dc, "the three probes parse");
    if (da && db && dc) {
        ok(fval_text_hash(da) == fval_text_hash(db), "identical texts hash alike");
        ok(fval_text_hash(da) != fval_text_hash(dc), "a changed byte changes the hash");
        ok(fval_text_len(da) == fval_text_len(dc), "...at the same length");
    }
    fval_free(da); fval_free(db); fval_free(dc);
}

static void total_row(const char *label, const tally_t *t)
{
    printf("  %-52s %6s %5d %5d %8zu %7zu %7zu  %.2fx\n", label, "",
           t->values, t->strings, t->cjson_target, t->fval_bytes,
           t->cjson_target - t->fval_bytes,
           (double) t->cjson_target / (double) t->fval_bytes);
}

int main(int argc, char **argv)
{
    tally_t t = { 0 }, faces = { 0 };

    printf("%-54s %6s %5s %5s %8s %7s %7s %6s\n",
           "document", "text", "vals", "strs", "cJSON B", "fval B", "saved",
           "ratio");
    for (int i = 1; i < argc; i++) walk_dir(argv[i], &t, &faces);

    if (faces.docs) total_row("TOTAL, the *.lumi.json documents", &faces);
    if (t.docs)       total_row("TOTAL, every document swept", &t);

    /* The saving is text-independent, and this is where that stops being a
     * claim. Both representations carry the document text, so everything the
     * flat form saves is structure: a 44-byte TLSF block per value becomes 12
     * bytes of array, and a 16-byte block per name and per string becomes
     * nothing at all. Minus one unused index-0 sentinel per document.
     *
     * It matters because the RATIO does move - with whitespace, which is a
     * property of how a document was serialised and not of either parser.
     * Quoting a ratio without saying which form it was taken over is how a
     * figure goes stale; the closed form below cannot. */
    start("the saving is structure, and does not depend on the text");
    size_t saved = t.cjson_target - t.fval_bytes;
    size_t closed = (size_t) t.values * 32 + (size_t) t.strings * 16
                  - (size_t) t.docs * 12;
    ok(saved == closed,
       "measured %zu bytes saved, closed form 32*%d + 16*%d - 12*%d = %zu",
       saved, t.values, t.strings, t.docs, closed);
    ok(t.docs > 0, "no documents were found - the runner passed no usable root");

    a_document_the_fixtures_do_not_contain();
    what_is_not_json();
    the_stated_limits();
    the_two_ceilings();
    the_things_lumilang_will_ask();
    the_same_bytes_hash_the_same();

    printf("fval against cJSON: %d document(s), %d checks, %d failures\n",
           t.docs, checks, fails);
    return fails ? 1 : 0;
}
