/* test_ai_link - link.c, told on stdin what comes and how time passes; prints what it does. test_ai_link.py plays the service. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "link.h"
#include "psa/crypto.h"

bool join_same(const uint8_t one[32], const uint8_t other[32]) { return !memcmp(one, other, 32); }   /* mqtt_link_join.c's, for mqtt_link_pair.c */

static link_t s_link;
static grant_clock_t s_clock;
static char s_where[8], s_what[8];   /* in this callback the caller does this, once */
static bool s_deaf, s_full;          /* nothing leaves; a status as long as it may be */

static void meanwhile(const char *here)
{
    if (strcmp(s_where, here)) return;
    s_where[0] = '\0';
    if (!strcmp(s_what, "down")) link_down(&s_link);
    else if (!strcmp(s_what, "up")) link_up(&s_link, s_clock);
    else printf("said %d\n", link_say(&s_link, s_clock, "input", "{}"));
}

static bool random_fill(void *bytes, size_t count)
{
    static uint8_t next = 1;
    for (size_t at = 0; at < count; at++) ((uint8_t *) bytes)[at] = next++;
    return true;
}

static bool sends(void *context, const uint8_t *bytes, size_t length)
{
    (void) context;
    if (s_deaf) return false;
    printf("send ");
    for (size_t at = 0; at < length; at++) printf("%02x", bytes[at]);
    printf("\n");
    meanwhile("send");
    return true;
}

static void status(void *context, char *payload, size_t room)
{
    (void) context;
    if (s_full) {
        memset(payload, ' ', room);
        payload[room - 1] = '\0';
    } else {
        strcpy(payload, "{}");
    }
    meanwhile("status");
}

static void proved(void *context, uint32_t now)
{
    (void) context;
    printf("proved %lu\n", (unsigned long) now);
    meanwhile("proved");
}

static void asked(void *context, const session_message_t *message)
{
    (void) context;
    meanwhile("asked");   /* the message must outlive it */
    printf("asked %s %lu %s\n", message->kind, (unsigned long) message->number, message->payload);
}

static void over(void *context)
{
    (void) context;
    printf("over\n");
    meanwhile("over");
}

static size_t unhex(const char *text, uint8_t *bytes)
{
    size_t count = 0;
    for (unsigned value; sscanf(text + 2 * count, "%2x", &value) == 1; count++) bytes[count] = (uint8_t) value;
    return count;
}

static char s_prologue[1000];
static session_ends_t s_ends = {.prologue = s_prologue};

/* What the test sets; false: not one of these. */
static bool sets(const char *line, char *rest, unsigned long value)
{
    if (!strcmp(line, "link")) unhex(rest, s_ends.link);
    else if (!strcmp(line, "mcp")) unhex(rest, s_ends.mcp_public);
    else if (!strcmp(line, "prologue")) s_prologue[unhex(rest, (uint8_t *) s_prologue)] = '\0';
    else if (!strcmp(line, "now")) s_clock.now = (uint32_t) value;
    else if (!strcmp(line, "deaf")) s_deaf = value;
    else if (!strcmp(line, "full")) s_full = value;
    else if (!strcmp(line, "in")) sscanf(rest, "%7s %7s", s_where, s_what);
    else if (!strcmp(line, "busy")) s_link.busy = value;
    else if (!strcmp(line, "number")) s_link.session.next_up = (uint32_t) value;
    else return false;
    return true;
}

static void takes(const char *text)
{
    size_t length = strlen(text) / 2;
    uint8_t *bytes = malloc(length + !length);   /* its own size, so a read past its end is seen */
    unhex(text, bytes);
    link_take(&s_link, s_clock, bytes, length);
    free(bytes);
}

static void waits(unsigned long seconds)
{
    while (seconds--) {
        s_clock.running_s++;
        if (s_clock.now) s_clock.now++;
        link_tick(&s_link, s_clock);
    }
}

static bool does(const char *line, char *rest, unsigned long value)
{
    if (!strcmp(line, "up")) link_up(&s_link, s_clock);
    else if (!strcmp(line, "down")) link_down(&s_link);
    else if (!strcmp(line, "take")) takes(rest);
    else if (!strcmp(line, "wait")) waits(value);
    else if (!strcmp(line, "say")) {
        const char *kind = strtok(rest, " ");
        link_say(&s_link, s_clock, kind, strtok(NULL, ""));
    } else {
        return false;
    }
    return true;
}

int main(void)
{
    static const link_calls_t CALLS = {random_fill, sends, status, proved, asked, over};
    static char line[20000];
    if (psa_crypto_init() != PSA_SUCCESS) return 3;
    s_link = (link_t) {.calls = &CALLS, .known = &s_ends, .session.max = 100000};
    while (fgets(line, sizeof line, stdin)) {
        char *rest = line + strcspn(line, " \n");
        if (*rest) *rest++ = '\0';
        rest[strcspn(rest, "\n")] = '\0';
        unsigned long value = strtoul(rest, NULL, 10);
        if (!sets(line, rest, value) && !does(line, rest, value)) return 2;
        printf("ready %d %d %d\n", s_link.step, s_link.session.text != NULL, s_link.clock_wrong);
        fflush(stdout);
    }
    link_down(&s_link);
    return 0;
}
