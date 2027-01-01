/* @req PLG-133 @req PLG-59
 *
 * json_pick keeps what a first-member reader reaches: the first of a member named twice and everything under it,
 * every array element, whole strings cut at an embedded NUL; the same at every split; and nothing for a document
 * that is malformed, cut short or holds a value longer than asked.
 *
 *     bash plugin/test/host_tests.sh cc
 */
#include <stdio.h>
#include <string.h>

#include "json_pick.h"

static int passed, failed;
#define CHECK(condition) do { \
    if (condition) { passed++; } \
    else { failed++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); } \
} while (0)

static const char *const PATHS[] = {".id", ".set", ".set[]", ".set[].id", ".inner", ".inner.name"};
enum { ID, SET, MEMBER, MEMBER_ID, INNER, INNER_NAME };

/* Every kept value as "path:kind:text;" in document order. */
static void describe(const json_pick_t *pick, char *out, size_t room)
{
    static const char letters[] = "lnsoa";
    size_t used = 0;
    out[0] = '\0';
    for (size_t index = 0; index < json_pick_count(pick) && used < room; index++) {
        used += (size_t) snprintf(out + used, room - used, "%zu:%c:%s;", json_pick_path(pick, index),
                                  letters[json_pick_kind(pick, index)], json_pick_text(pick, index));
    }
}

/* `text` fed in pieces of `size` bytes, described; "refused" when json_pick refuses it. */
static const char *picked(const char *text, size_t size, size_t longest)
{
    static char out[512];
    json_pick_t *pick = json_pick_open(PATHS, sizeof PATHS / sizeof PATHS[0], longest);
    bool ok = pick != NULL;
    for (size_t at = 0; ok && at < strlen(text); at += size) {
        size_t take = strlen(text) - at < size ? strlen(text) - at : size;
        char piece[64];
        memset(piece, 0xAA, sizeof piece);
        memcpy(piece, text + at, take);
        ok = json_pick_feed(pick, piece, take);
    }
    ok = ok && json_pick_end(pick);
    if (ok) {
        describe(pick, out, sizeof out);
    } else {
        snprintf(out, sizeof out, "refused");
    }
    json_pick_close(pick);
    return out;
}

/* The same answer at every split, and that answer is `want`. */
static void every_split(const char *text, const char *want)
{
    char whole[512];
    snprintf(whole, sizeof whole, "%s", picked(text, strlen(text) ? strlen(text) : 1, 64));
    CHECK(!strcmp(whole, want) || (fprintf(stderr, "  got  %s\n  want %s\n", whole, want), 0));
    for (size_t size = 1; size < strlen(text) && size <= 64; size++) {
        CHECK(!strcmp(picked(text, size, 64), whole));
    }
}

static void test_first_member_wins(void)
{
    every_split("{\"id\":\"a\",\"id\":\"b\"}", "0:s:a;");
    every_split("{\"id\":1,\"id\":\"b\"}", "0:n:1;");
    /* the second `inner` and its name are unreachable, as are the second name of the first */
    every_split("{\"inner\":{\"name\":\"x\",\"name\":\"y\"},\"inner\":{\"name\":\"z\"}}", "4:o:{;5:s:x;");
    every_split("{\"inner\":{},\"inner\":{\"name\":\"z\"}}", "4:o:{;");
    every_split("{\"inner\":\"text\",\"inner\":{\"name\":\"z\"}}", "4:s:text;");
}

static void test_each_element_counts(void)
{
    every_split("{\"set\":[{\"id\":\"a\",\"id\":\"b\"},{\"id\":\"c\"},\"d\",{}]}",
                "1:a:[;2:o:{;3:s:a;2:o:{;3:s:c;2:s:d;2:o:{;");
    every_split("{\"set\":[],\"set\":[{\"id\":\"z\"}]}", "1:a:[;");
    every_split("{\"set\":{\"k\":{\"id\":\"x\"},\"id\":7}}", "1:o:{;");   /* an object is no list */
}

static void test_strings_whole(void)
{
    every_split("{\"id\":\"a\\u0000b\"}", "0:s:a;");
    every_split("{\"id\":\"\\u00e4\\\"\"}", "0:s:\xc3\xa4\";");
    CHECK(!strcmp(picked("{\"id\":\"0123456789\"}", 3, 10), "0:s:0123456789;"));
    CHECK(!strcmp(picked("{\"id\":\"0123456789\"}", 3, 9), "refused"));   /* longer than asked for: no short value */
}

