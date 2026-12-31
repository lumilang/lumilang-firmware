/* @req SEC-45 */
#include "link.h"

#include <stdio.h>
#include <string.h>

enum { HELLO = 1, WELCOME, PART, CALL };   /* values.json: types */
enum { EXPIRY = 60, ANSWER_WAIT = 20, CALL_EVERY = 10, RECONNECT_MAX = 120, SESSION_MAX = 82800, SESSION_END_AFTER = 3600 };
static const uint8_t RETRY[] = {5, 10, 20, 40, 60};   /* hello_retry_s */

static void wait(link_t *link, grant_clock_t clock, link_step_t step, uint32_t seconds)
{
    link->step = step;
    link->due = clock.running_s + seconds;
}

static void hello(link_t *link, grant_clock_t clock)
{
    char payload[48];
    uint8_t message[SESSION_HELLO];
    wait(link, clock, LINK_ASKED, clock.now ? RETRY[link->tries] : 1);
    if (!clock.now) return;   /* no network time yet */
    if (link->tries + 1u < sizeof RETRY) link->tries++;
    snprintf(payload, sizeof payload, "{\"at\":%lu,\"max\":%u}", (unsigned long) clock.now, (unsigned) link->session.max);
    size_t length = session_hello(&link->session, link->ends, link->calls->random_fill, payload, message);
    if (length) link->calls->send(link->context, message, length);
}

static void anew(link_t *link, grant_clock_t clock)
{
    link->tries = 0;
    hello(link, clock);
}

static void status(link_t *link, grant_clock_t clock)
{
    char payload[LINK_ANSWER];
    link->calls->status(link->context, payload);
    wait(link, clock, LINK_SAID, ANSWER_WAIT);
    link_say(link, clock, "status", payload);
}

void link_up(link_t *link, grant_clock_t clock)
{
    link_down(link);
    anew(link, clock);
}

void link_down(link_t *link)
{
    bool live = link->session.live;
    session_end(&link->session);
    link->step = LINK_DOWN;
    if (live) link->calls->over(link->context);
}

bool link_say(link_t *link, grant_clock_t clock, const char *kind, const char *payload)
{
    bool said = session_send(&link->session, clock.now + EXPIRY, kind, payload, link->calls->send, link->context);
    if (!said && link->session.spent_up && link->step != LINK_ASKED) anew(link, clock);
    return said;
}

static void welcome(link_t *link, grant_clock_t clock, const uint8_t *bytes, size_t length)
{
    char payload[SESSION_HANDSHAKE];
    bool live = link->session.live;
    session_welcome_t said = session_welcome(&link->session, link->ends, bytes, length, payload);
    if (said == SESSION_REFUSED) {
        link->clock_wrong = strstr(payload, "\"clock\"");
        wait(link, clock, LINK_REFUSED, RECONNECT_MAX);
    } else if (said == SESSION_LIVE) {
        if (live) link->calls->over(link->context);
        link->clock_wrong = false;
        link->since = clock.running_s;
        link->tries = 0;
        status(link, clock);
    }
}

void link_take(link_t *link, grant_clock_t clock, const uint8_t *bytes, size_t length)
{
    session_message_t message;
    if (link->step == LINK_DOWN || !clock.now || length < 2 || bytes[0] != 3) return;
    if (bytes[1] == WELCOME) {
        welcome(link, clock, bytes, length);
    } else if (bytes[1] == CALL && length == 2) {
        if (clock.running_s < link->call_deaf) return;
        link->call_deaf = clock.running_s + CALL_EVERY;
        anew(link, clock);
    } else if (session_take(&link->session, bytes, length, clock.now, &message)) {
        if (link->step == LINK_SAID) wait(link, clock, LINK_OPEN, link->since + SESSION_MAX - clock.running_s);
        if (strcmp(message.kind, "heard")) link->calls->asked(link->context, &message);
        session_done(&link->session);
    }
}

void link_tick(link_t *link, grant_clock_t clock)
{
    session_tick(&link->session, clock.now);
    if (link->session.live && clock.running_s - link->since > SESSION_MAX + SESSION_END_AFTER) {
        link_up(link, clock);
    } else if (link->step != LINK_DOWN && clock.running_s >= link->due && !(link->step == LINK_OPEN && link->busy)) {
        if (link->step == LINK_SAID && !link->tries++) status(link, clock);
        else if (link->step == LINK_ASKED) hello(link, clock);
        else anew(link, clock);
    }
}
