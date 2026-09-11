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

static void run_one(size_t chunk_size, const char *label)
{
    const char *paths[] = {"/device/modelName", "/device/wifiMac", "/items/^/id"};
    rec_t recs[3] = {0};
    char scratch[64];
    json_stream_t *js = json_stream_open(paths, 3, scratch, sizeof(scratch),
                                         on_value, recs);
    CHECK(js != NULL);
    feed_chunked(js, DOC, chunk_size);
    CHECK(!json_stream_error(js));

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
    const char *paths[] = {"/items/^/id"};
    wildcard_ctx_t ctx = {0};
    char scratch[32];
    json_stream_t *js = json_stream_open(paths, 1, scratch, sizeof(scratch),
                                         on_wildcard_value, &ctx);
    CHECK(js != NULL);
    feed_chunked(js, DOC, 5);
    CHECK(!json_stream_error(js));
    CHECK(ctx.n == 3);
    CHECK(strcmp(ctx.seen[0], "1") == 0);
    CHECK(strcmp(ctx.seen[1], "22") == 0);
    CHECK(strcmp(ctx.seen[2], "333") == 0);
    json_stream_close(js);
}

static void test_truncation_flagged(void)
{
    const char *paths[] = {"/device/modelName"};
    rec_t recs[1] = {0};
    char scratch[4];   /* far smaller than the real 32-byte model name */
    json_stream_t *js = json_stream_open(paths, 1, scratch, sizeof(scratch),
                                         on_value, recs);
    CHECK(js != NULL);
    feed_chunked(js, DOC, 3);
    CHECK(recs[0].hits == 1);
    CHECK(recs[0].truncated);
    CHECK(recs[0].len == 4);   /* scratch_cap, not the real 32-byte value */
    json_stream_close(js);
}

static void test_malformed_json_refused(void)
{
    const char *paths[] = {"/device/modelName"};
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
    const char *paths[] = {"/nonexistent/field"};
    rec_t recs[1] = {0};
    char scratch[64];
    json_stream_t *js = json_stream_open(paths, 1, scratch, sizeof(scratch),
                                         on_value, recs);
    CHECK(js != NULL);
    feed_chunked(js, DOC, 9);
    CHECK(!json_stream_error(js));
    CHECK(recs[0].hits == 0);
    json_stream_close(js);
}

int main(void)
{
    test_boundary_split_every_offset();
    test_wildcard_each_value();
    test_truncation_flagged();
    test_malformed_json_refused();
    test_no_match_no_call();

    fprintf(stderr, "%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