static void test_refusals(void)
{
    static const char whole[] = "{\"id\":\"a\",\"set\":[{\"id\":\"b\"}]}";
    for (size_t cut = 0; cut < sizeof whole - 1; cut++) {
        char prefix[sizeof whole];
        memcpy(prefix, whole, cut);
        prefix[cut] = '\0';
        CHECK(!strcmp(picked(prefix, 1, 64), "refused"));
    }
    CHECK(!strcmp(picked("{\"id\":\"a\",}", 1, 64), "refused"));
    CHECK(!strcmp(picked("{\"id\":01}", 1, 64), "refused"));
    CHECK(!strcmp(picked("\"id\"", 1, 64), "refused"));
    CHECK(!strcmp(picked("{\"id\":\"a\"}\nsig 00ff\n", 1, 64), "0:s:a;"));   /* the bytes after a document are not read */
    CHECK(!strcmp(picked("[1,{\"id\":\"a\"}]", 1, 64), ""));
    const char *orphan[] = {".set[].id"};
    CHECK(json_pick_open(orphan, 1, 8) == NULL);   /* its parents are not in the set */
    const char *missing[] = {".id", NULL};
    CHECK(json_pick_open(missing, 2, 8) == NULL);
    CHECK(json_pick_read(PATHS, 6, NULL, 0) == NULL);
    CHECK(json_pick_first(NULL, ID, JSON_STREAM_STRING) == NULL);
}

static void test_first_reads_kind(void)
{
    static const char text[] = "{\"id\":7,\"inner\":{\"name\":\"n\"}}";
    json_pick_t *pick = json_pick_read(PATHS, 6, text, sizeof text - 1);
    json_stream_kind_t kind;
    CHECK(pick && json_pick_has(pick, INNER, &kind) && kind == JSON_STREAM_OBJECT);
    CHECK(json_pick_first(pick, ID, JSON_STREAM_STRING) == NULL);
    CHECK(json_pick_first(pick, ID, JSON_STREAM_NUMBER) && !strcmp(json_pick_first(pick, ID, JSON_STREAM_NUMBER), "7"));
    CHECK(!json_pick_has(pick, SET, &kind));
    json_pick_close(pick);
}

/* A member is looked for inside its own element only, never borrowed from the next. */
static void test_within_one_element(void)
{
    static const char text[] = "{\"set\":[{},{\"id\":\"b\"},\"c\",{\"id\":3}]}";
    json_pick_t *pick = json_pick_read(PATHS, 6, text, sizeof text - 1);
    const char *found[4] = {"unset", "unset", "unset", "unset"};
    int element = 0;
    for (size_t index = 0; pick && index < json_pick_count(pick); index++) {
        if (json_pick_path(pick, index) == MEMBER && element < 4) {
            found[element++] = json_pick_within(pick, index, MEMBER_ID, JSON_STREAM_STRING);
        }
    }
    CHECK(element == 4 && !found[0] && found[1] && !strcmp(found[1], "b") && !found[2] && !found[3]);
    json_pick_close(pick);
}

/* The same paths as they were spelled before jq's, for a capability written against them. */
static void test_older_spelling(void)
{
    static const char *const OLD[] = {"/id", "/set", "/set/" "^", "/set/" "^/id", "/inner", "/inner/name"};
    static const char text[] = "{\"id\":\"a\",\"set\":[{\"id\":\"b\"}],\"inner\":{\"name\":1}}";
    char said[2][256];
    for (size_t spelling = 0; spelling < 2; spelling++) {
        json_pick_t *pick = json_pick_read(spelling ? OLD : PATHS, 6, text, sizeof text - 1);
        CHECK(pick != NULL);
        describe(pick, said[spelling], sizeof said[spelling]);
        json_pick_close(pick);
    }
    CHECK(said[0][0] && !strcmp(said[0], said[1]));
}

int main(void)
{
    test_older_spelling();
    test_first_member_wins();
    test_each_element_counts();
    test_strings_whole();
    test_refusals();
    test_first_reads_kind();
    test_within_one_element();
    fprintf(stderr, "%d passed, %d failed\n", passed, failed);
    return failed != 0;
}
