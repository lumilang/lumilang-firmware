#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <assert.h>
#include "json_stream.h"

static int g_pass, g_fail;
#define CHECK(cond) do { \
    if (cond) { g_pass++; } \
    else { g_fail++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

typedef struct { const char *name; char buf[128]; size_t len; bool truncated; int hits; } rec_t;

static void on_value(void *ctx, size_t idx, const char *data, size_t len, bool trunc)
{
    rec_t *recs = ctx;
    rec_t *r = &recs[idx];
    size_t n = len < sizeof(r->buf) - 1 ? len : sizeof(r->buf) - 1;
    memcpy(r->buf, data, n);
    r->buf[n] = 0;
    r->len = len;
    r->truncated = trunc;
    r->hits++;
}

/* Feed `doc` through json_stream in `chunk_size`-byte pieces, each copied
 * into a scratch buffer that is poisoned (0xAA) before every chunk, so a
 * stale pointer into a freed/reused chunk shows up as garbage rather than
 * silently working because the real bytes were still sitting there. */
static void feed_chunked(json_stream_t *js, const char *doc, size_t chunk_size)
{
    size_t n = strlen(doc), i = 0;
    while (i < n) {
        size_t take = chunk_size < n - i ? chunk_size : n - i;
        char scratch[4096];
        memset(scratch, 0xAA, sizeof(scratch));
        memcpy(scratch, doc + i, take);
        CHECK(json_stream_feed(js, scratch, take));
        i += take;
    }
}

static const char *DOC =
    "{\"device\":{\"modelName\":\"UE55AU7100KXXC-1234567890ABCDEF\","
    "\"wifiMac\":\"aa:bb:cc:dd:ee:ff\",\"PowerState\":\"on\"},"
    "\"items\":[{\"id\":1},{\"id\":22},{\"id\":333}]}";

/* Every case in this file opens, feeds a whole document through
 * feed_chunked() at one chunk size, and checks the result wasn't refused -
 * the one shape every non-malformed-input case below shares. Pulled out
 * once so that shape doesn't get re-pasted per case (it did, before this
 * was factored out - copycheck (CI-10) caught it). */
static json_stream_t *open_and_feed(const char *const paths[], size_t n_paths,
                                    char *scratch, size_t scratch_cap,
                                    json_stream_value_fn cb, void *ctx,
                                    const char *doc, size_t chunk_size)
{
    json_stream_t *js = json_stream_open(paths, n_paths, scratch, scratch_cap,
                                         cb, ctx);
    CHECK(js != NULL);
    feed_chunked(js, doc, chunk_size);
    CHECK(!json_stream_error(js));
    return js;
}

static void run_one(size_t chunk_size, const char *label)
{
    const char *paths[] = {".device.modelName", ".device.wifiMac", ".items[].id"};
    rec_t recs[3] = {0};
    char scratch[64];
    json_stream_t *js = open_and_feed(paths, 3, scratch, sizeof(scratch),
                                      on_value, recs, DOC, chunk_size);

    CHECK(recs[0].hits == 1);
    CHECK(strcmp(recs[0].buf, "UE55AU7100KXXC-1234567890ABCDEF") == 0);
    CHECK(!recs[0].truncated);

    CHECK(recs[1].hits == 1);
    CHECK(strcmp(recs[1].buf, "aa:bb:cc:dd:ee:ff") == 0);

    CHECK(recs[2].hits == 3);
    /* only the LAST id survives in on_value's own tiny fixed record here;
     * the point of this case is the hit *count* and each individual value
     * at the time it fired - checked in test_wildcard_each below instead */

    json_stream_close(js);
    fprintf(stderr, "-- %s: ok\n", label);
}

/* The chunk-boundary-spanning-value hazard, named explicitly in the task
 * brief: split a target field's value across an artificial chunk boundary
 * (here, every possible boundary from 1 byte up to the whole document) and
 * confirm the extracted value is still byte-correct. */
static void test_boundary_split_every_offset(void)
{
    size_t n = strlen(DOC);
    for (size_t chunk = 1; chunk <= n; chunk++) {
        run_one(chunk, "boundary split");
    }
}

/* Each wildcard match delivered separately, in order, as it resolves -
 * proving this doesn't wait for the whole array before reporting anything,
 * which is the actual point of streaming a paginated-shaped reply. */
typedef struct { char seen[3][8]; int n; } wildcard_ctx_t;

static void on_wildcard_value(void *c, size_t idx, const char *data,
                              size_t len, bool trunc)
{
    (void) idx; (void) trunc;
    wildcard_ctx_t *cc = c;
    if (cc->n >= 3) {
        return;
    }
    size_t n = len < 7 ? len : 7;
    memcpy(cc->seen[cc->n], data, n);
    cc->seen[cc->n][n] = 0;
    cc->n++;
}

static void test_wildcard_each_value(void)
{
    const char *paths[] = {".items[].id"};
    wildcard_ctx_t ctx = {0};
    char scratch[32];
    json_stream_t *js = open_and_feed(paths, 1, scratch, sizeof(scratch),
                                      on_wildcard_value, &ctx, DOC, 5);
    CHECK(ctx.n == 3);
    CHECK(strcmp(ctx.seen[0], "1") == 0);
    CHECK(strcmp(ctx.seen[1], "22") == 0);
    CHECK(strcmp(ctx.seen[2], "333") == 0);
    json_stream_close(js);

    /* lwjson restarts only its counters between values: a shorter value after a longer one reads as itself. */
    wildcard_ctx_t shrinking = {0};
    js = open_and_feed(paths, 1, scratch, sizeof(scratch), on_wildcard_value, &shrinking,
                       "{\"items\":[{\"id\":\"333\"},{\"id\":22},{\"id\":\"1\"}]}", 3);
    CHECK(shrinking.n == 3);
    CHECK(strcmp(shrinking.seen[0], "333") == 0);
    CHECK(strcmp(shrinking.seen[1], "22") == 0);
    CHECK(strcmp(shrinking.seen[2], "1") == 0);
    json_stream_close(js);
}

static void test_truncation_flagged(void)
{
    const char *paths[] = {".device.modelName"};
    rec_t recs[1] = {0};
    char scratch[4];   /* far smaller than the real 32-byte model name */
    json_stream_t *js = open_and_feed(paths, 1, scratch, sizeof(scratch),
                                      on_value, recs, DOC, 3);
    CHECK(recs[0].hits == 1);
    CHECK(recs[0].truncated);
    CHECK(recs[0].len == 4);   /* scratch_cap, not the real 32-byte value */
    json_stream_close(js);
}

static void test_malformed_json_refused(void)
{
    const char *paths[] = {".device.modelName"};
    rec_t recs[1] = {0};
    char scratch[64];
    json_stream_t *js = json_stream_open(paths, 1, scratch, sizeof(scratch),
                                         on_value, recs);
    CHECK(js != NULL);
    const char *bad = "{\"device\": not json at all }}}";
    CHECK(!json_stream_feed(js, bad, strlen(bad)));
    CHECK(json_stream_error(js));
    json_stream_close(js);
}

static void test_no_match_no_call(void)
{
    const char *paths[] = {".nonexistent.field"};
    rec_t recs[1] = {0};
    char scratch[64];
    json_stream_t *js = open_and_feed(paths, 1, scratch, sizeof(scratch),
                                      on_value, recs, DOC, 9);
    CHECK(recs[0].hits == 0);
    json_stream_close(js);
}

/* @req PLG-59
 * ---- large-document / bounded-state case ----
 *
 * Every case above feeds the ~200-byte DOC. That proves chunk-boundary
 * reassembly is correct; it does not stress PLG-59's actual design claim
 * ("held state is bounded by the query... not by the document") because a
 * 200-byte document would fit whole in a caller buffer too. The floor this
 * case targets is 14336 bytes: plugin/plugins/upnp-av/upnp_av.c's
 * UPNP_AV_DESC_CAP, the largest fixed single-reply buffer this codebase has
 * ever used for one HTTP(S) reply, and the same figure sibling PR #557
 * (PLG-58) used for its own streaming test at scale. json_stream.h exposes
 * no accessor for json_stream_t's own heap footprint, so the caller-side
 * proof available is: the same fixed paths and the same fixed 64-byte
 * scratch buffer run_one() above uses, unresized, against two documents an
 * order of magnitude apart in size (run_large_document() below is called at
 * both) - if held state tracked the document at all, that gap is where it
 * would show. */
#define LARGE_DOC_MIN_BYTES 14336

/* Stop building a document this far past its target floor, so the result
 * sits unambiguously, comfortably over it rather than right on the line;
 * the one-shot buffer is sized off this same margin, plus enough slack for
 * the fixed prefix, one more item past the stop point, and the closing
 * "]}" - a single derivation instead of two independently-picked numbers. */
#define LARGE_DOC_STOP_MARGIN 2048
#define LARGE_DOC_BUF_SLACK   256

/* Builds an object with the same two small target fields near the front as
 * DOC above (so they resolve before most of the document has arrived),
 * followed by a several-hundred-plus-element ".items[].id"-shaped array
 * that supplies the bulk of the size - built with a loop, not one giant
 * literal, stopping once at least `min_bytes` have been written. Caller
 * frees the result and learns the element count through *out_count (the
 * wildcard path's expected hit count, and its last value). */
static char *build_large_doc(size_t min_bytes, size_t *out_len, int *out_count)
{
    size_t cap = min_bytes + LARGE_DOC_STOP_MARGIN + LARGE_DOC_BUF_SLACK;
    char *buf = malloc(cap);
    size_t len = 0;
    len += (size_t) snprintf(buf + len, cap - len,
        "{\"device\":{\"modelName\":\"BIGDOC-MODEL-0001\","
        "\"wifiMac\":\"aa:bb:cc:dd:ee:ff\"},\"items\":[");
    int n = 0;
    while (len < min_bytes + LARGE_DOC_STOP_MARGIN) {
        if (n) {
            buf[len++] = ',';
        }
        len += (size_t) snprintf(buf + len, cap - len, "{\"id\":%d}", n);
        n++;
    }
    len += (size_t) snprintf(buf + len, cap - len, "]}");
    buf[len] = '\0';   /* feed_chunked() below finds the length via strlen() */
    *out_len = len;
    *out_count = n;
    return buf;
}

/* Builds one document at `min_bytes` and feeds it through json_stream at
 * each of `chunk_sizes`, reusing DOC's own `paths`/rec_t/on_value shape
 * unchanged - the same generic per-index record run_one() above already
 * uses, including the "only the last wildcard hit survives" behaviour its
 * own comment names, which is exactly what checking the last item's id
 * below relies on. No bespoke struct or callback needed for a document
 * that differs from the small DOC only in size. */
static void run_large_document(size_t min_bytes, const size_t *chunk_sizes,
                               size_t n_chunks)
{
    size_t doc_len;
    int item_count;
    char *doc = build_large_doc(min_bytes, &doc_len, &item_count);
    CHECK(doc != NULL);
    CHECK(doc_len > min_bytes);

    const char *paths[] = {".device.modelName", ".device.wifiMac", ".items[].id"};

    for (size_t ci = 0; ci < n_chunks; ci++) {
        rec_t recs[3] = {0};
        char scratch[64];
        json_stream_t *js = open_and_feed(paths, 3, scratch, sizeof(scratch),
                                          on_value, recs, doc, chunk_sizes[ci]);

        CHECK(recs[0].hits == 1);
        CHECK(strcmp(recs[0].buf, "BIGDOC-MODEL-0001") == 0);
        CHECK(!recs[0].truncated);

        CHECK(recs[1].hits == 1);
        CHECK(strcmp(recs[1].buf, "aa:bb:cc:dd:ee:ff") == 0);

        char last_id[16];
        snprintf(last_id, sizeof(last_id), "%d", item_count - 1);
        CHECK(recs[2].hits == item_count);
        CHECK(strcmp(recs[2].buf, last_id) == 0);

        json_stream_close(js);
        fprintf(stderr, "-- large document (%zu bytes, %d items), chunk=%zu: ok\n",
                doc_len, item_count, chunk_sizes[ci]);
    }

    free(doc);
}

static void test_large_document_bounded_state(void)
{
    /* Only a handful of chunk sizes, not every offset the way
     * test_boundary_split_every_offset sweeps the small DOC: at this scale
     * a full 1-byte-up-to-whole-document sweep would run the feed loop tens
     * of thousands of times over and would not prove anything about
     * chunk-boundary reassembly the small-doc sweep hasn't already proven
     * byte-for-byte - these cases are about scale, not re-covering that
     * ground. */
    static const size_t small_chunks[] = {7, 13, 512, 4096};
    run_large_document(LARGE_DOC_MIN_BYTES, small_chunks,
                       sizeof(small_chunks) / sizeof(small_chunks[0]));

    /* The same fixed paths and 64-byte scratch buffer again, against a
     * document an order of magnitude bigger still (~140 KB) - the real
     * point of this second call. Fewer chunk sizes: re-sweeping isn't the
     * goal, the size jump with nothing else changed is. */
    static const size_t big_chunks[] = {13, 4096};
    run_large_document(LARGE_DOC_MIN_BYTES * 10, big_chunks,
                       sizeof(big_chunks) / sizeof(big_chunks[0]));
}

/* Eleven paths in one open (the plugin-push header's count), names longer than lwjson's 15-byte chunk, names
 * that only start or end like a queried one, and an array where a name is queried, all at every chunk size. */
static void test_query_sized_open(void)
{
    static const char doc[] =
        "{\"X_member_name_well_past_fifteen_bytes\":\"wrong\",\"ver\":\"wrong\",\"list\":[\"wrong\"],"
        "\"id\":\"scarf-hare\",\"version\":\"1.2.0\",\"kind\":\"python\",\"size\":40960,\"sha256\":\"ab12\","
        "\"a_member_name_well_past_fifteen_bytes\":\"long\",\"idx\":\"not id\",\"signature\":\"sig\","
        "\"requires\":[\"display\",\"touch\"],\"title\":\"Scarf Hare\",\"store\":{\"origin\":\"https://x\"},\"min\":3}";
    const char *paths[] = {".id", ".version", ".kind", ".size", ".sha256", ".a_member_name_well_past_fifteen_bytes",
                           ".signature", ".requires[]", ".list.origin", ".store.origin", ".min"};
    for (size_t chunk_size = 1; chunk_size <= sizeof doc - 1; chunk_size++) {
        rec_t records[11] = {0};
        char scratch[64];
        json_stream_t *js = open_and_feed(paths, 11, scratch, sizeof scratch, on_value, records, doc, chunk_size);
        CHECK(json_stream_end(js));
        CHECK(records[0].hits == 1 && !strcmp(records[0].buf, "scarf-hare"));
        CHECK(records[1].hits == 1 && !strcmp(records[1].buf, "1.2.0"));
        CHECK(records[8].hits == 0);
        CHECK(records[3].hits == 1 && !strcmp(records[3].buf, "40960"));
        CHECK(records[5].hits == 1 && !strcmp(records[5].buf, "long"));
        CHECK(records[7].hits == 2 && !strcmp(records[7].buf, "touch"));
        CHECK(records[9].hits == 1 && !strcmp(records[9].buf, "https://x"));
        CHECK(records[10].hits == 1 && !strcmp(records[10].buf, "3"));
        json_stream_close(js);
    }
}

/* What one value said about itself, for the cases below. */
typedef struct { json_stream_t *stream; char text[64]; size_t length; bool string; int hits; } kind_record_t;

static void on_kind(void *context, size_t path_index, const char *data, size_t length, bool truncated)
{
    kind_record_t *records = context;
    kind_record_t *record = &records[path_index];
    (void) truncated;
    record->length = length < sizeof record->text ? length : sizeof record->text;
    memcpy(record->text, data, record->length);
    record->string = json_stream_value_is_string(records[0].stream);
    record->hits++;
}

/* Escapes resolved to UTF-8 whatever the chunking, a number delivered as its literal and not a string. */
static void test_escapes_decoded_at_every_split(void)
{
    static const char doc[] = "{\"name\":\"a\\u00e4\\uD83D\\uDE00\\\"\\\\\\/\\n\\u0000z\",\"n\":-1.5e3}";
    static const char want[] = "a\xc3\xa4\xf0\x9f\x98\x80\"\\/\n";
    const char *paths[] = {".name", ".n"};
    for (size_t chunk_size = 1; chunk_size <= sizeof doc - 1; chunk_size++) {
        kind_record_t records[2] = {{0}};
        char scratch[64];
        records[0].stream = json_stream_open(paths, 2, scratch, sizeof scratch, on_kind, records);
        feed_chunked(records[0].stream, doc, chunk_size);
        CHECK(json_stream_end(records[0].stream));
        CHECK(records[0].hits == 1 && records[0].string);
        CHECK(records[0].length == sizeof want + 1 && !memcmp(records[0].text, want, sizeof want)
              && records[0].text[sizeof want] == 'z');
        CHECK(records[1].hits == 1 && !records[1].string && records[1].length == 6
              && !memcmp(records[1].text, "-1.5e3", 6));
        json_stream_close(records[0].stream);
    }
}

/* A member name matches with its escapes resolved, whatever the chunking; a near miss does not. */
static void test_escaped_names_matched_at_every_split(void)
{
    static const char doc[] = "{\"d\\u0069gits\":\"47\",\"long\\u00e4name\\uD83D\\uDE00tail\":1,\"\\u0064igitz\":2}";
    const char *paths[] = {".digits", ".\"long\xc3\xa4name\xf0\x9f\x98\x80tail\"", ".digitz"};
    for (size_t chunk_size = 1; chunk_size <= sizeof doc - 1; chunk_size++) {
        kind_record_t records[3] = {{0}};
        char scratch[16];
        records[0].stream = json_stream_open(paths, 3, scratch, sizeof scratch, on_kind, records);
        feed_chunked(records[0].stream, doc, chunk_size);
        CHECK(json_stream_end(records[0].stream));
        CHECK(records[0].hits == 1 && records[0].length == 2 && !memcmp(records[0].text, "47", 2));
        CHECK(records[1].hits == 1 && records[1].length == 1 && records[1].text[0] == '1');
        CHECK(records[2].hits == 1 && records[2].length == 1 && records[2].text[0] == '2');
        json_stream_close(records[0].stream);
    }
}

static bool whole_document(const char *doc, size_t chunk_size)
{
    const char *paths[] = {".a"};
    kind_record_t records[1] = {{0}};
    char scratch[16];
    records[0].stream = json_stream_open(paths, 1, scratch, sizeof scratch, on_kind, records);
    bool fed = true;
    for (size_t at = 0, length = strlen(doc); fed && at < length; at += chunk_size) {
        fed = json_stream_feed(records[0].stream, doc + at, chunk_size < length - at ? chunk_size : length - at);
    }
    bool whole = fed && json_stream_end(records[0].stream);
    json_stream_close(records[0].stream);
    return whole;
}

/* What lwjson alone lets through and JSON does not, refused anywhere in the document and at any chunking. */
static void test_lwjson_leniency_refused(void)
{
    static const char *const refused[] = {
        "{\"a\":1,}", "[1,]", "{\"b\":[1, ]}", "{\"b\":\"\\q\"}", "{\"b\":\"\\u12G4\"}", "{\"b\":\"\\uDE00\"}",
        "{\"b\":\"\\uD83Dx\"}", "{\"b\":\"\\uD83D\\u0041\"}", "{\"b\\x\":1}", "{\"b\":01}", "{\"b\":1.}", "{\"b\":-}",
        "{\"b\":1e}", "{\"b\":1.2.3}", "{\"b\":0x10}", "{\"b\":-01}",
    };
    static const char *const accepted[] = {
        "{\"a\":1}", "{\"b\":[1,2]}", "{\"b\":\"\\uD83D\\uDE00\\u0041\"}", "{\"b\":-0.5E+2}", "{\"b\":0}", "{\"b\":1e999}",
    };
    for (size_t chunk_size = 1; chunk_size <= 3; chunk_size += 2) {
        for (size_t index = 0; index < sizeof refused / sizeof refused[0]; index++) {
            CHECK(!whole_document(refused[index], chunk_size));
        }
        for (size_t index = 0; index < sizeof accepted / sizeof accepted[0]; index++) {
            CHECK(whole_document(accepted[index], chunk_size));
        }
    }
}

/* A document cut anywhere is refused, so a cut reply decides nothing; a number literal is read to 64 characters and
 * refused past them, never misread. */
static void test_cut_document_and_long_number_refused(void)
{
    static const char doc[] = "{\"a\":{\"b\":[1,{\"c\":\"\\u00e4\"}],\"d\":-0.5E+2},\"e\":true}";
    char cut[sizeof doc];
    CHECK(whole_document(doc, 1));
    for (size_t length = 0; length < sizeof doc - 1; length++) {
        memcpy(cut, doc, length);
        cut[length] = 0;
        CHECK(!whole_document(cut, 7));
    }
    char digits[66], number[80];
    memset(digits, '7', sizeof digits - 1);
    for (int count = 64; count <= 65; count++) {
        snprintf(number, sizeof number, "{\"b\":%.*s}", count, digits);
        CHECK(whole_document(number, 1) == (count == 64));
    }
}

static bool nested_whole(const char *open, const char *close, int depth)
{
    char doc[256] = "", scratch[8];
    for (int level = 0; level < depth; level++) {
        strcat(doc, open);
    }
    strcat(doc, "1");
    for (int level = 0; level < depth; level++) {
        strcat(doc, close);
    }
    const char *paths[] = {".a"};
    rec_t records[1] = {0};
    json_stream_t *js = json_stream_open(paths, 1, scratch, sizeof scratch, on_value, records);
    bool whole = json_stream_feed(js, doc, strlen(doc)) && json_stream_end(js);
    json_stream_close(js);
    return whole;
}

/* JSON_STREAM_MAX_LEVELS arrays or objects deep is read; one more is refused, as cJSON at DEV-21's limit. */
static void test_nesting_ceiling(void)
{
    CHECK(nested_whole("[", "]", JSON_STREAM_MAX_LEVELS) && !nested_whole("[", "]", JSON_STREAM_MAX_LEVELS + 1));
    CHECK(nested_whole("{\"a\":", "}", JSON_STREAM_MAX_LEVELS)
          && !nested_whole("{\"a\":", "}", JSON_STREAM_MAX_LEVELS + 1));
    CHECK(nested_whole("[{\"a\":", "}]", JSON_STREAM_MAX_LEVELS / 2)
          && !nested_whole("[{\"a\":", "}]", JSON_STREAM_MAX_LEVELS / 2 + 1));
}

/* A path is refused at open, never half-tracked; any number of paths is not. */
static void test_open_refusals(void)
{
    char scratch[8];
    const char *bad[] = {"a", ".", "", "..", ".a..b", ".a.", "/", "/a/", "/a//b", "//a", "a/b", ".a[0]", ".[0]", ".a[1:2]", ".a?", ".a | .b", ".a,.b", ".a b", ".a[",
                         ".a[\"b]", ".a[\"b\"", ".a\"b\"", ".\"a\\\"b\"", ".a-b", ".1a", ".[a]", ".a[] ", "length", ".a[]b"};
    for (size_t index = 0; index < sizeof bad / sizeof bad[0]; index++) {
        CHECK(json_stream_open(&bad[index], 1, scratch, sizeof scratch, on_value, NULL) == NULL);
    }
    const char *many[40];
    for (size_t index = 0; index < 40; index++) {
        many[index] = ".a";
    }
    json_stream_t *js = json_stream_open(many, 40, scratch, sizeof scratch, on_value, NULL);
    CHECK(js != NULL);
    json_stream_close(js);
}

static void on_joined(void *context, size_t path_index, const char *data, size_t length, bool truncated)
{
    (void) path_index; (void) truncated;
    snprintf((char *) context + strlen(context), 32 - strlen(context), "%.*s,", (int) length, data);
}

/* Every spelling of a path; `[]` finds nothing in an object. */
static void test_path_spellings(void)
{
    static const char DOC[] = "{\"a b\":[{\"^\":1,\"c\":2},{\"c\":3}],\"o\":{\"x\":{\"c\":4},\"y\":{\"c\":5}},\"\":6,\"_z9\":7}";
    static const struct { const char *path, *found; } CASES[] = {
        {".\"a b\"[].c", "2,3,"}, {".[\"a b\"][].c", "2,3,"}, {".[\"a b\"][][\"c\"]", "2,3,"}, {".\"a b\"[].\"^\"", "1,"},
        {".o[].c", ""}, {".o.x[]", ""}, {".[\"o\"].y.c", "5,"}, {".\"\"", "6,"}, {"._z9", "7,"}, {".o.z", ""}, {".a", ""}, {".o.c", ""},
        {"/a b/" "^/c", "2,3,"}, {"/o/" "^/c", ""}, {"/o/x/c", "4,"}, {"/_z9", "7,"}, {"/o/z", ""}, {"/a b/" "^", ""},   /* the spelling before jq's */
    };
    for (size_t index = 0; index < sizeof CASES / sizeof CASES[0]; index++) {
        for (size_t piece = 1; piece < sizeof DOC; piece++) {
            char scratch[8], found[32] = "";
            json_stream_t *js = json_stream_open(&CASES[index].path, 1, scratch, sizeof scratch, on_joined, found);
            for (size_t at = 0; js && at < sizeof DOC - 1; at += piece) {
                CHECK(json_stream_feed(js, DOC + at, at + piece < sizeof DOC - 1 ? piece : sizeof DOC - 1 - at));
            }
            CHECK(json_stream_end(js) && !strcmp(found, CASES[index].found));
            json_stream_close(js);
        }
    }
}

/* What kind each value was, for the options case below. */
typedef struct { json_stream_t *stream; char kinds[16]; size_t count; } option_record_t;

static void on_option(void *context, size_t path_index, const char *data, size_t length, bool truncated)
{
    option_record_t *record = context;
    (void) path_index; (void) truncated;
    static const char letters[] = "lnsoa";   /* literal, number, string, object, array */
    if (record->count < sizeof record->kinds - 1) {
        record->kinds[record->count++] = letters[json_stream_value_kind(record->stream)];
    }
    json_stream_kind_t kind = json_stream_value_kind(record->stream);
    CHECK(kind < JSON_STREAM_OBJECT || (length == 1 && data[0] == (kind == JSON_STREAM_OBJECT ? '{' : '[')));
}

/* @req PLG-133: containers are told as they open only when asked, and bytes after a document are ignored only when asked. */
static void test_options(void)
{
    static const char doc[] = "{\"a\":{\"b\":[1,\"x\",null,{},[]]}} sig 0123";
    const char *paths[] = {".a", ".a.b", ".a.b[]"};
    for (size_t chunk_size = 1; chunk_size <= sizeof doc - 1; chunk_size++) {
        char scratch[8];
        option_record_t record = {0};
        record.stream = json_stream_open(paths, 3, scratch, sizeof scratch, on_option, &record);
        json_stream_options(record.stream, JSON_STREAM_CONTAINERS | JSON_STREAM_FIRST_DOCUMENT);
        feed_chunked(record.stream, doc, chunk_size);
        CHECK(json_stream_end(record.stream));
        CHECK(!strcmp(record.kinds, "oansloa"));
        json_stream_close(record.stream);
    }
    char scratch[8];
    option_record_t record = {0};
    record.stream = json_stream_open(paths, 3, scratch, sizeof scratch, on_option, &record);
    CHECK(!json_stream_feed(record.stream, doc, sizeof doc - 1));
    CHECK(!strcmp(record.kinds, "nsl"));
    json_stream_close(record.stream);
}

int main(void)
{
    test_boundary_split_every_offset();
    test_wildcard_each_value();
    test_truncation_flagged();
    test_malformed_json_refused();
    test_no_match_no_call();
    test_large_document_bounded_state();
    test_query_sized_open();
    test_nesting_ceiling();
    test_open_refusals();
    test_path_spellings();
    test_escapes_decoded_at_every_split();
    test_escaped_names_matched_at_every_split();
    test_lwjson_leniency_refused();
    test_cut_document_and_long_number_refused();
    test_options();

    fprintf(stderr, "%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
