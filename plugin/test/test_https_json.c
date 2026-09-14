/* @req PLG-58
 * @req PLG-59
 *
 * The composed streaming path - https_json_get()/post() over
 * cap_https_get_stream()/post_stream() over json_stream_feed() - end to end,
 * with nothing between the pieces mocked out.
 *
 * Issue #488 is why it exists: each piece had its own test and the seam had
 * none, so two bugs that are only visible together (cap_https.c's read loop
 * and json_stream.h's json_stream_end(), which say why) shipped.
 *
 *   JSONSL=$(python3 ../../tools/fetchdep.py ../plugins/json-stream/deps/jsonsl.json)
 *   cc -Wall -Wextra -Werror -o test_https_json test_https_json.c \
 *      ../plugins/https-json/https_json.c \
 *      ../plugins/json-stream/json_stream.c "$JSONSL/jsonsl.c" \
 *      ../host/fakes/fake_cap_https.c ../host/fakes/fake_cap_tcp.c \
 *      ../host/fakes/fake_reset.c \
 *      -I../plugins/https-json/include -I../plugins/json-stream/include \
 *      -I"$JSONSL" \
 *      -I../caps/cap_https/include -I../caps/cap_tcp/include \
 *      -I../host/shim -I../host/fakes
 */
#include <stdio.h>
#include <string.h>

#include "fakes.h"
#include "https_json.h"

