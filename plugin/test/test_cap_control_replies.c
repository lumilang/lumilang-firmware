/* @req LAB-13
 * cap_control's reply routing across real threads (display-fleet#3330): a sink's fn runs inside a printf only on
 * the bound thread until it releases, a borrower's lines are handed over at give-back outside any printf, any other
 * thread's output reaches no sink, two threads' fragments never join, a queue over its bound says so, and a held
 * sink queues even the bound thread's lines. Built by plugin/test/host_tests.sh. */
#include <pthread.h>
#include <stdio.h>
#include <string.h>

#include "cap_control.h"

#define SAID_MAX 128

static int checks, fails;
static char said[SAID_MAX][128];
static pthread_t said_on[SAID_MAX];
static int said_count;
static pthread_t main_thread;
static FILE *sink;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        fprintf(stderr, "  FAIL  %s\n", what);
    }
}

static void record(const char *line, void *context)
{
    (void) context;
    if (said_count < SAID_MAX) {
        snprintf(said[said_count], sizeof(said[0]), "%s", line);
        said_on[said_count++] = pthread_self();
    }
}

static void other(const char *line, void *context)
{
    (void) line;
    (void) context;
}

static void on_thread(void *(*body)(void *))
{
    pthread_t thread;
    pthread_create(&thread, NULL, body, NULL);
    pthread_join(thread, NULL);
}

static void *unbound(void *unused)
{
    (void) unused;
    ok(cap_control_sink() == NULL, "a thread nobody bound or lent a sink to has none");
    printf("@@UNBOUND\n");
    return NULL;
}

static void *borrower(void *unused)
{
    (void) unused;
    ok(cap_control_replies_borrow(sink), "a known sink can be borrowed");
    ok(cap_control_sink() == sink, "and is then this thread's sink");
    printf("@@LENT 1\n@@LE");
    ok(said_count == 0, "a borrower's line never reaches fn inside its printf");
    printf("NT 2\n@@TAIL");
    cap_control_replies_give_back();
    ok(said_count == 3 && !strcmp(said[0], "@@LENT 1") && !strcmp(said[1], "@@LENT 2") && !strcmp(said[2], "@@TAIL"),
       "giving it back hands its lines over in order, the unterminated last one included");
    ok(said_count && pthread_equal(said_on[0], pthread_self()), "on the borrower's own thread");
    ok(cap_control_sink() == NULL, "and leaves the thread with no sink");
    return NULL;
}

static void *fragment_thread(void *unused)
{
    (void) unused;
    cap_control_replies_borrow(sink);
    printf("@@Y\n");
    cap_control_replies_give_back();
    return NULL;
}

static void *flooder(void *unused)
{
    (void) unused;
    char line[1100];
    memset(line, 'x', sizeof(line) - 1);
    line[sizeof(line) - 1] = '\0';
    cap_control_replies_borrow(sink);
    for (int line_index = 0; line_index < 70; line_index++) {
        printf("@@%s\n", line);
    }
    cap_control_replies_give_back();
    return NULL;
}

static void *borrower_held(void *unused)
{
    (void) unused;
    cap_control_replies_borrow(sink);
    printf("@@HELD 2\n");
    cap_control_replies_give_back();
    return NULL;
}

static void *second_transport(void *unused)
{
    (void) unused;
    ok(cap_control_replies_to(other, NULL) && cap_control_sink() && cap_control_sink() != sink,
       "a second transport gets a sink of its own");
    return NULL;
}

int main(void)
{
    main_thread = pthread_self();
    ok(!cap_control_replies_borrow(NULL), "nothing is lent for a NULL sink");
    ok(cap_control_replies_to(record, NULL), "the main thread binds a sink");
    sink = cap_control_sink();
    ok(sink != NULL, "and has it");
    ok(cap_control_replies_to(record, NULL) && cap_control_sink() == sink, "binding again with the same fn reuses it");

    printf("@@BOUND\n");
    ok(said_count == 1 && !strcmp(said[0], "@@BOUND") && pthread_equal(said_on[0], main_thread),
       "the bound thread's line reaches fn inside its own printf");

    said_count = 0;
    cap_control_replies_release();
    printf("@@RELEASED\n");
    cap_control_replies_flush(sink);
    ok(said_count == 0 && cap_control_sink() == NULL, "released, the bound thread's output reaches no sink");
    ok(cap_control_replies_to(record, NULL) && cap_control_sink() == sink, "and binding again restores it");

    said_count = 0;
    on_thread(unbound);
    cap_control_replies_flush(sink);
    ok(said_count == 0, "an unbound thread's line reaches no sink, now or at a flush");

    on_thread(borrower);
    said_count = 0;
    cap_control_replies_flush(sink);
    ok(said_count == 0, "and a later flush has nothing left to hand over");

    said_count = 0;
    printf("@@X");
    on_thread(fragment_thread);
    printf("Z\n");
    cap_control_replies_flush(sink);
    ok(said_count == 2 && !strcmp(said[0], "@@Y") && !strcmp(said[1], "@@XZ"),
       "fragments from two threads are never joined into one line");

    said_count = 0;
    fprintf(sink, "@@DIRECT\n");
    ok(said_count == 0, "a line written to the sink itself is queued, not called");
    cap_control_replies_flush(sink);
    ok(said_count == 1 && !strcmp(said[0], "@@DIRECT"), "and handed over at a flush");

    said_count = 0;
    on_thread(flooder);
    cap_control_replies_flush(sink);
    unsigned lost = 0;
    ok(said_count >= 2 && sscanf(said[said_count - 1], "@@ERR %u reply lines lost", &lost) == 1
       && said_count - 1 + (int) lost == 70, "a queue over its bound reports exactly how many lines it lost, last");
    said_count = 0;
    cap_control_replies_flush(sink);
    ok(said_count == 0, "and says it once");

    said_count = 0;
    cap_control_replies_hold(sink, true);
    printf("@@HELD 1\n");
    on_thread(borrower_held);
    cap_control_replies_flush(sink);
    ok(said_count == 0, "a held sink's bound line queues and a flush hands over nothing");
    cap_control_replies_hold(sink, false);
    cap_control_replies_flush(sink);
    ok(said_count == 2 && !strcmp(said[0], "@@HELD 1") && !strcmp(said[1], "@@HELD 2"),
       "let go, a flush hands the held lines over in order");

    on_thread(second_transport);
    fprintf(stderr, "test_cap_control_replies: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
