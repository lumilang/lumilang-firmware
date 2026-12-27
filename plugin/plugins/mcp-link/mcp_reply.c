/* @req SEC-29. The sink of an agent's verbs. cap_control hands it the lines of whichever task prints them, and a task that was slow prints
 * after nobody waits any more: so there is one sink for good, a verb's lines are told by its own tag, and between verbs it takes none. */
#include "mcp_reply.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "cap_control.h"
#include "esp_timer.h"

#ifndef MCP_REPLY_WAIT_MS
#define MCP_REPLY_WAIT_MS 5000
#endif
#define QUIET_MS 400              /* an answer is whole when nothing followed for so long: a scan prints after its verb is done */
#define LATE_MS 30000             /* how long a verb that never answered keeps the next one waiting */
#define LINE_MAX_BYTES 224

/* Under cap_control's lock; a line's bytes are copied outside it, into room it took inside. */
static struct {
    char *text;
    size_t room, used;
    unsigned number, writers;
    bool open, begun, done, cut, hidden;
    int64_t fed_us, last_us;
} s_reply;

/* The rows of a TREE from the first of the panel's own layers on, which the engine prints last: what the navigation bar or the console
 * strip shows is not the agent's. The keyboard is its own screen's. */
static bool of_panel(const char *line)
{
    static const char ROW[] = "@@W {\"name\":\"sys_";
    return !strncmp(line, ROW, sizeof ROW - 1) && strncmp(line + sizeof ROW - 1, "kb", 2);
}

static bool line_room(size_t length, size_t *at)
{
    size_t left = s_reply.room - s_reply.used;
    if (left < length + 2) {
        s_reply.cut = true;
        return false;
    }
    *at = s_reply.used;
    s_reply.used += length + 1;
    s_reply.writers++;
    return true;
}

static void on_reply(const char *line, void *context)
{
    (void) context;
    unsigned number = 0;
    size_t length = strlen(line), at = 0;
    bool begins = sscanf(line, "@@BEGIN m%u", &number) == 1, ends = !begins && sscanf(line, "@@DONE m%u", &number) == 1;
    bool row = !strncmp(line, "@@W ", 4), panels = of_panel(line);
    int64_t now = esp_timer_get_time();
    cap_control_critical_enter();
    bool takes = false;
    if (begins || ends) {
        bool ours = number == s_reply.number;
        s_reply.begun |= begins && ours;
        s_reply.done |= ends && ours;
    } else if (s_reply.open && s_reply.begun) {
        s_reply.hidden = row && (s_reply.hidden || panels);
        takes = !s_reply.hidden && line_room(length, &at);
    }
    s_reply.last_us = now;
    char *text = s_reply.text;
    cap_control_critical_exit();
    if (takes) {
        memcpy(text + at, line, length);
        text[at + length] = '\n';
        cap_control_critical_enter();
        s_reply.writers--;
        cap_control_critical_exit();
    }
}

static bool reply_open(char *text, size_t room)
{
    cap_control_critical_enter();
    bool busy = s_reply.number && !s_reply.done && esp_timer_get_time() - s_reply.fed_us < LATE_MS * 1000LL;
    if (!busy) {
        s_reply.text = text;
        s_reply.room = room;
        s_reply.used = 0;
        s_reply.number = s_reply.number % 999999 + 1;
        s_reply.begun = s_reply.done = s_reply.cut = s_reply.hidden = false;
        s_reply.fed_us = s_reply.last_us = esp_timer_get_time();
        s_reply.open = true;
    }
    cap_control_critical_exit();
    return !busy;
}

/* Nothing writes into the text once this returned. */
static void reply_close(mcp_answer_t *answer)
{
    unsigned writers;
    cap_control_critical_enter();
    s_reply.open = false;
    cap_control_critical_exit();
    do {
        cap_control_critical_enter();
        writers = s_reply.writers;
        cap_control_critical_exit();
        if (writers) usleep(1000);
    } while (writers);
    s_reply.text[s_reply.used] = '\0';
    answer->cut = s_reply.cut;
    s_reply.text = NULL;
}

/* Done, and quiet since; one that said nothing yet may still have a scan running. */
static bool reply_whole(int64_t now)
{
    cap_control_critical_enter();
    bool whole = s_reply.done && s_reply.used && now - s_reply.last_us >= QUIET_MS * 1000LL;
    cap_control_critical_exit();
    return whole;
}

const char *mcp_reply_run(const char *line, size_t room, mcp_answer_t *answer)
{
    char tagged[LINE_MAX_BYTES];
    *answer = (mcp_answer_t) {.text = malloc(room)};
    const char *why = !answer->text ? "too_big" : !reply_open(answer->text, room) ? "busy" : NULL;
    if (why) {
        free(answer->text);
        answer->text = NULL;
        return why;
    }
    int64_t started = s_reply.fed_us;
    snprintf(tagged, sizeof tagged, "#m%u %s", s_reply.number, line);
    bool bound = cap_control_replies_to(on_reply, NULL);
    if (bound) {
        FILE *sink = cap_control_sink();
        cap_control_feed_guest(tagged);
        while (!reply_whole(esp_timer_get_time()) && esp_timer_get_time() - started < MCP_REPLY_WAIT_MS * 1000LL) {
            usleep(20000);
            cap_control_replies_flush(sink);
        }
        cap_control_replies_flush(sink);
        cap_control_replies_release();
    }
    reply_close(answer);
    if (bound && s_reply.done) {
        return NULL;
    }
    s_reply.done |= !bound;   /* it was never fed */
    free(answer->text);
    answer->text = NULL;
    return "failed";
}
