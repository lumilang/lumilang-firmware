/* Documents are parsed on other tasks than the screen's (Local editing's server, the worker that talks to a server) while
 * the screen looks members up by name in its own, through the one name index the parser keeps. Built with the thread
 * sanitizer, which ends the run at any state the two share unguarded; with BOTH_LOOK the second task looks names up too,
 * and the run must fail, so the test would notice. @req PLG-198 */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "luminode.h"

_Static_assert(300 > LUMINODE_NAMES_MIN, "a root of that many members is looked up through the index");

enum { MEMBERS = 300, ROUNDS = 300 };

static luminode_doc_t *parsed(const char *text, size_t piece, luminode_err_t *error)
{
    luminode_stream_t *stream = luminode_stream_new();
    size_t length = strlen(text);
    for (size_t from = 0; from < length; from += piece) luminode_stream_feed(stream, text + from, length - from < piece ? length - from : piece);
    return luminode_stream_finish(stream, error);
}

static char *many_members(const char *prefix)
{
    char *text = malloc(MEMBERS * 32), *end = text;
    end += sprintf(end, "{");
    for (int member = 0; member < MEMBERS; member++) end += sprintf(end, "%s\"%s%d\":\"v%d\"", member ? "," : "", prefix, member, member);
    sprintf(end, "}");
    return text;
}

/* Every member of `document` found by its name, with its own value. */
static int wrong_members(const luminode_doc_t *document, const char *prefix)
{
    int wrong = 0;
    for (int member = 0; member < MEMBERS; member++) {
        char number[12], value[16], want[16];
        unsigned length = (unsigned) sprintf(number, "%d", member);
        uint16_t found = luminode_find_name(document, luminode_root(document), prefix, (unsigned) strlen(prefix), number, length);
        luminode_str_copy(document, found, value, sizeof value);
        sprintf(want, "v%d", member);
        wrong += !found || strcmp(value, want) != 0;
    }
    return wrong;
}

static void *other_task(void *text)
{
    long wrong = 0;
    for (int round = 0; round < ROUNDS; round++) {
        luminode_err_t error;
        luminode_doc_t *document = parsed(text, 61, &error);
        wrong += !document;
#ifdef BOTH_LOOK
        wrong += wrong_members(document, "b");
#endif
        luminode_free(document);
        document = parsed("{\"b\":[1,2,{\"c\":}", 3, &error);   /* a refused one gives all of it back */
        wrong += document != NULL;
    }
    return (void *) wrong;
}

int main(void)
{
    char *mine = many_members("a"), *theirs = many_members("b");
    pthread_t tasks[2];
    for (int task = 0; task < 2; task++) pthread_create(&tasks[task], NULL, other_task, theirs);
    long wrong = 0;
    for (int round = 0; round < ROUNDS; round++) {
        luminode_err_t error;
        luminode_doc_t *document = parsed(mine, 4096, &error);
        wrong += wrong_members(document, "a");
        luminode_names_release();
        luminode_free(document);
    }
    for (int task = 0; task < 2; task++) {
        void *failed;
        pthread_join(tasks[task], &failed);
        wrong += (long) failed;
    }
    free(mine);
    free(theirs);
    printf("test_parse_tasks: %ld wrong\n", wrong);
    return wrong != 0;
}