static int g_pass, g_fail;
#define CHECK(cond) do { \
    if (cond) { g_pass++; } \
    else { g_fail++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

#define URL "http://tv/api"

static const char *PATHS[] = { "/device/name", "/device/id", "/items/^/id" };

/* A document whose interesting field sits early, so that a cut past it
 * leaves the value matched and the document unfinished at the same time -
 * which is the state a caller cannot tell from a complete fetch without
 * both halves of the #488 fix. */
static const char *DOC =
    "{\"device\":{\"name\":\"Fernseher\",\"id\":\"abc123\"},"
    "\"items\":[{\"id\":\"one\"},{\"id\":\"two\"}]}";

/* A world with a network, and one rule that answers `body`. Every case is
 * this plus the one thing it varies, so only that one thing is on the page.
 * Chunk size and truncation are set afterwards: fake_https_reset() clears
 * them, and a cut applies to the rule just programmed. */
static void serve(const char *body)
{
    fake_https_reset();
    fake_tcp_set_up(ESP_OK);
    if (body) {
        fake_https_reply("/api", body);
    }
}

static esp_err_t fetch(https_json_value_t out[3])
{
    memset(out, 0, 3 * sizeof(out[0]));
    return https_json_get(URL, PATHS, out, 3);
}

/* ---------------------------------------------------- the fetch that works */

static void test_whole_body(size_t chunk)
{
    serve(DOC);
    fake_https_stream_chunk_size(chunk);

    https_json_value_t out[3];
    esp_err_t err = fetch(out);

    if (err != ESP_OK) {
        fprintf(stderr, "  (chunk size %u)\n", (unsigned) chunk);
    }
    CHECK(err == ESP_OK);
    CHECK(out[0].found && strcmp(out[0].buf, "Fernseher") == 0);
    CHECK(out[1].found && strcmp(out[1].buf, "abc123") == 0);
    /* A `^` path keeps the last match - https_json.h's own contract. */
    CHECK(out[2].found && strcmp(out[2].buf, "two") == 0);
    CHECK(!out[0].truncated);
}

/* Every chunk size from one byte up, through the fake rather than through
 * jsonsl directly: this is the composition being proven, not the parser.
 * fake_https_stream_chunk_size() had no caller before this file. */
static void test_every_boundary(void)
{
    for (size_t n = 1; n <= strlen(DOC) + 1; n++) {
        test_whole_body(n);
    }
    test_whole_body(0);        /* 0 means the whole body in one call */
}

/* ------------------------------------------- the fetch that stops part way */

/* #488's pair, in one call. The peer sends the first 40 bytes - past
 * "name", so the path the caller asked for HAS matched and out[0] holds a
 * real, correct value - and then closes cleanly. Nothing errored: no byte
 * was malformed, no read returned -1. Before the fix this answered ESP_OK
 * and a caller had no way to know it held a fragment. */
static void test_cut_mid_document(void)
{
    size_t deliver = 40;
    CHECK(deliver < strlen(DOC));
    CHECK(strstr(DOC, "Fernseher") - DOC + strlen("Fernseher\"") < deliver);

    serve(DOC);
    fake_https_truncate_after(deliver);

    https_json_value_t out[3];
    esp_err_t err = fetch(out);

    CHECK(err != ESP_OK);
    CHECK(https_json_why()[0] != '\0');
    /* The prefix reached the parser and the path matched, and it is still a
     * refusal - not a double that failed before delivering anything. Without
     * it, out[0] is what samsung-tv writes to NVS. */
    CHECK(out[0].found && strcmp(out[0].buf, "Fernseher") == 0);
}

/* The other half on its own, because no host test can reach the real
 * run_stream() (it needs esp_http_client and a socket): a transport
 * reporting nothing wrong, and a body that simply stops. Every prefix of
 * the document, at every offset, refused - including the empty one, and
 * including the offsets where a path has already matched. */
static void test_cut_at_every_offset(void)
{
    size_t n = strlen(DOC);
    size_t matched = 0;
    for (size_t at = 0; at <= n; at++) {
        char cut[256];
        memcpy(cut, DOC, at);
        cut[at] = '\0';

        serve(cut);                          /* an honest, complete delivery */
        fake_https_stream_chunk_size(at % 7 + 1);

        https_json_value_t out[3];
        esp_err_t err = fetch(out);
        bool want_fail = at < n;             /* only the whole thing is whole */
        if ((err == ESP_OK) != !want_fail) {
            fprintf(stderr, "FAIL %s:%d: %u-byte prefix answered %d\n",
                    __FILE__, __LINE__, (unsigned) at, (int) err);
            g_fail++;
            return;
        }
        if (want_fail && out[0].found) {
            matched++;
        }
    }
    /* Refused even where a value had already been extracted, which is the
     * case the old cJSON_Parse() covered and json_stream_error() did not. */
    CHECK(matched > 0);
    g_pass++;
}

/* POST composes the same way, and a whole document is still accepted when
 * it is whole - the guard above must not have become a blanket refusal.
 * The body and method are read back because cap_https once posted every
 * body with Content-Length: 0 and a double is what found it. */
static void test_post_round_trip(void)
{
    serve(DOC);

    https_json_value_t out[3] = {0};
    esp_err_t err = https_json_post(URL, "application/json",
                                    NULL, "{\"q\":1}", PATHS, out, 3);
    CHECK(err == ESP_OK);
    CHECK(out[0].found && strcmp(out[0].buf, "Fernseher") == 0);
    CHECK(strcmp(fake_https_last_method(), "POST") == 0);
    CHECK(strcmp(fake_https_last_body(), "{\"q\":1}") == 0);
}

/* A document that IS a bare scalar has no closing delimiter, so "everything
 * that opened has closed" cannot be asked of it directly. `true` is whole;
 * `tru` is the same #488 shape and must not pass as it. */
static void test_truncated_root_scalar(void)
{
    /* No bare root string: jsonsl refuses one outright
     * (STRING_OUTSIDE_CONTAINER), which is its own limit and predates this. */
    const char *whole[] = { "true", "123", "-1.5e3" };
    const char *cut[] = { "tru", "fals", "1e", "-" };
    const char *p[] = { "/a" };
    https_json_value_t out[1];

    for (size_t i = 0; i < sizeof(whole) / sizeof(whole[0]); i++) {
        serve(whole[i]);
        CHECK(https_json_get(URL, p, out, 1) == ESP_OK);
    }
    for (size_t i = 0; i < sizeof(cut) / sizeof(cut[0]); i++) {
        serve(cut[i]);
        CHECK(https_json_get(URL, p, out, 1) == ESP_FAIL);
    }
}

/* A body that really is malformed - the case that already worked - still
 * reports the same way, so the new refusal has not swallowed the old one. */
static void test_malformed_still_refused(void)
{
    serve("{\"device\": }");

    https_json_value_t out[3];
    CHECK(fetch(out) == ESP_FAIL);
}

/* A transport failure stays a transport failure, and keeps its own
 * sentence - json_stream_end() must not overwrite the reason. */
static void test_transport_failure_wins(void)
{
    serve(NULL);
    fake_https_fail_why("/api", ESP_ERR_TIMEOUT, "the handshake ran out of time");

    https_json_value_t out[3];
    CHECK(fetch(out) == ESP_ERR_TIMEOUT);
    CHECK(strstr(https_json_why(), "handshake") != NULL);
}

int main(void)
{
    test_every_boundary();
    test_cut_mid_document();
    test_cut_at_every_offset();
    test_truncated_root_scalar();
    test_post_round_trip();
    test_malformed_still_refused();
    test_transport_failure_wins();

    printf("test_https_json: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
