/* The pairing screen as builtin_document() lends it, piece by piece, against the same screen loaded
 * from its whole text: the same tree in every state, loaded once and then only given its new state, and at no moment as
 * much memory taken. @req FMT-31 @req CAP-6 */
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { GLASS_WIDTH = 480, GLASS_HEIGHT = 320, REFRESH_MS = 33 };   /* world()'s glass (lumilang_records_rig.h) */

#include "lumilang_doc.h"
#include "lumilang_records_rig.h"

/* These stand before libc's for the engine's library too. */
void *__libc_malloc(size_t size);
void *__libc_calloc(size_t count, size_t size);
void *__libc_realloc(void *old, size_t size);
void __libc_free(void *block);
static long s_held, s_peak;

static void *held(void *block)
{
    s_held += block ? (long) malloc_usable_size(block) : 0;
    if (s_held > s_peak) s_peak = s_held;
    return block;
}

void *malloc(size_t size) { return held(__libc_malloc(size)); }
void *calloc(size_t count, size_t size) { return held(__libc_calloc(count, size)); }
void free(void *block)
{
    s_held -= block ? (long) malloc_usable_size(block) : 0;
    __libc_free(block);
}
void *realloc(void *old, size_t size)
{
    long before = old ? (long) malloc_usable_size(old) : 0;
    void *block = __libc_realloc(old, size);
    if (block || !size) s_held -= before;
    return held(block);
}

static int s_reads;   /* times the entry was read */
static char s_text[65536];
static size_t s_length;

static bool read_so(luminode_stream_t *stream, const char *text, size_t length)
{
    s_reads += !s_length;
    memcpy(s_text + s_length, text, length);
    s_length += length;
    return luminode_stream_feed(stream, text, length);
}

#define luminode_stream_feed read_so
#define TAG builtin_doc_tag
#include "../main/builtin_doc.c"
#undef TAG
#undef luminode_stream_feed

static const char WHOLE[] = {
#include "pair_text.inc"
};
static const char EMPTY[] = "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"width\":\"fill\",\"height\":\"fill\"}}";
static const char *const STATES[] = {
    "{\"scene\":1,\"typing\":0,\"title\":\"Pair\",\"code\":123456,\"info\":0}",
    "{\"scene\":1,\"typing\":0,\"title\":\"Pair\",\"code\":987650,\"info\":0}",
    "{\"scene\":1,\"typing\":0,\"title\":\"Pair\",\"code\":987650,\"info\":1}",
    "{\"scene\":2,\"typing\":0,\"title\":\"No code\"}",
};

static lumilang_err_t from_text(const char *state, lumilang_report_t *report)
{
    char *text = strdup(WHOLE);   /* as it was: the whole text in the heap until the screen stood */
    lumilang_err_t result = lumilang_load_local(text, state, report);
    free(text);
    return result;
}

static lumilang_err_t from_pieces(const char *state, lumilang_report_t *report) { return lumilang_load_local(builtin_document("pair"), state, report); }

/* What stands on the glass after it, as text the caller frees; `peak`: the most memory it took. */
static char *shown(lumilang_err_t (*load)(const char *, lumilang_report_t *), const char *state, long *peak)
{
    lumilang_report_t report;
    char *text = NULL;
    size_t length = 0;
    long before = s_held;
    s_peak = s_held;
    s_length = 0;
    lumilang_err_t result = load(state, &report);
    *peak = s_peak - before;
    FILE *out = open_memstream(&text, &length);
    rig_run(rig_now() + 40);
    fprintf(out, "%d %d\n", (int) result, report.nodes);
    lumilang_dump_json(out);
    fclose(out);
    return text;
}

static void the_same_screen_in_every_state(void)
{
    lumilang_report_t report;
    long whole, pieces;
    rig_load(EMPTY, NULL, &report);
    free(shown(from_pieces, STATES[0], &pieces));   /* the host opens its zlib and libcrypto at the first use */
    for (size_t at = 0; at < sizeof STATES / sizeof STATES[0]; at++) {
        start("a screen read in pieces differs from its text");
        rig_load(EMPTY, NULL, &report);
        char *first = shown(from_text, STATES[at], &whole);
        rig_load(EMPTY, NULL, &report);
        char *second = shown(from_pieces, STATES[at], &pieces);
        if (strcmp(first, second) || strlen(first) < 200 || first[0] != '0') broke("state %zu.", at);
        else passed();
        start("the text put together from the pieces is not the document's");
        if (s_length != strlen(WHOLE) || memcmp(s_text, WHOLE, s_length)) broke("%zu bytes of %zu.", s_length, strlen(WHOLE));
        else passed();
        printf("  peak: %ld from the text, %ld in pieces\n", whole, pieces);
        start("reading in pieces takes as much memory");
        if (pieces + 8 * 1024 > whole) broke("%ld and %ld.", pieces, whole);   /* the chip's decoder takes that much more than the host's */
        else passed();
        free(first);
        free(second);
    }
}

static void once_up_it_is_not_parsed_again(void)
{
    lumilang_report_t report;
    long peak;
    rig_load(EMPTY, NULL, &report);
    free(shown(from_pieces, STATES[0], &peak));
    s_reads = 0;
    long opened = peak;
    char *changed = shown(from_pieces, STATES[1], &peak);
    start("the screen that is up was parsed again");
    if (s_reads || peak * 2 > opened) broke("read %d times, %ld of %ld.", s_reads, peak, opened);
    else passed();
    rig_load(EMPTY, NULL, &report);
    char *fresh = shown(from_pieces, STATES[1], &peak);
    start("a new state shows something else than a new load");
    if (strcmp(changed, fresh)) broke("%s", "");
    else passed();
    free(changed);
    free(fresh);
}

static void a_screen_that_is_none(void)
{
    lumilang_report_t report;
    long before = s_held;
    start("a name that is no screen");
    if (lumilang_load_local(builtin_document("nothing"), "{}", &report) != LUMILANG_ERR_INVALID_ARG || s_held != before) broke("held %ld more.", s_held - before);
    else passed();
}

static size_t reserve_only(void) { return LUMINODE_HEAP_RESERVE; }

static void the_decoder_leaves_the_reserve(void)
{
    enum { DECODER_BYTES = 16 * 1024 };
    size_t (*heap_free)(void) = luminode_heap_free;
    void *roomy = take(DECODER_BYTES);   /* the host's own decoder borrows nothing, so its source is asked itself */
    luminode_heap_free = reserve_only;
    void *tight = take(DECODER_BYTES);
    luminode_heap_free = heap_free;
    start("the decoder takes the memory kept for Wi-Fi and TLS");
    if (!roomy || tight) broke("lent with room %d, with the reserve alone %d.", roomy != NULL, tight != NULL);
    else passed();
    give(roomy);
    give(tight);
}

int main(void)
{
    printf("FMT-31: the pairing screen read piece by piece\n\n");
    world();
    the_same_screen_in_every_state();
    once_up_it_is_not_parsed_again();
    a_screen_that_is_none();
    the_decoder_leaves_the_reserve();
    printf("\nFMT-31: %d check(s), %d failure(s)\n", checks, fails);
    return fails ? 1 : 0;
}
