/* A control verb's answer (mcp_reply.c) over the real cap_control.c, with a UI thread that prints as late as it likes: what comes after
 * the caller left goes nowhere, and into no later answer. Built with AddressSanitizer by test_mcp_link.py. @req SEC-29 */
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "cap_control.h"
#include "esp_timer.h"
#include "mcp_reply.h"

static FILE *s_sink;
static char s_tag[16];

int64_t esp_timer_get_time(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec * 1000000LL + now.tv_nsec / 1000;
}

/* The core's half: the bracket opens here, the verb is the UI task's. */
void ctrl_feed_guest(const char *line)
{
    sscanf(line, "#%15s", s_tag);
    s_sink = cap_control_sink();
    printf("@@BEGIN %s\n", s_tag);
    if (strstr(line, " NOW")) {
        printf("@@OK now\n@@DONE %s\n", s_tag);
    }
}

typedef struct {
    int after_ms;
    const char *text;
    bool done;
} work_t;

static void *ui_thread(void *argument)
{
    const work_t *work = argument;
    usleep(work->after_ms * 1000);
    assert(cap_control_replies_borrow(s_sink));
    printf("%s", work->text);
    if (work->done) {
        printf("@@DONE %s\n", s_tag);
    }
    cap_control_replies_give_back();
    return NULL;
}

/* `line` run while the UI thread does `work`; its answer, or why there is none. */
static const char *run(const char *line, work_t work, char *said, size_t room)
{
    pthread_t ui;
    mcp_answer_t answer;
    pthread_create(&ui, NULL, ui_thread, &work);
    const char *why = mcp_reply_run(line, room, &answer);
    pthread_join(ui, NULL);
    snprintf(said, 4096, "%s%s", why ? why : answer.text, answer.cut ? "(cut)" : "");
    free(answer.text);
    return why;
}

int main(void)
{
    static char said[4096];
    assert(!run("TREE", (work_t) {50, "@@TREE 1\n@@W {\"name\":\"mine\"}\n@@W {\"name\":\"sys_kb\"}\n@@W {\"name\":\"sys_nav\"}\n@@W {\"name\":\"clock\"}\n@@LV end\n", true}, said, 1000));
    assert(!strcmp(said, "@@TREE 1\n@@W {\"name\":\"mine\"}\n@@W {\"name\":\"sys_kb\"}\n@@LV end\n"));   /* the panel's own layers are not the agent's */
    assert(!run("SCAN", (work_t) {0, "", true}, said, 1000) && !said[0]);                               /* nothing said is an answer */
    assert(!run("LONG", (work_t) {0, "0123456789\n0123456789\n0123456789\n", true}, said, 24) && strstr(said, "(cut)"));

    /* The caller gives up; its answer comes while nobody waits, then while the next one does. */
    assert(!strcmp(run("SLOW", (work_t) {MCP_REPLY_WAIT_MS + 300, "@@OLD 1\n", false}, said, 1000), "failed"));
    assert(!strcmp(run("TREE", (work_t) {0, "@@OLD 2\n", false}, said, 1000), "busy"));
    work_t end = {0, "@@OLD 3\n", true};
    ui_thread(&end);
    assert(!run("TREE", (work_t) {20, "@@NEW\n", true}, said, 1000) && !strcmp(said, "@@NEW\n"));

    mcp_answer_t answer;
    assert(!mcp_reply_run("NOW", 1000, &answer) && !strcmp(answer.text, "@@OK now\n"));
    free(answer.text);
    puts("an answer is its own verb's, and a late one goes nowhere");
    return 0;
}
