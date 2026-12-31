/* test_ai_link - link.c, told on stdin what comes and how time passes; prints what it does. test_ai_link.py plays the service. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "link.h"
#include "psa/crypto.h"

bool join_same(const uint8_t one[32], const uint8_t other[32]) { return !memcmp(one, other, 32); }   /* mqtt_link_join.c's, for mqtt_link_pair.c */

static link_t s_link;
static grant_clock_t s_clock;

static bool random_fill(void *bytes, size_t count)
{
    static uint8_t next = 1;
    for (size_t at = 0; at < count; at++) ((uint8_t *) bytes)[at] = next++;
    return true;
}

static bool sends(void *context, const uint8_t *bytes, size_t length)
{
    (void) context;
    printf("send ");
    for (size_t at = 0; at < length; at++) printf("%02x", bytes[at]);
    printf("\n");
    return true;
}

static void status(void *context, char *payload)
{
    (void) context;
    strcpy(payload, "{}");
}

static void asked(void *context, const session_message_t *message)
{
    (void) context;
    printf("asked %s %lu\n", message->kind, (unsigned long) message->number);
}

static void over(void *context)
{
    (void) context;
    printf("over\n");
}

static size_t unhex(const char *text, uint8_t *bytes)
{
    size_t count = 0;
    for (unsigned value; sscanf(text + 2 * count, "%2x", &value) == 1; count++) bytes[count] = (uint8_t) value;
    return count;
}

int main(void)
{
    static const link_calls_t CALLS = {random_fill, sends, status, asked, over};
    static char line[20000], prologue[1000];
    static session_ends_t ends = {.prologue = prologue};
    if (psa_crypto_init() != PSA_SUCCESS) return 3;
    s_link = (link_t) {.calls = &CALLS, .ends = &ends, .session.max = 100000};
    while (fgets(line, sizeof line, stdin)) {
        char *rest = line + strcspn(line, " \n");
        if (*rest) *rest++ = '\0';
        rest[strcspn(rest, "\n")] = '\0';
        unsigned long value = strtoul(rest, NULL, 10);
        if (!strcmp(line, "link")) unhex(rest, ends.link);
        else if (!strcmp(line, "mcp")) unhex(rest, ends.mcp_public);
        else if (!strcmp(line, "prologue")) prologue[unhex(rest, (uint8_t *) prologue)] = '\0';
        else if (!strcmp(line, "now")) s_clock.now = (uint32_t) value;
        else if (!strcmp(line, "up")) link_up(&s_link, s_clock);
        else if (!strcmp(line, "down")) link_down(&s_link);
        else if (!strcmp(line, "busy")) s_link.busy = value;
        else if (!strcmp(line, "number")) s_link.session.next_up = (uint32_t) value;
        else if (!strcmp(line, "say")) {
            const char *kind = strtok(rest, " ");
            link_say(&s_link, s_clock, kind, strtok(NULL, ""));
        } else if (!strcmp(line, "take")) {
            size_t length = strlen(rest) / 2;
            uint8_t *bytes = malloc(length + !length);   /* its own size, so a read past its end is seen */
            unhex(rest, bytes);
            link_take(&s_link, s_clock, bytes, length);
            free(bytes);
        } else if (!strcmp(line, "wait")) {
            while (value--) {
                s_clock.running_s++;
                if (s_clock.now) s_clock.now++;
                link_tick(&s_link, s_clock);
            }
        } else {
            return 2;
        }
        printf("ready %d %d %d\n", s_link.step, s_link.session.text != NULL, s_link.clock_wrong);
        fflush(stdout);
    }
    link_down(&s_link);
    return 0;
}
